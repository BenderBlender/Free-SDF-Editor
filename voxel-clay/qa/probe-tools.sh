#!/usr/bin/env bash
# Focused probe for the tools borrowed from Substance 3D Modeler:
# Warp / Elastic, Buildup, Paint, Crease and the swept brush shapes.
# Kept separate from smoke-agent.sh so a failing new tool does not hide the
# state of the rest of the build.
set -euo pipefail

URL="http://127.0.0.1:5173/"
ev() { agent-browser eval "$1" | tr -d '\r' | sed -e 's/\\"/"/g' -e 's/^"//' -e 's/"$//'; }
pass() { echo "PASS  $1"; }
fail() { echo "FAIL  $1"; exit 1; }

agent-browser set viewport 1600 900 >/dev/null
agent-browser errors --clear >/dev/null
agent-browser open "$URL" >/dev/null
agent-browser reload >/dev/null
agent-browser wait --load load >/dev/null

# Shared helpers injected into every eval. `wait` is required because a stroke
# only marks the node dirty; the geometry is rebuilt in the animation loop, so
# reading drawRange straight after a stroke returns the previous mesh.
HELPERS="
const wait=(ms)=>new Promise(r=>setTimeout(r,ms));
const d=window.__voxelDebug;
const V=d.camera.position.constructor;
const node=d.nodeScene.nodes.find(n=>n.name==='Корпус');
const reset=async()=>{node.ops.length=4;node.maskOps.length=0;node.rebuild(false);await wait(260);};
const screen=(p)=>{const v=new V(p[0],p[1],p[2]).project(d.camera);const r=d.canvas.getBoundingClientRect();return {x:Math.round(r.left+(v.x+1)/2*r.width),y:Math.round(r.top+(1-v.y)/2*r.height)};};
const c=screen([0,0.18,0]);
const fire=(type,dx,dy)=>d.canvas.dispatchEvent(new PointerEvent(type,{pointerType:'pen',pressure:0.7,buttons:type==='pointerup'?0:1,button:0,clientX:c.x+dx,clientY:c.y+dy,bubbles:true,cancelable:true,pointerId:41,isPrimary:true}));
const stroke=async(steps,dx,dy)=>{fire('pointerdown',0,0);for(let i=1;i<=steps;i+=1){fire('pointermove',i*dx,i*dy);}fire('pointerup',steps*dx,steps*dy);await wait(420);};
const stats=()=>{const g=node.fields[0].geometry;const pos=g.getAttribute('position');const count=Math.min(pos.count,g.drawRange.count);const lo=[1e9,1e9,1e9];const hi=[-1e9,-1e9,-1e9];let sig=0;for(let i=0;i<count;i+=1){const v=[pos.getX(i),pos.getY(i),pos.getZ(i)];for(let a=0;a<3;a+=1){if(v[a]<lo[a])lo[a]=v[a];if(v[a]>hi[a])hi[a]=v[a];sig+=v[a]*(a+1);}}return {tris:Math.round(count/3),sig:+sig.toFixed(3),size:[+(hi[0]-lo[0]).toFixed(3),+(hi[1]-lo[1]).toFixed(3),+(hi[2]-lo[2]).toFixed(3)]};};
const colorSum=()=>{const g=node.fields[0].geometry;const col=g.getAttribute('color');if(!col)return 0;let s=0;for(let i=0;i<col.count;i+=1){s+=col.getX(i)*3+col.getY(i)*5+col.getZ(i)*7;}return +s.toFixed(3);};
"

# --- Warp: dragging must change the silhouette without adding clay ----------
WARP=$(ev "(async()=>{${HELPERS}
await reset();
d.state.tool='warp';d.state.warpMode='drag';d.state.brushShape='sphere';d.state.strokeMode='direct';
const before=stats();
const opsBefore=node.ops.length;
await stroke(6,8,0);
const after=stats();
const ops=node.ops.slice(opsBefore);
const deltas=ops.filter(o=>o.delta).map(o=>+o.delta.length().toFixed(4));
return JSON.stringify({before,after,warpOps:ops.filter(o=>o.type==='warp').length,maxDelta:Math.max(0,...deltas),dSig:+(after.sig-before.sig).toFixed(3),dTris:after.tris-before.tris});
})()")
echo "WARP $WARP"
WOPS=$(echo "$WARP" | sed -E 's/.*"warpOps":([0-9]+).*/\1/')
MD=$(echo "$WARP" | sed -E 's/.*"maxDelta":([-0-9.]+).*/\1/')
DSIG=$(echo "$WARP" | sed -E 's/.*"dSig":([-0-9.]+).*/\1/')
DTRIS=$(echo "$WARP" | sed -E 's/.*"dTris":([-0-9]+).*/\1/')
awk "BEGIN{exit !($WOPS>=3)}" || fail "warp stroke recorded only $WOPS ops"
awk "BEGIN{exit !($MD>0.002)}" || fail "warp recorded a zero drag"
awk "BEGIN{exit !($DSIG>0.05 || $DSIG<-0.05)}" || fail "warp did not move the surface (dSig=$DSIG)"
# A drag must reshape, not inflate: the triangle count should barely move.
awk "BEGIN{exit !($DTRIS<400 && $DTRIS>-400)}" || fail "warp added clay instead of deforming (dTris=$DTRIS)"
pass "warp drags the clay: $WOPS ops, max Δ $MD, surface shift $DSIG, Δtris $DTRIS"

# --- Elastic: same drag, with volume compensation ---------------------------
ELASTIC=$(ev "(async()=>{${HELPERS}
await reset();
d.state.tool='elastic';d.state.warpMode='drag';d.state.compressibility=0.6;
await stroke(6,8,0);
const ops=node.ops.slice(4);
return JSON.stringify({elastic:ops.filter(o=>o.elastic).length,compress:ops[0]?ops[0].compressibility:null,tris:stats().tris});
})()")
echo "ELASTIC $ELASTIC"
[[ "$ELASTIC" == *'"elastic":'* && "$ELASTIC" != *'"elastic":0'* ]] || fail "elastic did not flag its ops"
[[ "$ELASTIC" == *'"compress":0.6'* ]] || fail "elastic dropped the compressibility setting"
pass "elastic carries the volume-compensation setting"

# --- Twist and scale modes --------------------------------------------------
MODES=$(ev "(async()=>{${HELPERS}
const run=async(mode)=>{await reset();const before=stats().sig;d.state.tool='warp';d.state.warpMode=mode;await stroke(5,7,4);const ops=node.ops.slice(4);return {twist:ops.filter(o=>o.twist).length,scale:ops.filter(o=>o.scale).length,delta:ops.filter(o=>o.delta).length,dSig:+(stats().sig-before).toFixed(3)};};
return JSON.stringify({twist:await run('twist'),scale:await run('scale'),drag:await run('drag')});
})()")
echo "MODES $MODES"
T_TWIST=$(echo "$MODES" | sed -E 's/.*"twist":\{"twist":([0-9]+).*/\1/')
T_SCALE=$(echo "$MODES" | sed -E 's/.*"scale":\{"twist":[0-9]+,"scale":([0-9]+).*/\1/')
T_DRAG=$(echo "$MODES" | sed -E 's/.*"drag":\{"twist":[0-9]+,"scale":[0-9]+,"delta":([0-9]+).*/\1/')
S_TWIST=$(echo "$MODES" | sed -E 's/.*"twist":\{[^}]*"dSig":([-0-9.]+).*/\1/')
S_SCALE=$(echo "$MODES" | sed -E 's/.*"scale":\{[^}]*"dSig":([-0-9.]+).*/\1/')
awk "BEGIN{exit !($T_TWIST>0)}" || fail "twist mode produced no twist ops"
awk "BEGIN{exit !($T_SCALE>0)}" || fail "scale mode produced no scale ops"
awk "BEGIN{exit !($T_DRAG>0)}" || fail "drag mode produced no drag ops"
awk "BEGIN{exit !($S_TWIST>0.05 || $S_TWIST<-0.05)}" || fail "twist did not move the surface (dSig=$S_TWIST)"
awk "BEGIN{exit !($S_SCALE>0.05 || $S_SCALE<-0.05)}" || fail "scale did not move the surface (dSig=$S_SCALE)"
pass "twist and scale deform the surface (dSig $S_TWIST / $S_SCALE)"

# --- Paint: colour only, geometry untouched ---------------------------------
PAINT=$(ev "(async()=>{${HELPERS}
await reset();
const trisBefore=stats().tris;
const colBefore=colorSum();
d.state.tool='paint';d.state.brushShape='sphere';d.state.brushColor='#ff2d55';d.state.paintRate=0.9;
await stroke(5,7,7);
const ops=node.ops.slice(4);
return JSON.stringify({trisBefore,trisAfter:stats().tris,colBefore,colAfter:colorSum(),paintOps:ops.filter(o=>o.type==='paint').length,rate:ops[0]?ops[0].rate:null});
})()")
echo "PAINT $PAINT"
[[ "$PAINT" == *'"paintOps":'* && "$PAINT" != *'"paintOps":0'* ]] || fail "paint produced no ops"
[[ "$PAINT" != *'"colBefore":'*'"colAfter":'* ]] || true
CB=$(echo "$PAINT" | sed -E 's/.*"colBefore":([-0-9.]+).*/\1/')
CA=$(echo "$PAINT" | sed -E 's/.*"colAfter":([-0-9.]+).*/\1/')
TB=$(echo "$PAINT" | sed -E 's/.*"trisBefore":([0-9]+).*/\1/')
TA=$(echo "$PAINT" | sed -E 's/.*"trisAfter":([0-9]+).*/\1/')
awk "BEGIN{exit !($CA!=$CB)}" || fail "paint did not touch the palette"
[[ "$TB" == "$TA" ]] || fail "paint changed geometry ($TB -> $TA triangles)"
pass "paint writes colour without moving the surface"

# --- Buildup: growth along the existing shell -------------------------------
BUILD=$(ev "(async()=>{${HELPERS}
await reset();
const before=stats();
d.state.tool='buildup';d.state.brushShape='sphere';
await stroke(5,6,6);
const ops=node.ops.slice(4);
return JSON.stringify({before,after:stats(),buildOps:ops.filter(o=>o.type==='buildup').length});
})()")
echo "BUILD $BUILD"
[[ "$BUILD" == *'"buildOps":'* && "$BUILD" != *'"buildOps":0'* ]] || fail "buildup produced no ops"
pass "buildup layers onto the surface"

# --- Swept shapes and crease ------------------------------------------------
SHAPES=$(ev "(async()=>{${HELPERS}
const run=async(tool,shape)=>{await reset();d.state.tool=tool;d.state.brushShape=shape;d.state.strokeMode='single';fire('pointerdown',0,0);fire('pointerup',0,0);await wait(400);const op=node.ops[node.ops.length-1];return {type:op.type,sign:op.sign,height:op.height?+op.height.toFixed(2):null,tris:stats().tris};};
return JSON.stringify({capsule:await run('clay','capsule'),cylinder:await run('clay','cylinder'),gouge:await run('clay','gouge'),crease:await run('crease','sphere')});
})()")
echo "SHAPES $SHAPES"
[[ "$SHAPES" == *'"capsule":{"type":"capsule"'* ]] || fail "capsule brush not wired"
[[ "$SHAPES" == *'"cylinder":{"type":"cylinder"'* ]] || fail "cylinder brush not wired"
[[ "$SHAPES" == *'"gouge":{"type":"gouge"'* ]] || fail "gouge brush not wired"
[[ "$SHAPES" == *'"crease":{"type":"gouge","sign":-1'* ]] || fail "crease is not a subtracting gouge"
pass "capsule, cylinder, gouge and crease all reach the kernel"

# --- Falloff curves actually differ -----------------------------------------
CURVES=$(ev "(async()=>{${HELPERS}
const run=async(curve)=>{await reset();d.state.tool='clay';d.state.brushShape='sphere';d.state.strokeMode='single';d.state.falloff=curve;fire('pointerdown',0,0);fire('pointerup',0,0);await wait(400);const op=node.ops[node.ops.length-1];return {tris:stats().tris,curve:op.curve};};
return JSON.stringify({smooth:await run('smooth'),sharp:await run('sharp'),linear:await run('linear'),step:await run('smoothstep')});
})()")
echo "CURVES $CURVES"
[[ "$CURVES" == *'"curve":"sharp"'* ]] || fail "the falloff curve does not reach the op"
SMOOTH=$(echo "$CURVES" | sed -E 's/.*"smooth":\{"tris":([0-9]+).*/\1/')
SHARP=$(echo "$CURVES" | sed -E 's/.*"sharp":\{"tris":([0-9]+).*/\1/')
awk "BEGIN{exit !($SMOOTH!=$SHARP)}" || fail "smooth and sharp falloff give an identical surface"
pass "falloff curves change the resulting surface ($SMOOTH vs $SHARP tris)"

# --- Spacing slider changes the number of stamps ----------------------------
SPACING=$(ev "(async()=>{${HELPERS}
const run=async(spacing)=>{await reset();d.state.tool='clay';d.state.brushShape='sphere';d.state.strokeMode='direct';d.state.falloff='smooth';d.state.spacing=spacing;await stroke(10,4,0);return node.ops.length-4;};
return JSON.stringify({fine:await run(0.05),coarse:await run(1.4)});
})()")
echo "SPACING $SPACING"
FINE=$(echo "$SPACING" | sed -E 's/.*"fine":([0-9]+).*/\1/')
COARSE=$(echo "$SPACING" | sed -E 's/.*"coarse":([0-9]+).*/\1/')
awk "BEGIN{exit !($FINE>$COARSE)}" || fail "spacing slider has no effect ($FINE vs $COARSE)"
pass "spacing slider changes stamp density ($FINE vs $COARSE stamps)"

# --- Watertightness after a mixed session ----------------------------------
MIXED=$(ev "(async()=>{${HELPERS}
const probe=(n)=>{const g=n.fields[0].geometry;const pos=g.getAttribute('position');const count=Math.min(pos.count,g.drawRange.count);const ids=new Map();const vid=(i)=>{const k=pos.getX(i).toFixed(4)+','+pos.getY(i).toFixed(4)+','+pos.getZ(i).toFixed(4);let v=ids.get(k);if(v===undefined){v=ids.size;ids.set(k,v);}return v;};const map=new Map();const ek=(a,b)=>a<b?a+'|'+b:b+'|'+a;for(let i=0;i<count;i+=3){const a=vid(i),b=vid(i+1),cc=vid(i+2);for(const [p,q] of [[a,b],[b,cc],[cc,a]]){const k=ek(p,q);map.set(k,(map.get(k)||0)+1);}}let open=0;for(const v of map.values())if(v===1)open+=1;return open;};
await reset();
d.state.tool='clay';d.state.brushShape='capsule';await stroke(3,6,0);
d.state.tool='buildup';await stroke(3,-6,0);
d.state.tool='crease';await stroke(2,0,7);
d.state.tool='warp';d.state.warpMode='drag';await stroke(3,7,0);
d.state.tool='paint';await stroke(2,0,-7);
return JSON.stringify({open:probe(node),tris:stats().tris,ops:node.ops.length});
})()")
echo "MIXED $MIXED"
[[ "$MIXED" == *'"open":0'* ]] || fail "shell opened after a mixed tool session"
pass "shell stays watertight after capsule + buildup + crease + warp + paint"

# --- Undo/redo of a deformation -------------------------------------------
# Warp ops carry a Vector3 drag vector and a twist axis. Both went through JSON
# as plain {x,y,z} and came back as NaN, which turned a redo into a mesh full of
# NaN vertices — invisible until something read the positions back.
UNDO=$(ev "(async()=>{${HELPERS}
const find=()=>d.nodeScene.nodes.find(x=>x.name==='Корпус');
const sig=()=>{const g=find().fields[0].geometry;const pos=g.getAttribute('position');const c=Math.min(pos.count,g.drawRange.count);let s=0,nan=0;for(let i=0;i<c;i+=1){const x=pos.getX(i);if(Number.isNaN(x))nan+=1;s+=x*1.7+pos.getY(i)*2.3;}return {s:Math.round(s),nan};};
await reset();
// Anchor the history with a committed clay stamp: undo then has a known state
// to return to, whatever earlier checks left in the undo stack.
d.state.tool='clay';d.state.brushShape='sphere';d.state.strokeMode='single';d.state.falloff='smooth';
fire('pointerdown',0,0);fire('pointerup',0,0);await wait(450);
const base=sig();
d.state.tool='warp';d.state.warpMode='drag';d.state.strokeMode='direct';
await stroke(4,7,0);
const warped=sig();
const key=(k,ctrl)=>window.dispatchEvent(new KeyboardEvent('keydown',{key:k,ctrlKey:!!ctrl,bubbles:true}));
key('z',true);await wait(700);
const undone=sig();
key('y',true);await wait(800);
const redone=sig();
return JSON.stringify({base,warped,undone,redone});
})()")
echo "UNDO $UNDO"
U_BASE=$(echo "$UNDO" | sed -E 's/.*"base":\{"s":([-0-9]+).*/\1/')
U_WARP=$(echo "$UNDO" | sed -E 's/.*"warped":\{"s":([-0-9]+).*/\1/')
U_UNDO=$(echo "$UNDO" | sed -E 's/.*"undone":\{"s":([-0-9]+).*/\1/')
U_REDO=$(echo "$UNDO" | sed -E 's/.*"redone":\{"s":([-0-9]+).*/\1/')
[[ "$UNDO" == *'"nan":0'* ]] || fail "undo/redo of a warp produced NaN vertices"
awk "BEGIN{exit !($U_WARP!=$U_BASE)}" || fail "the warp stroke did not change the surface"
[[ "$U_UNDO" == "$U_BASE" ]] || fail "undo did not restore the surface ($U_BASE vs $U_UNDO)"
[[ "$U_REDO" == "$U_WARP" ]] || fail "redo did not restore the deformation ($U_WARP vs $U_REDO)"
pass "undo and redo restore a warp exactly, without NaN vertices"

ERRORS=$(agent-browser errors | tr -d '\r')
echo "ERRORS $ERRORS"
[[ "$ERRORS" != *"Error"* ]] || fail "console errors: $ERRORS"

echo "PROBE_OK"
