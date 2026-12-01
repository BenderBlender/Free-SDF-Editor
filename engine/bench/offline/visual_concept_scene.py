"""Визуализирует native concept-scene напрямую из raw R16_SNORM atlas."""
from __future__ import annotations
import argparse, base64, html, json, math
from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy.ndimage import map_coordinates

ROOT=Path(__file__).resolve().parents[3]
DEFAULT=ROOT/"engine/bench/results/concept-scene"
SCENES=("blockout","detailed","stress","detailed-moved")
BG=np.array([0.945,0.960,0.976],dtype=np.float32)
INK=(27,43,59)
DISPLAY={"blockout":"Черновой блок-аут","detailed":"Детализированная сцена","stress":"Нагрузка · stress","detailed-moved":"Детализированная сцена · перемещение"}

def read_json(path): return json.loads(path.read_text(encoding="utf-8"))
def font(size=22):
    candidates=(Path("C:/Windows/Fonts/arial.ttf"),Path("C:/Windows/Fonts/segoeui.ttf"))
    for p in candidates:
        if p.exists(): return ImageFont.truetype(str(p),size)
    return ImageFont.load_default()

def _bound_run(meta, status, label):
    run=meta.get("run_id")
    if not isinstance(run,str) or not run.strip(): raise ValueError(f"{label}: scene.json не содержит run_id")
    if status.get("run_id")!=run: raise ValueError(f"{label}: run_id mismatch scene={run!r}, result={status.get('run_id')!r}")
    return run

def _phase(folder,meta):
    path=folder/"run-status.json"
    if not path.exists(): raise ValueError(f"{folder}: run-status.json отсутствует; результат может быть stale")
    state=read_json(path); run=_bound_run(meta,state,"run-status")
    phase=state.get("phase")
    if phase not in ("gpu_complete","cpu_complete"):
        raise ValueError(f"{folder}: run_id {run} находится в phase={phase!r}, требуется завершённый run")
    return phase,run

def _candidate(folder, meta, kind):
    phase,run=_phase(folder,meta)
    if kind=="gpu":
        raw=folder/"atlas.i16"; status_path=folder/"gpu-status.json"
        if not raw.exists(): return None
        if not status_path.exists(): raise ValueError(f"{folder}: atlas.i16 найден без gpu-status.json; нельзя исключить устаревший raw")
        status=read_json(status_path); status_run=_bound_run(meta,status,"GPU atlas")
        if status_run!=run: raise ValueError(f"{folder}: GPU status and run-status differ")
        if phase!="gpu_complete": return None
        if not (status.get("executed") is True and status.get("pass") is True): return None
        return raw,status,run
    raw=folder/"cpu-atlas.i16"; status_path=folder/"cpu-field.json"
    if not raw.exists(): return None
    if not status_path.exists(): raise ValueError(f"{folder}: cpu-atlas.i16 найден без cpu-field.json")
    status=read_json(status_path); status_run=_bound_run(meta,status,"CPU atlas")
    if status_run!=run: raise ValueError(f"{folder}: CPU status and run-status differ")
    if phase!="cpu_complete": return None
    if status.get("pass") is not True: return None
    return raw,status,run

def reconstruct(folder,source="auto"):
    meta=read_json(folder/"scene.json")
    if float(meta.get("spacing",0))!=1.0: raise ValueError(f"{folder}: поддерживается только spacing=1")
    if int(meta.get("brick_side",0))!=8 or int(meta.get("brick_pitch",0))!=7: raise ValueError(f"{folder}: ожидается brick_side=8, brick_pitch=7")
    gpu=_candidate(folder,meta,"gpu")
    cpu=_candidate(folder,meta,"cpu")
    if source=="gpu": chosen=gpu
    elif source=="cpu": chosen=cpu
    else:
        phase,_=_phase(folder,meta)
        chosen=gpu if phase=="gpu_complete" else cpu
    if chosen is None: raise FileNotFoundError(f"{folder}: нет подтверждённой raw/status пары для source={source}")
    raw_path,status,run=chosen; raw_name=raw_path.name
    extent=tuple(map(int,meta["extent"])); grid=tuple(map(int,meta["world_grid"])); first=tuple(map(int,meta["first_brick"]))
    side=int(meta["brick_side"]); pitch=int(meta["brick_pitch"])
    need=side**3*math.prod(grid)
    values=np.fromfile(raw_path,dtype="<i2")
    if values.size!=math.prod(extent): raise ValueError(f"{raw_path}: ожидалось {math.prod(extent)} i16, прочитано {values.size}")
    if extent!=tuple(g*side for g in grid): raise ValueError("extent не соответствует сетке слотов")
    if np.any(values==-32768): raise ValueError(f"{raw_path}: обнаружен sentinel -32768 среди данных")
    dense_shape=tuple((g-1)*pitch+side for g in grid)
    dense=np.empty((dense_shape[2],dense_shape[1],dense_shape[0]),dtype=np.float32)
    occupied=np.zeros(dense.shape,dtype=np.bool_); global_values={}
    with (folder/"programs.csv").open(encoding="utf-8-sig",newline="") as f:
        import csv
        jobs=list(csv.DictReader(f))
    if len(jobs)!=math.prod(grid): raise ValueError("число program rows не совпадает с world_grid")
    if len({int(j["job"]) for j in jobs})!=len(jobs): raise ValueError("повтор job в programs.csv")
    ex,ey,ez=extent; band=float(meta["band"])
    if not math.isfinite(band) or band<=0: raise ValueError("band должен быть конечным и положительным")
    physical_slots=set(); logical_bricks=set()
    for j in jobs:
        bx,by,bz=(int(j[k]) for k in ("bx","by","bz")); sx,sy,sz=(int(j[k]) for k in ("sx","sy","sz"))
        if not all(0<=s<g for s,g in zip((sx,sy,sz),grid)): raise ValueError(f"slot вне диапазона в job {j['job']}")
        slot=(sx,sy,sz); brick=(bx,by,bz)
        if slot in physical_slots: raise ValueError(f"дублирующийся physical slot {slot}")
        if brick in logical_bricks: raise ValueError(f"дублирующийся logical brick {brick}")
        physical_slots.add(slot); logical_bricks.add(brick)
        start=(bx-first[0],by-first[1],bz-first[2])
        if not all(0<=v<g for v,g in zip(start,grid)): raise ValueError(f"brick вне диапазона в job {j['job']}")
        base=(sz*side)*ex*ey+(sy*side)*ex+sx*side
        # Физический raw хранит X fastest; world-grid перекрытия должны быть точными.
        for z in range(side):
            for y in range(side):
                offsets=base+z*ex*ey+y*ex+np.arange(side)
                raw_values=values[offsets]
                wx=(start[0]*pitch)+np.arange(side); wy=start[1]*pitch+y; wz=start[2]*pitch+z
                dx0,dy0,dz0=wx[0],wy,wz
                for x,v in enumerate(raw_values):
                    key=(first[0]*pitch+dx0+x,first[1]*pitch+dy0,first[2]*pitch+dz0)
                    val=int(v)
                    prior=global_values.setdefault(key,val)
                    if prior!=val: raise ValueError(f"Несовпадение raw на общей мировой точке {key}: {prior} != {val}")
                ix0,iy0,iz0=dx0,wy,dz0
                block=raw_values.astype(np.float32)*(band/32767.0)
                sl=(iz0,iy0,ix0)
                existing=occupied[sl[0],sl[1],sl[2]:sl[2]+side]
                if existing.any():
                    old=dense[sl[0],sl[1],sl[2]:sl[2]+side]
                    if not np.array_equal(old[existing],block[existing]): raise ValueError(f"Dense overlap disagreement job {j['job']}")
                dense[sl[0],sl[1],sl[2]:sl[2]+side]=block
                occupied[sl[0],sl[1],sl[2]:sl[2]+side]=True
    if not occupied.all(): raise ValueError(f"dense volume has {occupied.size-int(occupied.sum())} unassigned voxels")
    import hashlib
    return meta,dense,raw_name,{"jobs":len(jobs),"nodes":int(occupied.sum()),"unique_world_nodes":len(global_values),"duplicate_world_nodes":need-len(global_values),"sha256":hashlib.sha256(raw_path.read_bytes()).hexdigest(),"run_id":run,"status":status}

def sample(volume,points,first):
    # XYZ мира преобразуются в индексы, а scipy читает Z,Y,X.
    idx=points-np.asarray(first,dtype=np.float32)*7.0
    coords=np.stack((idx[...,2],idx[...,1],idx[...,0]),axis=0)
    return map_coordinates(volume,coords,order=1,mode="constant",cval=1.2,prefilter=False)

def camera_for(meta,kind):
    cameras=meta["cameras"]
    keys={"quarter":("quarter","3/4","three","perspective","main"),"side":("side","profile"),"top":("top","above")}[kind]
    for c in cameras:
        name=c["name"].lower()
        if any(k in name for k in keys): return c
    if not cameras: raise ValueError("scene.json не содержит cameras")
    return cameras[0]

def render_view(meta,volume,camera,width=640,height=420):
    target=np.asarray(camera["target"],dtype=np.float32)
    eye=target+(np.asarray(camera["eye"],dtype=np.float32)-target)*0.62
    up0=np.asarray(camera["up"],dtype=np.float32)
    forward=target-eye; forward/=np.linalg.norm(forward); right=np.cross(forward,up0); right/=np.linalg.norm(right); up=np.cross(right,forward); up/=np.linalg.norm(up)
    fov=math.radians(float(camera["vertical_fov_degrees"])); half=math.tan(fov/2)
    xs=(2*(np.arange(width,dtype=np.float32)+.5)/width-1)*half*width/height
    ys=(1-2*(np.arange(height,dtype=np.float32)+.5)/height)*half
    dirs=forward[None,None,:]+xs[None,:,None]*right[None,None,:]+ys[:,None,None]*up[None,None,:]
    dirs/=np.linalg.norm(dirs,axis=2,keepdims=True)
    dflat=dirs.reshape(-1,3); origins=np.broadcast_to(eye,dflat.shape).copy()
    first=np.asarray(meta["first_brick"],dtype=np.float32)
    # Ограничиваем лучи рамкой сконструированного dense объёма.
    lo=first*7; hi=lo+(np.asarray(volume.shape[::-1])-1)
    t0=np.full(len(dflat),-np.inf,dtype=np.float32); t1=np.full(len(dflat),np.inf,dtype=np.float32)
    for a in range(3):
        safe=np.where(np.abs(dflat[:,a])<1e-8,1e-8,dflat[:,a]); u=(lo[a]-eye[a])/safe; v=(hi[a]-eye[a])/safe
        t0=np.maximum(t0,np.minimum(u,v)); t1=np.minimum(t1,np.maximum(u,v))
    near=np.maximum(t0,0); live=(t1>=near); t=near.copy(); prev=np.full(len(t),np.nan,dtype=np.float32)
    rgb=np.broadcast_to(BG,(len(t),3)).copy(); hit_points=np.zeros((len(t),3),dtype=np.float32); hitmask=np.zeros(len(t),dtype=bool)
    light=np.asarray([-0.42,-0.57,0.70],dtype=np.float32); light/=np.linalg.norm(light)
    for _ in range(220):
        ids=np.flatnonzero(live)
        if not len(ids): break
        pts=origins[ids]+dflat[ids]*t[ids,None]
        val=sample(volume,pts,first)
        crossing=np.isfinite(prev[ids])&(prev[ids]>0)&(val<=0)
        if crossing.any():
            hi_ids=ids[crossing]; v0=prev[hi_ids]; v1=val[crossing]; frac=v0/np.maximum(v0-v1,1e-8)
            th=t[hi_ids]-0.7*(1-frac)
            hp=origins[hi_ids]+dflat[hi_ids]*th[:,None]; hit_points[hi_ids]=hp; hitmask[hi_ids]=True
            eps=.6; offsets=np.eye(3,dtype=np.float32)*eps
            grad=np.stack([sample(volume,hp+q,first)-sample(volume,hp-q,first) for q in offsets],axis=1)
            norm=np.linalg.norm(grad,axis=1,keepdims=True); grad/=np.maximum(norm,1e-7)
            diffuse=np.maximum(grad@light,0); view=-dflat[hi_ids]; rim=(1-np.clip(np.sum(grad*view,axis=1),0,1))**2
            shade=(.42+.58*diffuse+.10*rim)[:,None]
            base=np.asarray([.20,.53,.67],dtype=np.float32)
            rgb[hi_ids]=np.clip(shade*base,0,1)
            live[hi_ids]=False
        remaining=ids[~crossing]
        if not len(remaining): continue
        prev[remaining]=val[~crossing]; t[remaining]+=0.65
        live[remaining]&=t[remaining]<=t1[remaining]
    image=np.clip(rgb.reshape(height,width,3)*255,0,255).astype(np.uint8)
    effective={"name":camera.get("name"),"benchmark_eye":camera.get("benchmark_eye",camera["eye"]),"benchmark_target":camera.get("benchmark_target",camera["target"]),"effective_eye":[float(x) for x in eye],"effective_target":[float(x) for x in target],"up":[float(x) for x in up0],"vertical_fov_degrees":float(camera["vertical_fov_degrees"]),"image_size":[width,height],"framing_eye_scale":0.62,"ray_step_world":0.65}
    return Image.fromarray(image,"RGB"),hitmask.reshape(height,width),hit_points[hitmask],effective

def section_image(volume,meta,z_index=None,width=640,height=420):
    z=volume.shape[0]//2 if z_index is None else max(0,min(volume.shape[0]-1,int(z_index))); field=volume[z]
    # Цветная карта узлов — только проекция знака измеренного raw SDF.
    ids=np.zeros(field.shape,dtype=np.uint8); ids[field>0]=0; ids[field<=0]=1
    im=Image.fromarray(ids,"P"); im.putpalette([226,234,240,42,113,133]+[0,0,0]*254)
    im=im.resize((width,height),Image.Resampling.NEAREST).convert("RGB")
    d=ImageDraw.Draw(im); d.rectangle((0,0,width-1,height-1),outline=(178,192,204),width=2)
    return im

def compose(results,outdir,source="auto",scene_names=None):
    selected=scene_names or [name for name in SCENES if (results/name/"scene.json").exists() and ((results/name/"atlas.i16").exists() or (results/name/"cpu-atlas.i16").exists())]
    loaded={name:reconstruct(results/name,source) for name in selected}
    if not loaded: raise ValueError("Не найдены сцены с scene.json, programs.csv и raw atlas")
    locality_path=results/"locality.json"; stale_path=results/"stale-run-regression.json"
    locality=read_json(locality_path) if locality_path.exists() else None
    stale=read_json(stale_path) if stale_path.exists() else None
    if locality is not None and locality.get("pass") is not True: raise ValueError("locality.json не прошёл проверку")
    if stale is not None and stale.get("pass") is not True: raise ValueError("stale-run-regression.json не прошёл проверку")
    cards=[]; stats={}; visual_views=[]
    for name,(meta,vol,raw,st) in loaded.items():
        if name=="detailed-moved": continue
        cam=camera_for(meta,"quarter"); view,mask,hits,used=render_view(meta,vol,cam,640,420)
        visual_views.append({"scene":name,"view":"quarter","camera":used,"approximate_hit_pixels":int(mask.sum())})
        cards.append((DISPLAY.get(name,name),"Вид 3/4 · "+raw,view))
        stats[name]={**st,"source":raw,"name":meta.get("name",name),"variant":meta.get("variant","base"),"prepare_cpu_ms":meta.get("prepare_cpu_ms"),"raw_atlas_sha256":st["sha256"]}
    focal="detailed" if "detailed" in loaded else next(iter(loaded))
    meta,vol,raw,_=loaded[focal]
    for kind,label in (("side","Вид сбоку"),("top","Вид сверху")):
        cam=camera_for(meta,kind); view,mask,_,used=render_view(meta,vol,cam,640,420); visual_views.append({"scene":focal,"view":kind,"camera":used,"approximate_hit_pixels":int(mask.sum())}); cards.append((DISPLAY.get(focal,focal),label,view))
    if "detailed-moved" in loaded and "detailed" in loaded:
        moved_meta=loaded["detailed-moved"][0]
        moved_edit=moved_meta["edits"][int(moved_meta["movable_edit"])]; section_z=float(moved_edit["position"][2])
        section_index=round(section_z-float(moved_meta["first_brick"][2])*7.0)
        for scene_name in ("detailed","detailed-moved"):
            m,v,_,_=loaded[scene_name]
            label="До перемещения" if scene_name=="detailed" else "После перемещения"
            cards.append((DISPLAY.get(scene_name,scene_name),f"Сечение XY z={section_z:g} мм · {label}",section_image(v,m,section_index)))
            visual_views.append({"scene":scene_name,"view":"section_xy_moved_detail","z_world_mm":section_z,"z_index":section_index,"source":"decoded raw R16_SNORM"})
        for scene_name in ("detailed","detailed-moved"):
            m,v,_,_=loaded[scene_name]
            edit=m["edits"][int(m["movable_edit"])]
            cam0=next((c for c in m["cameras"] if "service_closeup" in c["name"].lower()),camera_for(m,"quarter"))
            target=np.asarray(edit["position"],dtype=np.float32)
            source_target=np.asarray(cam0["target"],dtype=np.float32); source_eye=np.asarray(cam0["eye"],dtype=np.float32)
            cam=dict(cam0); cam["benchmark_eye"]=cam0["eye"]; cam["benchmark_target"]=cam0["target"]
            cam["target"]=[float(x) for x in target]
            cam["eye"]=[float(x) for x in target+(source_eye-source_target)]
            view,mask,_,used=render_view(m,v,cam,640,420)
            visual_views.append({"scene":scene_name,"view":"movable_edit_crop","edit_name":edit["name"],"edit_position":edit["position"],"camera":used,"approximate_hit_pixels":int(mask.sum())})
            label="Ручка до перемещения" if scene_name=="detailed" else "Ручка после перемещения"
            cards.append((DISPLAY.get(scene_name,scene_name),label,view))
    # Пластина из крупных панелей; локальное сравнение добавляет третий ряд.
    margin=28; title_h=76; gap=22; cardw=640; cardh=462
    rows_needed=(len(cards)+2)//3
    canvas=Image.new("RGB",(margin*2+cardw*3+gap*2,title_h+margin*2+cardh*rows_needed+gap*max(0,rows_needed-1)),(248,250,252)); draw=ImageDraw.Draw(canvas)
    draw.text((margin,18),"Насосная машина · геометрия из native raw atlas",font=font(30),fill=INK)
    for i,(scene,label,img) in enumerate(cards):
        row,col=divmod(i,3); x=margin+col*(cardw+gap); y=title_h+margin+row*(cardh+gap)
        draw.rounded_rectangle((x,y,x+cardw,y+cardh),radius=10,fill=(255,255,255),outline=(210,220,228),width=2)
        caption=f"{scene}: {label}"
        if draw.textlength(caption,font=font(18)) > cardw-26:
            caption=label
        draw.text((x+13,y+9),caption,font=font(18),fill=INK)
        canvas.paste(img,(x,y+38))
    outdir.mkdir(parents=True,exist_ok=True); png=outdir/"comparison.png"; canvas.save(png)
    img64=base64.b64encode(png.read_bytes()).decode("ascii")
    table="".join(f"<tr><th>{html.escape(DISPLAY.get(k,k))}</th><td>{html.escape(v['name'])} ({html.escape(v['variant'])})</td><td>{html.escape(v['source'])}</td><td><code>{v['run_id']}</code></td><td>{v['prepare_cpu_ms'] if v['prepare_cpu_ms'] is not None else '—'}</td><td>{v['jobs']}</td><td>{v['unique_world_nodes']:,}</td><td>{v['duplicate_world_nodes']:,}</td><td><code>{v['sha256']}</code></td></tr>" for k,v in stats.items())
    descriptions=[]
    for k,(m,vol,raw,st) in loaded.items():
        # Метрики берём только из status, который уже прошёл run_id/phase binding вместе с выбранным raw.
        status=st["status"]
        if raw=="atlas.i16": timing=f"GPU bake: {status.get('bake_gpu_ms')} мс, одиночное измерение; sample GPU: {status.get('sample_gpu_ms')} мс, одиночное измерение"
        else: timing=f"CPU field: {status.get('field_cpu_ms')} мс, одиночное измерение"
        descriptions.append(f"<li><b>{html.escape(DISPLAY.get(k,k))}</b>: {html.escape(timing)}</li>")
    moved_html="<p>Отдельная проверка локальности/устаревшего run пока отсутствует.</p>"
    if locality is not None and stale is not None:
        moved_html=(f"<p>Срезы и крупные виды ручки «до/после» получены из двух полных bake; проверка локальности сообщает {locality['changed_physical_nodes']} изменённых физических узла ({locality['changed_unique_world_nodes']} уникальных мировых), {len(locality['changed_jobs'])} затронутых brick и {locality['outside_influence_changes']} изменений за пределами влияния. {locality['unchanged_physical_nodes']} физических узлов неизменны. Область изменений: {locality['changed_world_min']} … {locality['changed_world_max']}. Это сравнение полных bake, не измерение времени incremental update.</p>"
                    f"<p>Stale-run regression: {html.escape(stale['scenario'])}; предыдущие GPU артефакты удалены: {stale['previous_gpu_artifacts_removed']}; GPU выполнен: {stale['gpu_executed']}.</p>")
    page=f"""<!doctype html><html lang="ru"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Насосная машина · native concept scene</title><style>body{{font:16px system-ui,sans-serif;max-width:1500px;margin:30px auto;padding:0 20px;color:#202b36}}h1{{font-size:30px}}table{{border-collapse:collapse;width:100%;margin:20px 0;font-size:14px}}th,td{{border:1px solid #ccd5dc;padding:8px;text-align:left}}img{{width:100%;height:auto;border:1px solid #d0d8df}}.note{{padding:14px;background:#f1f5f8;border-left:4px solid #52778e}}code{{font-size:11px;overflow-wrap:anywhere}}</style><h1>Насосная машина: offline-вид из raw данных</h1><p>Визуализация непосредственно из signed R16_SNORM native atlas. GPU atlas или CPU atlas подписан для каждого уровня; повторяющиеся world nodes проверяются на идентичность до построения плотного поля 113×85×57.</p><table><thead><tr><th>Срез</th><th>Сцена</th><th>Источник поля</th><th>Run ID</th><th>Подготовка CPU, мс</th><th>Заданий</th><th>Уникальных узлов</th><th>Повторных вхождений</th><th>SHA-256 raw</th></tr></thead><tbody>{table}</tbody></table><img alt="Виды насосной машины, восстановленные из raw atlas" src="data:image/png;base64,{img64}"><h2>Перемещение детали</h2>{moved_html}<h2>Измерения</h2><ul>{''.join(descriptions)}</ul><div class="note"><b>Ограничение трактовки.</b> Это офлайн-визуализация значений native SDF atlas (CPU shading и сечение для отчёта), не кадр движка и не renderer. Лучевой рендер приблизительный и сам по себе не доказывает качество попадания hit. Воксельный шаг здесь 1 мм: субвоксельные детали не гарантированы; число edits в stress-сцене не означает, что каждая деталь разрешилась в сетке. Bake — одиночное измерение; FPS и производительность полного рендера не выводятся. Геометрия не синтезировалась и не дорисовывалась.</div></html>"""
    (outdir/"report.html").write_text(page,encoding="utf-8")
    visual={"kind":"report-only approximate fixed-step ray casting from raw field; not a renderer hit-quality verification","grid_spacing_mm":float(loaded[focal][0]["spacing"]),"limitations":["Approximate offline ray casting is only for visualization and does not prove hit accuracy.","1 mm grid does not guarantee representation of subvoxel features; dense stress edit count is not equivalent to resolved detail."],"moved_comparison":{"base_scene":"detailed","moved_scene":"detailed-moved","edit_name":loaded["detailed-moved"][0]["edits"][int(loaded["detailed-moved"][0]["movable_edit"])]["name"],"base_position":loaded["detailed"][0]["edits"][int(loaded["detailed"][0]["movable_edit"])]["position"],"moved_position":loaded["detailed-moved"][0]["edits"][int(loaded["detailed-moved"][0]["movable_edit"])]["position"],"delta":loaded["detailed-moved"][0]["move_delta"],"locality_check":locality,"stale_run_regression":stale} if "detailed-moved" in loaded and "detailed" in loaded else None,"scenes":{k:{"source":v[2],"run_id":v[3]["run_id"],"phase":_phase(results/k,v[0])[0],"raw_sha256":v[3]["sha256"]} for k,v in loaded.items()},"views":visual_views,"cross_section":{"scene":focal,"plane":"XY","z_index":int(vol.shape[0]//2),"source":"decoded raw R16_SNORM"}}
    (outdir/"visual.json").write_text(json.dumps(visual,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    return stats

def main():
    ap=argparse.ArgumentParser(description=__doc__); ap.add_argument("--results",type=Path,default=DEFAULT); ap.add_argument("--out",type=Path); ap.add_argument("--source",choices=("auto","gpu","cpu"),default="auto"); ap.add_argument("--scene",choices=SCENES,action="append"); ap.add_argument("--self-test",action="store_true"); a=ap.parse_args()
    if a.self_test:
        print(json.dumps(self_test(a.results),ensure_ascii=False,indent=2)); return
    print(json.dumps(compose(a.results,a.out or a.results,a.source,a.scene),ensure_ascii=False,indent=2))

def self_test(results):
    import csv,shutil,tempfile
    base=results/"detailed"
    mutations=[]
    with tempfile.TemporaryDirectory(prefix="concept-scene-provenance-",dir=ROOT/".work") as td:
        root=Path(td); folder=root/"detailed"; shutil.copytree(base,folder)
        meta=read_json(folder/"scene.json"); gpu=read_json(folder/"gpu-status.json")
        runstatus=read_json(folder/"run-status.json") if (folder/"run-status.json").exists() else {"phase":"gpu_complete"}
        meta["run_id"]="selftest-run"; gpu["run_id"]="selftest-run"; runstatus["run_id"]="selftest-run"; runstatus["phase"]="gpu_complete"
        (folder/"scene.json").write_text(json.dumps(meta),encoding="utf-8"); (folder/"gpu-status.json").write_text(json.dumps(gpu),encoding="utf-8"); (folder/"run-status.json").write_text(json.dumps(runstatus),encoding="utf-8")
        reconstruct(folder,"gpu")
        runstatus["phase"]="preparing"; (folder/"run-status.json").write_text(json.dumps(runstatus),encoding="utf-8")
        try: reconstruct(folder,"gpu")
        except ValueError: mutations.append("interrupted_preparing")
        runstatus["phase"]="gpu_complete"; (folder/"run-status.json").write_text(json.dumps(runstatus),encoding="utf-8")
        gpu["run_id"]="stale-run"; (folder/"gpu-status.json").write_text(json.dumps(gpu),encoding="utf-8")
        try: reconstruct(folder,"gpu")
        except ValueError: mutations.append("run_id_mismatch")
        gpu["run_id"]="selftest-run"; (folder/"gpu-status.json").write_text(json.dumps(gpu),encoding="utf-8")
        raw=np.fromfile(folder/"atlas.i16",dtype="<i2"); raw[0]=-32768; raw.tofile(folder/"atlas.i16")
        try: reconstruct(folder,"gpu")
        except ValueError: mutations.append("sentinel")
        shutil.copyfile(base/"atlas.i16",folder/"atlas.i16")
        with (folder/"programs.csv").open(encoding="utf-8-sig",newline="") as f: rows=list(csv.DictReader(f)); fields=list(rows[0])
        rows[1]["sx"]=rows[0]["sx"]; rows[1]["sy"]=rows[0]["sy"]; rows[1]["sz"]=rows[0]["sz"]
        with (folder/"programs.csv").open("w",encoding="utf-8",newline="") as f:
            writer=csv.DictWriter(f,fieldnames=fields); writer.writeheader(); writer.writerows(rows)
        try: reconstruct(folder,"gpu")
        except ValueError: mutations.append("duplicate_slot")
    if mutations != ["interrupted_preparing","run_id_mismatch","sentinel","duplicate_slot"]: raise AssertionError(f"self-test mutants not rejected: {mutations}")
    return {"self_test":"PASS","rejected":mutations,"hardware_runs":0}

if __name__=="__main__": main()

