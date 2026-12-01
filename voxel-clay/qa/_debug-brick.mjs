import * as THREE from 'three';
import { createField, applyOperation } from '../src/clay.js';
import { SdfEngine } from '../src/sdf-engine.js';
import { BrickGrid, BRICK_SAMPLES } from '../src/brick-cache.js';
const mat=new THREE.MeshBasicMaterial();
const m=new THREE.Matrix4().makeTranslation(0,0.1,0);
const box={id:'x',type:'box',frame:m,size:{w:0.62,h:0.18,d:0.34},radius:0,bevel:0.01,color:'#838d92',mode:'union',sign:1,hardness:0.9,strengthFactor:1.05,blend:4};
const N=64; const full=createField(N,mat); full.reset(); applyOperation(full,box);
const eng=new SdfEngine(); eng.setOps([box],N); const grid=new BrickGrid(N);
for (const [bx,by,bz] of [[3,4,4],[3,4,3],[4,4,4]]) {
  const vals=new Float32Array(BRICK_SAMPLES), pal=new Float32Array(BRICK_SAMPLES*3);
  eng.evaluateOpBrick(box,grid,bx,by,bz,vals,pal);
  let max=0, idx=-1;
  for(let z=0;z<8;z++)for(let y=0;y<8;y++)for(let x=0;x<8;x++){
    const gx=grid.origin(bx)+x, gy=grid.origin(by)+y, gz=grid.origin(bz)+z;
    const fv=full.field[gx+N*gy+N*N*gz];
    const d=Math.abs(vals[x+8*y+64*z]-fv);
    if(d>max){max=d;idx=[x,y,z,gx,gy,gz,vals[x+8*y+64*z],fv];}
  }
  console.log('brick',bx,by,bz,'maxdiff',max,'at',idx);
}
