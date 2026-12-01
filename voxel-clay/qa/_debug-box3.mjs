import * as THREE from 'three';
import { createField, applyOperation } from '../src/clay.js';
const mat=new THREE.MeshBasicMaterial();
const m=new THREE.Matrix4().makeTranslation(0,0.1,0);
const box={id:'x',type:'box',frame:m,size:{w:0.62,h:0.18,d:0.34},radius:0,bevel:0.01,color:'#838d92',mode:'union',sign:1,hardness:0.9,strengthFactor:1.05,blend:4};
const N=64; const f=createField(N,mat); f.reset(); applyOperation(f,box);
let xs=new Set(),ys=new Set(),zs=new Set();
for(let z=0;z<N;z++)for(let y=0;y<N;y++)for(let x=0;x<N;x++){if(f.field[x+N*y+N*N*z]!==0){xs.add(x);ys.add(y);zs.add(z);}}
console.log('x',Math.min(...xs),Math.max(...xs),'y',Math.min(...ys),Math.max(...ys),'z',Math.min(...zs),Math.max(...zs));
console.log('value 32,32,32',f.field[32+N*32+N*N*32]);
console.log('value 32,36,32',f.field[32+N*36+N*N*32]);
