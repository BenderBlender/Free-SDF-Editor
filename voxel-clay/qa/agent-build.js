// Агент-скульптор: строит робота из видео теми же действиями, что и человек
// (новая деталь → штрих пером по плоскости), и замеряет, где ему неудобно.
// Возвращает JSON: шаги, время, проблемы.
(async () => {
  const wait = (ms) => new Promise((r) => setTimeout(r, ms));
  const d = window.__voxelDebug;
  const V = d.camera.position.constructor;
  const issues = [];
  const steps = [];
  window.confirm = () => true;

  d.newDocument();
  await wait(700);
  d.setGizmoMode(null);
  // Стартовый шар нового документа убираем: он стоит в центре и перехватывает
  // луч у всех деталей, которые агент ставит рядом.
  for (const n of [...d.nodeScene.nodes]) {
    if (n.name === 'Деталь') {
      d.nodeScene.nodes = d.nodeScene.nodes.filter((x) => x !== n);
      n.dispose();
    }
  }
  d.nodeScene.setSelected(null);
  await wait(150);
  const rect = d.canvas.getBoundingClientRect();

  // Ставим плоскость в точку детали и бьём пером ровно в неё: так штрих
  // попадает туда, куда целился, без ручной подгонки глубины.
  const screenOf = (world) => {
    const p = world.clone().project(d.camera);
    return {
      x: Math.round(rect.left + ((p.x + 1) / 2) * rect.width),
      y: Math.round(rect.top + ((1 - p.y) / 2) * rect.height),
    };
  };

  const fire = (type, x, y, pressure, extra) => d.canvas.dispatchEvent(new PointerEvent(type, {
    pointerType: 'pen', pressure, buttons: type === 'pointerup' ? 0 : 1, button: 0,
    clientX: x, clientY: y, bubbles: true, cancelable: true, pointerId: 91, isPrimary: true,
    ...(extra || {}),
  }));

  // «Чистый» поток, как в VR: ставим глубину и просто рисуем в пустоте.
  // Деталь должна появиться сама, без кнопок и без входа в зону.
  const partFree = async (name, world, brush, strokes) => {
    const t0 = performance.now();
    d.planeState.anchor.copy(world);
    d.nodeScene.setSelected(null);
    Object.assign(d.state, brush);
    let strokeMs = 0;
    let actions = 0;
    const before = new Set(d.nodeScene.nodes.map((n) => n.id));
    for (const s of strokes) {
      const a = screenOf(world.clone().add(new V(s[0], s[1], s[2])));
      const b = screenOf(world.clone().add(new V(s[3], s[4], s[5])));
      const st = performance.now();
      fire('pointerdown', a.x, a.y, s[6] ?? 0.7, { shiftKey: true });
      for (let i = 1; i <= 6; i += 1) {
        fire('pointermove', a.x + ((b.x - a.x) * i) / 6, a.y + ((b.y - a.y) * i) / 6, s[6] ?? 0.7, { shiftKey: true });
        await wait(14);
      }
      fire('pointerup', b.x, b.y, s[6] ?? 0.7, { shiftKey: true });
      await wait(90);
      strokeMs += performance.now() - st;
      actions += 1;
    }
    await wait(200);
    const created = d.nodeScene.nodes.filter((n) => !before.has(n.id));
    const node = created[0] || null;
    const tris = node && node.fields.length ? Math.round(node.fields[0].geometry.drawRange.count / 3) : 0;
    const step = {
      name,
      ms: Math.round(performance.now() - t0),
      strokeMs: Math.round(strokeMs),
      ops: node ? node.ops.length : 0,
      tris,
      actions,
      created: created.length,
      // Что система сама сказала о последнем штрихе — первое, на что смотреть,
      // когда деталь не появилась.
      diag: document.getElementById('sculptDiag').textContent.trim(),
    };
    steps.push(step);
    if (!created.length) issues.push(`${name}: штрих в пустоте не создал деталь`);
    else if (!tris) issues.push(`${name}: деталь создана, но пустая`);
    if (node) settle(node, step);
    return node;
  };

  // Деталь, нарисованная в воздухе, может не коснуться корпуса: глубину на
  // плоском экране не видно. Система это замечает — агент закрывает зазор
  // тем же действием, что и человек (C / кнопка в дереве), и записывает,
  // что именно пришлось поправлять.
  const settle = (node, step) => {
    d.nodeScene.measureContacts(node);
    const contact = node.contact;
    if (!contact) return;
    step.gap = contact.gap === null ? null : +contact.gap.toFixed(3);
    if (contact.touching) return;
    // Рядом вообще ничего нет — это первая деталь, ей не к чему прирастать.
    if (contact.gap === null) return;
    const shift = d.nodeScene.snapToNeighbours(node);
    step.snapped = shift ? +shift.length().toFixed(3) : 0;
    if (!shift) {
      issues.push(`${node.name}: висит в воздухе (${step.gap}) и притянуть не удалось`);
      return;
    }
    if (!node.contact?.touching) issues.push(`${node.name}: после притягивания всё ещё не соединена`);
  };

  const part = async (name, world, brush, strokes) => {
    const t0 = performance.now();
    d.planeState.anchor.copy(world);
    const node = d.nodeScene.createNode({
      name, type: 'clay', position: world.toArray(), scale: [1, 1, 1], resolution: 64, ops: [],
    });
    d.nodeScene.setSelected(node);
    // Как человек: заходим в деталь, чтобы штрих не уходил на соседнюю глину,
    // которая оказалась под лучом.
    d.nodeScene.enterZone(node);
    await wait(140);
    Object.assign(d.state, brush);
    let strokeMs = 0;
    let actions = 2; // новая деталь + вход в зону
    for (const s of strokes) {
      const a = screenOf(world.clone().add(new V(s[0], s[1], s[2])));
      const b = screenOf(world.clone().add(new V(s[3], s[4], s[5])));
      const st = performance.now();
      fire('pointerdown', a.x, a.y, s[6] ?? 0.7);
      const steps2 = 6;
      for (let i = 1; i <= steps2; i += 1) {
        fire('pointermove', a.x + ((b.x - a.x) * i) / steps2, a.y + ((b.y - a.y) * i) / steps2, s[6] ?? 0.7);
        await wait(14);
      }
      fire('pointerup', b.x, b.y, s[6] ?? 0.7);
      await wait(90);
      strokeMs += performance.now() - st;
      actions += 1;
    }
    await wait(160);
    d.nodeScene.exitZone();
    await wait(80);
    const tris = node.fields.length ? Math.round(node.fields[0].geometry.drawRange.count / 3) : 0;
    const step = {
      name,
      ms: Math.round(performance.now() - t0),
      strokeMs: Math.round(strokeMs),
      ops: node.ops.length,
      tris,
      actions: actions + 1, // выход из зоны
      diag: document.getElementById('sculptDiag').textContent.trim(),
    };
    steps.push(step);
    if (!tris) issues.push(`${name}: штрих не оставил глины (0 треугольников)`);
    if (step.ops > 24) issues.push(`${name}: штрих распался на ${step.ops} операций — это тормозит перестройку`);
    if (step.ms > 1200) issues.push(`${name}: деталь заняла ${step.ms} мс — рука чувствует паузу`);
    return node;
  };

  // Корпус: три мазка, чтобы вышел блок, а не шар.
  const bodyNode = await partFree('Корпус', new V(0, 0.34, 0),
    { tool: 'clay', brushShape: 'cube', brushRadius: 0.95, brushDepth: 1.1, brushSoftness: 0.35, strokeMode: 'direct' },
    [[-0.16, -0.1, 0, 0.16, 0.1, 0], [0, 0.16, 0, 0.02, 0.3, 0], [0, 0.42, 0, 0, 0.5, 0]]);

  // Голова и визор.
  await partFree('Голова', new V(0, 0.95, 0),
    { tool: 'clay', brushShape: 'cube', brushRadius: 0.5, brushDepth: 1, brushSoftness: 0.5, strokeMode: 'direct' },
    [[-0.08, -0.05, 0, 0.08, 0.05, 0], [0.05, 0.1, 0, 0.05, 0.14, 0]]);

  // Ноги — свип-капсулой, как в видео: один мазок = одна кость.
  const legs = [[-0.26, 0.02, -0.18], [0.26, 0.02, -0.18], [-0.26, 0.02, 0.18], [0.26, 0.02, 0.18]];
  for (let i = 0; i < legs.length; i += 1) {
    await partFree(`Опора ${i + 1}`, new V(legs[i][0], legs[i][1], legs[i][2]),
      { tool: 'clay', brushShape: 'capsule', brushRadius: 0.3, brushDepth: 1.4, brushSoftness: 0.4, strokeMode: 'direct' },
      [[0, 0.16, 0, 0, -0.16, 0]]);
  }

  // Руки.
  await partFree('Рука L', new V(-0.55, 0.55, 0),
    { tool: 'clay', brushShape: 'capsule', brushRadius: 0.26, brushDepth: 1.2, brushSoftness: 0.45, strokeMode: 'direct' },
    [[0.06, 0.1, 0, -0.06, -0.12, 0]]);
  await partFree('Рука R', new V(0.55, 0.55, 0),
    { tool: 'clay', brushShape: 'capsule', brushRadius: 0.26, brushDepth: 1.2, brushSoftness: 0.45, strokeMode: 'direct' },
    [[-0.06, 0.1, 0, 0.06, -0.12, 0]]);

  // Детализация: канавки на корпусе.
  const body = bodyNode || d.nodeScene.nodes.find((n) => n.fields.length);
  d.nodeScene.setSelected(body);
  d.planeState.anchor.copy(body.group.position);
  await wait(100);
  d.state.tool = 'crease';
  d.state.brushShape = 'sphere';
  d.state.brushRadius = 0.22;
  d.state.strokeMode = 'steady';
  // Рисуем по видимой грани, а не по точке в воздухе перед деталью: человек
  // ведёт перо по тому, что видит. Точка в воздухе проецируется мимо силуэта,
  // луч её не находит, и штрих уезжает на плоскость — то есть в центр детали,
  // где канавка ничего не режет.
  const centerPx = screenOf(body.group.position.clone());
  const c1 = { x: centerPx.x - 55, y: centerPx.y - 12 };
  const c2 = { x: centerPx.x + 55, y: centerPx.y - 12 };
  const creaseTris0 = Math.round(body.fields[0].geometry.drawRange.count / 3);
  fire('pointerdown', c1.x, c1.y, 0.8);
  // Между сэмплами обязателен кадр: режим 'steady' не штампует на движении, он
  // копит цель и выдаёт мазок в animate(). Без паузы очередь не успевает
  // отработать, и «штрих» остаётся одной точкой.
  for (let i = 1; i <= 6; i += 1) {
    fire('pointermove', c1.x + ((c2.x - c1.x) * i) / 6, c1.y, 0.8);
    await wait(16);
  }
  fire('pointerup', c2.x, c2.y, 0.8);
  await wait(300);
  const creaseTris1 = Math.round(body.fields[0].geometry.drawRange.count / 3);
  steps.push({ name: 'Канавка', ops: body.ops.length, tris: creaseTris1, diag: document.getElementById('sculptDiag').textContent.trim() });
  if (creaseTris1 === creaseTris0) issues.push('Канавка: штрих не изменил геометрию корпуса');

  // Проверки удобства: всё ли на месте и видно.
  const all = d.nodeScene.nodes.filter((n) => n.fields.length);
  const empty = all.filter((n) => !n.fields[0].geometry.drawRange.count);
  if (empty.length) issues.push(`${empty.length} деталей остались пустыми`);

  // Робот должен быть собран, а не рассыпан рядом друг с другом.
  d.nodeScene.measureContacts();
  const detached = d.nodeScene.detachedNodes();
  if (detached.length) {
    issues.push(`${detached.length} деталей не соединены с остальными: ${detached.map((n) => n.name).join(', ')}`);
  }

  const total = steps.reduce((s, x) => s + (x.ms || 0), 0);
  return JSON.stringify({
    parts: steps.length,
    nodes: d.nodeScene.nodes.length,
    detached: detached.length,
    totalMs: Math.round(total),
    avgPartMs: Math.round(total / steps.length),
    steps,
    issues,
  });
})()
