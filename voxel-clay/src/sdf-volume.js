import * as THREE from 'three';
import { ISO } from './clay.js';

// Объёмный рендер поля: марш луча по 3D-текстуре, без треугольников.
//
// Почему так. В референсном движке (Mike Turitzin) треугольная сетка строится
// ТОЛЬКО для физики: «I don't do this for rendering, but a mesh does work well
// for physics». Рендер идёт маршем луча по кэшу расстояний: трилинейная
// выборка из сетки — одна выборка текстуры, и поверхность получается гладкой
// при любом приближении. Полигонизация же платит за каждую правку поля и даёт
// фасетку на силуэте.
//
// Здесь то же самое для нашего амплитудного поля. Плотное поле остаётся
// источником истины на CPU (в него пишут ядра, из него считается экспорт и
// попадание пера), а на GPU уезжает нормализованная амплитуда в R8-текстуре.
// Изоповерхность — это уровень ISO; трилинейная интерполяция даёт ту же
// поверхность, что и marching cubes, но без треугольников.
//
// Ускорение — двухуровневое, как в geometry clipmap: грубая сетка (32³) хранит
// НИЖНЮЮ оценку расстояния до содержимого поля, по ней луч идёт сферами, а
// тонкая сетка доделывает последний грубый шаг половинными шагами ячейки.
// Оценка обязана быть снизу: если она завышена, луч перескочит тонкую деталь.
// Поэтому при локальной правке затронутые грубые ячейки обнуляются, а не
// пересчитываются — ноль всегда безопасен.

export const AMP_MAX = ISO * 1.25;
const COARSE_RES = 32;
const COARSE_MAX = 2.0;
const DEFAULT_COLOR = [0.72, 0.75, 0.8];

// Рендерер нужен только для частичной заливки через texSubImage3D. Узлы
// создаются раньше, чем до них доходит ссылка на рендерер, поэтому держим её
// модульной: одна сцена — один рендерер.
let activeRenderer = null;
export function setVolumeRenderer(renderer) {
  activeRenderer = renderer;
}

export function hasVolumeRenderer() {
  return !!activeRenderer;
}

const VERT = `
varying vec3 vLocal;
void main() {
  vLocal = position;
  gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0);
}
`;

const FRAG = `
precision highp float;
precision highp sampler3D;

uniform sampler3D uValue;
uniform sampler3D uColor;
uniform sampler3D uCoarse;
uniform float uHasColor;
uniform vec3  uCam;
uniform float uRes;
uniform float uCoarseRes;
uniform float uCoarseMax;
uniform float uIso;
uniform float uAmp;
uniform vec3  uSun;
uniform vec3  uSunColor;
uniform vec3  uSky;
uniform vec3  uGround;
uniform vec3  uBase;
// В three modelMatrix и projectionMatrix объявлены только в вершинном шейдере,
// а глубина считается здесь — значит матрицы приходят юниформами.
uniform mat4  uProj;
uniform mat4  uModelView;
uniform float uWriteDepth;
uniform float uDebugFlat;

varying vec3 vLocal;

vec3 valueUVW(vec3 p) {
  // Отсчёты поля стоят в -1 + 2i/N, то есть в i/N по uv. Центры текселей —
  // (i+0.5)/N, поэтому нужен сдвиг на полтекселя, иначе вся поверхность
  // уезжает на полъячейки и на стыке кирпичей появляется ступенька.
  return (p + 1.0) * 0.5 + 0.5 / uRes;
}

float ampAt(vec3 p) {
  return texture(uValue, valueUVW(p)).r * uAmp;
}

float coarseAt(vec3 p) {
  vec3 uvw = (p + 1.0) * 0.5 + 0.5 / uCoarseRes;
  return texture(uCoarse, uvw).r * uCoarseMax;
}

vec2 hitBox(vec3 ro, vec3 rd) {
  vec3 inv = 1.0 / rd;
  vec3 a = (-1.0 - ro) * inv;
  vec3 b = ( 1.0 - ro) * inv;
  vec3 lo = min(a, b);
  vec3 hi = max(a, b);
  return vec2(max(max(lo.x, lo.y), lo.z), min(min(hi.x, hi.y), hi.z));
}

vec3 gradientAt(vec3 p) {
  // Один полный шаг сетки, а не половинный: на половинном интервал любого
  // трилинейного куба даёт кусочно-постоянный градиент и вертикальные полосы.
  float h = 3.0 / uRes;
  return vec3(
    ampAt(p + vec3(h, 0.0, 0.0)) - ampAt(p - vec3(h, 0.0, 0.0)),
    ampAt(p + vec3(0.0, h, 0.0)) - ampAt(p - vec3(0.0, h, 0.0)),
    ampAt(p + vec3(0.0, 0.0, h)) - ampAt(p - vec3(0.0, 0.0, h))
  );
}

void main() {
  vec3 rd = normalize(vLocal - uCam);
  vec3 ro = uCam;
  vec2 t = hitBox(ro, rd);
  if (t.x > t.y) discard;
  float tEnter = max(t.x, 0.0);
  float tExit = t.y;

  float cell = 2.0 / uRes;
  float stepFine = cell * 0.5;
  float coarseCell = 2.0 / uCoarseRes;

  // --- Грубый проход: сферы по нижней оценке расстояния ---------------------
  float travel = tEnter;
  bool reached = false;
  for (int i = 0; i < 128; i++) {
    if (travel > tExit) break;
    float d = coarseAt(ro + rd * travel);
    if (d <= coarseCell) { reached = true; break; }
    travel += max(d * 0.9, coarseCell * 0.35);
  }
  if (!reached) discard;

  // --- Тонкий проход: половинные шаги ячейки до смены знака ----------------
  // Грубая сетка помечает ячейки с ЛЮБОЙ амплитудой, а изоповерхность ISO=80
  // лежит mucho глубже хвоста ядра (до 1.2 радиуса).Окно в полторы грубые
  // ячейки отрезало туловище: луч останавливался на первом слабом хвосте.
  // Восемь ячеек — с запасом; 192 половинных шага покрывают 32 ячейки.
  float t0 = max(tEnter, travel - coarseCell * 2.0);
  float t1 = min(tExit, travel + coarseCell * 8.0);
  float prevT = t0;
  // Амплитудное поле: ВНУТРИ больше ISO. Знак здесь обратный SDF — именно
  // поэтому previous версия считала «внутри» пустоту и рисовала границу
  // грубой ячейки вместо изоповерхности.
  float prevV = ampAt(ro + rd * t0) - uIso;
  bool inside = prevV > 0.0;
  float hitT = -1.0;

  if (inside) {
    hitT = t0;
  } else {
    float cur = t0;
    for (int i = 0; i < 192; i++) {
      float next = min(cur + stepFine, t1);
      float v = ampAt(ro + rd * next) - uIso;
      if (v > 0.0) {
        // Бисекция внутри найденной ячейки: 6 шагов дают 1/64 ячейки.
        float lo = cur;
        float hi = next;
        for (int k = 0; k < 6; k++) {
          float mid = (lo + hi) * 0.5;
          if (ampAt(ro + rd * mid) - uIso > 0.0) hi = mid; else lo = mid;
        }
        hitT = (lo + hi) * 0.5;
        break;
      }
      prevT = cur;
      prevV = v;
      cur = next;
      if (cur >= t1) break;
    }
  }

  if (hitT < 0.0) discard;

  vec3 p = ro + rd * hitT;
  // Производные точки попадания по экрану дают нормаль самой изоповерхности.
  // Центральная разность по полю разрывна на границах трилинейных ячеек и
  // рисовала концентрические кольца, которых нет в геометрии меша.
  vec3 n = normalize(cross(dFdx(p), dFdy(p)));
  if (dot(n, -rd) < 0.0) n = -n;

  vec3 albedo = uBase;
  if (uHasColor > 0.5) {
    vec4 c = texture(uColor, valueUVW(p));
    if (dot(c.rgb, c.rgb) > 0.0015) albedo = c.rgb;
  }

  vec3 viewDir = -rd;
  float ndl = max(dot(n, uSun), 0.0);
  vec3 ambient = mix(uGround, uSky, n.y * 0.5 + 0.5);

  // Глина: широкий блик + узкий слой лака, как у MeshPhysicalMaterial с
  // roughness 0.62 и clearcoat 0.28. Точно повторить PBR окружения в одном
  // шейдере нельзя, но связка «небо/земля + солнце» держит тот же характер.
  vec3 halfV = normalize(uSun + viewDir);
  float spec = pow(max(dot(n, halfV), 0.0), 14.0) * 0.10;
  float coat = pow(max(dot(n, halfV), 0.0), 90.0) * 0.35;
  float fres = pow(1.0 - max(dot(n, viewDir), 0.0), 4.0) * 0.18;

  vec3 color = albedo * (ambient * 0.50 + uSunColor * ndl * 0.62);
  color += (uSunColor * (spec + coat) + ambient * fres) * mix(0.2, 0.6, albedo.r);

  if (uDebugFlat > 3.5) color = albedo;
  else if (uDebugFlat > 2.5) color = n * 0.5 + 0.5;
  else if (uDebugFlat > 1.5) color = vec3(hitT * 0.2);
  else if (uDebugFlat > 0.5) color = vec3(1.0, 0.0, 1.0);
  gl_FragColor = vec4(color, 1.0);

  // Глубина настоящей точки поверхности, а не грани коробки: иначе гизмо,
  // ручки трубок и соседние узлы сортируются по коробке и просвечивают сквозь
  // модель.
  vec4 clip = uProj * uModelView * vec4(p, 1.0);
  gl_FragDepth = uWriteDepth > 0.5 ? clip.z / clip.w * 0.5 + 0.5 : gl_FragCoord.z;

  #include <tonemapping_fragment>
  #include <colorspace_fragment>
}
`;

function packValue(field, out) {
  const data = field.field;
  // 8 бит давали шаг 100/255 ≈ 0.39 амплитуды. На изоповерхности это
  // превращалось в ступенчатый градиент и концентрические кольца на глине,
  // которых нет в CPU-поле. Полуprecision (R16F) шаг ≈ 0.05 — кольца уходят,
  // а объём текстуры растёт всего вдвое (1.7 МБ на 96³).
  for (let i = 0; i < data.length; i += 1) {
    out[i] = THREE.DataUtils.toHalfFloat(data[i]);
  }
}

function packColor(field, out) {
  const palette = field.palette;
  const count = field.size ** 3;
  for (let i = 0; i < count; i += 1) {
    const p3 = i * 3;
    const r = palette[p3];
    const g = palette[p3 + 1];
    const b = palette[p3 + 2];
    const o = i * 4;
    if (r === 0 && g === 0 && b === 0) {
      // Непокрашенная ячейка — это ноль в палитре, а не чёрный материал.
      out[o] = (DEFAULT_COLOR[0] * 255) | 0;
      out[o + 1] = (DEFAULT_COLOR[1] * 255) | 0;
      out[o + 2] = (DEFAULT_COLOR[2] * 255) | 0;
    } else {
      out[o] = (r * 255) | 0;
      out[o + 1] = (g * 255) | 0;
      out[o + 2] = (b * 255) | 0;
    }
    out[o + 3] = 255;
  }
}

function hasPaint(field) {
  const palette = field.palette;
  for (let i = 0; i < palette.length; i += 1) {
    if (palette[i] > 0.02) return true;
  }
  return false;
}

// Нижняя оценка расстояния до содержимого поля. Двухпроходный чамфер по 26
// соседям: 32³ считается за пару миллисекунд и годится только как ускоритель,
// поэтому ошибка в пользу уменьшения безопасна.
function buildCoarse(field, out) {
  const n = field.size;
  const c = COARSE_RES;
  const data = field.field;
  const total = c * c * c;
  const dist = new Float32Array(total);
  const cell = 2 / c;
  const stride = n / c;

  for (let z = 0; z < c; z += 1) {
    for (let y = 0; y < c; y += 1) {
      for (let x = 0; x < c; x += 1) {
        let content = false;
        // Ячейка считается занятой, если в ней есть хоть какая-то амплитуда.
        // Проверяем не всё подряд, а с шагом: содержимое поля гладкое, и
        // пропустить тонкую оболочку внутри грубой ячейки невозможно —
        // оболочка тоньше ячейки всё равно не разрешается грубой сеткой.
        for (let sz = 0; sz < stride && !content; sz += 1) {
          for (let sy = 0; sy < stride && !content; sy += 1) {
            for (let sx = 0; sx < stride && !content; sx += 1) {
              const gx = x * stride + sx;
              const gy = y * stride + sy;
              const gz = z * stride + sz;
              if (gx >= n || gy >= n || gz >= n) continue;
              if (data[gx + n * gy + n * n * gz] > 0.5) content = true;
            }
          }
        }
        dist[x + c * y + c * c * z] = content ? 0 : 1e9;
      }
    }
  }

  const d1 = cell;
  const d2 = cell * 1.41421356;
  const d3 = cell * 1.73205081;
  const at = (x, y, z) => dist[x + c * y + c * c * z];

  for (let z = 0; z < c; z += 1) {
    for (let y = 0; y < c; y += 1) {
      for (let x = 0; x < c; x += 1) {
        let best = at(x, y, z);
        for (let dz = -1; dz <= 0; dz += 1) {
          for (let dy = -1; dy <= 1; dy += 1) {
            for (let dx = -1; dx <= 1; dx += 1) {
              if (dz === 0 && dy === 0 && dx >= 0) continue;
              const nx = x + dx;
              const ny = y + dy;
              const nz = z + dz;
              if (nx < 0 || ny < 0 || nz < 0 || nx >= c || ny >= c || nz >= c) continue;
              const w = dx === 0 && dy === 0 ? d1 : dz === 0 || dy === 0 || dx === 0 ? d2 : d3;
              const value = at(nx, ny, nz) + w;
              if (value < best) best = value;
            }
          }
        }
        dist[x + c * y + c * c * z] = best;
      }
    }
  }

  for (let z = c - 1; z >= 0; z -= 1) {
    for (let y = c - 1; y >= 0; y -= 1) {
      for (let x = c - 1; x >= 0; x -= 1) {
        let best = at(x, y, z);
        for (let dz = 0; dz <= 1; dz += 1) {
          for (let dy = -1; dy <= 1; dy += 1) {
            for (let dx = -1; dx <= 1; dx += 1) {
              if (dz === 0 && dy === 0 && dx <= 0) continue;
              const nx = x + dx;
              const ny = y + dy;
              const nz = z + dz;
              if (nx < 0 || ny < 0 || nz < 0 || nx >= c || ny >= c || nz >= c) continue;
              const w = dx === 0 && dy === 0 ? d1 : dz === 0 || dy === 0 || dx === 0 ? d2 : d3;
              const value = at(nx, ny, nz) + w;
              if (value < best) best = value;
            }
          }
        }
        dist[x + c * y + c * c * z] = best;
      }
    }
  }

  // Квантуем ВНИЗ: значение в шейдере обязано быть не больше настоящего.
  const scale = 255 / COARSE_MAX;
  for (let i = 0; i < total; i += 1) {
    const q = Math.min(255, Math.floor(dist[i] * scale));
    out[i] = q;
  }
}

export class SdfVolume {
  constructor(field, { renderer = null } = {}) {
    this.field = field;
    this.renderer = renderer;
    this.size = 0;
    this.valueTex = null;
    this.colorTex = null;
    this.coarseTex = null;
    this.scratch = null;
    this.stats = { uploads: 0, partial: 0, bytes: 0, coarseBuilds: 0, ms: 0 };

    this.material = new THREE.ShaderMaterial({
      vertexShader: VERT,
      fragmentShader: FRAG,
      uniforms: {
        uValue: { value: null },
        uColor: { value: null },
        uCoarse: { value: null },
        uHasColor: { value: 0 },
        uCam: { value: new THREE.Vector3() },
        uRes: { value: 1 },
        uCoarseRes: { value: COARSE_RES },
        uCoarseMax: { value: COARSE_MAX },
        uIso: { value: ISO },
        // R16F хранит амплитуду как есть — обратный масштаб 8-битной
        // текстуры здесь больше не нужен.
        uAmp: { value: 1 },
        uSun: { value: new THREE.Vector3(0.45, 0.8, 0.38).normalize() },
        uSunColor: { value: new THREE.Color(1.0, 0.98, 0.94) },
        uSky: { value: new THREE.Color(0.42, 0.46, 0.52) },
        uGround: { value: new THREE.Color(0.16, 0.17, 0.19) },
        uBase: { value: new THREE.Color(DEFAULT_COLOR[0], DEFAULT_COLOR[1], DEFAULT_COLOR[2]) },
        uProj: { value: new THREE.Matrix4() },
        uModelView: { value: new THREE.Matrix4() },
        uWriteDepth: { value: 0 },
        uDebugFlat: { value: 0 },
      },
      // Глубину пишем сами, а она в ES 3.00 доступна только без обёртки GLSL1
      // поверх 300 es — three компилирует всё как 300 es, так что работает.
      depthWrite: true,
      depthTest: true,
    });

    const geometry = new THREE.BoxGeometry(2, 2, 2);
    this.mesh = new THREE.Mesh(geometry, this.material);
    this.mesh.name = 'SdfVolume';
    this.mesh.userData.isSdfVolume = true;
    this.mesh.frustumCulled = false;
    this.mesh.onBeforeRender = (renderer2, scene, camera) => {
      const uniforms = this.material.uniforms;
      uniforms.uCam.value.copy(this.mesh.worldToLocal(camera.position.clone()));
      uniforms.uProj.value.copy(camera.projectionMatrix);
      uniforms.uModelView.value.multiplyMatrices(camera.matrixWorldInverse, this.mesh.matrixWorld);
      // Солнце сцены в локальных осях поля: иначе свет «прилипает» к модели и
      // поворачивается вместе с ней.
      uniforms.uSun.value.copy(SUN_LOCAL).transformDirection(this.mesh.matrixWorld.clone().invert());
    };
    field.add(this.mesh);
  }

  ensureTextures(size) {
    if (this.size === size && this.valueTex) return;
    this.disposeTextures();
    const count = size ** 3;

    const valueData = new Uint16Array(count);
    this.valueTex = new THREE.Data3DTexture(valueData, size, size, size);
    this.valueTex.format = THREE.RedFormat;
    this.valueTex.type = THREE.HalfFloatType;
    this.valueTex.minFilter = THREE.LinearFilter;
    this.valueTex.magFilter = THREE.LinearFilter;
    this.valueTex.wrapS = THREE.ClampToEdgeWrapping;
    this.valueTex.wrapT = THREE.ClampToEdgeWrapping;
    this.valueTex.wrapR = THREE.ClampToEdgeWrapping;
    this.valueTex.unpackAlignment = 1;
    this.valueTex.needsUpdate = true;

    const coarseData = new Uint8Array(COARSE_RES ** 3);
    this.coarseTex = new THREE.Data3DTexture(coarseData, COARSE_RES, COARSE_RES, COARSE_RES);
    this.coarseTex.format = THREE.RedFormat;
    this.coarseTex.type = THREE.UnsignedByteType;
    this.coarseTex.minFilter = THREE.LinearFilter;
    this.coarseTex.magFilter = THREE.LinearFilter;
    this.coarseTex.wrapS = THREE.ClampToEdgeWrapping;
    this.coarseTex.wrapT = THREE.ClampToEdgeWrapping;
    this.coarseTex.wrapR = THREE.ClampToEdgeWrapping;
    this.coarseTex.unpackAlignment = 1;
    this.coarseTex.needsUpdate = true;

    this.size = size;
    this.scratch = new Uint16Array(count);
    this.material.uniforms.uValue.value = this.valueTex;
    this.material.uniforms.uCoarse.value = this.coarseTex;
    this.material.uniforms.uRes.value = size;
    this.material.uniforms.uHasColor.value = 0;
    this.material.uniforms.uColor.value = null;
    this.stats.bytes = count * 2 + COARSE_RES ** 3;
  }

  ensureColor(field) {
    const count = field.size ** 3;
    if (this.colorTex) return;
    const data = new Uint8Array(count * 4);
    packColor(field, data);
    this.colorTex = new THREE.Data3DTexture(data, field.size, field.size, field.size);
    this.colorTex.format = THREE.RGBAFormat;
    this.colorTex.type = THREE.UnsignedByteType;
    this.colorTex.minFilter = THREE.LinearFilter;
    this.colorTex.magFilter = THREE.LinearFilter;
    this.colorTex.wrapS = THREE.ClampToEdgeWrapping;
    this.colorTex.wrapT = THREE.ClampToEdgeWrapping;
    this.colorTex.wrapR = THREE.ClampToEdgeWrapping;
    this.colorTex.needsUpdate = true;
    this.material.uniforms.uColor.value = this.colorTex;
    this.material.uniforms.uHasColor.value = 1;
    this.stats.bytes += count * 4;
  }

  // Полная заливка. Дорогая (мегабайты), поэтому только на полной пересборке.
  upload(field, { coarse = true } = {}) {
    const started = performance.now();
    this.ensureTextures(field.size);
    packValue(field, this.valueTex.image.data);
    this.valueTex.needsUpdate = true;
    if (hasPaint(field)) {
      this.ensureColor(field);
      packColor(field, this.colorTex.image.data);
      this.colorTex.needsUpdate = true;
    }
    if (coarse || !this.coarseReady) {
      buildCoarse(field, this.coarseTex.image.data);
      this.coarseTex.needsUpdate = true;
      this.coarseReady = true;
      this.stats.coarseBuilds += 1;
    }
    this.stats.uploads += 1;
    this.stats.ms += performance.now() - started;
    return this.stats.ms;
  }

  // Локальная заливка: только изменившаяся коробка. Именно это делает правку
  // параметра дешёвой — 128³ целиком перезаливать на каждый ползунок нельзя.
  uploadRegion(field, box) {
    if (!this.valueTex || this.size !== field.size) {
      this.upload(field);
      return;
    }
    const n = field.size;
    const cell = 2 / n;
    const x0 = Math.max(0, Math.floor((box.min.x + 1) / cell) - 1);
    const y0 = Math.max(0, Math.floor((box.min.y + 1) / cell) - 1);
    const z0 = Math.max(0, Math.floor((box.min.z + 1) / cell) - 1);
    const x1 = Math.min(n, Math.ceil((box.max.x + 1) / cell) + 1);
    const y1 = Math.min(n, Math.ceil((box.max.y + 1) / cell) + 1);
    const z1 = Math.min(n, Math.ceil((box.max.z + 1) / cell) + 1);
    const w = x1 - x0;
    const h = y1 - y0;
    const d = z1 - z0;
    if (w <= 0 || h <= 0 || d <= 0) return;

    const started = performance.now();
    const gl = (this.renderer || activeRenderer)?.getContext?.();
    const handle = gl ? (this.renderer || activeRenderer).properties.get(this.valueTex).__webglTexture : null;
    if (!gl || !handle) {
      this.upload(field);
      return;
    }

    const data = field.field;
    const sub = this.scratch && this.scratch.length >= w * h * d
      ? this.scratch
      : new Uint16Array(w * h * d);
    let o = 0;
    for (let z = z0; z < z1; z += 1) {
      for (let y = y0; y < y1; y += 1) {
        const row = n * y + n * n * z;
        for (let x = x0; x < x1; x += 1) {
          sub[o] = THREE.DataUtils.toHalfFloat(data[x + row]);
          o += 1;
        }
      }
    }
    gl.bindTexture(gl.TEXTURE_3D, handle);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
    gl.texSubImage3D(gl.TEXTURE_3D, 0, x0, y0, z0, w, h, d, gl.RED, gl.HALF_FLOAT, sub);

    if (this.colorTex && this.material.uniforms.uHasColor.value > 0.5) {
      const cgl = gl;
      const chandle = (this.renderer || activeRenderer).properties.get(this.colorTex).__webglTexture;
      if (chandle) {
        const csub = new Uint8Array(w * h * d * 4);
        const palette = field.palette;
        let co = 0;
        for (let z = z0; z < z1; z += 1) {
          for (let y = y0; y < y1; y += 1) {
            const row = n * y + n * n * z;
            for (let x = x0; x < x1; x += 1) {
              const p3 = (x + row) * 3;
              const r = palette[p3];
              const g = palette[p3 + 1];
              const b = palette[p3 + 2];
              if (r === 0 && g === 0 && b === 0) {
                csub[co] = (DEFAULT_COLOR[0] * 255) | 0;
                csub[co + 1] = (DEFAULT_COLOR[1] * 255) | 0;
                csub[co + 2] = (DEFAULT_COLOR[2] * 255) | 0;
              } else {
                csub[co] = (r * 255) | 0;
                csub[co + 1] = (g * 255) | 0;
                csub[co + 2] = (b * 255) | 0;
              }
              csub[co + 3] = 255;
              co += 4;
            }
          }
        }
        cgl.bindTexture(cgl.TEXTURE_3D, chandle);
        cgl.pixelStorei(cgl.UNPACK_ALIGNMENT, 1);
        cgl.texSubImage3D(cgl.TEXTURE_3D, 0, x0, y0, z0, w, h, d, cgl.RGBA, cgl.UNSIGNED_BYTE, csub);
      }
    }

    this.invalidateCoarse(box);
    this.stats.partial += 1;
    this.stats.ms += performance.now() - started;
  }

  // Ноль — безопасная нижняя оценка. Пересчитывать чамфер на каждый штрих
  // бессмысленно: он нужен только чтобы не тащиться через пустоту.
  invalidateCoarse(box) {
    if (!this.coarseTex) return;
    const data = this.coarseTex.image.data;
    const c = COARSE_RES;
    const cell = 2 / c;
    const x0 = Math.max(0, Math.floor((box.min.x + 1) / cell) - 1);
    const y0 = Math.max(0, Math.floor((box.min.y + 1) / cell) - 1);
    const z0 = Math.max(0, Math.floor((box.min.z + 1) / cell) - 1);
    const x1 = Math.min(c, Math.ceil((box.max.x + 1) / cell) + 1);
    const y1 = Math.min(c, Math.ceil((box.max.y + 1) / cell) + 1);
    const z1 = Math.min(c, Math.ceil((box.max.z + 1) / cell) + 1);
    for (let z = z0; z < z1; z += 1) {
      for (let y = y0; y < y1; y += 1) {
        const row = c * y + c * c * z;
        for (let x = x0; x < x1; x += 1) data[x + row] = 0;
      }
    }
    this.coarseTex.needsUpdate = true;
  }

  setVisible(visible) {
    this.mesh.visible = visible;
  }

  disposeTextures() {
    this.valueTex?.dispose();
    this.colorTex?.dispose();
    this.coarseTex?.dispose();
    this.valueTex = null;
    this.colorTex = null;
    this.coarseTex = null;
    this.size = 0;
  }

  dispose() {
    this.disposeTextures();
    this.mesh.geometry.dispose();
    this.material.dispose();
    this.mesh.removeFromParent();
  }
}

// Солнце сцены в мировых координатах. Шейдер переводит его в локальные сам:
// поле живёт в своей системе, и без перевода свет «прилипает» к модели.
const SUN_LOCAL = new THREE.Vector3(0.45, 0.8, 0.38).normalize();
