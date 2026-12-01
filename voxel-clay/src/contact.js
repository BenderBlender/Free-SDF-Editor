// Контакт деталей друг с другом.
//
// В VR рука чувствует глубину: если деталь висит в воздухе, это видно сразу.
// На плоском экране деталь, поставленная в плоскости рисования, выглядит
// приставленной к корпусу с одного ракурса и висит в воздухе с другого —
// ровно так агент-скульптор собрал робота с оторванными руками.
//
// Меряем по вершинам меша, а не по полю: вершины — это ровно то, что человек
// видит на экране. У поля своя система координат с лишним масштабом 1.2
// (объём поля шире куба узла), и любая ошибка в пересчёте даёт ложное
// «соединено» — проверено на опоре демо-сцены: поле говорило «касается»,
// а между мешами зазор 0.08.
import * as THREE from 'three';

// Ячейка пространственного хэша и радиус поиска. 0.1 при зазоре в две
// десятых даёт верный ответ, а на касании — доли ячейки. Радиус 1 ячейки
// достаточен: если сосед есть, он в соседней ячейке.
const CELL = 0.1;
const SEARCH = 1;
// Два меша считаем соединёнными, если их поверхности ближе полутора ячеек
// поля: на такой дистанции глина визуально слита в одно.
const TOUCH = 0.035;
// Каждая вторая вершина: точность та же (соседние вершины ближе ячейки),
// работы вдвое меньше.
const STRIDE = 2;
// Ключ ячейки — целое число, а не строка: на демо-сцене это разница между
// 130 и 20 мс, потому что вершин сотни тысяч.
const KEY_BIAS = 512;
const KEY_SPAN = 1024;

// Дальше этого деталь считаем не «соседней», а отдельно стоящей: зазор всё
// равно покажем, но пару для притягивания искать не будем.
const REACH = 0.8;

const _point = new THREE.Vector3();

function cellKey(x, y, z) {
  return ((x + KEY_BIAS) * KEY_SPAN + (y + KEY_BIAS)) * KEY_SPAN + (z + KEY_BIAS);
}

function worldVertices(node) {
  const out = [];
  for (const field of node.fields) {
    const position = field.geometry?.getAttribute('position');
    if (!position) continue;
    field.updateWorldMatrix(true, false);
    const count = Math.min(position.count, field.geometry.drawRange.count);
    for (let i = 0; i < count; i += STRIDE) {
      out.push(_point.set(position.getX(i), position.getY(i), position.getZ(i))
        .applyMatrix4(field.matrixWorld)
        .clone());
    }
  }
  return out;
}

function hashOf(points) {
  const cells = new Map();
  for (const point of points) {
    const key = cellKey(
      Math.floor(point.x / CELL),
      Math.floor(point.y / CELL),
      Math.floor(point.z / CELL),
    );
    const bucket = cells.get(key);
    if (bucket) bucket.push(point);
    else cells.set(key, [point]);
  }
  return cells;
}

// Минимальное расстояние от точек `points` до облака `cells`.
// Возвращает { distance, from, to }: ближайшую пару — по ней деталь можно
// подтянуть до касания одним движением.
// null — ближе SEARCH ячеек ничего нет.
function nearest(points, cells) {
  let best = Infinity;
  let from = null;
  let to = null;
  for (const point of points) {
    const bx = Math.floor(point.x / CELL);
    const by = Math.floor(point.y / CELL);
    const bz = Math.floor(point.z / CELL);
    for (let dx = -SEARCH; dx <= SEARCH; dx += 1) {
      for (let dy = -SEARCH; dy <= SEARCH; dy += 1) {
        for (let dz = -SEARCH; dz <= SEARCH; dz += 1) {
          const bucket = cells.get(cellKey(bx + dx, by + dy, bz + dz));
          if (!bucket) continue;
          for (const other of bucket) {
            const d = point.distanceToSquared(other);
            if (d < best) {
              best = d;
              from = point;
              to = other;
              // Касание уже случилось — дальше искать незачем.
              if (best <= TOUCH * TOUCH) return { distance: Math.sqrt(best), from, to };
            }
          }
        }
      }
    }
  }
  return Number.isFinite(best) ? { distance: Math.sqrt(best), from, to } : null;
}

function worldBox(node) {
  const box = new THREE.Box3();
  for (const field of node.fields) {
    if (!field.geometry) continue;
    field.updateWorldMatrix(true, false);
    const position = field.geometry.getAttribute('position');
    if (!position) continue;
    const count = Math.min(position.count, field.geometry.drawRange.count);
    for (let i = 0; i < count; i += STRIDE) {
      box.expandByPoint(_point.set(position.getX(i), position.getY(i), position.getZ(i))
        .applyMatrix4(field.matrixWorld));
    }
  }
  return box;
}

// Ближайшая к коробке точка облака — дешёвая замена полному перебору пар.
function closestToBox(points, box) {
  let best = Infinity;
  let found = null;
  for (const point of points) {
    const d = box.distanceToPoint(point);
    if (d < best) {
      best = d;
      found = point;
    }
  }
  return found;
}

function boxGap(a, b) {  let sum = 0;
  for (const axis of ['x', 'y', 'z']) {
    const d = Math.max(a.min[axis] - b.max[axis], b.min[axis] - a.max[axis], 0);
    sum += d * d;
  }
  return Math.sqrt(sum);
}

// { touching, gap, neighbour }:
//   touching  — поверхности соприкасаются;
//   gap       — расстояние до ближайшей чужой детали (в единицах сцены);
//   neighbour — до какой именно.
//
// Облако вершин и его хэш кэшируются на узле и сбрасываются по revision:
// на отпускании пера меняется ровно один узел, остальные восемь перебирать
// заново незачем (1322 мс против 20 на демо-сцене).
function cloud(node) {
  const cached = node.__contactCloud;
  if (cached && cached.revision === node.revision) return cached;
  const points = worldVertices(node);
  const entry = {
    revision: node.revision,
    points,
    hash: hashOf(points),
    box: worldBox(node),
  };
  node.__contactCloud = entry;
  return entry;
}

export function contactState(node, others) {
  const mine = cloud(node);
  if (!mine.points.length) return null;
  let best = null;
  let bestNode = null;
  let bestFrom = null;
  let bestTo = null;
  for (const other of others) {
    if (other === node || !other.fields?.length) continue;
    const theirs = cloud(other);
    if (!theirs.points.length) continue;
    // Габариты — первый фильтр: если коробки далеко, вершины не перебираем.
    const boxDistance = boxGap(mine.box, theirs.box);
    if (boxDistance > REACH) {
      if (best === null || boxDistance < best) {
        best = boxDistance;
        bestNode = other;
      }
      continue;
    }
    // Внутрь чужой коробки попадает малая часть моих вершин — ищем только по ним.
    const near = mine.points.filter((point) => theirs.box.distanceToPoint(point) <= TOUCH);
    const hit = near.length ? nearest(near, theirs.hash) : null;
    if (hit && hit.distance <= TOUCH) {
      return { touching: true, gap: hit.distance, neighbour: other, from: hit.from, to: hit.to };
    }
    // Коробки рядом, но вершины дальше ячейки: пара для притягивания берётся
    // по ближайшим к чужим габаритам точкам — этого хватает, чтобы закрыть
    // зазор одним движением.
    let distance = hit ? hit.distance : boxDistance;
    let from = hit ? hit.from : closestToBox(mine.points, theirs.box);
    let to = hit ? hit.to : closestToBox(theirs.points, mine.box);
    if (!hit && from && to) distance = from.distanceTo(to);
    if (best === null || distance < best) {
      best = distance;
      bestNode = other;
      bestFrom = from;
      bestTo = to;
    }
  }
  return { touching: false, gap: best, neighbour: bestNode, from: bestFrom, to: bestTo };
}
