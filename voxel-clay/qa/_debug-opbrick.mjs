import * as THREE from 'three';
import { createField, applyOperation, FIELD_HALF } from '../src/clay.js';
import { SdfEngine } from '../src/sdf-engine.js';
import { BrickGrid, BRICK_SAMPLES } from '../src/brick-cache.js';
const V=THREE.Vector3, mat=new THREE.MeshBasicMaterial();
const frameAt=(p,r=[0,0,0])=>{const m=new THREE.Matrix4();m.compose(new V(...p),new THREE.Quaternion().setFromEuler(new THREE.Euler(...r,'YXZ')),new V(1,1,1));return m;};
const blob=(p,r,c='#b7c0cc',mode='union')=>({id:`b${p}`,type:'blob',center:new V(...p),radius:r,color:c,mode,sign:mode==='subtract'?-1:1,hardness:0.8,strengthFactor:1.05,blend:6,frame:new THREE.Matrix4()});
const box=(p,s,c='#838d92',mode='union')=>({id:`x${p}`,type:'box',frame:frameAt(p),size:{w:s[0],h:s[1],d:s[2]},radius:0,bevel:0.01,color:c,mode,sign:mode==='subtract'?-1:1,hardness:0.9,strengthFactor:1.05,blend:4});
const disc=(p,r,h,c='#59646b')=>({id:`d${p}`,type:'disc',frame:frameAt(p),radius:r,height:h,bevel:0.005,color:c,mode:'union',sign:1,hardness:0.9,strengthFactor:1.05,blend:4});
const tube=(pts,r,c='#8a3a32')=>({id:`t${pts.length}`,type:'tube',frame:new THREE.Matrix4(),points:pts.map(p=>new V(...p)),radius:r,color:c,mode:'union',sign:1,hardness:0.9,strengthFactor:1.05,blend:4,profile:[{t:0,r:1},{t:1,r:1}],flatness:1,ends:{a:{cap:'flat'},b:{cap:'flat'}}});
const ops=[blob([0,0.35,0],0.22),box([0,0.1,0],[0.62,0.18,0.34]),disc([0,0.1,0.24],0.11,0.05),tube([[-0.22,0.1,0],[-0.32,0.24,0.1],[-0.28,0.38,0.2]],0.035),blob([0.2,0.42,-0.08],0.06,'#1e2326','subtract')];
const N=64; const M=new THREE.Matrix4().makeScale(1/FIELD_HALF,1/FIELD_HALF,1/FIELD_HALF);
const eng=new SdfEngine(); eng.setOps(ops,N); const grid=new BrickGrid(N);
for (const op of ops) {
  const f=createField(N,mat); f.reset(); applyOperation(f,{...op,frame:M.clone().multiply(op.frame||new THREE.Matrix4()),mode:'union',sign:1,blend:0});
  let max=0, where=null;
  for(let bz=0;bz<grid.bricksPerAxis;bz++)for(let by=0;by<grid.bricksPerAxis;by++)for(let bx=0;bx<grid.bricksPerAxis;bx++){
    const vals=new Float32Array(BRICK_SAMPLES), pal=new Float32Array(BRICK_SAMPLES*3);
    eng.evaluateOpBrick(op,grid,bx,by,bz,vals,pal);
    for(let z=0;z<8;z++)for(let y=0;y<8;y++)for(let x=0;x<8;x++){
      const gx=grid.origin(bx)+x, gy=grid.origin(by)+y, gz=grid.origin(bz)+z;
      if(gx>=N||gy>=N||gz>=N)continue;
      const d=Math.abs(vals[x+8*y+64*z]-f.field[gx+N*gy+N*N*gz]);
      if(d>max){max=d;where=[bx,by,bz,x,y,z,gx,gy,gz,vals[x+8*y+64*z],f.field[gx+N*gy+N*N*gz]];}
    }
  }
  console.log(op.id, op.type, 'max', max.toFixed(4), 'at', where);
}
