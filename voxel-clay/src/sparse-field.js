import * as THREE from 'three';
import { FIELD_EXTENT, FIELD_HALF, applyOps, buildDebugPoints, createField, finalizeField, normalizePalette, sealField } from './clay.js';
import { isSeparable, opBounds, opFingerprint } from './op-bounds.js';
import { SdfEngine } from './sdf-engine.js';
import { BrickMesher } from './brick-mesher.js';
import { BrickGrid } from './brick-cache.js';
import { SdfVolume, hasVolumeRenderer } from './sdf-volume.js';
import { raycastField } from './field-ray.js';

// The field volume is larger than the node's unit cube (-1..1). The extra room
// is headroom for the brush: a stamp as big as the model cannot be applied at
// the surface if the field ends exactly where the model does. The constant lives
// in clay.js because the kernels convert node coordinates with it.
export { FIELD_EXTENT };

function matrixScale(matrix) {
  const scale = new THREE.Vector3();
  matrix.decompose(new THREE.Vector3(), new THREE.Quaternion(), scale);
  return Math.max(Math.abs(scale.x), Math.abs(scale.y), Math.abs(scale.z)) || 1;
}

function transformedCenter(op) {
  const center = op.center ? op.center.clone() : new THREE.Vector3();
  return center.applyMatrix4(op.frame || new THREE.Matrix4());
}

function brickSpaceMatrix(brick, bricksPerAxis) {
  if (brick.full) {
    // Same convention as a sub-brick: the matrix maps node space to the
    // field's own -1..1 box, so every kernel can work in local units and never
    // has to know whether it sits inside a brick or in the whole volume.
    const matrix = new THREE.Matrix4().makeScale(1 / FIELD_HALF, 1 / FIELD_HALF, 1 / FIELD_HALF);
    return { matrix, center: new THREE.Vector3(), size: FIELD_EXTENT };
  }
  const size = FIELD_EXTENT / bricksPerAxis;
  const half = FIELD_EXTENT / 2;
  const min = new THREE.Vector3(
    -half + brick.ix * size,
    -half + brick.iy * size,
    -half + brick.iz * size,
  );
  const center = min.clone().addScalar(size / 2);
  const k = 2 / size;
  const matrix = new THREE.Matrix4().makeScale(k, k, k);
  matrix.setPosition(center.clone().multiplyScalar(-k));
  return { matrix, center, size };
}

function opForBrick(op, transform) {
  // Only the frame is rebased. Radius and size stay in node units: the kernels
  // convert them with the scale of this composed frame, and scaling them here
  // as well made every stamp inside a sub-brick 1.67x too big (or, worse, land
  // entirely outside the brick and draw nothing).
  return { ...op, frame: transform.clone().multiply(op.frame || new THREE.Matrix4()) };
}

function bricksInBox(grid, box) {
  const range = grid.rangeForBox(box, {});
  const list = [];
  for (let bz = range.minZ; bz <= range.maxZ; bz += 1) {
    for (let by = range.minY; by <= range.maxY; by += 1) {
      for (let bx = range.minX; bx <= range.maxX; bx += 1) {
        list.push({ bx, by, bz });
      }
    }
  }
  return list;
}

function normalizePaletteBox(field, box) {
  const n = field.size;
  const h = 2 / n;
  const x0 = Math.max(0, Math.floor((box.min.x + 1) / h));
  const y0 = Math.max(0, Math.floor((box.min.y + 1) / h));
  const z0 = Math.max(0, Math.floor((box.min.z + 1) / h));
  const x1 = Math.min(n - 1, Math.ceil((box.max.x + 1) / h));
  const y1 = Math.min(n - 1, Math.ceil((box.max.y + 1) / h));
  const z1 = Math.min(n - 1, Math.ceil((box.max.z + 1) / h));
  for (let z = z0; z <= z1; z += 1) {
    for (let y = y0; y <= y1; y += 1) {
      for (let x = x0; x <= x1; x += 1) {
        const p3 = (x + n * y + n * n * z) * 3;
        const max = Math.max(field.palette[p3], field.palette[p3 + 1], field.palette[p3 + 2]);
        if (max > 1) {
          field.palette[p3] /= max;
          field.palette[p3 + 1] /= max;
          field.palette[p3 + 2] /= max;
        }
      }
    }
  }
}

export class SparseBrickField {
  constructor(material, { bricksPerAxis = 2, brickResolution = 32, fullResolution = 48, renderMode = 'sdf', renderer = null } = {}) {
    this.material = material;
    this.bricksPerAxis = bricksPerAxis;
    this.brickResolution = brickResolution;
    this.fullResolution = fullResolution;
    // 'sdf' — поверхность рисует объёмный марш по 3D-текстуре (как в референсном
    // движке: треугольники только для физики/экспорта). 'mesh' — старый путь
    // через marching cubes, оставлен как запасной и для сравнения.
    // В Node-проверках нет WebGL-рендерера: объёмный марш там pointless —
    // они читают geometry и считают рёбра/объём. Без рендерера оставляем
    // классический меш, в браузере включается SDF-марш по текстуре.
    this.renderMode = renderMode === 'sdf' && (renderer || hasVolumeRenderer()) ? 'sdf' : 'mesh';
    this.renderer = renderer || null;
    this.group = new THREE.Group();
    this.group.name = 'SparseBricks';
    this.bricks = [];
    this.showDebug = false;
    // Ссылки на операнды, которые уже лежат в буфере поля. Пока стек растёт
    // дописыванием в конец, пересобирать его целиком не нужно (см. rebuild).
    this.appliedRefs = [];
    // Счётчики путей пересборки — по ним QA проверяет, что штрих действительно
    // идёт дописыванием, а не полным реплеем (см. qa/perf-drag.sh).
    this.stats = { append: 0, seal: 0, full: 0, dirty: 0, skipped: 0 };
    // The cached evaluator. `lastFingerprints` is the snapshot used to detect a
    // single-edit change and rebuild only the bricks it touched.
    this.engine = new SdfEngine({ capacity: 4096 });
    this.lastFingerprints = [];
    this.lastModes = [];
    this.lastBounds = [];
    this.lastResolution = 0;
    this.sealed = false;
  }

  get fields() {
    return this.bricks.map((brick) => brick.field);
  }

  key(ix, iy, iz) {
    return `${ix},${iy},${iz}`;
  }

  brickFor(ix, iy, iz) {
    return this.bricks.find((brick) => brick.ix === ix && brick.iy === iy && brick.iz === iz) || null;
  }

  parseKey(key) {
    if (key.startsWith('full')) return { ix: 'full', iy: 0, iz: 0 };
    const [ix, iy, iz] = key.split(',').map(Number);
    return { ix, iy, iz };
  }

  createBrick(ix, iy, iz) {
    const full = ix === 'full';
    const field = createField(full ? this.fullResolution : this.brickResolution, this.material);
    // Kernels work in the field's own -1..1 box; the matrix in
    // brickSpaceMatrix is what converts node coordinates into it.
    if (full) {
      field.scale.setScalar(FIELD_EXTENT / 2);
    } else {
      const size = FIELD_EXTENT / this.bricksPerAxis;
      const half = FIELD_EXTENT / 2;
      field.position.set(-half + (ix + 0.5) * size, -half + (iy + 0.5) * size, -half + (iz + 0.5) * size);
      field.scale.setScalar(size / 2);
    }
    this.group.add(field);
    const brick = {
      ix, iy, iz, full, field, debug: null, meshDirty: true,
      mesher: new BrickMesher(field, new BrickGrid(field.size)),
      volume: null,
    };
    if (this.renderMode === 'sdf') {
      // В кадре поверхность рисует марш луча по 3D-текстуре поля. Сетку
      // marching cubes держим «грязной» и строим только по требованию —
      // экспорт, анализ контактов, запекание, подставки.
      brick.volume = new SdfVolume(field, { renderer: this.renderer });
      field.material.visible = false;
    }
    this.bricks.push(brick);
    return brick;
  }

  // Полигонизация по требованию. Раньше сетка пересобиралась на каждой правке
  // и занимала почти половину кадра (замер: 5.5 из 11.5 мс на 139 операциях),
  // хотя в кадре её больше нет.
  ensureMesh() {
    if (this.renderMode !== 'sdf') return;
    for (const brick of this.bricks) {
      if (!brick.meshDirty) continue;
      brick.mesher.rebuildAll();
      brick.meshDirty = false;
    }
  }

  // Видимая часть обновления. Возвращает false, если включён путь через сетку.
  present(brick, box = null) {
    if (this.renderMode !== 'sdf' || !brick.volume) return false;
    if (box) brick.volume.uploadRegion(brick.field, box);
    else brick.volume.upload(brick.field);
    brick.meshDirty = true;
    return true;
  }

  // Попадание пера по полю. Точка и нормаль считаются по той же трилинейной
  // поверхности, которую видит шейдер, поэтому не зависят от тесселяции.
  raycast(ray) {
    let best = null;
    for (const brick of this.bricks) {
      const hit = raycastField(brick.field, ray);
      if (hit && (!best || hit.distance < best.distance)) best = hit;
    }
    return best;
  }

  disposeBrick(brick) {
    this.group.remove(brick.field);
    brick.field.geometry.dispose();
    brick.volume?.dispose();
    if (brick.debug) {
      this.group.remove(brick.debug);
      brick.debug.geometry.dispose();
      brick.debug.material.dispose();
    }
  }

  activeKeys(ops) {
    const keys = new Set();
    // Пустые узлы (группы, не несущие пластилин) не должны аллоцировать field.
    if (!ops.length) return keys;

    const bounds = ops.map(opBounds);

    for (const box of bounds) {
      const toIndex = (value) => THREE.MathUtils.clamp(
        Math.floor(((value + FIELD_EXTENT / 2) / FIELD_EXTENT) * this.bricksPerAxis),
        0,
        this.bricksPerAxis - 1,
      );
      const minIndex = toIndex;
      const maxIndex = toIndex;
      for (let ix = minIndex(box.min.x); ix <= maxIndex(box.max.x); ix += 1) {
        for (let iy = minIndex(box.min.y); iy <= maxIndex(box.max.y); iy += 1) {
          for (let iz = minIndex(box.min.z); iz <= maxIndex(box.max.z); iz += 1) {
            keys.add(this.key(ix, iy, iz));
          }
        }
      }
    }
    return keys;
  }

  syncDebug(brick, showDebug) {
    if (brick.debug) {
      this.group.remove(brick.debug);
      brick.debug.geometry.dispose();
      brick.debug.material.dispose();
      brick.debug = null;
    }
    if (showDebug) {
      brick.debug = buildDebugPoints(brick.field);
      this.group.add(brick.debug);
    }
  }

  rebuild(ops, showDebug = this.showDebug, fullResolution = null, mode = 'full') {
    this.showDebug = showDebug;
    if (fullResolution) this.fullResolution = fullResolution;
    // One field per node, deliberately. Sub-bricks used to be allocated by op
    // bounds, and every brick sealed its *own* borders — so clay crossing a
    // brick border was cut by the seal window on both sides and the pieces did
    // not line up: a 0.4-wide blob sitting on a border rendered 0.26 wide, and
    // some configurations produced no geometry at all. Until neighbouring grids
    // share a border layer, a single field is the only watertight option.
    // activeKeys() is kept for the day that stitching lands.
    const keys = new Set(['full,0,0']);

    let recreated = false;
    for (const brick of [...this.bricks]) {
      if (!keys.has(this.key(brick.ix, brick.iy, brick.iz))) {
        this.disposeBrick(brick);
        this.bricks = this.bricks.filter((item) => item !== brick);
        recreated = true;
      }
    }

    for (const key of keys) {
      const { ix, iy, iz } = this.parseKey(key);
      // A resolution change has to rebuild the grid, not just record it. Bake
      // raises a node's resolution after the node already has a field, and the
      // old grid silently kept being used — which is why a baked limb came out
      // at half the source density no matter what resolution the bake asked for.
      const wanted = ix === 'full' ? this.fullResolution : this.brickResolution;
      const existing = this.brickFor(ix, iy, iz);
      if (existing && existing.field.size !== wanted) {
        this.disposeBrick(existing);
        this.bricks = this.bricks.filter((item) => item !== existing);
        recreated = true;
      }
      if (!this.brickFor(ix, iy, iz)) {
        this.createBrick(ix, iy, iz);
        recreated = true;
      }
    }
    // Новая сетка = пустой буфер, дописывать в неё нечего.
    if (recreated) this.appliedRefs = [];

    const bufferReady = !recreated && this.bricks.length === 1;
    // Буфер годится для дописывания, только если он собран ровно из начала
    // текущего стека. Сравниваем ссылки, а не длину: вход в зону и выход из неё
    // меняют activeOps() на другой набор, и по одной длине это неотличимо от
    // «дописали новый штамп».
    const prefixOk = this.appliedRefs.length <= ops.length
      && this.appliedRefs.every((op, i) => ops[i] === op);

    const resolution = this.bricks[0]?.field.size || 0;
    const fingerprints = ops.map((op) => opFingerprint(op));
    // Смена режима булевой операции меняет не только сам операнд: первый
    // intersect в стеке работает как union, и инкрементальный merge даёт
    // другое поле, чем полный реплей. Пока это неразличение не исправлено,
    // режимы идут полным проходом — несколько миллисекунд против неверной
    // геометрии.
    const modes = ops.map((op) => op.mode || ((op.sign ?? 1) >= 0 ? 'union' : 'subtract'));
    const modeChanged = modes.some((mode, i) => mode !== this.lastModes[i]);
    this.lastModes = modes.slice();
    const sameShape = this.lastResolution === resolution
      && this.lastFingerprints.length === fingerprints.length;

    // A rebuild requested with the same stack and the same resolution is a
    // no-op. The UI fires on many events that do not change geometry (selection,
    // hover, layer visibility), and replaying 139 edits for them is waste.
    if (mode === 'full' && sameShape && fingerprints.every((value, i) => value === this.lastFingerprints[i])) {
      this.stats.skipped += 1;
      return;
    }

    // One edit changed: only the bricks in the union of its old and new bounds
    // can differ. This is the incremental path from the reference engine —
    // everything else keeps its cached values, including its palette.
    if (mode === 'full' && sameShape && !modeChanged && this.bricks.length === 1) {
      const changed = [];
      for (let i = 0; i < fingerprints.length; i += 1) {
        if (fingerprints[i] !== this.lastFingerprints[i]) changed.push(i);
      }
      const separable = ops.every(isSeparable);
      if (changed.length === 1 && separable) {
        const index = changed[0];
        const oldBox = this.lastBounds[index];
        const newBox = opBounds(ops[index]);
        if (oldBox && newBox) {
          const box = oldBox.clone().union(newBox);
          const inv = 1 / FIELD_HALF;
          box.min.multiplyScalar(inv);
          box.max.multiplyScalar(inv);
          // A margin of two cells absorbs the difference between the cached
          // brick lattice and the exact edit bounds.
          box.expandByScalar((2 / Math.max(2, resolution - 1)) * 2);
          this.engine.setOps(ops, resolution);
          const brick = this.bricks[0];
          this.engine.rebuildRegion(brick.field, box, { sealed: this.sealed });
          if (!this.present(brick, box)) {
            brick.mesher.rebuildBricks(bricksInBox(brick.mesher.grid, box));
          }
          this.syncDebug(this.bricks[0], showDebug);
          this.appliedRefs = ops.slice();
          this.lastFingerprints = fingerprints;
          this.lastBounds = ops.map((op) => opBounds(op));
          this.lastResolution = resolution;
          this.stats.dirty += 1;
          return;
        }
      }
    }

    // Быстрый путь: буфер уже содержит начало стека, остальное можно дописать.
    // Дописать — то же самое, что переиграть всё заново, потому что новые
    // операнды и так стоят последними. Замер (qa/bench-realistic.mjs, секция 7):
    // 20 шаров радиуса 0.42 на res 96 — полный реплей 188 мс, дописывание
    // 9.6 мс. Именно реплей, а не представление поля, и был тормозом.
    if (mode === 'append' && bufferReady && prefixOk && ops.length > this.appliedRefs.length) {
      const brick = this.bricks[0];
      const { matrix } = brickSpaceMatrix(brick, this.bricksPerAxis);
      applyOps(brick.field, ops.slice(this.appliedRefs.length), (op) => opForBrick(op, matrix));
      // seal здесь намеренно пропущен: он умножает приграничные ячейки на окно
      // и при повторном вызове съел бы оболочку. Полная сборка (на отпускании)
      // запечатает поле заново; до этого момента геометрия у самой границы
      // может быть открыта, но кисть туда и не достаёт — FIELD_EXTENT 2.4 против
      // куба 2.0 даёт запас.
      // Only the new stamps changed the field. Normalise and re-polygonise
      // their bricks instead of the whole node: a stroke sample must not pay
      // for the rest of the model.
      const fresh = ops.slice(this.appliedRefs.length);
      const box = new THREE.Box3();
      for (const op of fresh) box.union(opBounds(op));
      box.min.multiplyScalar(1 / FIELD_HALF);
      box.max.multiplyScalar(1 / FIELD_HALF);
      box.expandByScalar((2 / Math.max(2, brick.field.size - 1)) * 2);
      normalizePaletteBox(brick.field, box);
      if (!this.present(brick, box)) {
        brick.mesher.rebuildBricks(bricksInBox(brick.mesher.grid, box));
      }
      this.appliedRefs = ops.slice();
      this.syncDebug(brick, showDebug);
      this.sealed = false;
      this.lastFingerprints = fingerprints;
      this.lastBounds = ops.map((op) => opBounds(op));
      this.lastResolution = resolution;
      this.stats.append += 1;
      return;
    }

    // Отпускание пера, разрешение не менялось: в буфере уже всё, чего не хватает —
    // это печать поля. Полный реплей здесь стоил бы 30 мс там, где достаточно 11.
    if (mode === 'seal' && bufferReady && prefixOk && this.appliedRefs.length === ops.length) {
      const brick = this.bricks[0];
      sealField(brick.field);
      normalizePalette(brick.field);
      if (!this.present(brick)) brick.mesher.rebuildAll();
      this.syncDebug(brick, showDebug);
      this.sealed = true;
      this.lastFingerprints = fingerprints;
      this.lastBounds = ops.map((op) => opBounds(op));
      this.lastResolution = resolution;
      this.stats.seal += 1;
      return;
    }

    for (const brick of this.bricks) {
      const { matrix } = brickSpaceMatrix(brick, this.bricksPerAxis);
      brick.field.reset();
      applyOps(brick.field, ops, (op) => opForBrick(op, matrix));
      finalizeField(brick.field);
      if (brick.mesher.grid.resolution !== brick.field.size) {
        brick.mesher = new BrickMesher(brick.field, new BrickGrid(brick.field.size));
      }
      if (!this.present(brick)) brick.mesher.rebuildAll();
      this.syncDebug(brick, showDebug);
    }
    this.appliedRefs = ops.slice();
    this.engine.setOps(ops, resolution);
    this.engine.noteFullBuild();
    this.sealed = true;
    this.lastFingerprints = fingerprints;
    this.lastBounds = ops.map((op) => opBounds(op));
    this.lastResolution = resolution;
    this.stats.full += 1;
  }

  exportOBJ() {
    let out = '';
    let offset = 1;
    for (const brick of this.bricks) {
      brick.field.updateWorldMatrix(true, false);
      const position = brick.field.geometry.getAttribute('position');
      if (!position) continue;
      const count = Math.min(position.count, brick.field.geometry.drawRange.count);
      const point = new THREE.Vector3();
      for (let i = 0; i < count; i += 1) {
        point.fromBufferAttribute(position, i).applyMatrix4(brick.field.matrixWorld);
        out += `v ${point.x.toFixed(5)} ${point.y.toFixed(5)} ${point.z.toFixed(5)}\n`;
      }
      for (let i = 0; i < count; i += 3) {
        out += `f ${offset + i} ${offset + i + 1} ${offset + i + 2}\n`;
      }
      offset += count;
    }
    return out;
  }

  dispose() {
    for (const brick of [...this.bricks]) this.disposeBrick(brick);
    this.bricks = [];
    this.group.removeFromParent();
  }
}
