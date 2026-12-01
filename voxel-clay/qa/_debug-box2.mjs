import * as THREE from 'three';
import { createField, applyOperation } from '../src/clay.js';
const V=THREE.Vector3, mat=new THREE.MeshBasicMaterial();
const m=new THREE.Matrix4().makeTranslation(0,0.1,0);
const box={id:'x',type:'box',frame:m,size:{w:0.62,h:0.18,d:0.34},radius:0,bevel:0.01,color:'#838d92',mode:'union',sign:1,hardness:0.9,strengthFactor:1.05,blend:4};
for (const N of [16,32,64]) {
  const f=createField(N,mat); f.reset(); applyOperation(f,box);
  let nz=0,max=0; for(const v of f.field){if(v!==0)nz++; if(v>max)max=v;}
  console.log('N',N,'nonzero',nz,'max',max,'size',f.size,'len',f.field.length);
}
