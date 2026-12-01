"""edge_error.py — offline measurement for the SDF engine design (P-004 / P-011, council 2026-11-21).

Question (both Opus answers, «≈0.3·h» by hand): how far does the surface reconstructed from a grid of EXACT signed distances
(trilinear / bilinear interpolation, what a brick cache renders) deviate from the true surface at sharp features, as a function of
the cell size h? And which gaps collapse? And what does narrow-band clamping + 8/16-bit quantisation add?

Method: exact SDFs (convex polygon / box, union by min) sampled on a grid of step h whose origin is RANDOMLY shifted per trial (no
lucky alignment); the reconstruction is evaluated on a fine grid (h/32 in 2D, h/16 in 3D); every sign change of the reconstructed
field between neighbouring fine samples is a point of the reconstructed surface; its |exact SDF| is its distance to the true surface.
Reported in units of h (max over all points and trials; mean of the per-trial max). Flat faces must give ~0 (sanity check).

Run:  python -X utf8 engine/bench/offline/edge_error.py   → engine/bench/offline/EDGE_ERROR_RESULTS.md (overwrites only that file)
"""
import io
import os
import time

import numpy as np

RNG = np.random.default_rng(20261121)
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'EDGE_ERROR_RESULTS.md')


# ---------------------------------------------------------------- exact SDFs
def sd_polygon(px, py, verts):
    """exact signed distance to a simple polygon (IQ sdPolygon), vectorised; verts: (N,2) counter-clockwise or not"""
    v = np.asarray(verts, float)
    d = np.full(px.shape, np.inf)
    s = np.ones(px.shape)
    n = len(v)
    for i in range(n):
        a, b = v[i], v[i - 1]
        ex, ey = b[0] - a[0], b[1] - a[1]
        wx, wy = px - a[0], py - a[1]
        t = np.clip((wx * ex + wy * ey) / (ex * ex + ey * ey), 0.0, 1.0)
        bx, by = wx - ex * t, wy - ey * t
        d = np.minimum(d, bx * bx + by * by)
        c1 = py >= a[1]
        c2 = py < b[1]
        c3 = ex * wy > ey * wx
        flip = (c1 & c2 & c3) | (~c1 & ~c2 & ~c3)
        s = np.where(flip, -s, s)
    return s * np.sqrt(d)


def sd_box3(x, y, z, cx, cy, cz, hx, hy, hz):
    qx, qy, qz = np.abs(x - cx) - hx, np.abs(y - cy) - hy, np.abs(z - cz) - hz
    out = np.sqrt(np.maximum(qx, 0) ** 2 + np.maximum(qy, 0) ** 2 + np.maximum(qz, 0) ** 2)
    return out + np.minimum(np.maximum(qx, np.maximum(qy, qz)), 0.0)


# ---------------------------------------------------------------- storage models
def store(v, h, mode):
    """the value a brick would keep: 'f32' exact; 'band8'/'band16' clamped to ±½ cell diagonal (Turitzin) and quantised"""
    if mode == 'f32':
        return v
    bits = 8 if mode.endswith('8') else 16
    band = 0.5 * np.sqrt(3.0) * h          # ½ diagonal of a 3D cell
    c = np.clip(v, -band, band)
    q = (2 ** (bits - 1)) - 1
    return np.round(c / band * q) / q * band


# ---------------------------------------------------------------- reconstruction + measurement, 2D
def bilinear(grid, x0, y0, h, fx, fy):
    gx, gy = (fx - x0) / h, (fy - y0) / h
    i, j = np.floor(gx).astype(int), np.floor(gy).astype(int)
    tx, ty = gx - i, gy - j
    i = np.clip(i, 0, grid.shape[0] - 2)
    j = np.clip(j, 0, grid.shape[1] - 2)
    a, b = grid[i, j], grid[i + 1, j]
    c, d = grid[i, j + 1], grid[i + 1, j + 1]
    return (a * (1 - tx) + b * tx) * (1 - ty) + (c * (1 - tx) + d * tx) * ty


def surface_error_2d(sdf, h, half, trials, mode='f32', region=None, sub=32):
    """per-trial max |exact SDF| over the reconstructed zero set inside `region` (xmin,xmax,ymin,ymax) — in units of h"""
    maxes, cover = [], []
    for _ in range(trials):
        ox, oy = RNG.uniform(0, h, 2)
        nodes = np.arange(-half - 2 * h, half + 2 * h, h)
        gx, gy = np.meshgrid(nodes + ox, nodes + oy, indexing='ij')
        grid = store(sdf(gx, gy), h, mode)
        xmin, xmax, ymin, ymax = region or (-half, half, -half, half)
        fs = np.arange(xmin, xmax, h / sub)
        fx, fy = np.meshgrid(fs, np.arange(ymin, ymax, h / sub), indexing='ij')
        r = bilinear(grid, nodes[0] + ox, nodes[0] + oy, h, fx, fy)
        pts = []
        for ax in (0, 1):
            a = r.take(range(r.shape[ax] - 1), axis=ax)
            b = r.take(range(1, r.shape[ax]), axis=ax)
            m = (a <= 0) != (b <= 0)
            xa = fx.take(range(fx.shape[ax] - 1), axis=ax)[m]
            ya = fy.take(range(fy.shape[ax] - 1), axis=ax)[m]
            xb = fx.take(range(1, fx.shape[ax]), axis=ax)[m]
            yb = fy.take(range(1, fy.shape[ax]), axis=ax)[m]
            wa, wb = np.abs(a[m]), np.abs(b[m])
            t = wa / np.maximum(wa + wb, 1e-30)
            pts.append((xa + (xb - xa) * t, ya + (yb - ya) * t))
        px = np.concatenate([p[0] for p in pts])
        py = np.concatenate([p[1] for p in pts])
        cover.append(len(px))
        maxes.append(float(np.max(np.abs(sdf(px, py)))) / h if len(px) else np.nan)
    return np.array(maxes), np.array(cover)


def gap_visible_2d(g, h, trials, mode='f32'):
    """two squares with a straight gap of width g between them: share of trials whose reconstructed field still has a POSITIVE
    (outside) path through the gap at its middle line, i.e. the gap is not closed"""
    W = 6 * h

    def sdf(x, y):
        left = sd_polygon(x, y, [(-W - g / 2, -W), (-g / 2, -W), (-g / 2, W), (-W - g / 2, W)])
        right = sd_polygon(x, y, [(g / 2, -W), (W + g / 2, -W), (W + g / 2, W), (g / 2, W)])
        return np.minimum(left, right)
    seen = 0
    for _ in range(trials):
        ox, oy = RNG.uniform(0, h, 2)
        nodes = np.arange(-W - 3 * h, W + 3 * h, h)
        gx, gy = np.meshgrid(nodes + ox, nodes + oy, indexing='ij')
        grid = store(sdf(gx, gy), h, mode)
        ys = np.linspace(-W / 2, W / 2, 400)
        xs = np.linspace(-g, g, 200) if g > 0 else np.array([0.0])
        fx, fy = np.meshgrid(xs, ys, indexing='ij')
        r = bilinear(grid, nodes[0] + ox, nodes[0] + oy, h, fx, fy)
        # the gap is open if at every height some x inside the gap is outside (r > 0)
        seen += bool(np.all(np.any(r > 0, axis=0)))
    return seen / trials


# ---------------------------------------------------------------- 3D vertex (three faces), trilinear
def surface_error_3d_vertex(h, trials, mode='f32', sub=16):
    L = 8 * h
    sdf = lambda x, y, z: sd_box3(x, y, z, -L, -L, -L, L, L, L)  # noqa: E731  (convex vertex at the origin)
    maxes = []
    for _ in range(trials):
        o = RNG.uniform(0, h, 3)
        nodes = np.arange(-4 * h, 4 * h, h)
        gx, gy, gz = np.meshgrid(nodes + o[0], nodes + o[1], nodes + o[2], indexing='ij')
        grid = store(sdf(gx, gy, gz), h, mode)
        fs = np.arange(-2 * h, 2 * h, h / sub)
        fx, fy, fz = np.meshgrid(fs, fs, fs, indexing='ij')
        g = [(f - (nodes[0] + oo)) / h for f, oo in zip((fx, fy, fz), o)]
        i = [np.clip(np.floor(t).astype(int), 0, grid.shape[0] - 2) for t in g]
        t = [gg - ii for gg, ii in zip(g, i)]
        c = lambda a, b, cc: grid[i[0] + a, i[1] + b, i[2] + cc]  # noqa: E731
        x0 = c(0, 0, 0) * (1 - t[0]) + c(1, 0, 0) * t[0]
        x1 = c(0, 1, 0) * (1 - t[0]) + c(1, 1, 0) * t[0]
        x2 = c(0, 0, 1) * (1 - t[0]) + c(1, 0, 1) * t[0]
        x3 = c(0, 1, 1) * (1 - t[0]) + c(1, 1, 1) * t[0]
        r = (x0 * (1 - t[1]) + x1 * t[1]) * (1 - t[2]) + (x2 * (1 - t[1]) + x3 * t[1]) * t[2]
        a, b = r[:-1], r[1:]
        m = (a <= 0) != (b <= 0)
        wa, wb = np.abs(a[m]), np.abs(b[m])
        tt = wa / np.maximum(wa + wb, 1e-30)
        px = fx[:-1][m] + (fx[1:][m] - fx[:-1][m]) * tt
        py, pz = fy[:-1][m], fz[:-1][m]
        maxes.append(float(np.max(np.abs(sdf(px, py, pz)))) / h)
    return np.array(maxes)


# ---------------------------------------------------------------- run
def fmt(a):
    a = a[~np.isnan(a)]
    return f'{a.max():.3f} / {a.mean():.3f}'


def main():
    t0 = time.time()
    L = []
    h = 1.0
    T2, T3 = 96, 24
    L.append('# Офлайн-замер: ошибка кромки кэша расстояний против размера ячейки\n')
    L.append(f'Скрипт: `engine/bench/offline/edge_error.py` (seed 20261121). Сетка точных расстояний шага h со СЛУЧАЙНЫМ сдвигом в каждой '
             'попытке, восстановление билинейной (2D) / трилинейной (3D) интерполяцией, как рисует кэш; отклонение = |точное SDF| в точках '
             f'восстановленной поверхности. Числа — в долях h: «максимум по всем попыткам / среднее максимумов попыток»; попыток 2D {T2}, 3D {T3}.\n')

    # 0) sanity: a flat face must be exact
    flat = lambda x, y: x - 0.3  # noqa: E731
    e, _ = surface_error_2d(flat, h, 4 * h, 16)
    L.append(f'**Проверка метода:** плоская грань — {fmt(e)} (должно быть ≈ 0: билинейная интерполяция линейного поля точна).\n')

    # 1) convex 90° corner, 2D (an edge of a box seen in section)
    W = 10.0
    corner = lambda x, y: sd_polygon(x, y, [(-W, -W), (0, -W), (0, 0), (-W, 0)])  # noqa: E731
    L.append('## 1. Прямой угол (ребро бокса) и вершина из трёх граней\n')
    L.append('| Хранение | Ребро 90°, 2D | Вершина 3 граней, 3D |')
    L.append('|---|---|---|')
    for mode in ('f32', 'band16', 'band8'):
        e2, _ = surface_error_2d(corner, h, 3 * h, T2, mode, region=(-2.5, 2.5, -2.5, 2.5))
        e3 = surface_error_3d_vertex(h, T3, mode)
        L.append(f'| {mode} | {fmt(e2)} | {fmt(e3)} |')
    L.append('\n`f32` — точные значения; `band16`/`band8` — зажим в ±½ диагонали ячейки (Turitzin) и квантование 16/8 бит.\n')

    # 2) a 45° chamfer of width c on a 90° edge: how big must c be in cells to read as a flat face
    L.append('## 2. Фаска 45° ширины c на ребре: отклонение в долях фаски\n')
    L.append('| c / h | макс. отклонение / c | среднее макс. / c |')
    L.append('|---|---|---|')
    for ratio in (0.5, 1, 2, 3, 4, 6, 8):
        c = ratio * h
        k = c / np.sqrt(2)
        cham = lambda x, y, k=k: sd_polygon(x, y, [(-W, -W), (0, -W), (0, -k), (-k, 0), (-W, 0)])  # noqa: E731
        e, _ = surface_error_2d(cham, h, 3 * h + c, T2, 'f32', region=(-2.5 - k, 2.5, -2.5 - k, 2.5))
        L.append(f'| {ratio:g} | {np.nanmax(e) * h / c:.3f} | {np.nanmean(e) * h / c:.3f} |')
    L.append('')

    # 3) gaps
    L.append('## 3. Щель ширины g между двумя деталями: доля попыток, где щель видна (не схлопнулась)\n')
    L.append('| g / h | f32 | band8 |')
    L.append('|---|---|---|')
    for ratio in (0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0):
        L.append(f'| {ratio:g} | {gap_visible_2d(ratio * h, h, 48):.2f} | {gap_visible_2d(ratio * h, h, 48, "band8"):.2f} |')
    L.append('')
    L.append(f'Время прогона: {time.time() - t0:.1f} с.\n')
    io.open(OUT, 'w', encoding='utf-8', newline='\n').write('\n'.join(L) + '\n')
    print('\n'.join(L))


if __name__ == '__main__' and '--sharp' not in __import__('sys').argv:
    main()


# ---------------------------------------------------------------- 2026-11-21, after the EGM design critic (finding 17):
# sharp wedges and a cone tip — the 90° numbers must not be generalised. Two metrics: max |exact SDF| on the reconstructed
# surface (as above) AND the retreat of the TIP along the bisector / axis (what the eye sees as a blunted point).
def wedge_tip_2d(theta_deg, h, trials, mode='f32', sub=48):
    th = np.radians(theta_deg)
    L = 12 * h
    # convex wedge with its tip at the origin, bisector along -x
    a = (np.pi - th) / 2
    v = [(0.0, 0.0), (-L, -L * np.tan(th / 2)), (-L, L * np.tan(th / 2))]
    sdf = lambda x, y: sd_polygon(x, y, v)  # noqa: E731
    errs, retreat = [], []
    for _ in range(trials):
        ox, oy = RNG.uniform(0, h, 2)
        nodes = np.arange(-L - 3 * h, 3 * h, h)
        gx, gy = np.meshgrid(nodes + ox, nodes + oy, indexing='ij')
        grid = store(sdf(gx, gy), h, mode)
        # tip retreat: walk the bisector (y = 0) from outside to inside; first sign change of the reconstruction
        xs = np.arange(2 * h, -6 * h, -h / (sub * 4))
        r = bilinear(grid, nodes[0] + ox, nodes[0] + oy, h, xs, np.zeros_like(xs))
        inside = np.nonzero(r <= 0)[0]
        retreat.append((-xs[inside[0]]) / h if len(inside) else np.nan)
        e, _ = surface_error_2d(sdf, h, 6 * h, 1, mode, region=(-4 * h, 1.5 * h, -3 * h, 3 * h))   # (grid half-size must cover the region: 0 here was a bug, 21.11)
        errs.append(e[0])
    return np.array(errs), np.array(retreat)


def cone_tip_3d(half_angle_deg, h, trials, sub=64):
    ha = np.radians(half_angle_deg)
    H = 10 * h
    def sdf(x, y, z):          # exact SDF of a capped cone, tip at the origin, axis -z, height H (IQ sdCone variant, 2D in (q, z))
        q = np.sqrt(x * x + y * y)
        # 2D: triangle with tip (0,0), base corners (±H tan ha, -H)
        r = H * np.tan(ha)
        return sd_polygon(q, z, [(0.0, 0.0), (-r, -H), (r, -H)])
    retreat = []
    for _ in range(trials):
        o = RNG.uniform(0, h, 3)
        nodes = np.arange(-H - 3 * h, 3 * h, h)
        # only the trilinear cell column around the axis matters for the tip: sample the grid on a slab
        gx, gy, gz = np.meshgrid(nodes + o[0], nodes + o[1], nodes + o[2], indexing='ij')
        grid = sdf(gx, gy, gz)
        zs = np.arange(2 * h, -6 * h, -h / sub)
        fx = np.zeros_like(zs); fy = np.zeros_like(zs)
        g = [(f - (nodes[0] + oo)) / h for f, oo in zip((fx, fy, zs), o)]
        i = [np.clip(np.floor(t).astype(int), 0, grid.shape[0] - 2) for t in g]
        t = [gg - ii for gg, ii in zip(g, i)]
        c = lambda a, b, cc: grid[i[0] + a, i[1] + b, i[2] + cc]  # noqa: E731
        x0 = c(0, 0, 0) * (1 - t[0]) + c(1, 0, 0) * t[0]
        x1 = c(0, 1, 0) * (1 - t[0]) + c(1, 1, 0) * t[0]
        x2 = c(0, 0, 1) * (1 - t[0]) + c(1, 0, 1) * t[0]
        x3 = c(0, 1, 1) * (1 - t[0]) + c(1, 1, 1) * t[0]
        rr = (x0 * (1 - t[1]) + x1 * t[1]) * (1 - t[2]) + (x2 * (1 - t[1]) + x3 * t[1]) * t[2]
        inside = np.nonzero(rr <= 0)[0]
        retreat.append((-zs[inside[0]]) / h if len(inside) else np.nan)
    return np.array(retreat)


def main_sharp():
    h, T = 1.0, 64
    L = ['\n## 4. Острые клинья (2D) и остриё конуса (3D) — дополнение после ревью EGM (критик, п. 17)\n',
         'Две меры: макс. |точное SDF| на восстановленной поверхности и **отступ острия** вдоль биссектрисы/оси (на сколько '
         'тупее выглядит остриё). Числа в долях h: «максимум по попыткам / среднее»; попыток 64 (2D), 32 (3D).\n',
         '| Клин θ | макс. \|SDF\| / h | отступ острия / h |', '|---|---|---|']
    for th in (90, 60, 45, 30, 15):
        e, r = wedge_tip_2d(th, h, T)
        L.append(f'| {th}° | {np.nanmax(e):.3f} / {np.nanmean(e):.3f} | {np.nanmax(r):.3f} / {np.nanmean(r):.3f} |')
    L += ['', '| Конус, полуугол | отступ острия / h |', '|---|---|']
    for ha in (45, 30, 15):
        r = cone_tip_3d(ha, h, 32)
        L.append(f'| {ha}° | {np.nanmax(r):.3f} / {np.nanmean(r):.3f} |')
    L.append('')
    io.open(OUT, 'a', encoding='utf-8', newline='\n').write('\n'.join(L) + '\n')
    print('\n'.join(L))


if __name__ == '__main__' and '--sharp' in __import__('sys').argv:
    main_sharp()
