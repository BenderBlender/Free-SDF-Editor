#!/usr/bin/env bash
# Замер штриха в браузере: старый путь (полный реплей стека) против нового
# (дописывание штампа в готовый буфер). Числа из Node (qa/bench-realistic.mjs)
# не учитывают накладные расходы страницы, поэтому меряем там, где болит.
set -euo pipefail

URL="http://127.0.0.1:5173/"
ev() { agent-browser eval "$1" | tr -d '\r' | sed -e 's/\\"/"/g' -e 's/^"//' -e 's/"$//'; }

agent-browser set viewport 1600 900 >/dev/null
agent-browser open "$URL" >/dev/null
agent-browser reload >/dev/null
agent-browser wait --load load >/dev/null

# Стенд внутри страницы: строим штрих из 24 шаров радиуса 0.42 (худший случай —
# максимальная кисть) и меряем три режима пересборки на одном и том же стеке.
PROBE='
const d = window.__voxelDebug;
const THREE_V = d.camera.position.constructor;
const node = d.nodeScene.nodes.find((n) => n.name === "Корпус") || d.nodeScene.nodes[0];
const base = node.ops.length;
const mk = (i) => ({
  id: "perf" + i, type: "blob", mode: "union", sign: 1,
  center: new THREE_V(), radius: 0.42, strengthFactor: 1.05, pressure: 0.9,
  frame: new (d.camera.matrixWorld.constructor)().makeTranslation(-0.3 + (i / 23) * 0.6, 0.1, 0),
});
const time = (fn, n) => { const t0 = performance.now(); for (let i = 0; i < n; i += 1) fn(i); return performance.now() - t0; };

// 1) полный реплей: 24 операнда с нуля
node.ops.push(...Array.from({ length: 24 }, (_, i) => mk(i)));
const fullOne = time(() => node.rebuild(false, null, "full"), 5) / 5;

// 2) дописывание: буфер уже собран, добавляем по одному шару
node.rebuild(false, null, "full");
const appendOne = time((i) => {
  node.ops.push(mk(100 + i));
  node.rebuild(false, null, "append");
}, 12) / 12;

// 3) печать поля на отпускании
const sealOne = time(() => node.rebuild(false, null, "seal"), 5) / 5;

// 4) то, что чувствует пользователь: живой штрих на штатной сетке узла
const grid = node.sparse.fullResolution;
const res = node.resolution;
const grid40 = 48;
node.ops.length = base;
node.rebuild(false, null, "full");
const liveCap = time((i) => {
  node.ops.push(mk(200 + i));
  node.rebuild(false, 40, "append");
}, 10) / 10;

return JSON.stringify({
  resolution: res, grid,
  fullOne: +fullOne.toFixed(1),
  appendOne: +appendOne.toFixed(1),
  sealOne: +sealOne.toFixed(1),
  liveCap: +liveCap.toFixed(1),
  ops: node.ops.length,
});
'

echo "--- до правки это были бы fullOne на каждый сэмпл ---"
R=$(ev "JSON.stringify((()=>{${PROBE}})())")
echo "PERF $R"
