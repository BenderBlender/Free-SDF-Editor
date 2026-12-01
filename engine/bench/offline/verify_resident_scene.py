"""Независимая офлайн-проверка сертификатов resident-scene."""
from __future__ import annotations
import argparse, csv, hashlib, json, math, struct, tempfile, shutil
from collections import Counter
from pathlib import Path

ROOT=Path(__file__).resolve().parents[3]
BASE=ROOT/"engine/bench/results/s5-resident-scene/expected-summary.json"
OLD=ROOT/"engine/bench/results/s4-oracle-bake/atlas.i16"
OLD_META=ROOT/"engine/bench/results/s4-oracle-bake/atlas.json"

def need(ok,msg):
    if not ok: raise ValueError(msg)
def load(p): return json.loads(p.read_text(encoding="utf-8"))
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()

def classify(lo: int, hi: int) -> int:
    """Коды сертификата: 1 строго плюс, 2 строго минус, 0 возможен корень."""
    return 1 if lo > 0 else (2 if hi < 0 else 0)

def verify(results: Path, expected: dict):
    need(sha(OLD)==expected["sha256"], "Исходный S4 raw atlas не совпадает по SHA-256")
    baseline_meta=load(OLD_META)
    reports=[]
    for config in ("Release","Debug"):
        folder=results/config
        if not folder.exists(): continue
        meta=load(folder/"atlas.json"); got=load(folder/"resident-scene.json")
        need(meta==baseline_meta,f"{config}: метаданные layout/permutation отличаются от baseline")
        raw_path=folder/"atlas.i16"
        need(raw_path.stat().st_size==2*math.prod(meta["extent"]),f"{config}: размер atlas.i16")
        need(sha(raw_path)==expected["sha256"],f"{config}: raw atlas SHA-256 отличается от baseline")
        values=struct.unpack(f"<{math.prod(meta['extent'])}h",raw_path.read_bytes())
        ex,ey,ez=meta["extent"]
        jobs=list(csv.DictReader((folder/"programs.csv").open(encoding="utf-8",newline="")))
        need(len(jobs)==expected["jobs"],f"{config}: program count")
        sums=got["summaries"]
        need(len(sums)==expected["jobs"],f"{config}: число summaries")
        need([s["job"] for s in sums]==list(range(expected["jobs"])),f"{config}: порядок job")
        baseline=expected["summaries"]
        world_values={}
        for i,(a,b,program) in enumerate(zip(sums,baseline,jobs)):
            brick=[int(program[k]) for k in ("bx","by","bz")]
            need(int(program["job"])==i and a["brick"]==brick==b["brick"],f"{config}: brick/job {i}")
            sx,sy,sz=(int(program[k]) for k in ("sx","sy","sz"))
            need(0<=sx<meta["slot_grid"][0] and 0<=sy<meta["slot_grid"][1] and 0<=sz<meta["slot_grid"][2],f"{config}: slot {i}")
            physical_slot=(meta["permutation_multiplier"]*i+meta["permutation_offset"])%expected["jobs"]
            gx,gy,gz=meta["slot_grid"]
            need((sx,sy,sz)==(physical_slot%gx,physical_slot//gx%gy,physical_slot//(gx*gy)),f"{config}: physical ownership job {i}")
            node_values=[]
            for z in range(8):
                for y in range(8):
                    for x in range(8):
                        physical=(sz*8+z)*ex*ey+(sy*8+y)*ex+(sx*8+x)
                        value=values[physical]; node_values.append(value)
                        need(value!=-32768,f"{config}: occupied sentinel job {i}")
                        key=(7*brick[0]+x,7*brick[1]+y,7*brick[2]+z)
                        prior=world_values.setdefault(key,value)
                        need(prior==value,f"{config}: shared world-node value disagreement at {key}")
            actual_min,actual_max=min(node_values),max(node_values)
            need((a["min"],a["max"])==(actual_min,actual_max),f"{config}: raw min/max job {i}")
            need((a["min"],a["max"])==(b["min"],b["max"]),f"{config}: baseline min/max job {i}")
            sign=classify(actual_min,actual_max)
            need(a["sign"]==sign,f"{config}: неверный sign job {i}")
        classes=Counter(s["sign"] for s in sums)
        need(classes==Counter({1:expected["classes"]["StrictPositive"],2:0,0:expected["classes"]["MayContainRoot"]}),f"{config}: counts классов")
        need(got["jobs"]==expected["jobs"] and got["occupied_nodes"]==expected["occupied_nodes"],f"{config}: totals")
        need(got["classes"]=={"StrictPositive":714,"StrictNegative":0,"MayContainRoot":742},f"{config}: class schema")
        # Счётчики повторного присутствия считаются от координат brick и перекрывающихся узлов 8³ с pitch 7.
        multiplicity=Counter()
        for s in sums:
            bx,by,bz=s["brick"]
            for z in range(8):
                for y in range(8):
                    for x in range(8): multiplicity[(7*bx+x,7*by+y,7*bz+z)]+=1
        duplicates=sum(n-1 for n in multiplicity.values())
        pairs=sum(n*(n-1)//2 for n in multiplicity.values())
        need(len(world_values)==expected["unique_world_nodes"],f"{config}: unique world node count")
        need(duplicates==expected["duplicate_world_nodes"],f"{config}: duplicate world node count")
        need(pairs==got["shared_node_pairs"],f"{config}: shared-node pair count")
        need(got["unused_nodes"]==0 and got["pass"] is True,f"{config}: unused/pass")
        reports.append({"configuration":config,"verified":True,"atlas_sha256":sha(folder/"atlas.i16"),"jobs":len(sums),"classes":{str(k):v for k,v in sorted(classes.items())},"unique_world_nodes":len(world_values),"duplicate_world_nodes":duplicates,"shared_node_pairs":pairs,"prepare_cpu_ms":got["prepare_cpu_ms"],"certify_cpu_ms":got["certify_cpu_ms"],"bake_median_gpu_ms":got["bake_median_gpu_ms"]})
    need(reports,"Не найдено Release/ или Debug/ с resident-scene.json")
    return {"baseline_raw_sha256_verified":True,"baseline_summary_verified":True,"configurations":reports,"claim_limit":"Офлайн-совпадение сертификатов; не доказывает скорость полного renderer или готовность G1/G2."}

def self_test(results: Path, expected: dict):
    need(classify(1, 4)==1 and classify(-4,-1)==2 and classify(-1,1)==0,"classifier sign/unit cases")
    original=results/"Release"
    mutations=[]
    with tempfile.TemporaryDirectory(prefix="resident-scene-verify-",dir=ROOT/".work") as td:
        root=Path(td)/"results"; folder=root/"Release"; shutil.copytree(original,folder)
        raw=bytearray((folder/"atlas.i16").read_bytes()); raw[0]^=1; (folder/"atlas.i16").write_bytes(raw)
        try: verify(root,expected)
        except (ValueError,struct.error): mutations.append("raw")
        shutil.copytree(original,folder,dirs_exist_ok=True)
        sp=folder/"resident-scene.json"; d=load(sp); d["summaries"][0]["min"]-=1; sp.write_text(json.dumps(d),encoding="utf-8")
        try: verify(root,expected)
        except (ValueError,struct.error): mutations.append("summary")
        shutil.copytree(original,folder,dirs_exist_ok=True)
        mp=folder/"atlas.json"; d=load(mp); d["permutation_multiplier"]+=1; mp.write_text(json.dumps(d),encoding="utf-8")
        try: verify(root,expected)
        except (ValueError,struct.error): mutations.append("layout")
        shutil.copytree(original,folder,dirs_exist_ok=True)
        cp=folder/"programs.csv"
        with cp.open(encoding="utf-8",newline="") as stream:
            reader=csv.DictReader(stream); columns=reader.fieldnames; rows=list(reader)
        rows[0]["sx"]=str((int(rows[0]["sx"])+1)%load(OLD_META)["slot_grid"][0])
        with cp.open("w",encoding="utf-8",newline="") as stream:
            writer=csv.DictWriter(stream,fieldnames=columns); writer.writeheader(); writer.writerows(rows)
        try: verify(root,expected)
        except (ValueError,struct.error): mutations.append("ownership")
    need(mutations==["raw","summary","layout","ownership"],f"mutations не отклонены: {mutations}")
    return {"self_test":"PASS","mutations_rejected":mutations,"classifier_codes":{"positive":1,"negative":2,"may_contain_root":0}}

def main():
    ap=argparse.ArgumentParser(description=__doc__); ap.add_argument("--results",type=Path,required=True); ap.add_argument("--out",type=Path); ap.add_argument("--self-test",action="store_true"); a=ap.parse_args()
    expected=load(BASE)
    result=self_test(a.results,expected) if a.self_test else verify(a.results,expected); text=json.dumps(result,ensure_ascii=False,indent=2)+"\n"
    if a.out: a.out.write_text(text,encoding="utf-8")
    print(text,end="")
if __name__=="__main__": main()

