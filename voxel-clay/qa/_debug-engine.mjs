import * as THREE from 'three';
import { createField, applyOps, finalizeField, FIELD_HALF } from '../src/clay.js';
import { SdfEngine } from '../src/sdf-engine.js';
import { opBounds } from '../src/op-bounds.js';
const V=THREE.Vector3, mat=new THREE.MeshBasicMaterial();
const frameAt=(p,r=[0,0,0])=>{const m=new THREE.Matrix4();m.compose(new V(...p),new THREE.Quaternion().setFromEuler(new THREE.Euler(...r,'YXZ')),new V(1,1,1));return m;};
const blob=(p,r,c='#b7c0cc',mode='union')=>({id:`b${p}`,type:'blob',center:new V(...p),radius:r,color:c,mode,sign:mode==='subtract'?-1:1,hardness:0.8,strengthFactor:1.05,blend:6,frame:new THREE.Matrix4()});
const box=(p,s,c='#838d92',mode='union')=>({id:`x${p}`,type:'box',frame:frameAt(p),size:{w:s[0],h:s[1],d:s[2]},radius:0,bevel:0.01,color:c,mode,sign:mode==='subtract'?-1:1,hardness:0.9,strengthFactor:1.05,blend:4});
const disc=(p,r,h,c='#59646b')=>({id:`d${p}`,type:'disc',frame:frameAt(p),radius:r,height:h,bevel:0.005,color:c,mode:'union',sign:1,hardness:0.9,strengthFactor:1.05,blend:4});
const tube=(pts,r,c='#8a3a32')=>({id:`t${pts.length}`,type:'tube',frame:new THREE.Matrix4(),points:pts.map(p=>new V(...p)),radius:r,color:c,mode:'union',sign:1,hardness:0.9,strengthFactor:1.05,blend:4,profile:[{t:0,r:1},{t:1,r:1}],flatness:1,ends:{a:{cap:'flat'},b:{cap:'flat'}}});
const make=()=>[blob([0,0.35,0],0.22),box([0,0.1,0],[0.55,0.18,0.34]),disc([0,0.1,0.24],0.11,0.05),tube([[-0.22,0.1,0],[-0.32,0.24,0.1],[-0.28,0.38,0.2]],0.035),blob([0.2,0.42,-0.08],0.06,'#1e2326','subtract')];
const build=(ops,N)=>{const f=createField(N,mat);const M=new THREE.Matrix4().makeScale(1/FIELD_HALF,1/FIELD_HALF,1/FIELD_HALF);f.reset();applyOps(f,ops,op=>({...op,frame:M.clone().multiply(op.frame||new THREE.Matrix4())}));finalizeField(f);return f;};
const N=64; let ops=make(); const orig=build(ops,N); const dirty=build(ops,N);
const eng=new SdfEngine({capacity:512}); eng.setOps(ops,N);
ops=ops.map(o=>o.type==='box'?{...o,size:{...o.size,w:0.62}}:o);
const region=opBounds(make()[1]).clone().union(opBounds(ops[1]));
region.min.multiplyScalar(1/FIELD_HALF); region.max.multiplyScalar(1/FIELD_HALF); region.expandByScalar(2/(N-1)*2);
eng.setOps(ops,N); const rr=eng.rebuildRegion(dirty,region,{sealed:true});
const exp=build(ops,N);
let max=0,idx=-1; for(let i=0;i<dirty.field.length;i++){const d=Math.abs(dirty.field[i]-exp.field[i]);if(d>max){max=d;idx=i;}}
const n=N; const x=idx%n, y=Math.floor(idx/n)%n, z=Math.floor(idx/(n*n));
console.log('region',region.min.toArray(),region.max.toArray(),'bricks',rr.bricks,'max',max,'at',x,y,z,'dirty',dirty.field[idx],'exp',exp.field[idx],'orig',orig.field[idx]);
// count diffs > 1e-3 and their bbox
let count=0, mn=[1e9,1e9,1e9], mx=[-1e9,-1e9,-1e9];
for(let i=0;i<dirty.field.length;i++){if(Math.abs(dirty.field[i]-exp.field[i])>1e-3){count++;const xx=i%n,yy=Math.floor(i/n)%n,zz=Math.floor(i/(n*n));mn=[Math.min(mn[0],xx),Math.min(mn[1],yy),Math.min(mn[2],zz)];mx=[Math.max(mx[0],xx),Math.max(mx[1],yy),Math.max(mx[2],zz)];}}
console.log('diff count',count,'bbox samples',mn,mx,'of',n);
// compare a single brick manually
const grid=eng.grid; const r=grid.rangeForBox(region,{}); console.log('range',r);
