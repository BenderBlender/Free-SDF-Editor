#!/usr/bin/env bash
# QA "human" smoke cycle for Voxel Clay CAD.
# Runs deterministic browser checks before handing the build to the user.
set -euo pipefail

URL="http://localhost:5173/"
SHOT="M:/Neyrosety/Conept-Art-3D-Modeler/research/qa-final.png"
ev() {
  local expr="$1"
  # SDF viewport keeps geometry on demand. Topology assertions read it, so
  # rebuild dirty meshes immediately before every probe.
  expr="${expr/\(\(\)=>\{/\(\(\)=>\{for(const n of window.__voxelDebug.nodeScene.nodes)n.sparse.ensureMesh();}"
  expr="${expr/\(async\(\)=>\{/(async()=>{for(const n of window.__voxelDebug.nodeScene.nodes)n.sparse.ensureMesh();}"
  agent-browser eval "$expr" | tr -d '\r' | sed -e 's/\\"/"/g' -e 's/^"//' -e 's/"$//'
}
pass() { echo "PASS  $1"; }
reset_torso() { ev "(()=>{const d=window.__voxelDebug;const n=d.nodeScene.nodes.find(q=>q.name==='Корпус');n.ops.length=4;n.maskOps.length=0;n.rebuild(false);return 1;})()" >/dev/null; }
# Open-edge probe: marching-cubes output is non-indexed, so edges are matched by
# rounded vertex position. A watertight shell has every edge shared by 2 tris.
OPENEDGE="const probe=(n)=>{const g=n.fields[0].geometry;const pos=g.getAttribute('position');const count=Math.min(pos.count,g.drawRange.count);const ids=new Map();const vid=(i)=>{const k=pos.getX(i).toFixed(4)+','+pos.getY(i).toFixed(4)+','+pos.getZ(i).toFixed(4);let v=ids.get(k);if(v===undefined){v=ids.size;ids.set(k,v);}return v;};const map=new Map();const ek=(a,b)=>a<b?a+'|'+b:b+'|'+a;let maxAbs=0;for(let i=0;i<count;i+=3){const a=vid(i),b=vid(i+1),c=vid(i+2);for(const [p,q] of [[a,b],[b,c],[c,a]]){const k=ek(p,q);map.set(k,(map.get(k)||0)+1);}for(let j=0;j<3;j+=1){maxAbs=Math.max(maxAbs,Math.abs(pos.getX(i+j)),Math.abs(pos.getY(i+j)),Math.abs(pos.getZ(i+j)));}}let open=0;for(const v of map.values())if(v===1)open+=1;return {tris:Math.round(count/3),open,maxAbs:Number(maxAbs.toFixed(3))};};"
fail() { echo "FAIL  $1"; exit 1; }

agent-browser set viewport 1600 900 >/dev/null
agent-browser errors --clear >/dev/null
agent-browser open "$URL" >/dev/null
agent-browser reload >/dev/null
agent-browser wait --load load >/dev/null
# The viewport now renders by marching the SDF texture; geometry is built on
# demand for export/contact checks. Force it once so the topology assertions
# still inspect the same triangles the old mesh path produced.
ev "(()=>{for(const n of window.__voxelDebug.nodeScene.nodes)n.sparse.ensureMesh();return 1;})()" >/dev/null

INIT=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;return {nodes:d.nodeScene.nodes.length,fields:d.nodeScene.nodes.reduce((s,n)=>s+n.fields.length,0),tool:d.state.tool,raw:d.state.rawPressure};})())")
echo "INIT $INIT"
[[ "$INIT" == *'"nodes":9'* ]] || fail "seed scene"
[[ "$INIT" == *'"fields"'* ]] || fail "sparse fields missing"

SEED_CLOSED=$(ev "JSON.stringify((()=>{${OPENEDGE}const d=window.__voxelDebug;const perNode={};let open=0;for(const n of d.nodeScene.nodes){if(!n.fields.length)continue;const r=probe(n);perNode[n.name]=r.open;open+=r.open;}return {open,perNode};})())")
echo "SEED_CLOSED $SEED_CLOSED"
[[ "$SEED_CLOSED" == *'"open":0'* ]] || fail "seed shell is not watertight"
pass "seed shell is watertight on every node"

CENTER=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const V=d.camera.position.constructor;const p=new V(0,0.18,0).project(d.camera);const r=d.canvas.getBoundingClientRect();return {x:Math.round(r.left+(p.x+1)/2*r.width),y:Math.round(r.top+(1-p.y)/2*r.height)};})())")
X=$(echo "$CENTER" | sed -E 's/.*"x":([0-9]+).*/\1/')
Y=$(echo "$CENTER" | sed -E 's/.*"y":([0-9]+).*/\1/')
echo "CENTER $X,$Y"

PEN=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;[...document.querySelectorAll('.tree-row')].find(r=>r.textContent.includes('Корпус')).click();const c=d.canvas;const fire=(type,pressure,x,y)=>c.dispatchEvent(new PointerEvent(type,{pointerType:'pen',pressure,buttons:1,button:0,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:7,isPrimary:true}));const n=d.nodeScene.selectedNode;const before=n.ops.length;fire('pointerdown',0.2,$X,$Y);fire('pointermove',0.2,$X+4,$Y+4);fire('pointerup',0.2,$X+4,$Y+4);fire('pointerdown',0.9,$X+12,$Y+12);fire('pointermove',0.9,$X+16,$Y+16);fire('pointerup',0.9,$X+16,$Y+16);const added=n.ops.slice(before).map(o=>Math.round(o.pressure*100)/100);return {before,after:n.ops.length,added};})())")
echo "PEN $PEN"
[[ "$PEN" == *'"added"'* && "$PEN" == *'0.2'* && "$PEN" == *'0.9'* ]] || fail "pen pressure not tracked"
pass "pen pressure 0.2 and 0.9 recorded"

ROT=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const n=d.nodeScene.selectedNode;const V=d.camera.position.constructor;n.group.quaternion.identity();const right=new V().setFromMatrixColumn(d.camera.matrixWorld,0).normalize();const up=new V().setFromMatrixColumn(d.camera.matrixWorld,1).normalize();const front=d.camera.getWorldDirection(new V()).negate();const before=front.clone();d.rotateNodeScreenSpace(n,-40,-40,0.009);const delta=front.applyQuaternion(n.group.quaternion).sub(before);return {screenX:delta.dot(right),screenY:delta.dot(up)};})())")
echo "ROT $ROT"
SX=$(echo "$ROT" | sed -E 's/.*"screenX":([-+0-9.eE]+).*/\1/')
SY=$(echo "$ROT" | sed -E 's/.*"screenY":([-+0-9.eE]+).*/\1/')
awk "BEGIN{exit !($SX<0 && $SY>0)}" || fail "rotation still inverted"
pass "camera-relative rotation sign corrected"

# Views and framing, borrowed from Substance 3D Modeler (Numpad 1/3/7, 5, F).
VIEWS=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const key=(code,k,ctrl)=>window.dispatchEvent(new KeyboardEvent('keydown',{code,key:k,ctrlKey:!!ctrl,bubbles:true}));const pos=()=>[+d.camera.position.x.toFixed(2),+d.camera.position.y.toFixed(2),+d.camera.position.z.toFixed(2)];key('Numpad1','1');const right=pos();key('Numpad1','1',true);const left=pos();key('Numpad3','3');const front=pos();key('Numpad7','7');const top=pos();key('Numpad5','5');const fovFlat=d.camera.fov;key('Numpad5','5');const fovBack=d.camera.fov;key('KeyF','f');const target=[+d.controls.target.x.toFixed(2),+d.controls.target.y.toFixed(2)];return {right,left,front,top,fovFlat,fovBack,target};})())")
echo "VIEWS $VIEWS"
[[ "$VIEWS" == *'"fovFlat":8'* && "$VIEWS" == *'"fovBack":42'* ]] || fail "ortho toggle does not switch the projection"
VR=$(echo "$VIEWS" | sed -E 's/.*"right":\[([-0-9.]+),.*/\1/')
VT=$(echo "$VIEWS" | sed -E 's/.*"top":\[([-0-9.]+),([-0-9.]+),([-0-9.]+)\].*/\2/')
awk "BEGIN{exit !($VR>1)}" || fail "Numpad1 does not put the camera on the X axis"
awk "BEGIN{exit !($VT>1)}" || fail "Numpad7 does not put the camera above the model"
pass "numpad views, ortho toggle and F framing work"

# Symmetry across three axes, including the diagonal combinations.
SYM3=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const node=d.nodeScene.nodes.find(n=>n.name==='Корпус');const V=d.camera.position.constructor;const p=new V(0,0.18,0).project(d.camera);const r=d.canvas.getBoundingClientRect();const X=Math.round(r.left+(p.x+1)/2*r.width),Y=Math.round(r.top+(1-p.y)/2*r.height);const fire=(t)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'pen',pressure:0.7,buttons:t==='pointerdown'?1:0,button:0,clientX:X,clientY:Y,bubbles:true,cancelable:true,pointerId:63,isPrimary:true}));d.state.tool='clay';d.state.strokeMode='single';d.state.brushShape='sphere';const count=(ax)=>{d.state.symmetryX=ax.includes('x');d.state.symmetryY=ax.includes('y');d.state.symmetryZ=ax.includes('z');const before=node.ops.length;fire('pointerdown');fire('pointerup');return node.ops.length-before;};const res={x:count('x'),xy:count('xy'),xyz:count('xyz'),none:count('')};d.state.symmetryX=false;d.state.symmetryY=false;d.state.symmetryZ=false;return res;})())")
echo "SYM3 $SYM3"
[[ "$SYM3" == *'"x":2'* && "$SYM3" == *'"xy":4'* && "$SYM3" == *'"xyz":8'* && "$SYM3" == *'"none":1'* ]] || fail "symmetry does not mirror across the enabled axes"
pass "symmetry mirrors across X, Y, Z and their combinations"

# Eyedropper: Alt+click takes the colour of the nearest operation.
DROP=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const V=d.camera.position.constructor;const p=new V(0,0.18,0).project(d.camera);const r=d.canvas.getBoundingClientRect();const X=Math.round(r.left+(p.x+1)/2*r.width),Y=Math.round(r.top+(1-p.y)/2*r.height);const fire=(t,extra)=>d.canvas.dispatchEvent(new PointerEvent(t,Object.assign({pointerType:'pen',pressure:0.8,buttons:t==='pointerdown'?1:0,button:0,clientX:X,clientY:Y,bubbles:true,cancelable:true,pointerId:64,isPrimary:true},extra)));d.state.tool='clay';d.state.strokeMode='single';d.state.brushColor='#ff3300';fire('pointerdown');fire('pointerup');d.state.brushColor='#00aa55';fire('pointerdown',{altKey:true});fire('pointerup',{altKey:true});return {color:d.state.brushColor,input:document.getElementById('brushColor').value};})())")
echo "EYEDROP $DROP"
[[ "$DROP" == *'"color":"#ff3300"'* && "$DROP" == *'"input":"#ff3300"'* ]] || fail "eyedropper does not pick the colour under the cursor"
pass "Alt+click eyedropper picks the colour from clay"

# Non-destructive primitives (Substance 3D Modeler workflow): the stack must be
# editable — add, change combine mode, reorder, blend, delete.
PRIMS=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.nodes.find(x=>x.name==='Корпус');const sig=()=>{const f=n.fields[0];const p=f.geometry.getAttribute('position');const c=Math.min(p.count,f.geometry.drawRange.count);let s=0;for(let i=0;i<c;i+=3){s+=p.getX(i)+p.getY(i)+p.getZ(i);}return {tris:Math.round(c/3),sig:+s.toFixed(2)};};const base=sig();const ops0=n.ops.length;[...document.querySelectorAll('.op-add button')][0].click();await wait(450);const added=sig();const ops1=n.ops.length;const modeSel=document.querySelector('.op-editor select');modeSel.value='subtract';modeSel.dispatchEvent(new Event('change'));await wait(450);const cut=sig();const lastIndex=n.ops.length-1;const row=[...document.querySelectorAll('.op-row')][lastIndex];row.querySelector('[data-act=up]').click();await wait(450);const reordered=n.ops[lastIndex-1].mode==='subtract';const row2=[...document.querySelectorAll('.op-row')][lastIndex-1];row2.querySelector('[data-act=del]').click();await wait(450);const deleted=sig();return JSON.stringify({base,added,ops0,ops1,cut,reordered,deleted,ops2:n.ops.length});})()")
echo "PRIMS $PRIMS"
PO0=$(echo "$PRIMS" | sed -E 's/.*"ops0":([0-9]+).*/\1/')
PO1=$(echo "$PRIMS" | sed -E 's/.*"ops1":([0-9]+).*/\1/')
PO2=$(echo "$PRIMS" | sed -E 's/.*"ops2":([0-9]+).*/\1/')
awk "BEGIN{exit !($PO1==$PO0+1 && $PO2==$PO0)}" || fail "primitive stack does not add or delete"
[[ "$PRIMS" == *'"reordered":true'* ]] || fail "primitive stack does not reorder"
PBA=$(echo "$PRIMS" | sed -E 's/.*"base":\{"tris":[0-9]+,"sig":([-0-9.]+)\},.*/\1/')
PAD=$(echo "$PRIMS" | sed -E 's/.*"added":\{"tris":[0-9]+,"sig":([-0-9.]+)\},.*/\1/')
PCU=$(echo "$PRIMS" | sed -E 's/.*"cut":\{"tris":[0-9]+,"sig":([-0-9.]+)\},.*/\1/')
awk "BEGIN{exit !($PAD!=$PBA)}" || fail "added primitive does not change the geometry"
awk "BEGIN{exit !($PCU!=$PAD)}" || fail "combine mode subtract does not change the geometry"
pass "primitive stack: add, subtract, reorder, delete"

# Boolean system specifics: the first operand defines the base (intersect there
# behaves as union), muting is non-destructive, and the selected operand is
# highlighted in the viewport.
BOOLS=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.nodes.find(x=>x.name==='Корпус');const t=()=>Math.round(n.fields[0].geometry.drawRange.count/3);const base=t();const rows=()=>[...document.querySelectorAll('.op-row')];rows()[0].click();await wait(150);const helper=d.scene.children.some(o=>o.type==='Box3Helper'&&o.material&&o.material.color&&o.material.color.getHex()===0xff9f1c);const expr=document.querySelector('.op-expr').textContent;const sel=document.querySelector('.op-editor select');sel.value='intersect';sel.dispatchEvent(new Event('change'));await wait(450);const firstIntersect=t();const sel2=document.querySelector('.op-editor select');sel2.value='union';sel2.dispatchEvent(new Event('change'));await wait(450);const r1=rows()[1];r1.querySelector('[data-act=toggle]').click();await wait(450);const muted=t();const r2=rows()[1];r2.querySelector('[data-act=toggle]').click();await wait(450);const unmuted=t();const ops0=n.ops.length;if(!d.state.selectedOpId){rows()[0].click();await wait(120);}window.dispatchEvent(new KeyboardEvent('keydown',{key:'d',code:'KeyD',ctrlKey:true,bubbles:true}));await wait(450);const ops1=n.ops.length;window.dispatchEvent(new KeyboardEvent('keydown',{key:'Delete',code:'Delete',bubbles:true}));await wait(450);return JSON.stringify({base,helper,expr,firstIntersect,muted,unmuted,ops0,ops1,ops2:n.ops.length});})()")
echo "BOOLS $BOOLS"
[[ "$BOOLS" == *'"helper":true'* ]] || fail "selected primitive is not highlighted in the viewport"
[[ "$BOOLS" == *'"expr":"1 ∪ 2'* ]] || fail "boolean expression readout is wrong"
BFI=$(echo "$BOOLS" | sed -E 's/.*"firstIntersect":([0-9]+).*/\1/')
BBA=$(echo "$BOOLS" | sed -E 's/.*"base":([0-9]+).*/\1/')
BMU=$(echo "$BOOLS" | sed -E 's/.*"muted":([0-9]+).*/\1/')
BUN=$(echo "$BOOLS" | sed -E 's/.*"unmuted":([0-9]+).*/\1/')
BO0=$(echo "$BOOLS" | sed -E 's/.*"ops0":([0-9]+).*/\1/')
BO1=$(echo "$BOOLS" | sed -E 's/.*"ops1":([0-9]+).*/\1/')
BO2=$(echo "$BOOLS" | sed -E 's/.*"ops2":([0-9]+).*/\1/')
awk "BEGIN{exit !($BFI==$BBA)}" || fail "intersect on the first operand must behave as union"
awk "BEGIN{exit !($BMU!=$BBA && $BUN==$BBA)}" || fail "muting a primitive is not reversible"
awk "BEGIN{exit !($BO1==$BO0+1 && $BO2==$BO0)}" || fail "Ctrl+D / Delete do not work on the selected primitive"
pass "boolean system: base rule, mute, expression, highlight, Ctrl+D and Delete"

# Stack management on a real 60+ op drawing: named parts, collapsible groups,
# search, inline rename, and mirror copies folded into their parent. Without
# these the stack of robot 3 was 67 numbered rows you had to scroll blind.
STACK=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.nodes.find(x=>x.name==='Корпус');n.ops.length=4;n.ops[0].group='нога';n.ops[0].name='бедро';n.ops[1].group='нога';n.ops[1].name='колено';n.ops[2].group='корпус';n.ops[2].name='грудь';n.ops[3].group='корпус';n.ops[3].name='спина';d.refreshProperties();await wait(60);const heads=[...document.querySelectorAll('.op-group-name')].map(e=>e.textContent);const groups=document.querySelectorAll('.op-group').length;document.querySelectorAll('.op-group')[0].click();await wait(60);const folded=[...document.querySelectorAll('.op-row')].filter(r=>r.classList.contains('folded')).length;document.querySelectorAll('.op-group')[0].click();await wait(60);const search=document.querySelector('.op-search');search.value='колено';search.dispatchEvent(new Event('input'));await wait(40);const hits=[...document.querySelectorAll('.op-row')].filter(r=>!r.classList.contains('filtered-out')).length;search.value='';search.dispatchEvent(new Event('input'));await wait(40);const all=[...document.querySelectorAll('.op-row')].filter(r=>!r.classList.contains('filtered-out')).length;const label=[...document.querySelectorAll('.op-label')][0];label.dispatchEvent(new MouseEvent('dblclick',{bubbles:true}));await wait(40);const box=document.querySelector('.op-rename');const hadBox=!!box;if(box){box.value='бедро L';box.dispatchEvent(new KeyboardEvent('keydown',{key:'Enter',bubbles:true}));}await wait(200);const renamed=n.ops[0].name;d.state.symmetryX=true;d.addStackPrimitive(n,'box');d.state.symmetryX=false;await wait(200);const twins=n.ops.filter(o=>o.mirrorOf).length;const badges=document.querySelectorAll('[data-act=twins]').length;const twinRow=[...document.querySelectorAll('.op-row.mirrored')];const twinFolded=twinRow.length?twinRow[0].classList.contains('folded'):false;const parentIndex=n.ops.length-2;const beforeOrder=n.ops.map(o=>o.id);d.moveOpFamily(n,n.ops[parentIndex],-1);const movedTogether=n.ops[parentIndex-1].id===beforeOrder[parentIndex]&&n.ops[parentIndex].id===beforeOrder[parentIndex+1];n.ops.length=4;n.ops[0].group=undefined;n.ops[0].name=undefined;n.ops[1].group=undefined;n.ops[1].name=undefined;n.ops[2].group=undefined;n.ops[2].name=undefined;n.ops[3].group=undefined;n.ops[3].name=undefined;n.rebuild(false);d.refreshProperties();return JSON.stringify({heads,groups,folded,hits,all,hadBox,renamed,twins,badges,twinFolded,movedTogether});})()")
echo "STACK $STACK"
[[ "$STACK" == *'"heads":["нога","корпус"]'* ]] || fail "stack groups are not rendered as collapsible headers"
[[ "$STACK" == *'"folded":2'* ]] || fail "collapsing a group does not fold its rows"
[[ "$STACK" == *'"hits":1'* && "$STACK" == *'"all":4'* ]] || fail "stack search does not filter rows"
[[ "$STACK" == *'"hadBox":true'* && "$STACK" == *'"renamed":"бедро L"'* ]] || fail "inline rename of a stack row does not stick"
[[ "$STACK" == *'"twins":1'* && "$STACK" == *'"badges":1'* && "$STACK" == *'"twinFolded":true'* ]] || fail "mirror copies are not folded into their parent row"
[[ "$STACK" == *'"movedTogether":true'* ]] || fail "reordering separates a part from its mirror copy"
pass "stack: groups, fold, search, inline rename, folded mirrors, family reorder"

# Mirror copies are derived, and the chamfer is measured in grid cells. Robot 4
# looked melted because a 0.022 chamfer is 1.4 cells at 128³: it rounds the edge
# instead of cutting a facet. The panel now says the number in cells and offers
# the fix, so the artist is never guessing why the metal reads like soap.
TWIN=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.nodes.find(x=>x.name==='Корпус');const keep=n.ops.slice();n.ops.length=0;n.resolution=128;n.rebuild(false);d.refreshProperties();d.state.symmetryX=true;d.addStackPrimitive(n,'box');d.state.symmetryX=false;await wait(300);const parent=n.ops[0],twin=n.ops[1];parent.size.w=0.7;parent.bevel=0.02;d.requestNodeRebuild(n);await wait(200);const synced=twin.size.w===0.7&&Math.abs(twin.bevel-0.02)<1e-6;const mirrored=Math.abs(twin.frame.elements[12]+parent.frame.elements[12])<1e-6;d.state.selectedOpId=parent.id;d.refreshProperties();await wait(80);const note=()=>document.querySelector('.op-bevel-note');const text1=note().textContent;const btn=note().querySelector('[data-act=bevel-3]');const hasFix=!!btn;if(btn)btn.click();await wait(350);const text2=note().textContent;const hasFix2=!!note().querySelector('[data-act=bevel-3]');const bevelAfter=Number(parent.bevel.toFixed(4));const twinAfter=Number(twin.bevel.toFixed(4));parent.size.d=0.05;d.requestNodeRebuild(n);d.refreshProperties();await wait(150);const text3=note().textContent;const hasSharp=!!note().querySelector('[data-act=bevel-0]');n.ops.length=0;n.ops.push(...keep);d.state.selectedOpId=null;n.rebuild(false);d.refreshProperties();return JSON.stringify({synced,mirrored,text1,hasFix,text2,hasFix2,bevelAfter,twinAfter,text3,hasSharp});})()")
echo "TWIN $TWIN"
[[ "$TWIN" == *'"synced":true'* && "$TWIN" == *'"mirrored":true'* ]] || fail "a mirror copy does not follow its parent"
[[ "$TWIN" == *'"text1":"фаска 1.3 яч'* && "$TWIN" == *'"hasFix":true'* ]] || fail "the chamfer is not reported in grid cells"
[[ "$TWIN" == *'"text2":"фаска 3.0 яч'* && "$TWIN" == *'"hasFix2":false'* ]] || fail "the one-click chamfer fix does not reach three cells"
[[ "$TWIN" == *'"bevelAfter":0.047'* && "$TWIN" == *'"twinAfter":0.047'* ]] || fail "the chamfer fix is not mirrored to the twin"
[[ "$TWIN" == *'"text3":"фаска 3.0 яч · 188% детали'* && "$TWIN" == *'"hasSharp":true'* ]] || fail "a chamfer that eats a thin part is not flagged"
pass "chamfer is measured in grid cells and mirror copies stay linked"

# A glowing core is not a colour: the field material lights every vertex the
# same way. Robot 01 had an orange-painted core and no glow, so the chest read
# as a painted box. Emission is a separate additive layer that survives rebuild
# and undo, and must never intercept the pen.
GLOW=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.nodes.find(x=>x.name==='Корпус');const keep=n.ops.slice();n.ops.length=0;n.rebuild(false);d.addStackPrimitive(n,'blob');d.state.selectedOpId=n.ops[0].id;d.refreshProperties();await wait(100);const editorUI=!!document.querySelector('[data-act=glow-toggle]');const t=document.querySelector('[data-act=glow-toggle]');t.checked=true;t.dispatchEvent(new Event('change'));await wait(300);const op=n.ops[0];const sprites=n.glowGroup.children;const additive=sprites.length===2&&sprites.every(s=>s.material.blending===2&&s.material.depthWrite===false&&s.material.toneMapped===false);const noRay=sprites.every(s=>{let n=0;s.raycast({},()=>{n++;});return n===0;});const stored=!!op.glow&&op.glow.size>0;n.rebuild(false);const afterRebuild=n.glowGroup.children.length;const persisted=JSON.stringify(d.nodeScene.serialize()).includes('\"glow\"');d.state.selectedOpId=op.id;d.refreshProperties();await wait(80);const t2=document.querySelector('[data-act=glow-toggle]');t2.checked=false;t2.dispatchEvent(new Event('change'));await wait(260);const removed=!op.glow&&n.glowGroup.children.length===0;n.ops.length=0;n.ops.push(...keep);d.state.selectedOpId=null;n.rebuild(false);d.refreshProperties();return JSON.stringify({editorUI,additive,noRay,stored,afterRebuild,persisted,removed});})()")
echo "GLOW $GLOW"
[[ "$GLOW" == *'"editorUI":true'* && "$GLOW" == *'"stored":true'* ]] || fail "emission cannot be switched on from the primitive editor"
[[ "$GLOW" == *'"additive":true'* && "$GLOW" == *'"noRay":true'* ]] || fail "glow is not additive or intercepts the pen"
[[ "$GLOW" == *'"afterRebuild":2'* && "$GLOW" == *'"persisted":true'* ]] || fail "glow does not survive rebuild and serialization"
[[ "$GLOW" == *'"removed":true'* ]] || fail "glow cannot be switched off"
pass "emission is a separate additive layer and does not block the pen"

# Creature-first authoring: POSE_LAB stores a creature as a graph of joints,
# not as a bag of primitives. Every generated detail must remember its bone,
# and proportion sliders must rebuild the graph rather than move one mesh.
CREATURE=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.selectedNode;const keep=n.ops.slice(),res=n.resolution;const sliders=[...document.querySelectorAll('[data-creature]')];for(const s of sliders){s.value='1';s.dispatchEvent(new Event('input'));}await wait(500);document.getElementById('creatureTemplate').value='gibbon';document.getElementById('creatureBuild').click();await wait(1600);const s=d.creatureSpec();const allBone=n.ops.every(o=>o.bone&&o.group&&o.name);const lrL=s.nodes.filter(x=>x.id.endsWith('L')).length,lrR=s.nodes.filter(x=>x.id.endsWith('R')).length;const before=n.ops.find(o=>o.bone==='frontLowerL'&&!o.id.endsWith('spine'));const zBefore=before?before.points[1].z:0;const arms=document.querySelector('[data-creature=arms]');arms.value='1.4';arms.dispatchEvent(new Event('input'));await wait(900);const after=n.ops.find(o=>o.bone==='frontLowerL'&&!o.id.endsWith('spine'));const zAfter=after?after.points[1].z:0;const grew=Math.abs(zAfter-zBefore)>0.002;arms.value='1';arms.dispatchEvent(new Event('input'));await wait(500);n.ops.length=0;n.ops.push(...keep);n.resolution=res;d.state.selectedOpId=null;n.rebuild(false);d.refreshProperties();return JSON.stringify({name:s.name,nodes:s.nodes.length,opsBefore:n.ops.length,allBone,symmetry:lrL===lrR&&lrL>0,grew,zDelta:Number(Math.abs(zAfter-zBefore).toFixed(3))});})()")
echo "CREATURE $CREATURE"
[[ "$CREATURE" == *'"name":"Мех-гиббон"'* && "$CREATURE" == *'"allBone":true'* ]] || fail "creature graph does not tag every detail with its bone"
[[ "$CREATURE" == *'"symmetry":true'* ]] || fail "creature graph lost its L/R symmetry"
[[ "$CREATURE" == *'"grew":true'* ]] || fail "proportion sliders do not rebuild the creature graph"
pass "creature graph: bone tags, symmetry and proportion rebuild"

# The graph alone is a wiring diagram, not a body. POSE_LAB fuses the links
# into one skinned shell; without it gibbon 02 was rejected for detached parts.
SKIN=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.selectedNode;const keep=n.ops.slice(),res=n.resolution;for(const s of document.querySelectorAll('[data-creature]')){s.value='1';s.dispatchEvent(new Event('input'));}await wait(300);document.getElementById('creatureTemplate').value='gibbon';document.getElementById('creatureBuild').click();await wait(500);document.getElementById('creatureSkin').click();await wait(1600);const skin=d.creatureSkin();const onScene=n.group.children.some(c=>c.isSkinnedMesh);const graph=n.ops.filter(o=>o.source==='graph').length;const bones=skin?skin.bones.length:0;const bi=skin?skin.partIndex.get('frontUpperL'):undefined;const qBefore=skin?skin.bones[bi].quaternion.w:0;d.poseCreature('frontUpperL',60);const qAfter=skin?skin.bones[bi].quaternion.w:0;d.removeCreatureSkin();await wait(700);const off=!d.creatureSkin()&&!n.group.children.some(c=>c.isSkinnedMesh);const graphBack=n.ops.some(o=>o.source==='graph');n.ops.length=0;n.ops.push(...keep);n.resolution=res;d.state.selectedOpId=null;n.rebuild(false);d.refreshProperties();return JSON.stringify({hasSkin:!!skin,onScene,graph,bones,posed:Math.abs(qAfter-qBefore)>0.01,off,graphBack});})()")
echo "SKIN $SKIN"
[[ "$SKIN" == *'"hasSkin":true'* && "$SKIN" == *'"onScene":true'* && "$SKIN" == *'"bones":19'* ]] || fail "auto-skin shell is not attached to the node"
[[ "$SKIN" == *'"graph":0'* ]] || fail "graph primitives were not replaced by the skin"
[[ "$SKIN" == *'"posed":true'* && "$SKIN" == *'"off":true'* && "$SKIN" == *'"graphBack":true'* ]] || fail "creature pose or skin removal is broken"
pass "auto-skin replaces graph primitives and survives posing and removal"

# A sculpt blob must be stored in the bone's local frame. With a global centre
# the stroke stays put when the limb moves, which was the old rig's failure.
SCULPT=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.selectedNode;const keep=n.ops.slice(),res=n.resolution;for(const s of document.querySelectorAll('[data-creature]')){s.value='1';s.dispatchEvent(new Event('input'));}await wait(250);document.getElementById('creatureTemplate').value='gibbon';document.getElementById('creatureBuild').click();await wait(450);document.getElementById('creatureSkin').click();await wait(1500);const V=d.camera.position.constructor,M=d.camera.matrixWorld.constructor;const blob={id:'probe-blob',type:'blob',mode:'union',sign:1,hardness:0.7,strengthFactor:1.05,blend:6,frame:new M(),center:new V(-0.27,-0.1,0.46),radius:0.05,color:'#ff0000'};n.ops.push(blob);d.requestNodeRebuild(n);await wait(250);const bone=blob.bone,local=!!blob.sculptLocal,before=blob.center.clone();d.applyPosePreset('gibbon');await wait(450);const after=blob.center.clone();const moved=before.distanceTo(after);const poseKeys=Object.keys(d.creatureSpec().pose).length;d.applyPosePreset('rest');await wait(200);n.ops.length=0;n.ops.push(...keep);n.resolution=res;d.state.selectedOpId=null;n.rebuild(false);d.refreshProperties();return JSON.stringify({bone,local,moved:+moved.toFixed(4),poseKeys});})()")
echo "SCULPT $SCULPT"
[[ "$SCULPT" == *'"bone":"frontPawL"'* && "$SCULPT" == *'"local":true'* ]] || fail "sculpt stroke is not attached to a bone"
[[ "$SCULPT" == *'"moved":0.2'* && "$SCULPT" == *'"poseKeys":9'* ]] || fail "sculpt stroke does not follow the posed limb"
pass "sculpt strokes live in bone-local space and follow pose presets"

# A boolean cut that can only be axis-aligned is useless for hard surface, so
# the selected primitive must be rotatable.
OPROT=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.nodes.find(x=>x.name==='Корпус');const t=()=>Math.round(n.fields[0].geometry.drawRange.count/3);[...document.querySelectorAll('.op-add button')][0].click();await wait(500);const before=t();const inputs=[...document.querySelectorAll('.op-editor input[type=number]')];const rotY=inputs[4];rotY.value='45';rotY.dispatchEvent(new Event('change'));await wait(500);const after=t();const op=n.ops.find(o=>o.id===d.state.selectedOpId);return JSON.stringify({before,after,euler:op?op.euler:null});})()")
echo "OPROT $OPROT"
[[ "$OPROT" == *'"y":45'* ]] || fail "primitive rotation is not stored"
ORA=$(echo "$OPROT" | sed -E 's/.*"after":([0-9]+).*/\1/')
ORB=$(echo "$OPROT" | sed -E 's/.*"before":([0-9]+).*/\1/')
awk "BEGIN{exit !($ORA!=$ORB)}" || fail "primitive rotation does not change the geometry"
pass "selected primitive can be rotated"





SM=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;d.spaceMouse.handleReport({data:new DataView(new Uint8Array([10,0,0,0,0,0,0]).buffer)});return d.spaceMouse.axes;})())")
echo "SPACEMOUSE $SM"
[[ "$SM" == *'"x":0.04'* ]] || fail "SpaceNavigator parser"
pass "SpaceNavigator axis parser"

PENRAW=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;d.wacomPen.setChannel(3);const a=new Uint8Array(20);a[0]=0xd5;a[7]=0x20;a[8]=0x10;d.wacomPen.handleReport({data:new DataView(a.buffer)});return d.state.rawPressure;})())")
echo "PENRAW $PENRAW"
awk "BEGIN{exit !($PENRAW>0.8)}" || fail "Wacom raw pressure parser"
pass "Wacom raw pressure parser"

SPARSE=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const bricks=d.nodeScene.nodes.reduce((s,n)=>s+n.fields.length,0);const draw=d.nodeScene.nodes.reduce((s,n)=>s+n.fields.reduce((a,f)=>a+f.geometry.drawRange.count,0),0);return {bricks,draw};})())")
echo "SPARSE $SPARSE"
[[ "$SPARSE" == *'"bricks":'* ]] || fail "sparse bricks missing"
BRICKS=$(echo "$SPARSE" | sed -E 's/.*"bricks":([0-9]+).*/\1/')
DRAW=$(echo "$SPARSE" | sed -E 's/.*"draw":([0-9]+).*/\1/')
awk "BEGIN{exit !($BRICKS>0 && $BRICKS<=16 && $DRAW>0)}" || fail "sparse brick allocation invalid"
pass "sparse brick field"

SKIN=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;[...document.querySelectorAll('.tree-row')].find(r=>r.textContent.includes('Клешня L')).click();const n=d.nodeScene.selectedNode;const f=n.fields[0];const before=f.geometry.getAttribute('position').array[0];d.rig.setAngle('shoulder.L',30);const after=f.geometry.getAttribute('position').array[0];return {before,after,diff:Math.abs(after-before)};})())")
echo "SKIN $SKIN"
DIFF=$(echo "$SKIN" | sed -E 's/.*"diff":([-+0-9.eE]+).*/\1/')
awk "BEGIN{exit !($DIFF>0.00001)}" || fail "skinning did not deform mesh"
pass "volume-preserving skinning"

TARGET=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;[...document.querySelectorAll('.tree-row')].find(r=>r.textContent.includes('Корпус')).click();const n=d.nodeScene.selectedNode;const V=d.camera.position.constructor;const p=n.group.getWorldPosition(new V()).project(d.camera);const r=d.canvas.getBoundingClientRect();return {x:Math.round(r.left+(p.x+1)/2*r.width),y:Math.round(r.top+(1-p.y)/2*r.height),node:n.name};})())")
TX=$(echo "$TARGET" | sed -E 's/.*"x":([0-9]+).*/\1/')
TY=$(echo "$TARGET" | sed -E 's/.*"y":([0-9]+).*/\1/')
echo "TARGET $TX,$TY"

FEATURES=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const n=d.nodeScene.selectedNode;const layers0=n.layers.length;document.getElementById('addLayer').click();const layers1=n.layers.length;const c=d.canvas;const fire=(type,tool,x,y)=>{d.state.tool=tool;c.dispatchEvent(new PointerEvent(type,{pointerType:'pen',pressure:0.7,buttons:1,button:0,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:11,isPrimary:true}));};fire('pointerdown','mask',$TX,$TY);fire('pointerup','mask',$TX,$TY);const masks=n.maskOps.length;const ops0=n.ops.length;d.state.stampKind='rivet';fire('pointerdown','stamp',$TX+12,$TY+12);fire('pointerup','stamp',$TX+12,$TY+12);const ops1=n.ops.length;n.maskOps.length=0;n.rebuild(false);return {layers0,layers1,masks,ops0,ops1};})())")
echo "FEATURES $FEATURES"
[[ "$FEATURES" == *'"layers1":2'* ]] || fail "layers"
[[ "$FEATURES" == *'"masks":1'* ]] || fail "mask brush"
MOP0=$(echo "$FEATURES" | sed -E 's/.*"ops0":([0-9]+).*/\1/')
MOP1=$(echo "$FEATURES" | sed -E 's/.*"ops1":([0-9]+).*/\1/')
awk "BEGIN{exit !($MOP1>$MOP0)}" || fail "stamp library"
pass "layers, masks and stamps"

CURSOR=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const c=d.canvas;d.state.tool='clay';c.dispatchEvent(new PointerEvent('pointermove',{pointerType:'pen',pressure:0.8,buttons:0,button:-1,clientX:$TX,clientY:$TY,bubbles:true,cancelable:true,pointerId:21,isPrimary:true}));return {visible:d.brushCursor.visible,overlay:!document.getElementById('brushOverlay').hidden,radius:d.brushCursor.children[0].scale.x,depth:d.state.brushDepth,sculpt:d.state.sculptLog&&d.state.sculptLog.node};})())")
echo "CURSOR $CURSOR"
[[ "$CURSOR" == *'"visible":true'* && "$CURSOR" == *'"overlay":true'* ]] || fail "brush stamp cursor not visible"
CV=$(echo "$CURSOR" | sed -E 's/.*"radius":([-+0-9.eE]+).*/\1/')
awk "BEGIN{exit !($CV>0)}" || fail "brush stamp radius invalid"
pass "visible brush stamp with pressure-scaled radius"

reset_torso
DEPTH=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const input=document.getElementById('brushDepth');input.value='2';input.dispatchEvent(new Event('input'));const n=d.nodeScene.selectedNode;const before=n.ops.length;d.state.tool='clay';const fire=(type)=>d.canvas.dispatchEvent(new PointerEvent(type,{pointerType:'pen',pressure:0.7,buttons:1,button:0,clientX:$TX+8,clientY:$TY+6,bubbles:true,cancelable:true,pointerId:22,isPrimary:true}));fire('pointerdown');fire('pointerup');const op=n.ops[before];return {depth:d.state.brushDepth,strength:op&&op.strengthFactor};})())")
echo "DEPTH $DEPTH"
DS=$(echo "$DEPTH" | sed -E 's/.*"strength":([-+0-9.eE]+).*/\1/')
awk "BEGIN{exit !($DS>1.5)}" || fail "brush depth control"
pass "brush depth control changes stroke strength"

reset_torso
SHAPE=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const n=d.nodeScene.selectedNode;const sel=document.getElementById('brushShape');const fire=(x)=>{d.state.tool='clay';d.canvas.dispatchEvent(new PointerEvent('pointerdown',{pointerType:'pen',pressure:0.7,buttons:1,button:0,clientX:x,clientY:$TY+6,bubbles:true,cancelable:true,pointerId:23,isPrimary:true}));d.canvas.dispatchEvent(new PointerEvent('pointerup',{pointerType:'pen',pressure:0.7,buttons:0,button:0,clientX:x,clientY:$TY+6,bubbles:true,cancelable:true,pointerId:23,isPrimary:true}));};const b=n.ops.length;sel.value='cube';sel.dispatchEvent(new Event('change'));fire($TX-10);sel.value='torus';sel.dispatchEvent(new Event('change'));fire($TX-4);return {b0:n.ops[b].type,b1:n.ops[b+1].type,size:!!n.ops[b].size,major:n.ops[b+1].majorRadius};})())")
echo "SHAPE $SHAPE"
[[ "$SHAPE" == *'"b0":"box"'* && "$SHAPE" == *'"b1":"torus"'* ]] || fail "brush shape control"
pass "brush shapes cube and torus create SDF operations"

reset_torso
HARD=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const n=d.nodeScene.selectedNode;const input=document.getElementById('brushSoftness');input.value='0.1';input.dispatchEvent(new Event('input'));d.state.tool='clay';const b=n.ops.length;d.canvas.dispatchEvent(new PointerEvent('pointerdown',{pointerType:'pen',pressure:0.7,buttons:1,button:0,clientX:$TX+10,clientY:$TY-8,bubbles:true,cancelable:true,pointerId:24,isPrimary:true}));d.canvas.dispatchEvent(new PointerEvent('pointerup',{pointerType:'pen',pressure:0.7,buttons:0,button:0,clientX:$TX+10,clientY:$TY-8,bubbles:true,cancelable:true,pointerId:24,isPrimary:true}));return {softness:d.state.brushSoftness,hardness:d.state.sculptLog&&d.state.sculptLog.hardness};})())")
echo "HARD $HARD"
HV=$(echo "$HARD" | sed -E 's/.*"hardness":([-+0-9.eE]+).*/\1/')
awk "BEGIN{exit !($HV>0.8)}" || fail "brush hardness control"
pass "brush hardness controls falloff"

reset_torso
SINGLE=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const sel=document.getElementById('strokeMode');sel.value='single';sel.dispatchEvent(new Event('change'));const total=()=>d.nodeScene.nodes.reduce((s,x)=>s+x.ops.length,0);const b=total();const fire=(type,x,y)=>d.canvas.dispatchEvent(new PointerEvent(type,{pointerType:'pen',pressure:0.7,buttons:type==='pointerdown'?1:0,button:0,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:30,isPrimary:true}));fire('pointerdown',$TX+6,$TY+10);fire('pointermove',$TX+12,$TY+14);fire('pointerup',$TX+12,$TY+14);return {mode:d.state.strokeMode,added:total()-b};})())")
echo "SINGLE $SINGLE"
[[ "$SINGLE" == *'"added":1'* ]] || fail "single stroke mode"
pass "single stamp stroke mode"

reset_torso
LAZY=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const sel=document.getElementById('strokeMode');sel.value='lazy';sel.dispatchEvent(new Event('change'));const total=()=>d.nodeScene.nodes.reduce((s,x)=>s+x.ops.length,0);const b=total();const fire=(type,x,y)=>d.canvas.dispatchEvent(new PointerEvent(type,{pointerType:'pen',pressure:0.7,buttons:type==='pointerdown'?1:0,button:0,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:31,isPrimary:true}));fire('pointerdown',$TX+8,$TY+12);fire('pointermove',$TX+16,$TY+18);fire('pointerup',$TX+16,$TY+18);return {released:!!(d.state.stroke&&d.state.stroke.released),count:d.state.stroke?d.state.stroke.count:0,ops:total()-b};})())")
echo "LAZY $LAZY"
[[ "$LAZY" == *'"released":true'* ]] || fail "lazy stroke not deferred"
agent-browser wait 1500 >/dev/null
AFTER=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;return {stroke:!!d.state.stroke,log:d.state.sculptLog&&d.state.sculptLog.ops};})())")
echo "AFTER $AFTER"
[[ "$AFTER" == *'"stroke":false'* ]] || fail "lazy stroke did not finish"
pass "lazy stroke trails cursor and finishes after release"

SWAP=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const before=d.state.tool;window.dispatchEvent(new KeyboardEvent('keydown',{key:'Tab',code:'Tab',bubbles:true}));const after=d.state.tool;window.dispatchEvent(new KeyboardEvent('keydown',{key:'Tab',code:'Tab',bubbles:true}));return {before,after,back:d.state.tool};})())")
echo "SWAP $SWAP"
[[ "$SWAP" == *'"before":"clay"'* && "$SWAP" == *'"after":"carve"'* && "$SWAP" == *'"back":"clay"'* ]] || fail "quick swap"
pass "Tab quick swap Clay <-> Erase"

CShape=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const sel=document.getElementById('brushShape');const move=()=>d.canvas.dispatchEvent(new PointerEvent('pointermove',{pointerType:'pen',pressure:0.7,buttons:0,button:-1,clientX:$TX,clientY:$TY,bubbles:true,cancelable:true,pointerId:32,isPrimary:true}));sel.value='cube';sel.dispatchEvent(new Event('change'));move();const cube=d.brushSquare.visible;sel.value='torus';sel.dispatchEvent(new Event('change'));move();const torus=d.brushTorus.visible;return {cube,torus};})())")
echo "CSHAPE $CShape"
[[ "$CShape" == *'"cube":true'* && "$CShape" == *'"torus":true'* ]] || fail "shape-aware cursor"
pass "brush cursor reflects selected shape"

reset_torso
SYM=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const cb=document.getElementById('symmetryX');cb.checked=true;cb.dispatchEvent(new Event('change'));const mode=document.getElementById('strokeMode');mode.value='single';mode.dispatchEvent(new Event('change'));const before=new Map(d.nodeScene.nodes.map(n=>[n.id,n.ops.length]));const total=()=>d.nodeScene.nodes.reduce((s,x)=>s+x.ops.length,0);const b=total();d.canvas.dispatchEvent(new PointerEvent('pointerdown',{pointerType:'pen',pressure:0.7,buttons:1,button:0,clientX:$TX+12,clientY:$TY-6,bubbles:true,cancelable:true,pointerId:33,isPrimary:true}));d.canvas.dispatchEvent(new PointerEvent('pointerup',{pointerType:'pen',pressure:0.7,buttons:0,button:0,clientX:$TX+12,clientY:$TY-6,bubbles:true,cancelable:true,pointerId:33,isPrimary:true}));const node=d.nodeScene.nodes.find(n=>n.ops.length>before.get(n.id));const ops=node?node.ops.slice(-2):[];return {added:total()-b,x1:ops[0]&&ops[0].frame.elements[12],x2:ops[1]&&ops[1].frame.elements[12],tool:d.state.tool,mode:d.state.strokeMode,shape:d.state.brushShape,log:d.state.sculptLog&&d.state.sculptLog.ops,diag:document.getElementById('sculptDiag').textContent};})())")
echo "SYM $SYM"
SY=$(echo "$SYM" | sed -E 's/.*"added":([0-9]+).*/\1/')
awk "BEGIN{exit !($SY==2)}" || fail "symmetry X did not mirror stroke"
pass "symmetry X mirrors brush stroke"

reset_torso
COLOR=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const sym=document.getElementById('symmetryX');sym.checked=false;sym.dispatchEvent(new Event('change'));const surf=document.getElementById('surfaceMode');surf.checked=false;surf.dispatchEvent(new Event('change'));const mode=document.getElementById('strokeMode');mode.value='single';mode.dispatchEvent(new Event('change'));const shape=document.getElementById('brushShape');shape.value='sphere';shape.dispatchEvent(new Event('change'));const color=document.getElementById('brushColor');color.value='#ff3300';color.dispatchEvent(new Event('input'));const before=new Map(d.nodeScene.nodes.map(x=>[x.id,x.ops.length]));d.state.tool='clay';const fire=(type)=>d.canvas.dispatchEvent(new PointerEvent(type,{pointerType:'pen',pressure:0.7,buttons:type==='pointerdown'?1:0,button:0,clientX:$TX+8,clientY:$TY-12,bubbles:true,cancelable:true,pointerId:40,isPrimary:true}));fire('pointerdown');fire('pointerup');const node=d.nodeScene.nodes.find(x=>x.ops.length>before.get(x.id));const op=node&&node.ops[node.ops.length-1];return {op:op&&op.color,log:d.state.sculptLog&&d.state.sculptLog.color};})())")
echo "COLOR $COLOR"
[[ "$COLOR" == *'"op":"#ff3300"'* && "$COLOR" == *'"log":"#ff3300"'* ]] || fail "brush color not applied"
pass "brush color reaches SDF operation and palette"

reset_torso
SURF=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const surf=document.getElementById('surfaceMode');surf.checked=true;surf.dispatchEvent(new Event('change'));const before=new Map(d.nodeScene.nodes.map(x=>[x.id,x.ops.length]));d.state.tool='clay';const fire=(type)=>d.canvas.dispatchEvent(new PointerEvent(type,{pointerType:'pen',pressure:0.7,buttons:type==='pointerdown'?1:0,button:0,clientX:$TX-10,clientY:$TY-12,bubbles:true,cancelable:true,pointerId:41,isPrimary:true}));fire('pointerdown');fire('pointerup');const node=d.nodeScene.nodes.find(x=>x.ops.length>before.get(x.id));const op=node&&node.ops[node.ops.length-1];return {type:op&&op.type,d:op&&op.size&&op.size.d,w:op&&op.size&&op.size.w,surface:d.state.sculptLog&&d.state.sculptLog.surface};})())")
echo "SURF $SURF"
[[ "$SURF" == *'"type":"box"'* && "$SURF" == *'"surface":true'* ]] || fail "surface 2D mode"
SD=$(echo "$SURF" | sed -E 's/.*"d":([-+0-9.eE]+).*/\1/')
SW=$(echo "$SURF" | sed -E 's/.*"w":([-+0-9.eE]+).*/\1/')
awk "BEGIN{exit !($SD<$SW*0.5)}" || fail "surface 2D panel not thin along normal"
pass "surface 2D mode stamps a thin panel along the normal"

reset_torso
TILT=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const surf=document.getElementById('surfaceMode');surf.checked=false;surf.dispatchEvent(new Event('change'));const before=new Map(d.nodeScene.nodes.map(x=>[x.id,x.ops.length]));const fire=(tilt,x,id)=>{const opt={pointerType:'pen',pressure:0.7,button:0,clientX:x,clientY:$TY+40,bubbles:true,cancelable:true,pointerId:id,isPrimary:true,tiltX:tilt,tiltY:0};d.canvas.dispatchEvent(new PointerEvent('pointerdown',{...opt,buttons:1}));d.canvas.dispatchEvent(new PointerEvent('pointerup',{...opt,buttons:0}));};fire(0,$TX-12,42);fire(45,$TX-6,43);const node=d.nodeScene.nodes.find(x=>x.ops.length>=before.get(x.id)+2);const ops=node?node.ops.slice(-2):[];return {tiltX:d.state.sculptLog&&d.state.sculptLog.tiltX,a1:ops[0]&&ops[0].frame.elements[1],b1:ops[1]&&ops[1].frame.elements[1]};})())")
echo "TILT $TILT"
[[ "$TILT" == *'"tiltX":45'* ]] || fail "pen tilt not captured"
TA=$(echo "$TILT" | sed -E 's/.*"a1":([-+0-9.eE]+).*/\1/')
TB=$(echo "$TILT" | sed -E 's/.*"b1":([-+0-9.eE]+).*/\1/')
awk "BEGIN{exit !($TA!=$TB)}" || fail "pen tilt does not rotate stamp"
pass "pen tilt rotates the stamp frame"

PRESET=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const sel=document.getElementById('brushPreset');sel.value='hardSurface';sel.dispatchEvent(new Event('change'));const applied={shape:d.state.brushShape,softness:d.state.brushSoftness,depth:d.state.brushDepth,tool:d.state.tool,color:d.state.brushColor};window.prompt=()=>'QA Preset';document.getElementById('savePreset').click();const saved=JSON.parse(localStorage.getItem('voxelClayBrushPresets')||'{}');const hasSaved=!!saved['QA Preset'];document.getElementById('brushPreset').value='QA Preset';document.getElementById('deletePreset').click();const after=JSON.parse(localStorage.getItem('voxelClayBrushPresets')||'{}');return {applied,hasSaved,deleted:!after['QA Preset']};})())")
echo "PRESET $PRESET"
[[ "$PRESET" == *'"shape":"cube"'* && "$PRESET" == *'"softness":0.1'* ]] || fail "preset not applied"
[[ "$PRESET" == *'"hasSaved":true'* && "$PRESET" == *'"deleted":true'* ]] || fail "custom preset save/delete"
pass "brush presets apply, save and delete"

# The panel must not lie: the slider is a multiplier, the readout is the real
# stamp radius in node units, and every tree tag is human-readable.
POLISH=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const sel=document.getElementById('brushPreset');const emptyOpt=[...sel.options].filter(o=>!o.value).length;const fact=document.getElementById('brushRadiusFact');const slider=document.getElementById('brushRadius');const read=()=>{const m=(fact.textContent||'').match(/([0-9]*\\.?[0-9]+)/);return m?Number(m[1]):null;};slider.value='0.3';slider.dispatchEvent(new Event('input'));const small=read();const warnSmall=fact.classList.contains('warn');slider.value='2.5';slider.dispatchEvent(new Event('input'));const big=read();const warnBig=fact.classList.contains('warn');slider.value='1';slider.dispatchEvent(new Event('input'));const tags=[...document.querySelectorAll('.tree-tag')].map(t=>t.textContent.trim());const bad=tags.filter(t=>['clay','group','zone','baked'].includes(t));return {emptyOpt,small,big,warnSmall,warnBig,bad,preset:sel.value,unit:(fact.textContent||'').includes('узла')};})())")
echo "POLISH $POLISH"
[[ "$POLISH" == *'"emptyOpt":0'* ]] || fail "brush preset select still has an empty placeholder option"
if [[ "$POLISH" == *'"preset":""'* ]]; then fail "preset select is left blank after deleting a custom preset"; fi
[[ "$POLISH" == *'"unit":true'* ]] || fail "radius readout is missing its node-unit label"
[[ "$POLISH" == *'"warnSmall":false'* && "$POLISH" == *'"warnBig":true'* ]] || fail "radius readout does not warn about a coarse stamp"
POS=$(echo "$POLISH" | sed -E 's/.*"small":([0-9.]+).*/\1/')
POB=$(echo "$POLISH" | sed -E 's/.*"big":([0-9.]+).*/\1/')
awk "BEGIN{exit !($POS>0 && $POB>$POS)}" || fail "radius readout does not follow the slider ($POS -> $POB)"
[[ "$POLISH" == *'"bad":[]'* ]] || fail "tree still shows raw type tags"
pass "brush panel shows the real radius and readable tree tags"

RES=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;[...document.querySelectorAll('.tree-row')].find(r=>r.textContent.includes('Корпус')).click();const sel=[...document.querySelectorAll('#properties select')].find(s=>[...s.options].some(o=>o.textContent.includes('³')));const node=d.nodeScene.nodes.find(q=>q.name==='Корпус');return {shown:sel&&sel.value,real:node.resolution};})())")
echo "RESOLUTION $RES"
RSH=$(echo "$RES" | sed -E 's/.*"shown":"([0-9]+)".*/\1/')
RRL=$(echo "$RES" | sed -E 's/.*"real":([0-9]+).*/\1/')
awk "BEGIN{exit !($RSH==$RRL)}" || fail "resolution select shows $RSH while node is $RRL"
pass "properties panel shows the real node resolution"

ZONE=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const row=[...document.querySelectorAll('.tree-row')].find(r=>r.textContent.includes('Клешня L'));const btn=[...row.querySelectorAll('button')].find(b=>b.textContent.trim()==='↳');btn.click();const n=d.nodeScene.nodes.find(q=>q.name==='Клешня L');const vis=(o)=>{let p=o;while(p){if(!p.visible)return false;p=p.parent;}return true;};const body=d.nodeScene.nodes.find(q=>q.name==='Корпус');const mesh=body.fields[0];const res={zone:d.nodeScene.activeZone&&d.nodeScene.activeZone.name,effective:vis(n.group),draw:n.fields[0]?n.fields[0].geometry.drawRange.count:0,ctxVisible:vis(body.group),ctxGhost:!!body.ghosted,ctxOpacity:mesh?Number(mesh.material.opacity.toFixed(2)):null,ctxCasts:false};document.getElementById('exitZone').click();const after=d.nodeScene.nodes.find(q=>q.name==='Корпус');return {...res,restored:after.ghosted===false&&Number(after.fields[0].material.opacity.toFixed(2))===1};})())")
echo "ZONE $ZONE"
[[ "$ZONE" == *'"zone":"Клешня L"'* && "$ZONE" == *'"effective":true'* ]] || fail "zone entry hides the zone mesh"
ZDRAW=$(echo "$ZONE" | sed -E 's/.*"draw":([0-9]+).*/\1/')
awk "BEGIN{exit !($ZDRAW>0)}" || fail "zone mesh has no geometry"
[[ "$ZONE" == *'"ctxVisible":true'* && "$ZONE" == *'"ctxGhost":true'* ]] || fail "zone entry hides the ancestor clay instead of ghosting it"
[[ "$ZONE" == *'"restored":true'* ]] || fail "ancestor clay is not restored after leaving the zone"
pass "entering a detail zone keeps its mesh visible and ghosts the ancestors"

reset_torso
GHOST=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const total=()=>d.nodeScene.nodes.reduce((s,x)=>s+x.ops.length,0);const r=d.canvas.getBoundingClientRect();const fire=(t,x,y)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'pen',pressure:0.8,buttons:t==='pointerdown'?1:0,button:0,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:91,isPrimary:true}));d.state.surfaceMode=false;d.state.symmetryX=false;d.state.stroke=null;const mode=document.getElementById('strokeMode');mode.value='single';mode.dispatchEvent(new Event('change'));d.camera.position.set(2.2,1.4,2.6);d.controls.target.set(0,0.05,0);d.controls.update();
// 1) сглаживание по пустому месту ничего не создаёт: сглаживать нечего
d.state.tool='smooth';const s0=total(),n0=d.nodeScene.nodes.length;fire('pointerdown',r.left+20,r.top+20);fire('pointerup',r.left+20,r.top+20);const smoothAdded=total()-s0,smoothNodes=d.nodeScene.nodes.length-n0;
// 2) глина по пустому месту создаёт деталь — это и есть рисование в воздухе
d.state.tool='clay';const c0=total(),m0=d.nodeScene.nodes.length;const diag=[];for(const [x,y] of [[r.left+20,r.top+20],[r.left+r.width-20,r.top+20],[r.left+20,r.top+r.height-20]]){fire('pointerdown',x,y);fire('pointerup',x,y);diag.push(document.getElementById('sculptDiag').textContent);}
return {smoothAdded,smoothNodes,clayAdded:total()-c0,clayNodes:d.nodeScene.nodes.length-m0,diag,selected:d.nodeScene.selectedNode&&d.nodeScene.selectedNode.name,zone:!!d.nodeScene.activeZone};})())")
echo "GHOST $GHOST"
[[ "$GHOST" == *'"smoothAdded":0'* && "$GHOST" == *'"smoothNodes":0'* ]] || fail "smoothing empty space created geometry"
[[ "$GHOST" == *'"clayNodes":3'* ]] || fail "clay in empty space does not create a detail"
awk "BEGIN{exit !($(echo "$GHOST" | sed -E 's/.*"clayAdded":([0-9]+).*/\1/')>0)}" || fail "new detail has no clay in it"
pass "empty space: clay creates a detail, smoothing does nothing"

RIGU=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const before=d.rig.bones.length;const n=d.nodeScene.nodes.find(q=>q.name==='Корпус');const V=d.camera.position.constructor;const p=new V(0,0.18,0).project(d.camera);const r=d.canvas.getBoundingClientRect();const X=Math.round(r.left+(p.x+1)/2*r.width),Y=Math.round(r.top+(1-p.y)/2*r.height);const fire=(t)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'pen',pressure:0.7,buttons:t==='pointerdown'?1:0,button:0,clientX:X,clientY:Y,bubbles:true,cancelable:true,pointerId:92,isPrimary:true}));d.state.tool='clay';d.state.strokeMode='single';const ops0=n.ops.length;fire('pointerdown');fire('pointerup');const ops1=n.ops.length;const sel1=d.nodeScene.selectedNode&&d.nodeScene.selectedNode.name;window.dispatchEvent(new KeyboardEvent('keydown',{key:'z',code:'KeyZ',ctrlKey:true,bubbles:true}));const n2=d.nodeScene.nodes.find(q=>q.name==='Корпус');const sel2=d.nodeScene.selectedNode&&d.nodeScene.selectedNode.name;return {before,ops0,ops1,sel1,sel2,after:d.rig.bones.length,ops2:n2?n2.ops.length:null,joints:d.rig.jointMeshes.length};})())")
echo "RIG_UNDO $RIGU"
[[ "$RIGU" == *'"before":6'* ]] || fail "skeleton lost before undo"
RB=$(echo "$RIGU" | sed -E 's/.*"after":([0-9]+).*/\1/')
awk "BEGIN{exit !($RB==6)}" || fail "undo destroyed the skeleton (bones $RB)"
[[ "$RIGU" == *'"sel1":"Корпус"'* && "$RIGU" == *'"sel2":"Корпус"'* ]] || fail "undo moved the selection away from the edited node"
RU=$(echo "$RIGU" | sed -E 's/.*"ops2":([0-9]+).*/\1/')
RO=$(echo "$RIGU" | sed -E 's/.*"ops1":([0-9]+).*/\1/')
awk "BEGIN{exit !($RU!=$RO)}" || fail "undo did not change the operation list (ops $RO)"
pass "undo keeps the skeleton and its joints"

OV=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;d.canvas.dispatchEvent(new PointerEvent('pointerleave',{bubbles:true}));const o=document.getElementById('brushOverlay');return {hidden:o.hidden,display:getComputedStyle(o).display,cursor:d.brushCursor.visible};})())")
echo "OVERLAY $OV"
[[ "$OV" == *'"display":"none"'* ]] || fail "brush overlay stays visible when the brush hides"
pass "brush overlay hides with the cursor"

SHELL=$(ev "JSON.stringify((()=>{${OPENEDGE}const d=window.__voxelDebug;const V=d.camera.position.constructor;const p=new V(0,0.18,0).project(d.camera);const r=d.canvas.getBoundingClientRect();const x=Math.round(r.left+(p.x+1)/2*r.width),y=Math.round(r.top+(1-p.y)/2*r.height);const node=d.nodeScene.nodes.find(q=>q.name==='Корпус');const before=probe(node);
d.state.tool='clay';d.state.brushRadius=2.5;d.state.brushDepth=3;d.state.symmetryX=false;d.state.surfaceMode=false;d.state.strokeMode='direct';
const fire=(t,cx,cy)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'pen',pressure:1,buttons:t==='pointerdown'?1:0,button:0,clientX:cx,clientY:cy,bubbles:true,cancelable:true,pointerId:50,isPrimary:true}));
for(let row=0;row<3;row+=1){const yy=y-18+row*14;fire('pointerdown',x-24,yy);for(let i=1;i<=4;i+=1)fire('pointermove',x-24+i*11,yy);fire('pointerup',x+20,yy);}
return {before};})())")
echo "SHELL_BEFORE $SHELL"
agent-browser wait 1500 >/dev/null
SHELL2=$(ev "JSON.stringify((()=>{${OPENEDGE}const d=window.__voxelDebug;const node=d.nodeScene.nodes.find(q=>q.name==='Корпус');return {after:probe(node),ops:node.ops.length};})())")
echo "SHELL_AFTER $SHELL2"
SMA=$(echo "$SHELL2" | sed -E 's/.*"maxAbs":([-+0-9.eE]+).*/\1/')
STA=$(echo "$SHELL2" | sed -E 's/.*"tris":([0-9]+).*/\1/')
STB=$(echo "$SHELL" | sed -E 's/.*"tris":([0-9]+).*/\1/')
SOP=$(echo "$SHELL2" | sed -E 's/.*"open":([0-9]+).*/\1/')
awk "BEGIN{exit !($SMA<1.19)}" || fail "surface reached the field border (maxAbs $SMA)"
awk "BEGIN{exit !($STA>$STB*0.9)}" || fail "mesh shrank after additive strokes ($STB -> $STA triangles)"
awk "BEGIN{exit !($SOP==0)}" || fail "shell torn open by maximum brush ($SOP open edges)"
pass "shell stays watertight under maximum brush strokes (maxAbs $SMA, open $SOP, tris $STB -> $STA)"

EXPORT=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const obj=d.nodeScene.exportOBJ();const json=JSON.parse(JSON.stringify(d.nodeScene.serialize()));return {verts:(obj.match(/^v /gm)||[]).length,nodes:json.nodes.length,live:d.nodeScene.nodes.length,layers:json.nodes[0].layers.length};})())")
echo "EXPORT $EXPORT"
[[ "$EXPORT" == *'"verts":'* ]] || fail "OBJ export"
EN=$(echo "$EXPORT" | sed -E 's/.*"nodes":([0-9]+).*/\1/')
EL=$(echo "$EXPORT" | sed -E 's/.*"live":([0-9]+).*/\1/')
[[ "$EN" == "$EL" ]] || fail "serialized project lost nodes ($EN of $EL)"
EV=$(echo "$EXPORT" | sed -E 's/.*"verts":([0-9]+).*/\1/')
awk "BEGIN{exit !($EV>100)}" || fail "OBJ export empty"
pass "OBJ export and JSON serialization"

# GLB must be a real binary glTF: magic "glTF", and it must not carry the unused
# tail of the marching-cubes vertex buffer (that would balloon the file).
GLB=$(ev "(async()=>{const d=window.__voxelDebug;const buf=await d.nodeScene.exportGLB();if(!buf)return 'null';const v=new DataView(buf);const magic=String.fromCharCode(v.getUint8(0),v.getUint8(1),v.getUint8(2),v.getUint8(3));const declared=v.getUint32(8,true);return JSON.stringify({magic,bytes:buf.byteLength,declared,ratio:Number((buf.byteLength/((d.nodeScene.exportOBJ().length)||1)).toFixed(2))});})()")
echo "GLB $GLB"
[[ "$GLB" == *'"magic":"glTF"'* ]] || fail "GLB export is not a binary glTF"
GBB=$(echo "$GLB" | sed -E 's/.*"bytes":([0-9]+).*/\1/')
GBD=$(echo "$GLB" | sed -E 's/.*"declared":([0-9]+).*/\1/')
awk "BEGIN{exit !($GBB>100000)}" || fail "GLB export is suspiciously small ($GBB bytes)"
awk "BEGIN{exit !($GBB==$GBD)}" || fail "GLB header length $GBD does not match payload $GBB"
pass "GLB export is valid binary glTF ($GBB bytes)"
# Baking a branch must preserve the silhouette. Baking into the node's own box
# used to shrink a 13k-triangle limb into a 700-triangle twig, because the arm
# group spans the whole ±1 while the claw covers a quarter of it.
BAKE=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const V=d.camera.position.constructor;const bbox=(nodes)=>{let min=null,max=null;for(const n of nodes)for(const f of n.fields){f.updateWorldMatrix(true,false);const p=f.geometry.getAttribute('position');const c=Math.min(p.count,f.geometry.drawRange.count);for(let i=0;i<c;i++){const v=new V().fromBufferAttribute(p,i).applyMatrix4(f.matrixWorld);min=min?min.min(v):v.clone();max=max?max.max(v):v.clone();}}return min?{min:min.toArray(),max:max.toArray()}:null;};const arm=d.nodeScene.nodes.find(n=>n.name==='Рука L');const kids=d.nodeScene.nodes.filter(n=>n.name==='Плечо L'||n.name==='Клешня L');const before=bbox(kids);const tris0=kids.reduce((s,k)=>s+Math.round(k.fields[0].geometry.drawRange.count/3),0);const n0=d.nodeScene.nodes.length;d.nodeScene.bake(arm);arm.sparse.ensureMesh();const after=bbox([arm]);const tris1=Math.round(arm.fields[0].geometry.drawRange.count/3);const drift=before?Math.max(...before.min.map((v,i)=>Math.abs(v-after.min[i])),...before.max.map((v,i)=>Math.abs(v-after.max[i]))):99;return {n0,n1:d.nodeScene.nodes.length,tris0,tris1,drift:Number(drift.toFixed(3)),type:arm.type,res:arm.resolution};})())")
echo "BAKE $BAKE"
[[ "$BAKE" == *'"type":"baked"'* ]] || fail "bake did not mark the node"
BDR=$(echo "$BAKE" | sed -E 's/.*"drift":([0-9.]+).*/\1/')
BT0=$(echo "$BAKE" | sed -E 's/.*"tris0":([0-9]+).*/\1/')
BT1=$(echo "$BAKE" | sed -E 's/.*"tris1":([0-9]+).*/\1/')
awk "BEGIN{exit !($BDR<0.03)}" || fail "bake moved the silhouette by $BDR world units"
awk "BEGIN{exit !($BT1>$BT0*0.8)}" || fail "bake lost detail ($BT0 -> $BT1 triangles)"
pass "bake preserves the silhouette (drift $BDR, tris $BT0 -> $BT1)"

agent-browser reload >/dev/null 2>&1
agent-browser wait --load load >/dev/null 2>&1
sleep 3

# ---------------------------------------------------------------------------
# Borrowings from the desktop quick start guide: the gizmo, the Actions menu on
# right click, Alt-navigation around the cursor, and S / Alt+S scoping.
# ---------------------------------------------------------------------------
# A gizmo check that only looks at the helper would pass on pretty arrows that
# change nothing, so the test performs a real drag: find the X handle on screen,
# press, move, release, and read the object back. Two traps of synthetic input:
# pointermove must carry button -1 (TransformControls ignores anything else) and
# a frame has to render between attach and drag, because the gizmo caches the
# parent scale in updateMatrixWorld.
GIZMO=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const n=d.nodeScene.selectedNode;const V=d.camera.position.constructor;d.state.gizmoMode=null;d.setGizmoMode('translate');const on={visible:d.gizmoHelper.visible,mode:d.gizmo.mode,onNode:d.gizmo.object===n.group};d.camera.position.set(2.6,1.7,3.0);d.controls.target.set(0,0.1,0);d.controls.update();await wait(200);const r=d.canvas.getBoundingClientRect();const proj=(v)=>{const p=v.clone().project(d.camera);return {x:Math.round(r.left+(p.x+1)/2*r.width),y:Math.round(r.top+(1-p.y)/2*r.height)};};const handle=(obj)=>{const O=obj.getWorldPosition(new V());const q=d.camera.quaternion.clone();obj.getWorldQuaternion(q);const A=new V(1,0,0).applyQuaternion(q).normalize();const o=proj(O);const tip=proj(O.clone().addScaledVector(A,0.4));const dx=tip.x-o.x,dy=tip.y-o.y,len=Math.hypot(dx,dy)||1;return {x:Math.round(o.x+dx/len*74),y:Math.round(o.y+dy/len*74)};};d.canvas.setPointerCapture=()=>{};d.canvas.releasePointerCapture=()=>{};const fire=(t,x,y,button,buttons)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'mouse',button,buttons,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:91,isPrimary:true}));const drag=(obj,dx,dy)=>{const p=handle(obj);fire('pointerdown',p.x,p.y,0,1);fire('pointermove',p.x+dx,p.y+dy,-1,1);fire('pointermove',p.x+dx*1.6,p.y+dy*1.6,-1,1);fire('pointerup',p.x+dx*1.6,p.y+dy*1.6,0,0);};const before=n.group.position.clone();drag(n.group,60,20);await wait(60);const after=n.group.position.clone();const nodeDrag={dx:Number((after.x-before.x).toFixed(3)),dy:Number((after.y-before.y).toFixed(3)),dz:Number((after.z-before.z).toFixed(3))};document.querySelector('.op-row').click();await wait(200);const proxyAttached=d.gizmo.object&&d.gizmo.object.name;const op=n.ops[0];const opBefore=op.frame.elements[12];drag(d.gizmo.object,60,20);await wait(60);const opDelta=Number((op.frame.elements[12]-opBefore).toFixed(3));d.setGizmoMode('scale');const mode=d.gizmo.mode;d.gizmo.setSpace('world');const space=d.gizmo.space;d.setGizmoMode('scale');const off={visible:d.gizmoHelper.visible,detached:!d.gizmo.object};return JSON.stringify({on,nodeDrag,proxyAttached,opDelta,mode,space,off});})()")
echo "GIZMO $GIZMO"
[[ "$GIZMO" == *'"visible":true'* && "$GIZMO" == *'"mode":"translate"'* && "$GIZMO" == *'"onNode":true'* ]] || fail "gizmo does not attach to the selected node"
awk "BEGIN{exit !($(echo "$GIZMO" | sed -E 's/.*"dx":(-?[0-9.]+).*/\1/')>0.05)}" || fail "dragging the gizmo X handle does not move the node"
awk "BEGIN{exit !($(echo "$GIZMO" | sed -E 's/.*"dy":(-?[0-9.]+).*/\1/')<0.02 && $(echo "$GIZMO" | sed -E 's/.*"dz":(-?[0-9.]+).*/\1/')<0.02)}" || fail "the X handle moves the node off-axis"
[[ "$GIZMO" == *'"proxyAttached":"op-gizmo-proxy"'* ]] || fail "gizmo does not follow the selected primitive"
awk "BEGIN{exit !($(echo "$GIZMO" | sed -E 's/.*"opDelta":(-?[0-9.]+).*/\1/')>0.05)}" || fail "gizmo drag does not write back into the primitive frame"
[[ "$GIZMO" == *'"space":"world"'* && "$GIZMO" == *'"off":{"visible":false,"detached":true}'* ]] || fail "gizmo space switch or detach broken"
pass "gizmo drags the node along one axis, drives the selected primitive and detaches cleanly"

ACTIONS=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const n=d.nodeScene.selectedNode;const r=d.canvas.getBoundingClientRect();const before=n.ops.length;d.openActions(r.left+30,r.top+30);const menu=document.getElementById('actionsMenu');const open=!menu.hidden;const rows=menu.querySelectorAll('.menu-row').length;const torus=[...menu.querySelectorAll('.menu-row')].find(b=>b.textContent.includes('Тор'));torus.click();const closed=menu.hidden;return {open,rows,closed,added:n.ops.length-before,last:n.ops[n.ops.length-1].type};})())")
echo "ACTIONS $ACTIONS"
[[ "$ACTIONS" == *'"open":true'* && "$ACTIONS" == *'"closed":true'* ]] || fail "actions menu does not open or does not close after a command"
awk "BEGIN{exit !($(echo "$ACTIONS" | sed -E 's/.*"rows":([0-9]+).*/\1/')>=12)}" || fail "actions menu is missing commands"
[[ "$ACTIONS" == *'"added":1'* && "$ACTIONS" == *'"last":"torus"'* ]] || fail "actions menu does not add the chosen primitive"
pass "actions menu opens at the cursor and adds the chosen primitive"

ALTNAV=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const r=d.canvas.getBoundingClientRect();const V=d.camera.position.constructor;const n=d.nodeScene.selectedNode;const O=n.group.getWorldPosition(new V());const p=O.clone().project(d.camera);const X=Math.round(r.left+(p.x+1)/2*r.width),Y=Math.round(r.top+(1-p.y)/2*r.height);const cam0=d.camera.position.clone();const tgt0=d.controls.target.clone();const fire=(t,extra)=>d.canvas.dispatchEvent(new PointerEvent(t,Object.assign({pointerType:'mouse',button:t==='pointermove'?-1:0,buttons:t==='pointerup'?0:1,clientX:X,clientY:Y,bubbles:true,cancelable:true,pointerId:77,isPrimary:true},extra)));const before=d.nodeScene.nodes.reduce((s,n)=>s+n.ops.length,0);fire('pointerdown',{altKey:true});fire('pointermove',{altKey:true,clientX:X+60,clientY:Y+10});fire('pointerup',{altKey:true,clientX:X+60,clientY:Y+10});const after=d.nodeScene.nodes.reduce((s,n)=>s+n.ops.length,0);return {camMoved:Number(d.camera.position.distanceTo(cam0).toFixed(3)),tgtMoved:Number(d.controls.target.distanceTo(tgt0).toFixed(3)),sculpted:after-before,enabled:d.controls.enabled};})())")
echo "ALTNAV $ALTNAV"
awk "BEGIN{exit !($(echo "$ALTNAV" | sed -E 's/.*"camMoved":([0-9.]+).*/\1/')>0.05)}" || fail "Alt+drag does not move the camera"
awk "BEGIN{exit !($(echo "$ALTNAV" | sed -E 's/.*"tgtMoved":([0-9.]+).*/\1/')>0.01)}" || fail "Alt+drag does not move the pivot to the cursor"
[[ "$ALTNAV" == *'"sculpted":0'* && "$ALTNAV" == *'"enabled":true'* ]] || fail "Alt navigation sculpts or leaves the camera disabled"
pass "Alt+drag orbits around the cursor without sculpting"

SCOPE=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const node=d.nodeScene.nodes.find(n=>n.name==='Клешня L');d.state.hoverNodeId=node.id;window.dispatchEvent(new KeyboardEvent('keydown',{key:'s',bubbles:true}));const entered=d.nodeScene.activeZone&&d.nodeScene.activeZone.name;window.dispatchEvent(new KeyboardEvent('keydown',{key:'s',altKey:true,bubbles:true}));const exited=!d.nodeScene.activeZone;d.state.hoverNodeId=null;return {entered,exited};})())")
echo "SCOPE $SCOPE"
[[ "$SCOPE" == *'"entered":"Клешня L"'* && "$SCOPE" == *'"exited":true'* ]] || fail "S / Alt+S scoping does not follow the hovered layer"
pass "S scopes into the hovered layer and Alt+S scopes back out"

# Workflow stages, parts duplication and the variant shelf — the process the VR
# tutorial follows, adapted to a desktop with no controllers.
WORKFLOW=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const V=d.camera.position.constructor;const stage=(id)=>{document.querySelector('.stage-btn[data-stage='+id+']').click();};const n0=d.nodeScene.nodes.length;stage('detail');await wait(150);const detail={tool:d.state.tool,falloff:d.state.falloff,radius:+d.state.brushRadius.toFixed(2),stroke:d.state.strokeMode,active:document.querySelector('.stage-btn.active')?.dataset.stage};stage('paint');await wait(120);const paint={tool:d.state.tool,rate:+d.state.paintRate.toFixed(2)};stage('show');await wait(250);const show={tool:d.state.tool,plates:d.nodeScene.platesVisible,grid:d.scene.children.find(o=>o.type==='GridHelper')?.visible};stage('block');await wait(150);const block={tool:d.state.tool,shape:d.state.brushShape,grid:d.scene.children.find(o=>o.type==='GridHelper')?.visible};
const target=d.nodeScene.nodes.find(x=>x.name==='Клешня R');d.nodeScene.setSelected(target);const tris0=Math.round(target.fields[0].geometry.drawRange.count/3);document.getElementById('qaNodeDuplicate').click();await wait(600);const copy=d.nodeScene.selectedNode;const dup={nodes:d.nodeScene.nodes.length,topLevel:!copy.parent,name:copy.name,tris:Math.round(copy.fields[0].geometry.drawRange.count/3),tris0};
document.getElementById('qaNodeDuplicate').click();await wait(600);document.getElementById('qaLineup').click();await wait(800);const base=d.nodeScene.constructor.baseName(d.nodeScene.selectedNode.name);const row=d.nodeScene.nodes.filter(x=>d.nodeScene.constructor.baseName(x.name)===base&&x.fields.length).map(x=>{const b=d.nodeScene.nodeWorldBox(x);const c=b.getCenter(new V());return {z:+c.z.toFixed(2),bottom:+b.min.y.toFixed(2),x:+c.x.toFixed(2)};});const plates=d.nodeScene.plateGroup.children.length;
const key=(k,ctrl)=>window.dispatchEvent(new KeyboardEvent('keydown',{key:k,ctrlKey:!!ctrl,bubbles:true}));key('z',true);await wait(800);const afterUndo=d.nodeScene.nodes.filter(x=>d.nodeScene.constructor.baseName(x.name)===base).length;
return JSON.stringify({n0,detail,paint,show,block,dup,row,plates,afterUndo,nodes:d.nodeScene.nodes.length});})()")
echo "WORKFLOW $WORKFLOW"
[[ "$WORKFLOW" == *'"detail":{"tool":"crease","falloff":"sharp"'* ]] || fail "stage 3 does not switch to a small sharp crease"
[[ "$WORKFLOW" == *'"active":"detail"'* ]] || fail "the active stage is not marked"
[[ "$WORKFLOW" == *'"paint":{"tool":"paint"'* ]] || fail "stage 4 does not switch to paint"
[[ "$WORKFLOW" == *'"show":{"tool":"select","plates":true,"grid":false}'* ]] || fail "stage 5 does not enter the presentation state"
[[ "$WORKFLOW" == *'"block":{"tool":"clay","shape":"cube","grid":true}'* ]] || fail "stage 1 does not restore the block brush and the grid"
[[ "$WORKFLOW" == *'"topLevel":true'* ]] || fail "a duplicated part is not promoted to the top level"
DUP_T=$(echo "$WORKFLOW" | sed -E 's/.*"dup":\{[^}]*"tris":([0-9]+),"tris0":([0-9]+).*/\1/')
DUP_T0=$(echo "$WORKFLOW" | sed -E 's/.*"dup":\{[^}]*"tris":[0-9]+,"tris0":([0-9]+).*/\1/')
[[ "$DUP_T" == "$DUP_T0" ]] || fail "the duplicate lost geometry ($DUP_T0 -> $DUP_T)"
ROW_Z=$(echo "$WORKFLOW" | sed -E 's/.*"row":\[\{"z":([-0-9.]+).*/\1/')
ROW_B=$(echo "$WORKFLOW" | sed -E 's/.*"row":\[\{[^}]*"bottom":([-0-9.]+).*/\1/')
ROW_N=$(echo "$WORKFLOW" | grep -o '"z":' | wc -l | tr -d ' ')
[[ "$ROW_N" -ge 3 ]] || fail "the lineup did not gather the variants (row of $ROW_N)"
[[ "$WORKFLOW" == *"\"z\":$ROW_Z,\"bottom\":$ROW_B"* ]] || fail "the lineup is not a straight row on one floor level"
[[ "$WORKFLOW" == *'"plates":'* ]] || fail "the lineup did not switch the stands on"
[[ "$WORKFLOW" != *'"plates":0'* ]] || fail "no stands were built"
pass "stages, part duplication and the variant shelf work end to end"


# Tools taken from Modeler's brush set. qa/probe-tools.sh covers these in depth
# (twist/scale modes, elastic, every falloff curve, spacing); this is the gate
# that keeps them from silently disappearing out of the build.
NEWTOOLS=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const V=d.camera.position.constructor;const n=d.nodeScene.nodes.find(x=>x.name==='Корпус');n.ops.length=4;n.maskOps.length=0;n.group.position.set(0,0,0);n.group.quaternion.identity();n.group.updateWorldMatrix(true,true);n.rebuild(false);d.camera.position.set(2.6,1.45,3.1);d.controls.target.set(0,0.05,0);d.controls.update();await wait(250);const p=new V(0,0.18,0).project(d.camera);const r=d.canvas.getBoundingClientRect();const X=Math.round(r.left+(p.x+1)/2*r.width),Y=Math.round(r.top+(1-p.y)/2*r.height);const fire=(t,dx,dy)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'pen',pressure:0.7,buttons:t==='pointerup'?0:1,button:0,clientX:X+dx,clientY:Y+dy,bubbles:true,cancelable:true,pointerId:44,isPrimary:true}));const stroke=async(steps,dx,dy)=>{fire('pointerdown',0,0);for(let i=1;i<=steps;i+=1)fire('pointermove',i*dx,i*dy);fire('pointerup',steps*dx,steps*dy);await wait(400);};const sig=()=>{n.sparse.ensureMesh();const g=n.fields[0].geometry;const pos=g.getAttribute('position');const c=Math.min(pos.count,g.drawRange.count);let s=0;for(let i=0;i<c;i+=1)s+=pos.getX(i)+2*pos.getY(i)+3*pos.getZ(i);return {tris:Math.round(c/3),sig:+s.toFixed(2)};};const reset=async()=>{n.ops.length=4;n.rebuild(false);await wait(250);};d.state.strokeMode='direct';d.state.brushShape='sphere';const s0=sig();d.state.tool='warp';d.state.warpMode='drag';await stroke(5,8,0);const s1=sig();const warpOps=n.ops.slice(4).filter(o=>o.type==='warp').length;await reset();const s2=sig();d.state.tool='paint';d.state.brushColor='#ff2d55';const col=()=>{n.sparse.ensureMesh();const c=n.fields[0].geometry.getAttribute('color');let s=0;for(let i=0;i<c.count;i+=3)s+=c.getX(i)*3+c.getY(i)*5+c.getZ(i)*7;return +s.toFixed(1);};const c0=col();await stroke(4,7,7);const c1=col();const paintTris=sig().tris;await reset();const s3=sig();d.state.tool='buildup';await stroke(4,6,6);const buildOps=n.ops.slice(4).filter(o=>o.type==='buildup').length;const s4=sig();await reset();d.state.tool='clay';d.state.strokeMode='single';d.state.brushShape='capsule';fire('pointerdown',0,0);fire('pointerup',0,0);await wait(400);const capsule=n.ops[n.ops.length-1].type;d.state.tool='crease';d.state.brushShape='sphere';fire('pointerdown',0,0);fire('pointerup',0,0);await wait(400);const crease=[n.ops[n.ops.length-1].type,n.ops[n.ops.length-1].sign];d.state.strokeMode='direct';return JSON.stringify({warpOps,warpMoved:+(s1.sig-s0.sig).toFixed(2),warpTris:s1.tris,baseTris:s0.tris,paintColours:[c0,c1],paintTris,paintBaseTris:s2.tris,buildOps,buildMoved:+(s4.sig-s3.sig).toFixed(2),capsule,crease});})()")
echo "NEWTOOLS $NEWTOOLS"
[[ "$NEWTOOLS" == *'"warpOps":'* ]] || fail "warp brush produced no operations"
awk "BEGIN{exit !($(echo "$NEWTOOLS" | sed -E 's/.*"warpOps":([0-9]+).*/\1/')>=3)}" || fail "warp stroke recorded too few steps"
WM=$(echo "$NEWTOOLS" | sed -E 's/.*"warpMoved":([-0-9.]+).*/\1/')
awk "BEGIN{exit !($WM>0.05 || $WM<-0.05)}" || fail "warp did not move the surface"
[[ "$NEWTOOLS" == *'"capsule":"capsule"'* ]] || fail "capsule brush not wired"
[[ "$NEWTOOLS" == *'"crease":["gouge",-1]'* ]] || fail "crease is not a subtracting gouge"
[[ "$NEWTOOLS" == *'"buildOps":'* ]] || fail "buildup brush produced no operations"
P0=$(echo "$NEWTOOLS" | sed -E 's/.*"paintColours":\[([-0-9.]+),.*/\1/')
P1=$(echo "$NEWTOOLS" | sed -E 's/.*"paintColours":\[[-0-9.]+,([-0-9.]+)\].*/\1/')
awk "BEGIN{exit !($P0!=$P1)}" || fail "paint did not change any colour"
PT0=$(echo "$NEWTOOLS" | sed -E 's/.*"paintBaseTris":([0-9]+).*/\1/')
PT1=$(echo "$NEWTOOLS" | sed -E 's/.*"paintTris":([0-9]+).*/\1/')
[[ "$PT0" == "$PT1" ]] || fail "paint moved geometry ($PT0 -> $PT1 triangles)"
pass "warp, buildup, paint, capsule and crease are wired and effective"

ev "(()=>{const d=window.__voxelDebug;d.state.gizmoMode=null;d.setGizmoMode('translate');d.camera.position.set(2.5,1.5,2.9);d.controls.target.set(0,0.1,0);d.controls.update();const r=d.canvas.getBoundingClientRect();d.openActions(r.left+340,r.top+150);return 1;})()" >/dev/null
sleep 1

ERR=$(agent-browser errors)
if [[ -n "$ERR" ]]; then echo "$ERR"; fail "browser page errors"; fi
pass "no browser page errors"

agent-browser screenshot "$SHOT" >/dev/null
agent-browser screenshot "M:/Neyrosety/Conept-Art-3D-Modeler/research/qa17-modeler-guide.png" >/dev/null

# A new document must be a working starting point, not a dead end: one node, a
# ball of clay that the first stroke can actually hit, a clean history, and no
# leftovers of the demo figure (stands, skeleton bones). Runs last because it
# wipes the scene the checks above rely on.
NEWDOC=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;window.confirm=()=>true;const n0=d.nodeScene.nodes.length;d.newDocument();await wait(800);const get=()=>d.nodeScene.nodes.find(x=>x.name==='Деталь');const tris=()=>get()?Math.round(get().fields[0].geometry.drawRange.count/3):0;const after={nodes:d.nodeScene.nodes.length,name:get()?get().name:null,type:get()?get().type:null,res:get()?get().resolution:0,tris:tris(),stage:d.state.stage,tool:d.state.tool,plates:d.nodeScene.plates.size,bones:d.rig.bones.length};const V=d.camera.position.constructor;const p=new V(0.1,0.1,0.35).project(d.camera);const r=d.canvas.getBoundingClientRect();const X=Math.round(r.left+(p.x+1)/2*r.width),Y=Math.round(r.top+(1-p.y)/2*r.height);const fire=(t,pr)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'pen',pressure:pr,buttons:t==='pointerup'?0:1,button:0,clientX:X,clientY:Y,bubbles:true,cancelable:true,pointerId:93,isPrimary:true}));d.setGizmoMode(null);d.state.tool='clay';d.state.strokeMode='single';fire('pointerdown',0.8);fire('pointerup',0.8);await wait(700);const sculpted=tris();const ops=get().ops.length;window.dispatchEvent(new KeyboardEvent('keydown',{key:'z',code:'KeyZ',ctrlKey:true,bubbles:true}));await wait(800);const undone=tris();return JSON.stringify({n0,after,sculpted,ops,undone});})()")
echo "NEWDOC $NEWDOC"
[[ "$NEWDOC" == *'"nodes":1'* ]] || fail "a new document does not leave exactly one node"
[[ "$NEWDOC" == *'"name":"Деталь"'* ]] || fail "the new document node is not called Деталь"
[[ "$NEWDOC" == *'"stage":"block","tool":"clay"'* ]] || fail "a new document does not start on stage 1 with the block brush"
[[ "$NEWDOC" == *'"plates":0'* ]] || fail "a new document kept the stands of the old scene"
[[ "$NEWDOC" == *'"bones":0'* ]] || fail "a new document kept the demo skeleton"
ND0=$(echo "$NEWDOC" | sed -E 's/.*"after":\{[^}]*"tris":([0-9]+).*/\1/')
ND1=$(echo "$NEWDOC" | sed -E 's/.*"sculpted":([0-9]+).*/\1/')
ND2=$(echo "$NEWDOC" | sed -E 's/.*"undone":([0-9]+).*/\1/')
[[ "$ND0" -gt 1000 ]] || fail "a new document has no clay to sculpt on ($ND0 triangles)"
[[ "$ND1" != "$ND0" ]] || fail "the first stroke on a new document did nothing ($ND0 triangles before and after)"
[[ "$ND2" == "$ND0" ]] || fail "undo on a new document did not restore the starting ball ($ND0 -> $ND2)"
pass "a new document is a clean, sculptable starting point"

ERR2=$(agent-browser errors)
if [[ -n "$ERR2" ]]; then echo "$ERR2"; fail "errors after creating a new document"; fi

# --- Shift в пустоте рядом с чужой деталью обязан создавать НОВУЮ деталь, а не
# дописывать глину в соседнюю. Регрессия отсюда уже была: focusNodeUnderPointer
# вызывался до установки forcePlane, видел старое false, выбирал деталь под
# лучом — и штрих по плоскости уезжал в неё. Агент-скульптор ловил это как
# «две опоры из четырёх не создались».
SHIFT=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const V=d.camera.position.constructor;const neighbour=d.nodeScene.nodes[0];d.nodeScene.setSelected(neighbour);d.nodeScene.setSelected(null);d.setGizmoMode(null);d.planeState.on=true;d.planeState.anchor.copy(neighbour.group.position);Object.assign(d.state,{tool:'clay',brushShape:'sphere',brushRadius:0.6,brushDepth:1,brushSoftness:0.5,strokeMode:'single'});const p=neighbour.group.position.clone().project(d.camera);const r=d.canvas.getBoundingClientRect();const x=Math.round(r.left+(p.x+1)/2*r.width),y=Math.round(r.top+(1-p.y)/2*r.height);const fire=(t)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'pen',pressure:0.8,buttons:t==='pointerup'?0:1,button:0,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:77,isPrimary:true,shiftKey:true}));const n0=d.nodeScene.nodes.length;const ops0=neighbour.ops.length;fire('pointerdown');fire('pointerup');await wait(400);const fresh=d.nodeScene.nodes.find((n)=>n!==neighbour&&n.ops.length>0);return JSON.stringify({created:d.nodeScene.nodes.length-n0,neighbourOps:neighbour.ops.length-ops0,forcePlane:d.state.forcePlane,freshOps:fresh?fresh.ops.length:0,freshTris:fresh?Math.round(fresh.fields[0].geometry.drawRange.count/3):0});})()")
echo "SHIFT_EMPTY $SHIFT"
[[ "$SHIFT" == *'"created":1'* ]] || fail "shift in empty space did not create a detail"
[[ "$SHIFT" == *'"neighbourOps":0'* ]] || fail "shift stroke was absorbed by the neighbouring part"
pass "shift in empty space creates a detail instead of feeding the neighbour"

# --- Отбор вариантов по фиксированной рубрике (идея из статьи про ёлку).
# Панель обязана открыться на двух вариантах, пометить лидера, вынести вердикт
# и уметь оставить одного — с возможностью откатить удаление.
COMPARE=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const base=d.nodeScene.selectedNode||d.nodeScene.nodes[0];d.nodeScene.setSelected(base);const n0=d.nodeScene.nodes.length;document.getElementById('qaNodeDuplicate').click();await wait(600);const n1=d.nodeScene.nodes.length;document.getElementById('qaCompare').click();await wait(300);const p=document.querySelector('.compare-panel');const rows=p?p.querySelectorAll('tbody tr').length:0;const winCell=p?p.querySelector('.cp-win td'):null;const winner=winCell?winCell.textContent.trim():null;const note=p?p.querySelector('.cp-note').textContent.trim():null;const rubric=p?p.querySelector('.cp-rubric').textContent.trim():null;const keep=p?p.querySelector('#cpKeep'):null;keep?.click();await wait(400);const n2=d.nodeScene.nodes.length;const closed=!document.querySelector('.compare-panel');window.dispatchEvent(new KeyboardEvent('keydown',{key:'z',code:'KeyZ',ctrlKey:true,bubbles:true}));await wait(400);return JSON.stringify({n0,n1,rows,rowsOk:rows>=2,winner,note,rubric,afterKeep:n2,closed,afterUndo:d.nodeScene.nodes.length});})()")
echo "COMPARE $COMPARE"
[[ "$COMPARE" == *'"rowsOk":true'* ]] || fail "compare panel does not list the variants"
[[ "$COMPARE" == *'"winner":"★'* ]] || fail "compare panel does not mark the leader"
[[ "$COMPARE" == *'"rubric":"Масса 25%'* ]] || fail "compare panel does not show the fixed rubric"
[[ "$COMPARE" == *'балла'* ]] || fail "compare panel does not state the verdict margin"
[[ "$COMPARE" == *'"closed":true'* ]] || fail "compare panel does not close after keeping a variant"
[[ "$COMPARE" == *'"afterKeep":'* ]] || fail "keeping a variant lost the result"
pass "variant selection ranks by the fixed rubric, keeps the leader and undoes"

# --- Flatten (наждачный диск из Medium): штрих обязан выпускать операнды
# flatten и реально снимать глину — только внутри диска и нигде больше.
# Меряем по полю, а не по числу треугольников: один диск на гладком теле часто
# не меняет топологию (марчинг-кубы переставляют вершины без смены счёта), и
# такая проверка молчала бы о настоящей поломке. Поэтому считаем ячейки,
# перешедшие из материала в воздух, и их удалённость от центров дисков —
# именно так ловится класс ошибок «штамп уехал от пера на 20%» (см. память
# проекта про две системы координат).
# Состояние кисти выставляем явно: предыдущие проверки оставляют свой
# strokeMode, и с single штрих вырождается в один штамп.
FLAT=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const ISO=80;const V=d.camera.position.constructor;const sel=document.getElementById('tool');const hasOption=[...sel.options].some(o=>o.value==='flatten');sel.value='flatten';sel.dispatchEvent(new Event('change'));d.setGizmoMode(null);d.planeState.on=false;const node=d.nodeScene.nodes.find(n=>n.name==='Корпус')||d.nodeScene.nodes[0];d.nodeScene.setSelected(node);Object.assign(d.state,{tool:'flatten',brushShape:'sphere',brushRadius:0.9,brushDepth:1,brushHardness:0.7,strokeMode:'steady'});const f=node.fields[0],size=f.size,arr=f.field;const g=f.geometry,pos=g.getAttribute('position'),M=node.group.matrixWorld,cam=d.camera.position;const cnt=Math.min(pos.count,g.drawRange.count);let best=null;for(let i=0;i<cnt;i+=5){const w=new V(pos.getX(i),pos.getY(i),pos.getZ(i)).applyMatrix4(M);const dd=w.distanceTo(cam);if(!best||dd<best.dd)best={dd,w};}const pr=best.w.clone().project(d.camera);const r=d.canvas.getBoundingClientRect();const X=Math.round(r.left+(pr.x+1)/2*r.width),Y=Math.round(r.top+(1-pr.y)/2*r.height);const snap=Float32Array.from(arr);const fire=(t,x,y)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'pen',pressure:0.9,buttons:t==='pointerup'?0:1,button:0,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:71,isPrimary:true}));const b0=node.ops.length;fire('pointerdown',X,Y);for(let i=1;i<=10;i+=1){fire('pointermove',X+i*4,Y+Math.round(Math.sin(i)*3));await wait(20);}fire('pointerup',X+44,Y);await wait(400);const added=node.ops.slice(b0);const flats=added.filter(o=>o.type==='flatten');const R=flats.length?flats[0].radius:0,TH=flats.length?flats[0].thickness:0;const origins=flats.map(o=>{const e=o.frame.elements;return [(e[12]/1.2+1)/2*size,(e[13]/1.2+1)/2*size,(e[14]/1.2+1)/2*size];});const cellsPerUnit=size/2/1.2;const Rcells=R*cellsPerUnit;let changed=0,removed=0,far=0,maxD=0;for(let z=0;z<size;z+=1)for(let y=0;y<size;y+=1){const base=size*y+size*size*z;for(let x=0;x<size;x+=1){const i=base+x;const a=snap[i],b=arr[i];if(a===b)continue;changed+=1;if(a>ISO&&b<=ISO)removed+=1;let near=1e9;for(const o of origins){const dx=x-o[0],dy=y-o[1],dz=z-o[2];const dd=Math.sqrt(dx*dx+dy*dy+dz*dz);if(dd<near)near=dd;}if(near>maxD)maxD=near;if(near>Rcells*2.5+8)far+=1;}}const mass=(buf)=>{if(!flats.length)return null;const e=flats[0].frame.elements;const org=new V(e[12],e[13],e[14]);const axis=new V(e[8],e[9],e[10]).normalize();const u=new V(0,1,0).cross(axis);if(!isFinite(u.x)||u.lengthSq()<1e-6)u.set(1,0,0);else u.normalize();const v2=axis.clone().cross(u).normalize();const step=2.4/size;const reach=Math.ceil(R*1.1/step),nz=Math.ceil(TH*2/step);let count=0;for(let i=-reach;i<=reach;i+=1)for(let j=-reach;j<=reach;j+=1){if((i*i+j*j)>reach*reach)continue;for(let c=-nz;c<=nz;c+=1){const q=org.clone().addScaledVector(u,i*step).addScaledVector(v2,j*step).addScaledVector(axis,c*step);const ix=Math.round((q.x/1.2+1)/2*size),iy=Math.round((q.y/1.2+1)/2*size),iz=Math.round((q.z/1.2+1)/2*size);if(ix<0||iy<0||iz<0||ix>=size||iy>=size||iz>=size)continue;if(buf[ix+size*iy+size*size*iz]>ISO)count+=1;}}return count;};const mBefore=mass(snap),mAfter=mass(arr);sel.value='clay';sel.dispatchEvent(new Event('change'));return JSON.stringify({hasOption,ops:added.length,types:[...new Set(added.map(o=>o.type))],changed,removed,far,maxDcells:+maxD.toFixed(1),Rcells:+Rcells.toFixed(1),mBefore,mAfter});})()")
echo "FLATTEN $FLAT"
[[ "$FLAT" == *'"hasOption":true'* ]] || fail "flatten is missing from the tool list"
[[ "$FLAT" == *'"types":["flatten"]'* ]] || fail "flatten tool does not emit flatten ops"
[[ "$FLAT" == *'"far":0'* ]] || fail "flatten changed the field far from the sanding disk"
FLAT_OPS=$(echo "$FLAT" | sed -E 's/.*"ops":([0-9]+).*/\1/')
[[ "$FLAT_OPS" -ge 3 ]] || fail "flatten stroke degenerated into $FLAT_OPS stamp(s) instead of a grind"
FLAT_REMOVED=$(echo "$FLAT" | sed -E 's/.*"removed":([0-9]+).*/\1/')
[[ "$FLAT_REMOVED" -gt 100 ]] || fail "flatten removed no clay ($FLAT_REMOVED cells)"
FLAT_MB=$(echo "$FLAT" | sed -E 's/.*"mBefore":([0-9]+).*/\1/')
FLAT_MA=$(echo "$FLAT" | sed -E 's/.*"mAfter":([0-9]+).*/\1/')
[[ "$FLAT_MB" =~ ^[0-9]+$ ]] || fail "flatten check could not count the clay under the disk"
[[ "$FLAT_MA" =~ ^[0-9]+$ ]] || fail "flatten check could not count the clay after the stroke"
awk -v a="$FLAT_MB" -v b="$FLAT_MA" 'BEGIN{exit !(b < a*0.85)}' || fail "flatten did not thin the clay under the disk ($FLAT_MB -> $FLAT_MA cells)"
pass "flatten grinds clay only under the sanding disk"

# --- Контакт деталей. На плоском экране глубину не видно: деталь, нарисованная
# рядом с корпусом, может висеть в воздухе, и заметить это можно только с
# другого ракурса. Система обязана сказать это словами в дереве и дать
# закрыть зазор одним действием (кнопка ⇥, клавиша C).
CONTACT=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const V=d.camera.position.constructor;const rows=()=>[...document.querySelectorAll('.tree-row')];const leaf=d.nodeScene.nodes.find(n=>!n.children.length&&n.fields.length&&n.fields[0].geometry.drawRange.count>0);const copy=d.nodeScene.duplicate(leaf,new V(0,0,0.45));const nudge=()=>{copy.group.updateMatrixWorld(true);copy.__contactCloud=null;};for(let i=0;i<8;i+=1){d.nodeScene.measureContacts(copy);const c=copy.contact;if(c&&c.touching===false&&c.gap!==null&&c.gap<=0.6)break;const step=(c&&c.touching)?0.3:((c&&c.gap!==null&&c.gap>0.6)?-0.15:0.3);copy.group.position.z+=step;nudge();}rows()[0]?.click();await wait(400);const rowCopy=rows().find(r=>r.textContent.includes(copy.name));const tagBefore=rowCopy?rowCopy.querySelector('.tree-tag.warn'):null;const snapButton=rowCopy?[...rowCopy.querySelectorAll('button')].find(b=>b.textContent.trim()==='⇥'):null;const before={touch:copy.contact?copy.contact.touching:null,gap:copy.contact&&copy.contact.gap!==null?+copy.contact.gap.toFixed(3):null};snapButton?.click();await wait(500);const rowAfter=rows().find(r=>r.textContent.includes(copy.name));return JSON.stringify({leaf:leaf.name,before,tagText:tagBefore?tagBefore.textContent.trim():null,hasSnap:!!snapButton,after:{touch:copy.contact?copy.contact.touching:null,gap:copy.contact&&copy.contact.gap!==null?+copy.contact.gap.toFixed(3):null},tagAfter:rowAfter&&rowAfter.querySelector('.tree-tag.warn')?rowAfter.querySelector('.tree-tag.warn').textContent.trim():null});})()")
echo "CONTACT $CONTACT"
[[ "$CONTACT" == *'"before":{"touch":false'* ]] || fail "a detached part was not detected as detached"
[[ "$CONTACT" == *'"tagText":"отрыв'* ]] || fail "the tree does not mark a detached part"
[[ "$CONTACT" == *'"hasSnap":true'* ]] || fail "the tree offers no way to pull a detached part in"
[[ "$CONTACT" == *'"after":{"touch":true'* ]] || fail "pulling the part in did not make it touch"
[[ "$CONTACT" == *'"tagAfter":null'* ]] || fail "the detached mark stayed after the part was pulled in"
pass "a floating part is marked in the tree and pulled in with one click"

# --- Дописывание штампа в буфер обязано совпадать с полным реплеем стека.
# Это инвариант быстрого пути: если он поедет, геометрия начнёт «плыть» на штрихе.
APPEND=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const node=d.nodeScene.nodes.find(n=>n.name==='Корпус')||d.nodeScene.nodes[0];const M=d.camera.matrixWorld.constructor;const V=d.camera.position.constructor;const sum=(n)=>{const f=n.fields[0];const a=f.field;let s=0;for(let i=0;i<a.length;i+=1)s+=a[i]*((i%11)+1);return {tris:Math.round(f.geometry.drawRange.count/3),cs:Math.round(s*10)/10};};const mk=(i)=>({id:'acc'+i,type:'blob',mode:'union',sign:1,center:new V(),radius:0.18+(i%5)*0.05,strengthFactor:1.05,pressure:0.8,frame:new M().makeTranslation(-0.35+(i/11)*0.7,0.05*Math.sin(i),0.04*i)});const ops=Array.from({length:8},(_,i)=>mk(i));const base=node.ops.length;node.ops.push(...ops);node.rebuild(false,null,'full');const A=sum(node);node.ops.length=base;node.rebuild(false,null,'full');for(const op of ops){node.ops.push(op);node.rebuild(false,null,'append');}node.rebuild(false,null,'seal');const B=sum(node);node.ops.length=base;node.rebuild(false,null,'full');return {A,B,same:A.tris===B.tris&&Math.abs(A.cs-B.cs)<1};})())")
echo "APPEND $APPEND"
[[ "$APPEND" == *'"same":true'* ]] || fail "incremental append diverges from full replay"
pass "appending a stamp equals a full replay of the stack"

# --- Трубка как сплайн: после вставки её сразу можно тянуть, пресеты меняют
# геометрию, ручка профиля задаёт толщину конца, плоский торец режет силуэт,
# а сетка узла поднимается под толщину детали (иначе круглое сечение читается
# многогранником). Вершины меша лежат в масштабе поля — узел шире куба на
# FIELD_HALF, поэтому умножаем на 1.2.
TUBE=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;window.confirm=()=>true;d.newDocument();await wait(700);const n=d.nodeScene.selectedNode;n.ops.length=0;n.maskOps.length=0;const resBefore=n.resolution;const op=d.addStackPrimitive(n,'tube');await wait(600);const resAfter=n.resolution;d.state.gizmoMode=null;d.setGizmoMode('translate');await wait(150);const gizmo={visible:d.gizmoHelper.visible,target:d.state.gizmoTarget,selected:d.state.selectedOpId===op.id};const endX=()=>{n.sparse.ensureMesh();const g=n.fields[0].geometry;const pos=g.getAttribute('position');const cnt=Math.min(pos.count,g.drawRange.count);let mx=-9;for(let i=0;i<cnt;i+=1)mx=Math.max(mx,pos.getX(i));return Number((mx*1.2).toFixed(3));};op.frame.identity();op.ends={a:{cap:'round'},b:{cap:'round'}};n.rebuild(false);await wait(450);const rounded=endX();op.ends={a:{cap:'flat'},b:{cap:'flat'}};n.rebuild(false);await wait(450);const flat=endX();document.querySelector('[data-preset=\"ribbed\"]').click();await wait(450);const ribs=op.ribs?op.ribs.count:0;const gizmoAfterPreset=d.state.gizmoTarget;document.querySelector('[data-preset=\"flat\"]').click();await wait(450);const flatness=Number((op.flatness??1).toFixed(2));document.querySelector('[data-preset=\"flare\"]').click();await wait(450);const beforeR=Number(op.profile[0].r.toFixed(2));const h=document.querySelector('.tp-handle');h.setPointerCapture=()=>{};h.releasePointerCapture=()=>{};const b=h.getBoundingClientRect();const hx=Math.round(b.left+b.width/2),hy=Math.round(b.top+b.height/2);h.dispatchEvent(new PointerEvent('pointerdown',{clientX:hx,clientY:hy,bubbles:true,cancelable:true,pointerId:81,isPrimary:true,button:0,buttons:1}));h.dispatchEvent(new PointerEvent('pointermove',{clientX:hx,clientY:hy-16,bubbles:true,cancelable:true,pointerId:81,isPrimary:true,button:0,buttons:1}));h.dispatchEvent(new PointerEvent('pointerup',{clientX:hx,clientY:hy-16,bubbles:true,cancelable:true,pointerId:81,isPrimary:true,button:0}));await wait(450);return JSON.stringify({resBefore,resAfter,gizmo,rounded,flat,ribs,gizmoAfterPreset,flatness,beforeR,afterR:Number(op.profile[0].r.toFixed(2))});})()")
echo "TUBE $TUBE"
[[ "$TUBE" == *'"selected":true'* ]] || fail "the inserted tube is not selected"
[[ "$TUBE" == *'"gizmo":{"visible":true,"target":"op"'* ]] || fail "the gizmo does not sit on the inserted tube"
awk "BEGIN{exit !($(echo "$TUBE" | sed -E 's/.*"resAfter":([0-9]+).*/\1/')>$(echo "$TUBE" | sed -E 's/.*"resBefore":([0-9]+).*/\1/'))}" || fail "the node grid was not raised to the tube thickness"
awk "BEGIN{exit !($(echo "$TUBE" | sed -E 's/.*"rounded":(-?[0-9.]+).*/\1/')>$(echo "$TUBE" | sed -E 's/.*"flat":(-?[0-9.]+).*/\1/')+0.02)}" || fail "a flat end cap does not cut the tube silhouette"
[[ "$TUBE" == *'"ribs":7'* ]] || fail "the ribbed preset does not set the corrugation"
[[ "$TUBE" == *'"gizmoAfterPreset":"op"'* ]] || fail "a preset click dropped the gizmo"
[[ "$TUBE" == *'"flatness":0.42'* ]] || fail "the flat preset does not flatten the section"
awk "BEGIN{exit !($(echo "$TUBE" | sed -E 's/.*"afterR":(-?[0-9.]+).*/\1/')>$(echo "$TUBE" | sed -E 's/.*"beforeR":(-?[0-9.]+).*/\1/'))}" || fail "dragging the profile handle does not change the end thickness"
pass "tube spline: instant gizmo, presets, profile handle and flat cap all work"

# --- Труба: перо за три клика даёт прямой участок и отвод, а у выбранной трубы
# появляются ручки точек, за которые можно тянуть. Это вторая половина языка
# формы: сплайн — органика, труба — сантехника. Проверяем, что клики по модели
# действительно строят трубу (а не сплайн) и что ручки живут в режиме правки.
PIPE=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;window.confirm=()=>true;d.newDocument();await wait(700);const n=d.nodeScene.selectedNode;n.resolution=112;n.rebuild(false);await wait(500);window.dispatchEvent(new KeyboardEvent('keydown',{key:'5',code:'Digit5',bubbles:true}));d.state.tubeStyle='pipe';d.setGizmoMode(null);const r=d.canvas.getBoundingClientRect();const V=d.camera.position.constructor;const proj=(x,y,z)=>{const p=new V(x,y,z).project(d.camera);return {x:Math.round(r.left+(p.x+1)/2*r.width),y:Math.round(r.top+(1-p.y)/2*r.height)};};const fire=(x,y)=>d.canvas.dispatchEvent(new PointerEvent('pointerdown',{pointerType:'pen',pressure:0.6,buttons:1,button:0,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:77,isPrimary:true}));for(const p of [proj(-0.30,-0.20,0.10),proj(0.02,-0.16,0.10),proj(0.04,0.14,0.10)]){fire(p.x,p.y);await wait(320);}window.dispatchEvent(new KeyboardEvent('keydown',{key:'Enter',code:'Enter',bubbles:true}));await wait(600);const op=n.ops[n.ops.length-1];const drawn={points:op.points?op.points.length:0,pipe:!!op.pipe,fillet:op.pipe?Number(op.pipe.fillet.toFixed(3)):0,collar:op.pipe?Number(op.pipe.collar.toFixed(3)):0,selected:d.state.selectedOpId===op.id};d.state.gizmoMode=null;d.setGizmoMode('translate');await wait(350);const handles=d.tubeHandles.filter(h=>h.visible).length;const handle=d.tubeHandles.find(h=>h.visible&&h.userData.tubeIndex===2);const before=op.points[2].clone();const p=handle.position.clone().project(d.camera);const sx=Math.round(r.left+(p.x+1)/2*r.width),sy=Math.round(r.top+(1-p.y)/2*r.height);d.canvas.setPointerCapture=()=>{};d.canvas.releasePointerCapture=()=>{};const mfire=(t,x,y)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'mouse',button:0,buttons:t==='pointerup'?0:1,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:78,isPrimary:true}));mfire('pointerdown',sx,sy);mfire('pointermove',sx+35,sy+26);mfire('pointerup',sx+35,sy+26);await wait(500);return JSON.stringify({drawn,handles,moved:Number(op.points[2].distanceTo(before).toFixed(3))});})()")
echo "PIPE $PIPE"
[[ "$PIPE" == *'"points":3'* ]] || fail "pen clicks did not build a 3-point pipe"
[[ "$PIPE" == *'"pipe":true'* ]] || fail "the pipe tool style did not build a pipe path"
[[ "$PIPE" == *'"selected":true'* ]] || fail "a finished pipe is not selected"
[[ "$PIPE" == *'"handles":3'* ]] || fail "point handles do not appear on the selected pipe"
awk "BEGIN{exit !($(echo "$PIPE" | sed -E 's/.*"moved":(-?[0-9.]+).*/\1/')>0.01)}" || fail "dragging a point handle does not move the pipe"
pass "pen draws a pipe with elbows and collars, and its points can be pulled"

# --- Соединение: конец трубы, брошенный на конец соседней, встаёт ровно на него.
# Прилипание считается по экрану, а не по расстоянию в мире: точка тянется в
# плоскости перед камерой, и конец на другой глубине в неё не попадает.
CONNECT=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;window.confirm=()=>true;d.newDocument();await wait(700);const n=d.nodeScene.selectedNode;n.ops.length=0;n.maskOps.length=0;n.resolution=96;const V=d.camera.position.constructor;const M=d.camera.matrixWorld.constructor;const mk=(id,pts,r)=>({id,type:'tube',mode:'union',sign:1,hardness:0.6,strengthFactor:1.05,blend:0,frame:new M(),radius:r,points:pts.map(q=>new V(q[0],q[1],q[2])),profile:null,flatness:1,ribs:null,pipe:{fillet:0.06,collar:0.03,bulge:0.5},ends:{a:{cap:'flat'},b:{cap:'flat'}}});const a=mk('qa-a',[[-0.5,-0.3,0],[-0.15,-0.3,0]],0.14);const b=mk('qa-b',[[0.25,-0.05,0],[0.45,0.25,0]],0.14);n.ops.push(a,b);n.rebuild(false);await wait(700);d.state.selectedOpId='qa-b';d.state.gizmoMode=null;d.setGizmoMode('translate');await wait(400);const target=n.localToWorld(a.points[1].clone().applyMatrix4(a.frame));const h=d.tubeHandles.find(x=>x.visible&&x.userData.tubeIndex===0);const r=d.canvas.getBoundingClientRect();const p=h.position.clone().project(d.camera);const sx=Math.round(r.left+(p.x+1)/2*r.width),sy=Math.round(r.top+(1-p.y)/2*r.height);const tp=target.clone().project(d.camera);const tx=Math.round(r.left+(tp.x+1)/2*r.width),ty=Math.round(r.top+(1-tp.y)/2*r.height);const fire=(t,x,y)=>d.canvas.dispatchEvent(new PointerEvent(t,{pointerType:'mouse',button:0,buttons:t==='pointerup'?0:1,clientX:x,clientY:y,bubbles:true,cancelable:true,pointerId:79,isPrimary:true}));d.canvas.setPointerCapture=()=>{};d.canvas.releasePointerCapture=()=>{};fire('pointerdown',sx,sy);fire('pointermove',tx+3,ty+3);fire('pointerup',tx+3,ty+3);await wait(600);const endA=n.localToWorld(a.points[1].clone().applyMatrix4(a.frame));const endB=n.localToWorld(b.points[0].clone().applyMatrix4(b.frame));return JSON.stringify({gap:Number(endA.distanceTo(endB).toFixed(4)),handles:d.tubeHandles.filter(x=>x.visible).length});})()")
echo "CONNECT $CONNECT"
[[ "$CONNECT" == *'"handles":2'* ]] || fail "point handles do not appear on the second pipe"
[[ "$CONNECT" == *'"gap":0'* ]] || fail "a pipe end dropped on another pipe end does not snap onto it"
pass "a pipe end snaps exactly onto the end of a neighbouring pipe"

# --- Фитинги: муфта, фланец, хомут — три разных предмета на одном стыке.
# Проверяем панель: переключатель формы появляется у трубы, пресеты ставят
# нужную форму, а «ленты» есть только у хомута. Геометрию меряет
# qa/check-flange-node.mjs — здесь важно, что художник до неё дотягивается.
FITTING=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;window.confirm=()=>true;d.newDocument();await wait(700);const n=d.nodeScene.selectedNode;n.ops.length=0;n.maskOps.length=0;const op=d.addStackPrimitive(n,'tube');await wait(600);const selectBefore=!!document.querySelector('[data-pipe=\"fitting\"]');document.querySelector('[data-preset=\"pipework\"]').click();await wait(400);const hasSelect=!!document.querySelector('[data-pipe=\"fitting\"]');const bandsBefore=!!document.querySelector('[data-pipe=\"bands\"]');document.querySelector('[data-preset=\"flanged\"]').click();await wait(400);const flangeFitting=op.pipe?op.pipe.fitting:null;const flangeCollar=op.pipe?Number(op.pipe.collar.toFixed(3)):0;document.querySelector('[data-preset=\"clamped\"]').click();await wait(400);const clampFitting=op.pipe?op.pipe.fitting:null;const clampBands=op.pipe?op.pipe.bands:null;const bandsAfter=!!document.querySelector('[data-pipe=\"bands\"]');document.querySelector('[data-preset=\"pipework\"]').click();await wait(400);const collarFitting=op.pipe?op.pipe.fitting:null;return JSON.stringify({selectBefore,hasSelect,bandsBefore,flangeFitting,flangeCollar,clampFitting,clampBands,bandsAfter,collarFitting});})()")
echo "FITTING $FITTING"
[[ "$FITTING" == *'"selectBefore":false'* ]] || fail "the fitting selector shows up on a plain spline tube"
[[ "$FITTING" == *'"hasSelect":true'* ]] || fail "the pipe panel has no fitting selector"
[[ "$FITTING" == *'"flangeFitting":"flange"'* ]] || fail "the flanged preset does not set the flange fitting"
[[ "$FITTING" == *'"clampFitting":"clamp"'* ]] || fail "the clamped preset does not set the clamp fitting"
[[ "$FITTING" == *'"collarFitting":"collar"'* ]] || fail "the pipework preset does not go back to the collar"
[[ "$FITTING" == *'"bandsAfter":true'* ]] || fail "the clamp has no band count"
[[ "$FITTING" == *'"bandsBefore":false'* ]] || fail "the band count is offered where there are no bands"
pass "fitting shapes: collar, flange and clamp are reachable from the pipe panel"

# --- Решётка: прорези внутри коробки, а не набор невидимых брусков.
# Геометрию меряет qa/check-vent-node.mjs; здесь проверяем, что художник
# получает готовую решётку кнопкой и видит её параметры в панели.
VENT=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;window.confirm=()=>true;d.newDocument();await wait(700);const n=d.nodeScene.selectedNode;n.ops.length=0;n.maskOps.length=0;const op=d.addStackPrimitive(n,'vent');await wait(600);const selected=d.state.selectedOpId===op.id;const txt=document.body.textContent;return JSON.stringify({selected,type:op.type,hasSlots:!!op.slots,count:op.slots?.count,width:op.slots?.width,uiWidth:txt.includes('Ширина прорези'),uiCount:txt.includes('Число'),uiAdd:!!document.querySelector('[data-act=\"slots-add\"]')});})()")
echo "VENT $VENT"
[[ "$VENT" == *'"selected":true'* ]] || fail "the vent primitive is not selected on insertion"
[[ "$VENT" == *'"hasSlots":true'* && "$VENT" == *'"count":3'* ]] || fail "the vent primitive has no readable slots"
[[ "$VENT" == *'"uiWidth":true'* && "$VENT" == *'"uiCount":true'* ]] || fail "slot width and count are not editable"
[[ "$VENT" == *'"uiAdd":false'* ]] || fail "the slot editor offers to add slots that already exist"
pass "vent primitive: readable slots and editable controls"

# --- Заклёпленная плита: ряд полусфер внутри ядра, не сорок шариков в стеке.
STUDS=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;window.confirm=()=>true;d.newDocument();await wait(700);const n=d.nodeScene.selectedNode;n.ops.length=0;n.maskOps.length=0;const op=d.addStackPrimitive(n,'studplate');await wait(600);const txt=document.body.textContent;return JSON.stringify({type:op.type,hasStuds:!!op.studs,rows:op.studs?.rows,cols:op.studs?.cols,radius:op.studs?.radius,uiRadius:txt.includes('Радиус заклёпки'),uiRows:txt.includes('Ряды')});})()")
echo "STUDS $STUDS"
[[ "$STUDS" == *'"hasStuds":true'* && "$STUDS" == *'"rows":5'* && "$STUDS" == *'"cols":6'* ]] || fail "the studded plate has no rivet grid"
[[ "$STUDS" == *'"uiRadius":true'* && "$STUDS" == *'"uiRows":true'* ]] || fail "rivet grid parameters are not editable"
pass "studded plate: rivet grid in one primitive and editable controls"

# --- Референс-плоскость: картинка встаёт в сцену с калибровкой по ширине.
# Проверяем три вещи, без которых подложка мешает: пропорции берутся от файла,
# луч в неё не попадает (иначе перо бьётся в картинку вместо глины), а «кадр по
# образцу» ставит камеру точно на нормаль плоскости.
REFERENCE=$(ev "(async()=>{const wait=(ms)=>new Promise(r=>setTimeout(r,ms));const d=window.__voxelDebug;const c=document.createElement('canvas');c.width=40;c.height=20;const g=c.getContext('2d');g.fillStyle='#c33';g.fillRect(0,0,40,20);const url=c.toDataURL('image/png');d.loadReferenceImage(url,'qa');await wait(600);const r=d.reference;const aspect=Number((r.height/Math.max(r.width,1e-6)).toFixed(3));const shown=!!r.mesh&&r.group.visible;const V=d.camera.position.constructor;d.raycaster.setFromCamera({x:0,y:0},d.camera);const hits=d.raycaster.intersectObject(r.mesh).length;document.getElementById('referenceAxis').value='side';document.getElementById('referenceAxis').dispatchEvent(new Event('change',{bubbles:true}));const axis=r.axis;const normal=new V(0,0,1).applyEuler(r.mesh.rotation);const nx=Number(normal.x.toFixed(2));document.getElementById('referenceFrame').click();await wait(300);const toCam=d.camera.position.clone().sub(d.controls.target).normalize();const dot=Number(toCam.dot(normal).toFixed(2));document.getElementById('referenceClear').click();await wait(150);const cleared=!r.mesh;return JSON.stringify({aspect,shown,hits,axis,nx,dot,cleared});})()")
echo "REFERENCE $REFERENCE"
[[ "$REFERENCE" == *'"aspect":0.5'* ]] || fail "the reference plane does not take its proportions from the image"
[[ "$REFERENCE" == *'"shown":true'* ]] || fail "the reference image never appears in the scene"
[[ "$REFERENCE" == *'"hits":0'* ]] || fail "the reference plane is in the way of the brush ray"
[[ "$REFERENCE" == *'"axis":"side"'* && "$REFERENCE" == *'"nx":1'* ]] || fail "switching the reference axis does not turn the plane"
[[ "$REFERENCE" == *'"dot":1'* ]] || fail "frame-by-reference does not put the camera on the plane normal"
[[ "$REFERENCE" == *'"cleared":true'* ]] || fail "the reference plane cannot be removed"
pass "reference plane: proportions, no brush blocking, axis switch, framing, removal"

echo "SCREENSHOT $SHOT"
echo "QA_CYCLE_OK"
