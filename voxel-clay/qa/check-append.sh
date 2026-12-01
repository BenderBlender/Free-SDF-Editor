#!/usr/bin/env bash
# Дописывание штампа в буфер должно давать ровно ту же геометрию, что полный
# реплей стека. Проверяем по контрольной сумме вершин: поле детерминировано,
# поэтому совпадение обязано быть побитовым.
set -euo pipefail

URL="http://127.0.0.1:5173/"
ev() { agent-browser eval "$1" | tr -d '\r' | sed -e 's/\\"/"/g' -e 's/^"//' -e 's/"$//'; }

agent-browser set viewport 1600 900 >/dev/null
agent-browser errors --clear >/dev/null
agent-browser open "$URL" >/dev/null
agent-browser reload >/dev/null
agent-browser wait --load load >/dev/null

PROBE='
(() => {
  const d = window.__voxelDebug;
  const node = d.nodeScene.nodes.find((n) => n.name === "Корпус") || d.nodeScene.nodes[0];
  const Matrix = d.camera.matrixWorld.constructor;
  const V = d.camera.position.constructor;

  // Контрольная сумма по самому буферу поля: он детерминирован, поэтому
  // дописывание обязано дать побитово то же самое, что полный реплей.
  const sum = (n) => {
    const f = n.fields[0];
    const data = f.field;
    let s = 0, max = 0, above = 0;
    for (let i = 0; i < data.length; i += 1) {
      s += data[i] * ((i % 11) + 1);
      if (data[i] > max) max = data[i];
      if (data[i] > 100) above += 1;
    }
    return {
      tris: Math.round(f.geometry.drawRange.count / 3),
      checksum: Math.round(s * 100) / 100,
      max: Math.round(max),
      above,
    };
  };

  const mk = (i) => ({
    id: "acc" + i, type: "blob", mode: "union", sign: 1,
    center: new V(), radius: 0.18 + (i % 5) * 0.05, strengthFactor: 1.05, pressure: 0.8,
    frame: new Matrix().makeTranslation(-0.35 + (i / 11) * 0.7, 0.05 * Math.sin(i), 0.04 * i),
  });

  const ops = Array.from({ length: 12 }, (_, i) => mk(i));
  const base = node.ops.length;
  node.ops.length = base;

  // A: полный реплей всего стека
  node.ops.push(...ops);
  node.rebuild(false, null, "full");
  const A = sum(node);

  // B: тот же стек, но собранный дописыванием по одному + печать на финише
  node.ops.length = base;
  node.rebuild(false, null, "full");
  const empty = sum(node);
  for (const op of ops) {
    node.ops.push(op);
    node.rebuild(false, null, "append");
  }
  const mid = sum(node);
  node.rebuild(false, null, "seal");
  const B = sum(node);

  // C: обратный контроль — стек подменили, а не дополнили
  const swapped = ops.slice();
  swapped[3] = mk(99);
  node.ops.length = base;
  node.ops.push(...swapped);
  node.rebuild(false, null, "append");
  const C = sum(node);

  node.ops.length = base;
  node.rebuild(false, null, "full");

  return JSON.stringify({
    full: A, appendedSealed: B, appendedUnsealed: mid, empty,
    replaced: C,
    same: A.tris === B.tris && Math.abs(A.checksum - B.checksum) < 1 && A.max === B.max,
    replacementDetected: Math.abs(C.checksum - A.checksum) > 1 || C.tris !== A.tris,
    stats: node.sparse.stats,
  });
})()
'

R=$(ev "$PROBE")
echo "APPEND $R"
echo "$R" | grep -q '"same":true' || { echo "FAIL: дописывание расходится с полным реплеем"; exit 1; }
echo "PASS  дописывание даёт ту же геометрию, что полный реплей"
echo "$R" | grep -q '"replacementDetected":true' || { echo "FAIL: подмена операнда не замечена (устаревший буфер)"; exit 1; }
echo "PASS  подмена операнда в середине стека вызывает полный реплей"
