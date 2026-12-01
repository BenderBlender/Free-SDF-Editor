#!/usr/bin/env bash
# Реальный штрих в браузере: одна точка на кадр, как при живой руке.
# Считаем длительность кадров и проверяем, что пересборка шла дописыванием.
set -euo pipefail

URL="http://127.0.0.1:5173/"
ev() { agent-browser eval "$1" | tr -d '\r' | sed -e 's/\\"/"/g' -e 's/^"//' -e 's/"$//'; }

agent-browser set viewport 1600 900 >/dev/null
agent-browser errors --clear >/dev/null
agent-browser open "$URL" >/dev/null
agent-browser reload >/dev/null
agent-browser wait --load load >/dev/null

D=$(ev "JSON.stringify((()=>{const d=window.__voxelDebug;const V=d.camera.position.constructor;const p=new V(0,0.18,0).project(d.camera);const r=d.canvas.getBoundingClientRect();return {x:Math.round(r.left+(p.x+1)/2*r.width),y:Math.round(r.top+(1-p.y)/2*r.height)};})())")
X=$(echo "$D" | sed -E 's/.*"x":([0-9]+).*/\1/')
Y=$(echo "$D" | sed -E 's/.*"y":([0-9]+).*/\1/')
echo "CENTER $X,$Y"

# Штрих: 48 кадров, по одному pointermove в кадре. Каждый кадр меряем.
PROBE=$(cat <<EOF
(async () => {
  const d = window.__voxelDebug;
  const node = d.nodeScene.nodes.find((n) => n.name === 'Корпус') || d.nodeScene.nodes[0];
  d.setGizmoMode(null);
  nodeSceneSelect(node);
  const c = d.canvas;
  const fire = (type, pressure, x, y) => c.dispatchEvent(new PointerEvent(type, {
    pointerType: 'pen', pressure, buttons: type === 'pointerup' ? 0 : 1, button: 0,
    clientX: x, clientY: y, bubbles: true, cancelable: true, pointerId: 9, isPrimary: true,
  }));
  function nodeSceneSelect(n) {
    [...document.querySelectorAll('.tree-row')].find((r) => r.textContent.includes(n.name))?.click();
  }
  if (window.__perfRes) node.resolution = window.__perfRes;
  node.rebuild(false, null, 'full');
  const before = node.ops.length;
  const stats = node.sparse.stats;
  const base = { append: stats.append, seal: stats.seal, full: stats.full };
  const frames = [];
  const t0 = performance.now();
  let last = t0;
  fire('pointerdown', 0.9, $X, $Y);
  await new Promise((resolve) => {
    let i = 0;
    const step = () => {
      const now = performance.now();
      frames.push(now - last);
      last = now;
      if (i < 48) { fire('pointermove', 0.9, $X + i * 2, $Y + Math.sin(i / 6) * 8); i += 1; requestAnimationFrame(step); }
      else resolve();
    };
    requestAnimationFrame(step);
  });
  fire('pointerup', 0.9, $X + 96, $Y);
  const total = performance.now() - t0;
  const sorted = [...frames].sort((a, b) => a - b);
  return JSON.stringify({
    resolution: node.resolution,
    grid: node.sparse.fullResolution,
    opsAdded: node.ops.length - before,
    frames: frames.length,
    medianFrame: +sorted[Math.floor(sorted.length / 2)].toFixed(1),
    p95Frame: +sorted[Math.floor(sorted.length * 0.95)].toFixed(1),
    maxFrame: +sorted[sorted.length - 1].toFixed(1),
    fps: +(1000 / (total / frames.length)).toFixed(0),
    appendHits: stats.append - base.append,
    sealHits: stats.seal - base.seal,
    fullHits: stats.full - base.full,
  });
})()
EOF
)

if [[ -n "${RES:-}" ]]; then ev "window.__perfRes=$RES" >/dev/null; fi
R=$(ev "$PROBE")
echo "DRAG $R"
echo "$R" | grep -q '"appendHits":[1-9]' || { echo "FAIL: штрих не пошёл дописыванием"; exit 1; }
echo "PASS  штрих идёт дописыванием буфера"
