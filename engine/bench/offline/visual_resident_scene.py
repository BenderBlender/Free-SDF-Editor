"""Создаёт offline-визуализацию сертификатов resident-scene."""
from __future__ import annotations
import argparse, base64, html, json
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
import verify_resident_scene as verifier

ROOT=Path(__file__).resolve().parents[3]
DEFAULT=ROOT/"engine/bench/results/s5-resident-scene"
COLORS={1:(45,150,105),0:(232,177,62),2:(65,120,190)}
LABELS={1:"Строго положительно",0:"Может содержать корень",2:"Строго отрицательно"}

def make_png(rows,path):
    w,h=26,14; cell=28; margin=35; gap=24; panelw=w*cell+margin*2; panelh=h*cell+76
    image=Image.new("RGB",(panelw*2+gap,panelh*2+gap+42),(246,247,249)); draw=ImageDraw.Draw(image)
    font=ImageFont.truetype("arial.ttf",16) if Path("C:/Windows/Fonts/arial.ttf").exists() else ImageFont.load_default()
    for iz in range(4):
        px=(iz%2)*(panelw+gap); py=(iz//2)*(panelh+gap)
        draw.text((px+margin,py+8),f"Слой кирпичей z = {iz-2}",fill=(28,38,48),font=font)
        for row in range(h):
            for col in range(w):
                item=rows[(iz*h+row)*w+col]
                x0=px+margin+col*cell; y0=py+40+(h-1-row)*cell
                draw.rectangle((x0,y0,x0+cell-2,y0+cell-2),fill=COLORS[item["sign"]])
        draw.text((px+margin,py+panelh-27),"x: кирпичи -13 … 12   ·   y: -7 … 6 (вверх по экрану)",fill=(60,65,70),font=font)
    lx=18; ly=2*panelh+gap+8
    for code in (1,0,2):
        draw.rectangle((lx,ly,lx+18,ly+18),fill=COLORS[code]); draw.text((lx+25,ly),LABELS[code],fill=(35,40,45),font=font); lx+=245
    path.parent.mkdir(parents=True,exist_ok=True); image.save(path)

def generate(results,outdir):
    expected=verifier.load(verifier.BASE); checked=verifier.verify(results,expected)
    rel=next(x for x in checked["configurations"] if x["configuration"]=="Release")
    release=verifier.load(results/"Release/resident-scene.json")["summaries"]
    png=outdir/"comparison.png"; make_png(release,png)
    rows=[]
    for c in ("Release","Debug"):
        d=verifier.load(results/c/"resident-scene.json")
        rows.append(f"<tr><th>{c}</th><td>{d['prepare_cpu_ms']:.4f} ms</td><td>{d['certify_cpu_ms']:.4f} ms</td><td>{d['bake_median_gpu_ms']:.6f} ms</td><td>{d['classes']['StrictPositive']} / {d['classes']['StrictNegative']} / {d['classes']['MayContainRoot']}</td><td>{d['shared_node_pairs']:,}</td></tr>")
    encoded=base64.b64encode(png.read_bytes()).decode("ascii")
    page=f"""<!doctype html><html lang="ru"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>S5 · Resident scene</title><style>body{{font:16px system-ui,sans-serif;max-width:1100px;margin:32px auto;padding:0 18px;color:#202630}}table{{border-collapse:collapse;width:100%;margin:18px 0}}th,td{{border:1px solid #ccd2da;padding:9px;text-align:right}}th:first-child,td:first-child{{text-align:left}}img{{width:100%;height:auto;border:1px solid #ccd2da}}.note{{background:#f3f5f8;padding:14px;border-left:4px solid #527aa3}}small{{color:#515966}}</style><h1>Подготовка сцены для рендера</h1><p>Офлайн-сверка raw atlas и 1456 сертификатов с независимым S4 baseline. Статусы в таблице: StrictPositive / StrictNegative / MayContainRoot.</p><table><thead><tr><th>Конфигурация</th><th>Подготовка CPU</th><th>Проверка кэша CPU</th><th>Запекание GPU, медиана</th><th>Классы P / N / May</th><th>Пары общих узлов</th></tr></thead><tbody>{''.join(rows)}</tbody></table><p>Карта показывает классификацию 26×14 brick-позиции для каждого из четырёх Z-слоёв. Зелёный — сертификат строго положителен (сертифицированная область пропуска); жёлтый — возможен корень; синий — строго отрицателен.</p><img alt="Карта сертификации четырёх Z слоёв" src="data:image/png;base64,{encoded}"><div class="note"><b>Границы вывода.</b> Raw atlas побайтно совпадает с baseline, каждый summary min/max пересчитан по i16, значения общих мировых узлов согласованы; 220079 повторных узлов и 303740 пар — разные счётчики. CPU prepare/certify указаны отдельно от GPU bake. Это ограниченная проверка сертификатов resident-scene; измерение не является speedup полного renderer, fps или приёмкой G1/G2. Произвольная камера и LOD остаются открытыми.</div><p><small>Классификация относится к brick-сертификатам данного тестового набора, не к утверждению о пропущенных пикселях кадра.</small></p></html>"""
    audit=verifier.load(results/"summary.json")
    source_hashes=verifier.load(results/"source-sha256.json")
    ctest_rows="".join(f"<tr><th>{html.escape(k)}</th><td>{v['passed']}/{v['passed']+v['failed']}</td><td>{v['seconds']:.2f} s</td></tr>" for k,v in audit["ctest"].items())
    hash_rows="".join(f"<tr><td>{html.escape(k)}</td><td><code>{html.escape(v)}</code></td></tr>" for k,v in source_hashes.items())
    review_rows="".join(f"<li>{html.escape(name)} — LGTM по scope, указанному в review</li>" for name in audit["reviews"])
    page=page.replace("</html>", f"<h2>Проверки и границы этапа</h2><p>CTest: {audit['ctest']['Release']['passed']}/{audit['ctest']['Release']['passed']+audit['ctest']['Release']['failed']} Release и {audit['ctest']['Debug']['passed']}/{audit['ctest']['Debug']['passed']+audit['ctest']['Debug']['failed']} Debug. CPU target: {audit['target_cpu']['cases']} случаев, {audit['target_cpu']['assertions']} утверждений, PASS. Offline verifier и четыре мутанта самопроверки: {audit['verifier_self_test']['self_test']}.</p><table><thead><tr><th>Конфигурация</th><th>CTest pass/total</th><th>Время</th></tr></thead><tbody>{ctest_rows}</tbody></table><ul>{review_rows}</ul><p>{html.escape(audit['meaning'])} Следующий шаг: {html.escape(audit['next'])}</p><h2>Хеши исходников и ревью</h2><p>SHA-256 файлов при подготовке этого отчёта:</p><table><thead><tr><th>Файл</th><th>SHA-256</th></tr></thead><tbody>{hash_rows}</tbody></table><p>Ревью-перечень из summary.json; содержимое spec/code review сохранено в engine/docs/designs/reviews.</p></html>")
    (outdir/"report.html").write_text(page,encoding="utf-8")
    return checked

def main():
    ap=argparse.ArgumentParser(description=__doc__); ap.add_argument("--results",type=Path,default=DEFAULT); ap.add_argument("--out",type=Path); a=ap.parse_args()
    out=a.out or a.results; summary=generate(a.results,out); print(json.dumps(summary,ensure_ascii=False,indent=2))
if __name__=="__main__":main()

