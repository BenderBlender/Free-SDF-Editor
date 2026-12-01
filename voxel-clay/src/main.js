import * as THREE from 'three';
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js';
import { TransformControls } from 'three/examples/jsm/controls/TransformControls.js';
import { RoomEnvironment } from 'three/examples/jsm/environments/RoomEnvironment.js';
import { brushParams, opMode, PipePath, tubeProfileAt } from './clay.js';
import { setVolumeRenderer } from './sdf-volume.js';
import { blobOp, latheOp, NodeScene, panelOp, stampOps, TUBE_PRESETS, tubeOp } from './scene.js';
import { SkeletonRig } from './rig.js';
import { SpaceMouse } from './spacemouse.js';
import { WacomPen } from './wacom-pen.js';
import { applySkinningToNode } from './skinning.js';
import {
  TEMPLATES, PROPORTIONS, POSE_PRESETS, specFromDescription, weirdCreature,
  normalizeSpec, buildCreatureOps, creatureBones,
} from './creature.js';
import {
  buildCreatureSkin, applyCreaturePose, poseCreatureSkin, resetCreatureSkin,
  disposeCreatureSkin, skinMetrics, attachSculptToBone, reposeSculptOps,
} from './creature-skin.js';

const $ = (id) => document.getElementById(id);
const viewport = $('viewport');
const treeEl = $('tree');
const propertiesEl = $('properties');
const precisionEl = $('precision');
const rigPanelEl = $('rigPanel');
const breadcrumbEl = $('breadcrumb');
const radialEl = $('radial');
const statusEl = $('status');
const pressureBar = $('pressureBar');
const pressureText = $('pressureText');
const deviceText = $('deviceText');
const toolSelect = $('tool');
const orbitTargetSelect = $('orbitTarget');
const curvePresetSelect = $('curvePreset');
const allowMouseSculpt = $('allowMouseSculpt');
const voxelDebugCheckbox = $('voxelDebug');
const skeletonCheckbox = $('skeletonVisible');
const exitZoneButton = $('exitZone');
const hidDiag = $('hidDiag');
const hidWords = $('hidWords');
const pressureChannelSelect = $('pressureChannel');
const layersEl = $('layers');
const addLayerButton = $('addLayer');
const orbitInvert = $('orbitInvert');
const sculptDiag = $('sculptDiag');
const brushRadiusInput = $('brushRadius');
const brushDepthInput = $('brushDepth');
const brushSoftnessInput = $('brushSoftness');
const brushCursorCheckbox = $('brushCursor');
const symmetryXCheckbox = $('symmetryX');
const brushPresetSelect = $('brushPreset');
const savePresetButton = $('savePreset');
const deletePresetButton = $('deletePreset');
const surfaceModeCheckbox = $('surfaceMode');
const brushColorInput = $('brushColor');
const cubeParamsEl = $('cubeParams');
const torusParamsEl = $('torusParams');
const cubeWInput = $('cubeW');
const cubeHInput = $('cubeH');
const cubeDInput = $('cubeD');
const torusRInput = $('torusR');
const torusTInput = $('torusT');
const brushShapeSelect = $('brushShape');
const strokeModeSelect = $('strokeMode');
const tubeStyleSelect = $('tubeStyle');
const tubeStyleRow = $('tubeStyleRow');
const falloffSelect = $('falloff');
const warpModeSelect = $('warpMode');
const spacingInput = $('spacing');
const compressInput = $('compressibility');
const paintRateInput = $('paintRate');
const brushOverlay = $('brushOverlay');
const brushOverlayLabel = $('brushOverlayLabel');

const renderer = new THREE.WebGLRenderer({ antialias: true });
renderer.setPixelRatio(Math.min(window.devicePixelRatio || 1, 2));
renderer.setSize(viewport.clientWidth, viewport.clientHeight);
renderer.outputColorSpace = THREE.SRGBColorSpace;
// Filmic roll-off keeps the lit side from clipping to pure white once the
// environment map adds its own contribution on top of the two lights.
renderer.toneMapping = THREE.ACESFilmicToneMapping;
renderer.toneMappingExposure = 1.0;
viewport.prepend(renderer.domElement);
const canvas = renderer.domElement;
setVolumeRenderer(renderer);

const scene = new THREE.Scene();
scene.background = new THREE.Color(0xe9edf3);
scene.fog = new THREE.Fog(0xe9edf3, 7, 16);

const camera = new THREE.PerspectiveCamera(42, viewport.clientWidth / viewport.clientHeight, 0.01, 100);
camera.position.set(2.6, 1.45, 3.1);

const hemi = new THREE.HemisphereLight(0xffffff, 0xb8c2d2, 0.85);
scene.add(hemi);
const sun = new THREE.DirectionalLight(0xffffff, 1.5);
sun.position.set(3, 5, 4);
scene.add(sun);

// A neutral studio environment is what makes clay read as clay: the soft
// gradient in the reflection gives the surface a gradient from lit to shadowed
// side even on a flat wall, which a single directional light cannot do. It is
// generated in memory, so the build stays asset-free.
const pmrem = new THREE.PMREMGenerator(renderer);
scene.environment = pmrem.fromScene(new RoomEnvironment(), 0.04).texture;
scene.environmentIntensity = 0.5;
pmrem.dispose();

const groundGrid = new THREE.GridHelper(6, 24, 0xc2ccda, 0xd8dee8);
groundGrid.position.y = -0.92;
groundGrid.material.transparent = true;
groundGrid.material.opacity = 0.65;
scene.add(groundGrid);

const nodeScene = new NodeScene(scene);
// The stands rest on the same floor as the grid: a shelf floating 0.9 above the
// visible floor reads as a rendering bug, not as a presentation.
nodeScene.groundY = groundGrid.position.y;
nodeScene.seed();

// ---- Рабочая плоскость ----------------------------------------------------
// У кисти в VR есть глубина: рука ставит штамп в точку пространства. У пера на
// планшете осей только две, поэтому третью приходится задавать явно — плоскостью,
// которая всегда смотрит в камеру. Главное свойство: её не нужно вращать
// отдельно. Повернули вид — плоскость повернулась вместе с ним, как голова в VR.
const workPlane = new THREE.Group();
workPlane.name = 'WorkPlane';
scene.add(workPlane);
const planeGrid = new THREE.GridHelper(4, 16, 0x7f95bb, 0xb9c4d6);
planeGrid.material.transparent = true;
planeGrid.material.opacity = 0.16;
planeGrid.material.depthWrite = false;
// GridHelper лежит в XZ (нормаль +Y). Поворот на 90° вокруг X переводит его в XY,
// то есть нормалью становится +Z — так группа и ориентация плоскости совпадают.
planeGrid.rotation.x = Math.PI / 2;
const planeSheet = new THREE.Mesh(
  new THREE.PlaneGeometry(4, 4),
  new THREE.MeshBasicMaterial({
    color: 0x2f6df6, transparent: true, opacity: 0.02, depthWrite: false, side: THREE.DoubleSide,
  }),
);
planeSheet.name = 'WorkPlaneSheet';
workPlane.add(planeGrid, planeSheet);
workPlane.visible = false;

const planeState = {
  on: true,
  // Точка, через которую проходит плоскость. Ставится в место последнего касания
  // глины, поэтому «глубина рисования» — это глубина, на которой вы работали.
  anchor: new THREE.Vector3(0, 0.12, 0),
  normal: new THREE.Vector3(0, 0, 1),
  locked: false,
  highlight: 0,
};

function planeNormal() {
  if (planeState.locked) return planeState.normal.clone();
  return camera.getWorldDirection(new THREE.Vector3()).negate();
}

function updateWorkPlane() {
  if (!planeState.on) {
    workPlane.visible = false;
    return;
  }
  if (!planeState.locked) planeState.normal.copy(planeNormal());
  workPlane.position.copy(planeState.anchor);
  workPlane.quaternion.setFromUnitVectors(new THREE.Vector3(0, 0, 1), planeState.normal);
  workPlane.visible = true;
  const glow = planeState.highlight;
  planeSheet.material.opacity = 0.02 + glow * 0.08;
  planeGrid.material.opacity = 0.16 + glow * 0.38;
}

function planePointAt(clientX, clientY) {
  const plane = new THREE.Plane().setFromNormalAndCoplanarPoint(planeNormal(), planeState.anchor);
  raycaster.setFromCamera(getPointerNDC(clientX, clientY), camera);
  return raycaster.ray.intersectPlane(plane, new THREE.Vector3());
}

// Глубина плоскости. Не через выбор оси: двигаем по направлению взгляда, то есть
// «ближе/дальше от меня», как рука в VR.
function nudgePlane(step) {
  const direction = camera.getWorldDirection(new THREE.Vector3());
  planeState.anchor.addScaledVector(direction, step);
  updateWorkPlane();
  status(`Плоскость: ${step > 0 ? 'дальше' : 'ближе'} · глубина ${planeState.anchor.distanceTo(camera.position).toFixed(2)}`);
}

function togglePlane() {
  planeState.on = !planeState.on;
  updateWorkPlane();
  const box = $('workPlane');
  if (box) box.checked = planeState.on;
  status(planeState.on ? 'Рабочая плоскость включена' : 'Рабочая плоскость выключена');
}

// ---- Референс-плоскость ----------------------------------------------------
// Метод anymachine начинается с того, что художник меряет по видам: пиксели на
// метр, где пол, где ось стыка. У нас такой опоры не было — картинку держали
// рядом глазами. Здесь она ставится в сцену: плоскость с картинкой, жёстко
// привязанная к мировым осям, с заданной шириной в единицах модели. Ширина —
// это и есть калибровка: поставили 1.8, значит фигура на картинке 1.8 единицы
// в высоту, и все примитивы ставятся уже в её масштабе.
//
// Три правила, без которых это мешает лепить:
//   1. Плоскость не участвует в луче — иначе перо бьётся в неё вместо глины.
//   2. depthWrite выключен: она не заслоняет глину и призраков зоны.
//   3. toneMapped выключен: картинка должна остаться своего цвета, а не
//      выцветать в ACES вместе с глиной.
const REFERENCE_AXES = {
  front: { label: 'спереди', normal: new THREE.Vector3(0, 0, 1), rotation: new THREE.Euler(0, 0, 0), up: new THREE.Vector3(0, 1, 0) },
  side: { label: 'сбоку', normal: new THREE.Vector3(1, 0, 0), rotation: new THREE.Euler(0, Math.PI / 2, 0), up: new THREE.Vector3(0, 1, 0) },
  top: { label: 'сверху', normal: new THREE.Vector3(0, 1, 0), rotation: new THREE.Euler(-Math.PI / 2, 0, 0), up: new THREE.Vector3(0, 0, -1) },
};

const reference = {
  group: new THREE.Group(),
  mesh: null,
  texture: null,
  width: 1,
  height: 1,
  axis: 'front',
  depth: -1.2,
  opacity: 0.6,
  visible: true,
};
reference.group.name = 'Reference';
scene.add(reference.group);

function referenceUpdate() {
  const spec = REFERENCE_AXES[reference.axis] ?? REFERENCE_AXES.front;
  reference.mesh?.rotation.copy(spec.rotation);
  reference.mesh?.scale.set(reference.width, reference.height, 1);
  if (reference.mesh) {
    reference.mesh.position.copy(spec.normal).multiplyScalar(reference.depth);
    reference.mesh.material.opacity = reference.opacity;
  }
  reference.group.visible = reference.visible && Boolean(reference.mesh);
  const clearButton = $('referenceClear');
  if (clearButton) clearButton.hidden = !reference.mesh;
  const loadButton = $('referenceLoad');
  if (loadButton) loadButton.textContent = reference.mesh ? 'Другая картинка' : 'Загрузить картинку';
}

function loadReferenceImage(url, name = '') {
  const texture = new THREE.TextureLoader().load(url, () => {
    const image = texture.image;
    const aspect = image && image.width ? image.height / image.width : 1;
    reference.width = Number($('referenceWidth')?.value) || 1;
    reference.height = reference.width * aspect;
    referenceUpdate();
    status(`Референс: ${image?.width ?? '?'}×${image?.height ?? '?'} px · ${reference.width.toFixed(2)} ед. в ширину`);
  });
  texture.colorSpace = THREE.SRGBColorSpace;
  texture.anisotropy = 4;
  if (reference.texture) reference.texture.dispose();
  reference.texture = texture;

  if (!reference.mesh) {
    const geometry = new THREE.PlaneGeometry(1, 1);
    const material = new THREE.MeshBasicMaterial({
      map: texture,
      transparent: true,
      opacity: reference.opacity,
      depthWrite: false,
      side: THREE.DoubleSide,
      toneMapped: false,
      fog: false,
    });
    reference.mesh = new THREE.Mesh(geometry, material);
    reference.mesh.name = 'ReferencePlane';
    // Перо и мышь не должны попадать в картинку: это подложка, а не деталь.
    reference.mesh.raycast = () => {};
    reference.mesh.userData.noPick = true;
    reference.mesh.renderOrder = -10;
    reference.group.add(reference.mesh);
  } else {
    reference.mesh.material.map = texture;
    reference.mesh.material.needsUpdate = true;
  }
  reference.mesh.name = name ? `ReferencePlane:${name}` : 'ReferencePlane';
  referenceUpdate();
}

function clearReference() {
  if (reference.mesh) {
    reference.group.remove(reference.mesh);
    reference.mesh.geometry.dispose();
    reference.mesh.material.dispose();
    reference.mesh = null;
  }
  if (reference.texture) {
    reference.texture.dispose();
    reference.texture = null;
  }
  referenceUpdate();
}

// Кадр по образцу: камера встаёт на нормаль плоскости и берёт её целиком.
// Это замена «покрути и попади в вид» — вид обязан совпасть с картинкой,
// иначе масштаб, снятый с неё, врёт.
function frameReference() {
  if (!reference.mesh) return status('Референс не загружен');
  const spec = REFERENCE_AXES[reference.axis] ?? REFERENCE_AXES.front;
  const centre = reference.mesh.position.clone();
  const height = Math.max(reference.height, 0.05);
  const distance = (height / 2 / Math.tan(THREE.MathUtils.degToRad(camera.fov / 2))) * 1.12;
  camera.up.copy(spec.up);
  controls.target.copy(centre);
  camera.position.copy(centre).addScaledVector(spec.normal, distance);
  camera.lookAt(centre);
  controls.maxDistance = Math.max(12, distance * 1.6);
  camera.far = Math.max(100, distance + height * 12);
  camera.updateProjectionMatrix();
  controls.update();
  status(`Кадр по образцу: ${spec.label} · ${reference.width.toFixed(2)} × ${reference.height.toFixed(2)} ед.`);
}

const rig = new SkeletonRig(scene, nodeScene);

function applySkin() {
  for (const node of nodeScene.nodes) applySkinningToNode(node, rig);
}

function wireSkinning() {
  for (const node of nodeScene.nodes) {
    node.onGeometryRebuilt = () => applySkinningToNode(node, rig);
  }
  applySkin();
}

wireSkinning();
rig.onPoseChanged = applySkin;

const state = {
  tool: 'clay',
  // Workflow stage, after the VR tutorial: block → form → detail → paint → show.
  stage: 'block',
  curvePreset: 'organic',
  orbitTarget: 'camera',
  allowMouseSculpt: false,
  showDebug: false,
  precisionMode: false,
  stroke: null,
  // Shift на нажатии: штрих идёт по плоскости, даже если под пером чужая глина.
  forcePlane: false,
  tubeDraft: null,
  latheProfileIndex: 0,
  stampKind: 'gear',
  lastPressure: 0,
  rawPressure: null,
  lastDevice: 'Мышь / клавиатура',
  brushRadius: 1,
  brushDepth: 1,
  brushSoftness: 0.65,
  brushShape: 'sphere',
  strokeMode: 'direct',
  // Falloff and spacing come straight from Modeler's brush panel: the same
  // radius with a different curve is a different tool (a sharp step carves a
  // panel line, a smooth one swells a form), so these are per-stroke settings.
  falloff: 'smooth',
  spacing: 0.35,
  warpMode: 'drag',
  compressibility: 0.5,
  paintRate: 0.55,
  symmetryX: false,
  symmetryY: false,
  symmetryZ: false,
  selectedOpId: null,
  // Стиль трубки для пера: сплайн (органика) или труба (отводы и муфты).
  tubeStyle: 'spline',
  surfaceMode: false,
  brushColor: '#b7c0cc',
  cubeW: 1,
  cubeH: 1,
  cubeD: 1,
  torusR: 0.75,
  torusT: 0.25,
  sculptLog: null,
  lastPointer: null,
  // Gizmo, after Substance 3D Modeler: handles are only shown when a transform
  // mode is on, so a pen stroke never grabs an axis by accident.
  gizmoMode: null,
  gizmoSpace: 'local',
  gizmoTarget: 'node',
  hoverNodeId: null,
  altNav: null,
};

const BRUSH_PRESETS = {
  clayRound: { tool: 'clay', shape: 'sphere', radius: 1, depth: 1, softness: 0.65, stroke: 'direct', color: '#b7c0cc' },
  clayBlock: { tool: 'clay', shape: 'cube', radius: 0.9, depth: 1.1, softness: 0.35, stroke: 'direct', color: '#b7c0cc' },
  clayRing: { tool: 'clay', shape: 'torus', radius: 1, depth: 0.9, softness: 0.5, stroke: 'direct', color: '#b7c0cc' },
  carve: { tool: 'carve', shape: 'sphere', radius: 0.8, depth: 1.3, softness: 0.4, stroke: 'direct', color: '#e8863c' },
  smooth: { tool: 'smooth', shape: 'sphere', radius: 1.2, depth: 0.7, softness: 0.9, stroke: 'lazy', color: '#45b98a' },
  inflate: { tool: 'inflate', shape: 'sphere', radius: 1, depth: 0.8, softness: 0.7, stroke: 'direct', color: '#2f6df6' },
  detail: { tool: 'clay', shape: 'sphere', radius: 0.45, depth: 1.4, softness: 0.2, stroke: 'steady', color: '#b7c0cc' },
  hardSurface: { tool: 'clay', shape: 'cube', radius: 0.75, depth: 1.5, softness: 0.1, stroke: 'direct', color: '#9aa6b4' },
};

function loadCustomPresets() {
  try {
    return JSON.parse(localStorage.getItem('voxelClayBrushPresets') || '{}');
  } catch {
    return {};
  }
}

function allPresets() {
  return { ...BRUSH_PRESETS, ...loadCustomPresets() };
}

// The slider is a multiplier (0.3–2.5), while the stamp radius is clamped to
// 0.46 of the node. Showing the resulting size removes the "why is the brush
// bigger/smaller than the slider says" confusion.
function updateRadiusFact() {
  const el = $('brushRadiusFact');
  if (!el) return;
  const base = brushParams(0.7, state.curvePreset);
  const actual = THREE.MathUtils.clamp(base.radius * state.brushRadius, 0.035, 0.46);
  el.textContent = `≈${actual.toFixed(2)} узла`;
  // A stamp wider than a third of the node swallows whole details and reads as
  // "the model inflates into a sausage". Say so before the stroke, not after.
  const coarse = actual >= 0.34;
  el.classList.toggle('warn', coarse);
  el.title = coarse
    ? 'Крупный штамп: детали тоньше этого радиуса сглаживаются. Для проработки войдите в зону и уменьшите радиус'
    : 'Фактический радиус штампа в координатах узла (с учётом давления и ограничения объёма)';
}

function syncBrushUI() {
  brushShapeSelect.value = state.brushShape;
  strokeModeSelect.value = state.strokeMode;
  if (tubeStyleSelect) tubeStyleSelect.value = state.tubeStyle;
  falloffSelect.value = state.falloff;
  warpModeSelect.value = state.warpMode;
  spacingInput.value = String(state.spacing);
  compressInput.value = String(state.compressibility);
  paintRateInput.value = String(state.paintRate);
  brushRadiusInput.value = String(state.brushRadius);
  brushDepthInput.value = String(state.brushDepth);
  brushSoftnessInput.value = String(state.brushSoftness);
  brushColorInput.value = state.brushColor;
  cubeWInput.value = String(state.cubeW);
  cubeHInput.value = String(state.cubeH);
  cubeDInput.value = String(state.cubeD);
  torusRInput.value = String(state.torusR);
  torusTInput.value = String(state.torusT);
  $('brushRadiusValue').textContent = state.brushRadius.toFixed(2);
  updateRadiusFact();
  $('brushDepthValue').textContent = state.brushDepth.toFixed(2);
  $('brushSoftnessValue').textContent = state.brushSoftness.toFixed(2);
  $('spacingValue').textContent = state.spacing.toFixed(2);
  $('compressValue').textContent = state.compressibility.toFixed(2);
  $('paintRateValue').textContent = state.paintRate.toFixed(2);
  $('cubeWValue').textContent = state.cubeW.toFixed(2);
  $('cubeHValue').textContent = state.cubeH.toFixed(2);
  $('cubeDValue').textContent = state.cubeD.toFixed(2);
  $('torusRValue').textContent = state.torusR.toFixed(2);
  $('torusTValue').textContent = state.torusT.toFixed(2);
  cubeParamsEl.hidden = state.brushShape !== 'cube';
  torusParamsEl.hidden = state.brushShape !== 'torus';
  // Only the rows that change anything for the current tool are shown: a panel
  // of nine dead sliders is how a sculpting app starts feeling like a cockpit.
  const warpTool = state.tool === 'warp' || state.tool === 'elastic';
  $('warpRow').hidden = !warpTool;
  $('compressRow').hidden = state.tool !== 'elastic';
  $('paintRow').hidden = state.tool !== 'paint';
  // Стиль имеет смысл только у трубки: у кисти нет ни отводов, ни муфт.
  if (tubeStyleRow) tubeStyleRow.hidden = state.tool !== 'tube';
}

function applyBrushPreset(name) {
  const preset = allPresets()[name];
  if (!preset) return;
  setTool(preset.tool || 'clay');
  state.brushShape = preset.shape || 'sphere';
  state.brushRadius = preset.radius ?? 1;
  state.brushDepth = preset.depth ?? 1;
  state.brushSoftness = preset.softness ?? 0.65;
  state.strokeMode = preset.stroke || 'direct';
  state.brushColor = preset.color || '#b7c0cc';
  syncBrushUI();
  status(`Пресет: ${name}`);
}

function refreshPresetOptions() {
  const custom = loadCustomPresets();
  const current = brushPresetSelect.value;
  for (const option of [...brushPresetSelect.querySelectorAll('option[data-custom]')]) option.remove();
  for (const name of Object.keys(custom)) {
    const option = document.createElement('option');
    option.value = name;
    option.textContent = name;
    option.dataset.custom = '1';
    brushPresetSelect.appendChild(option);
  }
  brushPresetSelect.value = current;
}

// After a custom preset is deleted the select would keep an empty value and the
// panel would claim no preset is active while the brush still uses its settings.
// Fall back to whichever preset matches the current state, else the default.
function matchingPresetName() {
  const presets = allPresets();
  const near = (a, b) => Math.abs((a ?? 0) - (b ?? 0)) < 1e-6;
  for (const [name, preset] of Object.entries(presets)) {
    if ((preset.tool || 'clay') !== state.tool) continue;
    if ((preset.shape || 'sphere') !== state.brushShape) continue;
    if (!near(preset.radius ?? 1, state.brushRadius)) continue;
    if (!near(preset.depth ?? 1, state.brushDepth)) continue;
    if (!near(preset.softness ?? 0.65, state.brushSoftness)) continue;
    if ((preset.stroke || 'direct') !== state.strokeMode) continue;
    return name;
  }
  return 'clayRound';
}

const raycaster = new THREE.Raycaster();
const pointerNDC = new THREE.Vector2();
const dirtyNodes = new Set();
// Узлы, которым на отпускании пера нужна только печать поля, без реплея стека.
const sealNodes = new Set();
// Выше этого разрешения живой штрих считается на грубой сетке: 154³ — это
// уже 30 мс только на полигонизацию, а смена сетки выбрасывает буфер и требует
// полного реплея. До 96 (сетка 115, замер 41 fps) узлы рисуются в своём
// качестве — переключать сетку ради 15 fps не стоит потери детали.
const LIVE_CAP_LIMIT = 96;
const LIVE_CAP_RESOLUTION = 56;
let refineTimer = null;
const history = [];
let historyIndex = -1;
let selectionHelper = null;
let statusTimer = null;

const brushCursor = new THREE.Group();
brushCursor.name = 'BrushCursor';
brushCursor.renderOrder = 999;
const brushRing = new THREE.Mesh(
  new THREE.RingGeometry(0.88, 1, 48),
  new THREE.MeshBasicMaterial({ color: 0x2f6df6, side: THREE.DoubleSide, transparent: true, opacity: 0.95, depthTest: false }),
);
const brushDisc = new THREE.Mesh(
  new THREE.CircleGeometry(0.88, 48),
  new THREE.MeshBasicMaterial({ color: 0x2f6df6, side: THREE.DoubleSide, transparent: true, opacity: 0.14, depthTest: false }),
);
const brushSquare = new THREE.Mesh(
  new THREE.RingGeometry(0.86, 1, 4),
  new THREE.MeshBasicMaterial({ color: 0x2f6df6, side: THREE.DoubleSide, transparent: true, opacity: 0.95, depthTest: false }),
);
brushSquare.rotation.z = Math.PI / 4;
const brushTorus = new THREE.Mesh(
  new THREE.TorusGeometry(0.72, 0.1, 8, 48),
  new THREE.MeshBasicMaterial({ color: 0x2f6df6, side: THREE.DoubleSide, transparent: true, opacity: 0.9, depthTest: false }),
);
const brushStem = new THREE.Mesh(
  new THREE.CylinderGeometry(1, 1, 1, 8),
  new THREE.MeshBasicMaterial({ color: 0x2f6df6, transparent: true, opacity: 0.55, depthTest: false }),
);
// The handle points along the stamp axis (local +Z = surface normal).
brushStem.rotation.x = Math.PI / 2;
brushCursor.add(brushDisc, brushRing, brushSquare, brushTorus, brushStem);
brushCursor.visible = false;
scene.add(brushCursor);
const cursorZ = new THREE.Vector3(0, 0, 1);

function cloneJSON(value) {
  return JSON.parse(JSON.stringify(value));
}

function commitHistory() {
  const snapshot = cloneJSON(nodeScene.serialize());
  // Skip no-op commits: pointer handlers fire on every stroke phase, and a
  // duplicated snapshot makes the first Undo presses look broken.
  if (historyIndex >= 0 && JSON.stringify(history[historyIndex]) === JSON.stringify(snapshot)) return;
  history.splice(historyIndex + 1);
  history.push(snapshot);
  if (history.length > 40) history.shift();
  historyIndex = history.length - 1;
}

function restoreHistory() {
  const snapshot = history[historyIndex];
  if (!snapshot) return;
  // deserialize recreates node objects, so the selection has to be passed by id
  // or the tree and the properties panel jump to another node after each undo.
  nodeScene.deserialize(cloneJSON(snapshot), nodeScene.selectedNode?.id ?? null);
  // Rebuild only the skeleton visuals. The rig is not part of the clay history,
  // and wiping rig.bones here killed posing after the first Undo.
  rig.buildVisuals();
  wireSkinning();
  refreshAll();
}

function undo() {
  if (historyIndex <= 0) return status('Нечего отменять');
  historyIndex -= 1;
  restoreHistory();
  status('Отменено');
}

function redo() {
  if (historyIndex >= history.length - 1) return status('Нечего повторять');
  historyIndex += 1;
  restoreHistory();
  status('Повторено');
}

function status(message) {
  statusEl.textContent = message;
  statusEl.classList.add('show');
  clearTimeout(statusTimer);
  statusTimer = setTimeout(() => statusEl.classList.remove('show'), 1800);
}

function downloadBlob(blob, filename) {
  const url = URL.createObjectURL(blob);
  const link = document.createElement('a');
  link.href = url;
  link.download = filename;
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function markDirty(node) {
  dirtyNodes.add(node);
}

function requestNodeRebuild(node) {
  if (!node) return;
  // Лепка поверх скина должна помнить кость: иначе мазок остаётся в старом
  // месте при первом же повороте ветки.
  if (node.creatureSkin && creatureSpec) {
    for (const op of node.ops) attachSculptToBone(node.creatureSkin, creatureSpec, op);
  }
  syncTwins(node);
  markDirty(node);
}

// Зеркальные копии — производные от родителя.
//
// Симметрия ставила пару красиво, но через минуту правок половины расходились:
// поправил радиус на одной стороне — на другой остался старый. Копия не должна
// быть независимой операцией, она должна пересчитываться. Отражение — это
// `mirrorOp` родителя по той же оси, что записана в копии.
function syncTwins(node) {
  if (!node || !node.ops || node.ops.length < 2) return;
  const byId = new Map();
  for (const op of node.ops) byId.set(op.id, op);
  for (const twin of node.ops) {
    if (!twin.mirrorOf) continue;
    const parent = byId.get(twin.mirrorOf);
    if (!parent || parent.mirrorOf) continue;
    const axis = twin.mirrorAxis || 'x';
    const fresh = mirrorOp(parent, axis);
    if (!fresh) continue;
    Object.assign(twin, fresh, { id: twin.id, mirrorOf: parent.id, mirrorAxis: axis });
  }
}

// Уточнение крупного узла после паузы. Полная сетка для res 96 — это 115³,
// ~220 мс реплея: один раз, когда перо уже лежит, вместо рывка на отпускании.
function scheduleRefine(node) {
  if (refineTimer) clearTimeout(refineTimer);
  refineTimer = setTimeout(() => {
    refineTimer = null;
    if (state.stroke) return;
    requestNodeRebuild(node);
  }, 260);
}

function getPointerNDC(clientX, clientY) {
  const rect = canvas.getBoundingClientRect();
  pointerNDC.set(
    ((clientX - rect.left) / rect.width) * 2 - 1,
    -((clientY - rect.top) / rect.height) * 2 + 1,
  );
  return pointerNDC;
}

function raycastNode(clientX, clientY) {
  raycaster.setFromCamera(getPointerNDC(clientX, clientY), camera);
  const candidates = nodeScene.nodes
    // Ghosted ancestors are context only: letting them catch the ray would put
    // the stroke on the body instead of the detail being sculpted.
    .filter((n) => n.group.visible && n.sparse.group.visible && !n.ghosted);
  let best = null;
  for (const node of candidates) {
    const hit = node.sparse.raycast(raycaster.ray);
    if (hit && (!best || hit.distance < best.distance)) best = { node, hit };
  }
  if (!best) return null;
  return {
    node: best.node,
    point: best.hit.point,
    world: best.hit.point,
    normal: best.hit.normal,
    distance: best.hit.distance,
  };
}

function sculptPoint(clientX, clientY, nodeHint) {
  // Shift — рисовать строго по плоскости. Иначе новую деталь нельзя поставить
  // за уже стоящей глиной: луч упирается в неё и штрих уходит на чужую форму.
  const hit = state.forcePlane ? null : raycastNode(clientX, clientY);
  if (hit?.node && (!nodeScene.activeZone || hit.node === nodeScene.activeZone)) {
    return {
      node: hit.node,
      point: hit.node.worldToLocal(hit.point.clone()),
      world: hit.world,
      normal: hit.normal,
    };
  }

  // Shift: луч игнорируется, значит и подсвеченный узел под курсором — тоже.
  // Иначе штрих по плоскости в пустоте уезжает в соседнюю деталь, чей объём
  // случайно накрыл точку: подсветка берётся из луч-теста, а он в этом режиме
  // как раз и отключён. Именно это ломало две опоры из четырёх у агента —
  // те, что проецируются ближе к центру экрана, где луч попадает в корпус.
  const target = nodeScene.activeZone
    || (state.forcePlane ? null : nodeHint)
    || nodeScene.selectedNode;
  if (!planeState.on) return null;
  const planePoint = planePointAt(clientX, clientY);
  if (!planePoint) return null;
  const normal = planeNormal();
  if (target && target.type !== 'group') {
    const local = target.worldToLocal(planePoint.clone());
    // За пределы поля узла не лепим: там штампа просто нет, а не «обрежется».
    if (Math.max(Math.abs(local.x), Math.abs(local.y), Math.abs(local.z)) <= 1.05) {
      return {
        node: target,
        point: local,
        world: planePoint,
        normal,
        onPlane: true,
      };
    }
  }
  // Точка на плоскости, но ни в одном узле. Возвращаем её без узла: вызывающий
  // сам решит, создавать ли под неё новую деталь (в VR глина в воздухе просто
  // появляется — здесь её надо куда-то положить).
  return {
    node: null,
    point: null,
    world: planePoint,
    normal,
    onPlane: true,
    needsNode: true,
  };
}

// Курсор пересчитывался каждый кадр, а это райкаст по всем мешам сцены
// (сотни тысяч треугольников) — самый дорогой вызов в покое. Пересчитываем
// только когда действительно что-то изменилось: указатель, камера, геометрия
// или параметры кисти.
let cursorCache = { sig: '', rebuilds: -1 };
let rebuildCounter = 0;

function updateBrushCursor(clientX, clientY, pressure) {
  const hide = () => {
    brushCursor.visible = false;
    brushOverlay.hidden = true;
    cursorCache.sig = '';
  };
  if (!brushCursorCheckbox.checked) return hide();
  const sculptTools = new Set([
    'clay', 'carve', 'smooth', 'inflate', 'warp', 'elastic', 'crease', 'buildup', 'paint',
  ]);
  if (!sculptTools.has(state.tool) || clientX == null || clientY == null) return hide();

  const sig = [
    clientX, clientY, pressure,
    state.tool, state.brushShape, state.brushRadius.toFixed(3), state.brushDepth.toFixed(3),
    state.brushSoftness.toFixed(3), state.warpMode, state.brushColor,
    camera.matrixWorld.elements.join(','),
    nodeScene.selectedNode?.id, nodeScene.activeZone?.id,
    planeState.anchor.toArray().map((v) => v.toFixed(3)).join(','),
    planeState.on ? 1 : 0,
  ].join('|');
  if (sig === cursorCache.sig && cursorCache.rebuilds === rebuildCounter) return;
  cursorCache = { sig, rebuilds: rebuildCounter };

  const sampled = sculptPoint(clientX, clientY, currentNodeForSculpt());
  if (!sampled) return hide();
  // Плоскость подсвечивается, когда перо на ней, а не на глине: это единственный
  // сигнал «сейчас я рисую в пустоте».
  planeState.highlight = sampled.onPlane ? 1 : 0;

  const p = pressure ?? state.lastPressure ?? 0.5;
  const brush = effectiveBrush(p);
  const fittedRadius = sampled.node ? fitStamp(sampled.point, brush.radius).radius : brush.radius;
  const worldScale = sampled.node
    ? (sampled.node.group.getWorldScale(new THREE.Vector3()).x || 1)
    : 1;
  const worldRadius = Math.max(0.001, fittedRadius * worldScale);

  brushCursor.visible = true;
  brushCursor.position.copy(sampled.world || sampled.point);
  brushCursor.quaternion.setFromUnitVectors(cursorZ, sampled.normal.clone().normalize());
  const isCube = state.brushShape === 'cube';
  const isTorus = state.brushShape === 'torus';
  // Swept shapes (capsule / cylinder / gouge) are a chain of spheres along the
  // brush axis, so the cursor has to show that length — a flat ring would let
  // the user aim at the wrong place and cut past the stroke.
  const sweptHeight = state.brushShape === 'capsule'
    ? 1.6
    : state.brushShape === 'cylinder'
      ? 2.0
      : state.brushShape === 'gouge'
        ? 2.2
        : 0;
  const isSwept = sweptHeight > 0;
  brushRing.visible = !isCube && !isTorus;
  brushSquare.visible = isCube;
  brushTorus.visible = isTorus;
  brushDisc.visible = !isTorus && !isSwept;
  brushRing.scale.setScalar(worldRadius);
  brushSquare.scale.setScalar(worldRadius * 0.95);
  brushTorus.scale.setScalar(worldRadius * 1.25);
  brushDisc.scale.setScalar(worldRadius * (0.35 + 0.65 * state.brushSoftness));

  const TOOL_COLORS = {
    carve: 0xe8863c,
    crease: 0xe2552f,
    smooth: 0x45b98a,
    warp: 0x8b5cf6,
    elastic: 0x8b5cf6,
    buildup: 0x14b8a6,
    paint: new THREE.Color(state.brushColor).getHex(),
  };
  const color = TOOL_COLORS[state.tool] ?? 0x2f6df6;
  const cssColor = `#${color.toString(16).padStart(6, '0')}`;
  for (const part of [brushRing, brushDisc, brushSquare, brushTorus, brushStem]) part.material.color.setHex(color);
  brushDisc.material.opacity = 0.08 + 0.22 * Math.min(1, brush.strengthFactor / 2);
  // Handle stays proportional to the brush: length follows depth, radius is a
  // thin fraction of the stamp so it reads as a tool axis, not a floating stick.
  // For swept shapes the same cylinder becomes the body of the capsule, centred
  // on the stamp instead of sticking out of it.
  const stemLength = isSwept
    ? worldRadius * sweptHeight
    : worldRadius * (0.9 + 0.7 * state.brushDepth);
  const stemRadius = isSwept
    ? Math.max(0.0035, worldRadius * 0.92)
    : Math.max(0.0035, worldRadius * 0.09);
  brushStem.scale.set(stemRadius, stemLength, stemRadius);
  brushStem.position.set(0, 0, isSwept ? 0 : stemLength * 0.5);
  brushStem.material.opacity = isSwept ? 0.28 : 0.55;

  const rect = viewport.getBoundingClientRect();
  const focal = canvas.clientHeight / (2 * Math.tan(THREE.MathUtils.degToRad(camera.fov) / 2));
  const distance = Math.max(0.05, camera.position.distanceTo(sampled.world || sampled.point));
  const radiusPx = THREE.MathUtils.clamp((worldRadius / distance) * focal, 7, 180);
  brushOverlay.hidden = false;
  const localX = clientX - rect.left;
  const localY = clientY - rect.top;
  brushOverlay.style.left = `${THREE.MathUtils.clamp(localX, radiusPx, Math.max(radiusPx, rect.width - radiusPx))}px`;
  brushOverlay.style.top = `${THREE.MathUtils.clamp(localY, radiusPx, Math.max(radiusPx, rect.height - radiusPx))}px`;
  brushOverlay.style.width = `${radiusPx * 2}px`;
  brushOverlay.style.height = `${radiusPx * 2}px`;
  brushOverlay.style.borderColor = cssColor;
  brushOverlay.style.borderRadius = isCube ? '6px' : '50%';
  brushOverlay.style.boxShadow = `0 0 0 1px rgba(255,255,255,0.9), 0 0 12px ${cssColor}80`;
  // The label names what the stroke will actually do: for a warp the drag mode
  // matters more than the stamp shape, and for paint the rate matters more than
  // the depth.
  let label;
  if (!sampled.node) {
    label = `новая деталь · r~${fittedRadius.toFixed(2)} · пустота`;
  } else if (state.tool === 'warp' || state.tool === 'elastic') {
    label = `${state.warpMode} · r~${fittedRadius.toFixed(2)} · ${
      state.tool === 'elastic' ? `сжатие ${state.compressibility.toFixed(2)}` : `сила ${state.brushDepth.toFixed(2)}`
    }`;
  } else if (state.tool === 'paint') {
    label = `paint · r~${fittedRadius.toFixed(2)} · ${cssColor} · ${state.paintRate.toFixed(2)}`;
  } else {
    label = `${state.brushShape} · r~${fittedRadius.toFixed(2)} · d ${state.brushDepth.toFixed(2)} · p ${p.toFixed(2)}`;
  }
  brushOverlayLabel.textContent = label;
}

function translationFrame(point) {
  const matrix = new THREE.Matrix4();
  matrix.makeTranslation(point.x, point.y, point.z);
  return matrix;
}

function brushFrame(point, normal = null, tilt = null) {
  const quaternion = new THREE.Quaternion();
  if (normal) quaternion.setFromUnitVectors(cursorZ, normal.clone().normalize());
  if (tilt && (tilt.x || tilt.y || tilt.twist)) {
    const euler = new THREE.Euler(
      THREE.MathUtils.degToRad(tilt.y || 0),
      THREE.MathUtils.degToRad(tilt.x || 0),
      THREE.MathUtils.degToRad(tilt.twist || 0),
      'XYZ',
    );
    quaternion.multiply(new THREE.Quaternion().setFromEuler(euler));
  }
  const matrix = new THREE.Matrix4().makeRotationFromQuaternion(quaternion);
  matrix.setPosition(point);
  return matrix;
}

function eventSamples(event) {
  const coalesced = event.getCoalescedEvents?.();
  return coalesced?.length ? coalesced : [event];
}

function readPressure(event) {
  const samples = eventSamples(event);
  let pressure = Math.max(event.pressure || 0, ...samples.map((sample) => sample.pressure || 0));
  if (pressure <= 0 && event.buttons) pressure = 0.62;
  if (state.rawPressure !== null) pressure = Math.max(pressure, state.rawPressure);
  return THREE.MathUtils.clamp(pressure, 0, 1);
}

function currentNodeForSculpt() {
  return nodeScene.activeZone || nodeScene.selectedNode;
}

// Sculpting follows the surface under the cursor (direct manipulation), so keep
// the hierarchy in sync: otherwise a selected node in the tree and the node that
// actually receives the stroke disagree and the UI looks broken.
function focusNodeUnderPointer(event) {
  // В режиме «только плоскость» под пером ничего не выбираем: иначе Shift-штрих
  // в пустоте перехватывает соседняя деталь, чей объём оказался под лучом.
  if (nodeScene.activeZone || state.forcePlane) return;
  const hit = raycastNode(event.clientX, event.clientY);
  if (!hit?.node || hit.node === nodeScene.selectedNode) return;
  nodeScene.setSelected(hit.node);
  refreshTree();
  status(`Активный узел: ${hit.node.name}`);
}

function effectiveBrush(pressure) {
  const base = brushParams(pressure, state.curvePreset);
  return {
    radius: THREE.MathUtils.clamp(base.radius * state.brushRadius, 0.035, 0.46),
    strengthFactor: THREE.MathUtils.clamp(base.strengthFactor * state.brushDepth, 0.05, 2.4),
  };
}

// A node's field is larger than its cube (-1.2..1.2, see FIELD_EXTENT). A stamp
// whose kernel reaches past that box gets clipped by marching cubes, which shows
// up as an open rim in the shell. Shrink the brush so the whole kernel stays
// inside the node volume.
// Marching cubes skips the outer cell layer of its grid, so the visible surface
// must stop ~2 cells short of the field edge: the limit is 1.08 of the node's
// 1.2 half-extent (0.9 of the grid), which keeps a real margin instead of
// landing exactly on the last polygonisable cell.
const FIELD_LIMIT = 1.08;

// How far the *visible* surface of a stamp lands from its centre, per unit of
// brush radius. Sphere kernels stop at ~0.74 r (iso surface inside the reach);
// a cube stamp is radius * 1.6 wide, so it reaches further and needs its own
// factor. Without this the cube brush kept cutting the shell at the field edge.
function stampReachFactor() {
  if (state.surfaceMode) {
    // Thin patch: full width in-plane, a fraction of the radius along the normal.
    const s = 1.6;
    return Math.max(s * state.cubeW, s * state.cubeH, 0.35) * 0.5 * 1.55;
  }
  if (state.brushShape === 'cube') {
    const s = 1.6;
    return Math.max(s * state.cubeW, s * state.cubeH, s * state.cubeD) * 0.5 * 1.55;
  }
  if (state.brushShape === 'torus') {
    return (state.torusR + state.torusT) * 1.55;
  }
  // A swept shape reaches half its height along the brush axis on top of the
  // radius, so it clips the field edge earlier than a ball of the same radius.
  // Capsule height is 1.6 r, gouge is 2.2 r (see applySwept / applyGouge).
  if (state.brushShape === 'capsule' || state.brushShape === 'cylinder') {
    return 1.45;
  }
  if (state.brushShape === 'gouge') {
    return 1.6;
  }
  return 0.78;
}

function fitStamp(localPoint, radius) {
  const factor = stampReachFactor();
  // A stamp bigger than the volume can never fit: cap it to the volume first.
  const need = Math.min(radius * factor, FIELD_LIMIT * 0.98);
  const limit = FIELD_LIMIT - need;
  const point = localPoint.clone();
  let moved = false;
  // Slide the stamp inward instead of shrinking it: a brush that collapses from
  // 0.46 to 0.02 mid-stroke reads as "the pen stopped working". Sliding keeps
  // the stroke size and just refuses to grow the shell past the volume.
  for (const axis of ['x', 'y', 'z']) {
    if (Math.abs(point[axis]) > limit) {
      point[axis] = Math.sign(point[axis] || 1) * Math.max(limit, 0);
      moved = true;
    }
  }
  return { point, radius: need / factor, moved };
}

function makeBrushOp(node, localPoint, pressure, normal = null, tilt = null) {
  const brush = effectiveBrush(pressure);
  const fit = fitStamp(localPoint, brush.radius);
  const radius = fit.radius;
  if (radius < 0.02) return null;
  const { strengthFactor } = brush;
  const frame = brushFrame(fit.point, normal, tilt);
  const base = {
    id: `op${Date.now().toString(36)}${Math.floor(Math.random() * 1000)}`,
    frame,
    radius,
    strengthFactor,
    hardness: THREE.MathUtils.clamp(1 - state.brushSoftness, 0.05, 1),
    pressure,
    color: state.brushColor,
    layerId: node.activeLayerId || 'base',
    edge: fit.moved,
    curve: state.falloff,
  };

  switch (state.tool) {
    case 'clay':
    case 'carve': {
      const sign = state.tool === 'carve' ? -1 : 1;
      const power = state.tool === 'carve' ? strengthFactor * 1.15 : strengthFactor;
      if (state.surfaceMode) {
        const s = radius * 1.6;
        return {
          ...base,
          type: 'box',
          sign,
          strengthFactor: power,
          size: { w: s * state.cubeW, h: s * state.cubeH, d: Math.max(0.02, radius * 0.35) },
        };
      }
      if (state.brushShape === 'cube') {
        const s = radius * 1.6;
        return {
          ...base,
          type: 'box',
          sign,
          strengthFactor: power,
          size: { w: s * state.cubeW, h: s * state.cubeH, d: s * state.cubeD },
        };
      }
      if (state.brushShape === 'torus') {
        return {
          ...base,
          type: 'torus',
          sign,
          strengthFactor: power,
          majorRadius: radius * state.torusR,
          minorRadius: radius * state.torusT,
        };
      }
      // Swept shapes: a chain of spheres along the brush axis. Modeler builds
      // these from a swept profile; for an SDF a chain is the same form.
      if (state.brushShape === 'capsule' || state.brushShape === 'cylinder') {
        return {
          ...base,
          type: state.brushShape,
          sign,
          strengthFactor: power,
          center: new THREE.Vector3(),
          height: radius * (state.brushShape === 'cylinder' ? 2.0 : 1.6),
          taper: state.brushShape === 'cylinder' ? 0 : 0.15,
        };
      }
      if (state.brushShape === 'gouge') {
        return {
          ...base,
          type: 'gouge',
          sign,
          strengthFactor: power,
          center: new THREE.Vector3(),
          height: radius * 2.2,
        };
      }
      return { ...base, type: 'blob', sign, strengthFactor: power, center: new THREE.Vector3() };
    }
    case 'smooth':
      return { ...base, type: 'smooth', sign: 1, center: new THREE.Vector3(), strengthFactor: 0.72 };
    case 'inflate':
      return { ...base, type: 'inflate', sign: 1, center: new THREE.Vector3(), strengthFactor: 0.55 * strengthFactor };
    // Flatten, after Medium's sanding disk: a flat disk pressed onto the clay
    // along the surface normal. Bumps above the disk get ground down, hollows
    // below it get filled — the fastest way to square off a biomechanical
    // surface without a boolean.
    //
    // Диск ставится не в точку удара, а чуть внутрь по нормали: касательная
    // плоскость к выпуклой поверхности лежит снаружи, и диск, поставленный
    // ровно на поверхность, не срезал бы ничего — весь бугор оказался бы под
    // ним. Глубина берётся тем же ползунком, что у остальных кистей.
    case 'flatten': {
      const sink = radius * THREE.MathUtils.clamp(state.brushDepth * 0.3, 0.05, 0.9);
      const anchor = normal
        ? fit.point.clone().addScaledVector(new THREE.Vector3(normal.x, normal.y, normal.z).normalize(), -sink)
        : fit.point.clone();
      return {
        ...base,
        frame: brushFrame(anchor, normal, tilt),
        type: 'flatten',
        sign: 1,
        center: new THREE.Vector3(),
        strengthFactor: 0.85 * strengthFactor,
        thickness: radius * 0.45,
      };
    }
    // Crease, after Modeler: a narrow, hard-edged cut. Built as a gouge rather
    // than a small ball so the channel keeps its width along the stroke instead
    // of tapering to a row of pits.
    case 'crease':
      return {
        ...base,
        type: 'gouge',
        sign: -1,
        center: new THREE.Vector3(),
        height: radius * 1.2,
        strengthFactor: strengthFactor * 1.35,
        hardness: Math.max(base.hardness, 0.8),
        curve: state.falloff === 'smooth' ? 'sharp' : state.falloff,
      };
    // Buildup: clay layered onto the existing shell, not dropped as a ball. The
    // difference shows on a curved surface — a ball bulges, a buildup thickens.
    case 'buildup':
      return {
        ...base,
        type: 'buildup',
        sign: 1,
        center: new THREE.Vector3(),
        strengthFactor: 0.55 * strengthFactor,
        colorIntensity: 0.35,
      };
    // Paint touches colour only, so it is safe to run with any brush shape.
    case 'paint':
      return {
        ...base,
        type: 'paint',
        sign: 1,
        center: new THREE.Vector3(),
        rate: state.paintRate,
        strengthFactor: 1,
      };
    case 'warp':
    case 'elastic':
      // The deformation itself is assembled in pushWarpOp, which knows the
      // previous point of the stroke and therefore the drag vector.
      return null;
    default:
      return null;
  }
}

// Warp is the one brush that needs the stroke's history: the drag vector is the
// difference between this sample and the previous one, so the op cannot be built
// from a single point.
//
// Drag appends one op per sample: each op advects the clay a little further
// along the path, which is what makes the form follow the pen.
// Twist and Scale instead *accumulate into a single op*. Chaining them was
// wrong twice over — each op rotated by a fraction of a degree (invisible), and
// the fractions compounded into a full turn at the end of the stroke.
function pushWarpOp(node, local, pressure, normal, tilt) {
  const previous = state.stroke?.warpPoint;
  if (state.stroke) state.stroke.warpPoint = local.clone();
  if (!previous) return 0;
  const delta = local.clone().sub(previous);
  if (delta.length() < 0.0015) return 0;
  const brush = effectiveBrush(pressure);
  const fit = fitStamp(local, brush.radius);
  const radius = fit.radius;
  if (radius < 0.02) return 0;
  const mode = state.warpMode;
  // Twisting around the surface normal is a no-op on a locally flat wall: a
  // solid half-space rotated about its own normal is the same half-space. The
  // view axis is what the user actually sees rotate, so that is the axis the
  // twist uses — converted into node space, where the kernel resamples.
  const viewAxis = () => {
    const dir = camera.getWorldDirection(new THREE.Vector3());
    const q = node.group.getWorldQuaternion(new THREE.Quaternion()).invert();
    return dir.applyQuaternion(q).normalize();
  };

  if (mode === 'twist' || mode === 'scale') {
    const existing = state.stroke?.warpOpId
      ? node.ops.find((op) => op.id === state.stroke.warpOpId)
      : null;
    const spin = (delta.x - delta.y) * 6;
    if (existing) {
      existing.frame = brushFrame(fit.point, normal, tilt);
      if (mode === 'twist') existing.twist = THREE.MathUtils.clamp(existing.twist + spin, -3.2, 3.2);
      else existing.scale = THREE.MathUtils.clamp(existing.scale + spin, -0.75, 1.2);
      if (mode === 'twist') existing.axis = viewAxis();
      requestNodeRebuild(node);
      if (state.stroke) state.stroke.count += 1;
      sculptDiag.textContent = `Деформация: ${mode} · r=${radius.toFixed(2)} · ${
        mode === 'twist' ? `${existing.twist.toFixed(2)} рад` : `${existing.scale.toFixed(2)}`
      }`;
      return 1;
    }
  }

  const op = {
    id: `op${Date.now().toString(36)}${Math.floor(Math.random() * 1000)}`,
    type: 'warp',
    frame: brushFrame(fit.point, normal, tilt),
    center: new THREE.Vector3(),
    radius,
    curve: state.falloff,
    hardness: THREE.MathUtils.clamp(1 - state.brushSoftness, 0.05, 1),
    strengthFactor: THREE.MathUtils.clamp(state.brushDepth, 0.1, 2),
    layerId: node.activeLayerId || 'base',
    pressure,
  };
  if (mode === 'twist') {
    // Horizontal motion twists around the view axis (see viewAxis above).
    op.twist = THREE.MathUtils.clamp((delta.x - delta.y) * 6, -3.2, 3.2);
    op.axis = viewAxis();
  } else if (mode === 'scale') {
    op.scale = THREE.MathUtils.clamp((delta.x - delta.y) * 6, -0.75, 1.2);
  } else {
    op.delta = delta;
    if (state.tool === 'elastic') op.elastic = true;
  }
  if (state.tool === 'elastic') op.compressibility = state.compressibility;
  node.ops.push(op);
  if (mode === 'twist' || mode === 'scale') {
    if (state.stroke) state.stroke.warpOpId = op.id;
  }
  requestNodeRebuild(node);
  if (state.stroke) state.stroke.count += 1;
  state.sculptLog = {
    node: node.name,
    pressure: Number(pressure.toFixed(2)),
    radius: Number(radius.toFixed(3)),
    depth: Number(op.strengthFactor.toFixed(2)),
    hardness: op.hardness,
    type: 'warp',
    mode,
    delta: [Number(delta.x.toFixed(3)), Number(delta.y.toFixed(3)), Number(delta.z.toFixed(3))],
    ops: node.ops.length,
    pointerType: 'pen',
    at: Date.now(),
  };
  sculptDiag.textContent = `Деформация: ${mode} · r=${radius.toFixed(2)} · Δ=${delta.length().toFixed(3)}`;
  return 1;
}

function applyMaskSample(sample) {
  const sampled = sculptPoint(sample.clientX, sample.clientY, currentNodeForSculpt());
  if (!sampled) return;
  const node = sampled.node;
  const pressure = sample.pointerType === 'pen' ? readPressure(sample) : 0.7;
  const radius = effectiveBrush(pressure).radius;
  node.maskOps.push({
    id: `mask${Date.now().toString(36)}`,
    type: 'blob',
    sign: state.tool === 'mask' ? 1 : -1,
    radius,
    strengthFactor: 1,
    center: new THREE.Vector3(),
    frame: translationFrame(sampled.point),
  });
  requestNodeRebuild(node);
  status(state.tool === 'mask' ? 'Маска добавлена' : 'Маска снята');
}

function placeStamp(sample) {
  const sampled = sculptPoint(sample.clientX, sample.clientY, currentNodeForSculpt());
  if (!sampled) return;
  const node = sampled.node;
  const p = sampled.point;
  const ops = stampOps(state.stampKind, [p.x, p.y, p.z], [0, 0, 0], 0.9);
  for (const op of ops) op.layerId = node.activeLayerId;
  node.ops.push(...ops);
  requestNodeRebuild(node);
  commitHistory();
  refreshTree();
  status(`Штамп: ${state.stampKind}`);
}

// Mirrors the stamp across every enabled axis, including the diagonal
// combinations: with X and Y on, a stamp in one quadrant lands in all four.
// Substance 3D Modeler symmetrises layers the same way, and for biomechanical
// parts (paired arms, mirrored panels) this is half of the work.
function symmetryVariants(point, normal) {
  let variants = [{ point, normal }];
  for (const axis of ['x', 'y', 'z']) {
    if (!state[`symmetry${axis.toUpperCase()}`]) continue;
    const added = [];
    for (const variant of variants) {
      if (Math.abs(variant.point[axis]) < 0.01) continue;
      const mirroredPoint = variant.point.clone();
      mirroredPoint[axis] = -mirroredPoint[axis];
      const mirroredNormal = variant.normal ? variant.normal.clone() : null;
      if (mirroredNormal) mirroredNormal[axis] = -mirroredNormal[axis];
      added.push({ point: mirroredPoint, normal: mirroredNormal });
    }
    variants = variants.concat(added);
  }
  return variants;
}

function pushBrushOp(node, point, pressure, prebuilt = null, normal = null, tilt = null) {
  const op = prebuilt || makeBrushOp(node, point, pressure, normal, tilt);
  if (!op) return 0;
  node.ops.push(op);
  let added = 1;
  for (const variant of symmetryVariants(point, normal).slice(1)) {
    const mirrored = makeBrushOp(node, variant.point, pressure, variant.normal, tilt);
    if (!mirrored) continue;
    node.ops.push(mirrored);
    added += 1;
  }
  return added;
}

function stampBrushPoint(node, local, pressure, pointerType = 'pen', normal = null, tilt = null, subdivide = true) {
  if (node.isMasked(local)) {
    sculptDiag.textContent = `Штрих: заблокирован маской · ${node.name}`;
    return 0;
  }
  // Warp and Elastic carry their own stroke history (the drag vector), so they
  // do not go through the stamp path at all.
  if (state.tool === 'warp' || state.tool === 'elastic') {
    const warped = pushWarpOp(node, local, pressure, normal, tilt);
    if (warped && state.stroke) state.stroke.lastPoint = local.clone();
    return warped;
  }
  const op = makeBrushOp(node, local, pressure, normal, tilt);
  if (!op) {
    // Happens when the stamp would fall outside the node volume; say so instead
    // of silently swallowing the stroke.
    sculptDiag.textContent = `Штрих: край объёма узла · ${node.name} · ${local.x.toFixed(2)}/${local.y.toFixed(2)}/${local.z.toFixed(2)}`;
    return 0;
  }

  // Spacing-inspired stamping: interpolate between samples so fast movements
  // do not leave gaps and slow movements do not pile up stamps. The slider is
  // the same "spacing" Modeler exposes, expressed as a fraction of the radius.
  const spacing = Math.max(0.004, op.radius * (0.05 + state.spacing * 0.28));
  const points = [];
  // Отложенный штрих (lazy/steady) сам ведёт точку мелким шагом — дробить его
  // ещё раз спейсингом значит получать десятки операций на кадр.
  if (subdivide && state.stroke?.lastPoint) {
    const from = state.stroke.lastPoint;
    const distance = local.distanceTo(from);
    if (distance < spacing) return 0;
    const steps = Math.min(24, Math.floor(distance / spacing));
    for (let i = 1; i < steps; i += 1) points.push(from.clone().lerp(local, i / steps));
  }
  points.push(local);

  let added = 0;
  points.forEach((point, index) => {
    const stampOp = index === points.length - 1 ? op : null;
    added += pushBrushOp(node, point, pressure, stampOp, normal, tilt);
  });
  if (!added) return 0;
  requestNodeRebuild(node);
  state.sculptLog = {
    node: node.name,
    pressure: Number(pressure.toFixed(2)),
    radius: Number(op.radius.toFixed(3)),
    depth: Number((op.strengthFactor ?? 0).toFixed(2)),
    hardness: op.hardness ?? null,
    color: op.color ?? null,
    type: op.type,
    edge: !!op.edge,
    surface: state.surfaceMode,
    shape: state.brushShape,
    tiltX: Math.round(tilt?.x || 0),
    tiltY: Math.round(tilt?.y || 0),
    twist: Math.round(tilt?.twist || 0),
    ops: node.ops.length,
    pointerType,
    at: Date.now(),
  };
  sculptDiag.textContent = `Штрих: ${node.name} · p=${state.sculptLog.pressure} · r=${state.sculptLog.radius} · ops=${state.sculptLog.ops}${op.edge ? ' · у края объёма' : ''}`;
  if (state.stroke) {
    state.stroke.lastPoint = local.clone();
    state.stroke.count += added;
  }
  return added;
}

function applyBrushSample(sample, nodeHint, phase = 'move') {
  let sampled = sculptPoint(sample.clientX, sample.clientY, nodeHint);
  if (!sampled) {
    sculptDiag.textContent = 'Штрих: нет попадания на поверхность';
    return;
  }
  // Штрих в пустоте: в VR глина появляется прямо в воздухе. У нас её некуда
  // положить, пока нет узла, поэтому под точку плоскости создаётся деталь —
  // ровно то, что в видео делает рука, начиная новый кусок.
  if (!sampled.node) {
    if (!['clay', 'buildup', 'inflate'].includes(state.tool)) {
      sculptDiag.textContent = 'Штрих: пусто (нужна глина или наращивание)';
      return;
    }
    const created = createDetailAt(sampled.world);
    sampled = { ...sampled, node: created, point: created.worldToLocal(sampled.world.clone()), needsNode: false };
  }
  const node = sampled.node;
  const local = sampled.point;
  const pressure = sample.pointerType === 'pen' ? readPressure(sample) : 0.62;
  const tilt = { x: sample.tiltX || 0, y: sample.tiltY || 0, twist: sample.twist || 0 };
  state.lastPressure = pressure;

  if (!state.stroke) return;
  if (state.stroke.node !== node) {
    state.stroke.node = node;
    state.stroke.point = local.clone();
    state.stroke.target = local.clone();
    state.stroke.lastPoint = null;
    state.stroke.warpPoint = null;
    state.stroke.warpOpId = null;
  }
  state.stroke.pressure = pressure;
  state.stroke.normal = sampled.normal ? sampled.normal.clone() : null;
  state.stroke.tilt = tilt;

  if (state.stroke.mode === 'single') {
    if (phase === 'down') stampBrushPoint(node, local, pressure, sample.pointerType, sampled.normal, tilt);
    return;
  }
  if (state.stroke.mode === 'lazy' || state.stroke.mode === 'steady') {
    if (!state.stroke.point) state.stroke.point = local.clone();
    state.stroke.target = local.clone();
    if (phase === 'down') stampBrushPoint(node, local, pressure, sample.pointerType, sampled.normal, tilt);
    return;
  }

  stampBrushPoint(node, local, pressure, sample.pointerType, sampled.normal, tilt);
}

function advanceDeferredStroke() {
  const stroke = state.stroke;
  if (!stroke || (stroke.mode !== 'lazy' && stroke.mode !== 'steady') || !stroke.target) return;
  if (!stroke.point) {
    stroke.point = stroke.target.clone();
    return;
  }
  const distance = stroke.point.distanceTo(stroke.target);
  if (distance < 0.0001) return;
  const radius = effectiveBrush(stroke.pressure || 0.6).radius;
  let step;
  if (stroke.mode === 'lazy') {
    step = Math.min(distance, Math.max(distance * 0.28, radius * 0.05));
    if (distance < radius * 0.08) step = distance;
  } else {
    step = Math.min(distance, Math.max(radius * 0.35, distance * 0.12));
  }
  stroke.point.lerp(stroke.target, step / distance);
  stampBrushPoint(stroke.node, stroke.point, stroke.pressure || 0.6, 'pen', stroke.normal, stroke.tilt, false);
  if (stroke.point.distanceTo(stroke.target) < 0.0001 && stroke.released) finishStroke();
}

function finishStroke() {
  const stroke = state.stroke;
  if (!stroke) return;
  // Отпустили перо — пересчитываем ту деталь, по которой шли, в полном
  // разрешении. Грубая сетка была только для отзывчивости во время движения.
  const touched = stroke.node;
  state.stroke = null;
  if (touched) {
    if (touched.resolution > LIVE_CAP_LIMIT) {
      // Крупный узел рисовался на грубой сетке: возврат к полной стоит сотни
      // миллисекунд, и делать это в момент отпускания пера — значит дёрнуть
      // картинку ровно тогда, когда художник смотрит на результат. Уточняем
      // после короткой паузы; новый штрих отменяет уточнение.
      scheduleRefine(touched);
    } else {
      // Разрешение не менялось, в буфере уже лежит готовый результат — не
      // хватает только печати поля. Полный реплей там стоил бы втрое дороже
      // ради того же результата.
      sealNodes.add(touched);
      requestNodeRebuild(touched);
    }
  }
  if (stroke.count > 0) {
    commitHistory();
    refreshTree();
    refreshProperties();
  }
  controls.enabled = true;
}


function placeTubePoint(sample) {
  const sampled = sculptPoint(sample.clientX, sample.clientY, currentNodeForSculpt());
  if (!sampled) return;
  const node = sampled.node;
  const local = sampled.point;
  const radius = effectiveBrush(sample.pointerType === 'pen' ? readPressure(sample) : 0.7).radius * 0.72;

  if (!state.tubeDraft || state.tubeDraft.node !== node) {
    if (state.tubeDraft?.opId && state.tubeDraft.node) {
      state.tubeDraft.node.ops = state.tubeDraft.node.ops.filter((op) => op.id !== state.tubeDraft.opId);
      requestNodeRebuild(state.tubeDraft.node);
    }
    state.tubeDraft = { node, points: [], opId: null };
  }

  state.tubeDraft.points.push([local.x, local.y, local.z]);
  // Стиль пера: сплайн для органики, труба для сантехники. Труба берёт те же
  // точки как ломаную, поэтому три клика дают прямой участок и один отвод.
  // Радиус здесь — радиус кисти, а труба вдвое тоньше (base/2), поэтому
  // отвод и муфта считаются от фактического радиуса трубы, а не от кисти.
  const pipe = state.tubeStyle === 'pipe'
    ? { pipe: { fillet: radius * 0.6, collar: radius * 0.26, bulge: 0.5, fitting: 'collar' } }
    : {};
  const op = tubeOp(state.tubeDraft.points, radius, pipe);
  // Сетка под самую мелкую деталь — у трубы это муфта. Без этого на 64³ муфты
  // не видно совсем, и художник решает, что инструмент не работает.
  const needed = neededResolution(op);
  if (needed > node.resolution) node.resolution = Math.min(128, needed);
  if (state.tubeDraft.opId) {
    node.ops = node.ops.filter((item) => item.id !== state.tubeDraft.opId);
  }
  state.tubeDraft.opId = op.id;
  node.ops.push(op);
  requestNodeRebuild(node);
  status(`Трубка: ${state.tubeDraft.points.length} точек · Enter — завершить`);
}

function finishTube() {
  if (!state.tubeDraft) return;
  // Готовую трубку сразу выделяем: следующий шаг — либо пресет, либо гизмо,
  // и искать её в дереве руками незачем.
  if (state.tubeDraft.opId) state.selectedOpId = state.tubeDraft.opId;
  state.tubeDraft = null;
  commitHistory();
  refreshTree();
  refreshProperties();
  syncGizmo();
  status('Трубка зафиксирована · E — гизмо и точки, чтобы тянуть концы');
}

const LATHE_PROFILES = [
  [{ y: -0.32, r: 0.16 }, { y: -0.12, r: 0.3 }, { y: 0.16, r: 0.3 }, { y: 0.34, r: 0.12 }],
  [{ y: -0.34, r: 0.06 }, { y: -0.1, r: 0.22 }, { y: 0.2, r: 0.1 }, { y: 0.34, r: 0.02 }],
  [{ y: -0.24, r: 0.34 }, { y: -0.08, r: 0.36 }, { y: 0.12, r: 0.2 }, { y: 0.28, r: 0.06 }],
];

function placePrimitive(sample) {
  const sampled = sculptPoint(sample.clientX, sample.clientY, currentNodeForSculpt());
  if (!sampled) return;
  const node = sampled.node;
  const local = sampled.point;
  const radius = brushParams(0.8, state.curvePreset).radius * 0.6;

  if (state.tool === 'lathe') {
    const profile = LATHE_PROFILES[state.latheProfileIndex % LATHE_PROFILES.length];
    node.ops.push(latheOp([local.x, local.y, local.z], profile, radius));
    state.latheProfileIndex += 1;
    status(`Тело вращения · профиль ${state.latheProfileIndex % LATHE_PROFILES.length + 1}`);
  } else if (state.tool === 'panel') {
    node.ops.push(panelOp([local.x, local.y, local.z], { w: 0.52, h: 0.34, d: 0.18 }, radius * 0.75));
    status('Панель добавлена');
  }
  requestNodeRebuild(node);
  commitHistory();
  refreshTree();
}

function selectAt(clientX, clientY) {
  const hit = raycastNode(clientX, clientY);
  if (!hit) return;
  nodeScene.setSelected(hit.node);
  refreshAll();
}

function updateSelectionHelper() {
  if (selectionHelper) {
    scene.remove(selectionHelper);
    selectionHelper.geometry.dispose();
    selectionHelper.material.dispose();
    selectionHelper = null;
  }
  const node = nodeScene.selectedNode;
  if (!node?.fields.length) return;
  const box = new THREE.Box3();
  for (const field of node.fields) {
    field.updateWorldMatrix(true, false);
    box.expandByObject(field);
  }
  selectionHelper = new THREE.Box3Helper(box, 0x2f6df6);
  selectionHelper.material.transparent = true;
  selectionHelper.material.opacity = 0.7;
  scene.add(selectionHelper);
}

function rotateNodeScreenSpace(node, dx, dy, scale) {
  if (!node) return;
  const sign = orbitInvert.checked ? -1 : 1;
  const right = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 0).normalize();
  const up = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 1).normalize();
  const yaw = new THREE.Quaternion().setFromAxisAngle(up, dx * scale * sign);
  const pitch = new THREE.Quaternion().setFromAxisAngle(right, dy * scale * sign);
  const worldRotation = pitch.multiply(yaw);
  node.group.quaternion.premultiply(worldRotation).normalize();
}

// The old "drag anywhere to move/rotate" mode is gone: it competed with
// sculpting and could only work in the screen plane. The gizmo replaces it.
function startObjectOrbit(event) {
  const node = nodeScene.selectedNode;
  if (!node) return false;
  state.objectOrbit = {
    x: event.clientX,
    y: event.clientY,
    rotation: node.group.rotation.clone(),
    quaternion: node.group.quaternion.clone(),
  };
  controls.enabled = false;
  return true;
}

function moveObjectOrbit(event) {
  const node = nodeScene.selectedNode;
  const start = state.objectOrbit;
  if (!node || !start) return;
  const dx = event.clientX - start.x;
  const dy = event.clientY - start.y;
  node.group.quaternion.copy(start.quaternion);
  node.group.rotation.order = 'XYZ';
  rotateNodeScreenSpace(node, dx, dy, 0.006);
  updateSelectionHelper();
}

function endObjectOrbit() {
  if (!state.objectOrbit) return;
  state.objectOrbit = null;
  controls.enabled = true;
  commitHistory();
}

// Eyedropper (Modeler: Q). Picks the colour of the nearest operation under the
// cursor, so a shade can be reproduced later without a palette.
function pickColorAt(clientX, clientY) {
  const hit = raycastNode(clientX, clientY);
  if (!hit?.node) return status('Пипетка: нет попадания на глину');
  const node = hit.node;
  const local = node.worldToLocal(hit.point.clone());
  let best = null;
  let bestDistance = Infinity;
  for (const op of node.ops) {
    if (!op.color) continue;
    const points = [];
    if (op.center) points.push(op.center.clone().applyMatrix4(op.frame));
    if (op.points) for (const p of op.points) points.push(p.clone().applyMatrix4(op.frame));
    for (const p of points) {
      const distance = p.distanceTo(local);
      if (distance < bestDistance) {
        bestDistance = distance;
        best = op;
      }
    }
  }
  if (!best) return status('Пипетка: у этой глины нет цвета операции');
  state.brushColor = best.color;
  const input = $('brushColor');
  if (input) input.value = best.color;
  status(`Цвет взят: ${best.color}`);
}

// ---------------------------------------------------------------------------
// Alt-navigation, after Modeler's desktop camera: Alt+LMB orbits, Alt+MMB pans,
// Alt+RMB zooms, and the pivot is the point under the cursor rather than the
// scene centre. Orbiting around the detail you are looking at is the difference
// between inspecting it and losing it off-screen.
// ---------------------------------------------------------------------------
function startAltNav(mode, event) {
  event.preventDefault();
  event.stopImmediatePropagation();
  const hit = raycastNode(event.clientX, event.clientY);
  const pivot = hit?.point.clone() || controls.target.clone();
  const offset = camera.position.clone().sub(pivot);
  state.altNav = {
    mode,
    x: event.clientX,
    y: event.clientY,
    moved: 0,
    pivot,
    offset,
    spherical: new THREE.Spherical().setFromVector3(offset),
    positionStart: camera.position.clone(),
    targetStart: controls.target.clone(),
  };
  controls.enabled = false;
  brushCursor.visible = false;
  brushOverlay.hidden = true;
}

function moveAltNav(event) {
  const nav = state.altNav;
  if (!nav) return;
  const dx = event.clientX - nav.x;
  const dy = event.clientY - nav.y;
  nav.moved = Math.max(nav.moved, Math.hypot(dx, dy));
  const sign = orbitInvert.checked ? -1 : 1;

  if (nav.mode === 'pan') {
    const distance = nav.positionStart.distanceTo(nav.targetStart) || 1;
    const right = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 0);
    const up = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 1);
    const delta = right.multiplyScalar(-dx * distance * 0.0016)
      .add(up.multiplyScalar(dy * distance * 0.0016));
    camera.position.copy(nav.positionStart).add(delta);
    controls.target.copy(nav.targetStart).add(delta);
    return;
  }

  // Orbit and zoom keep the cursor point fixed. OrbitControls.update() re-aims
  // the camera at its target every frame, so the target has to move with the
  // pivot or the model slides sideways under the drag.
  controls.target.copy(nav.pivot);
  if (nav.mode === 'orbit') {
    const spherical = nav.spherical.clone();
    spherical.theta -= dx * 0.008 * sign;
    spherical.phi = THREE.MathUtils.clamp(spherical.phi - dy * 0.008 * sign, 0.06, Math.PI - 0.06);
    camera.position.copy(nav.pivot).add(new THREE.Vector3().setFromSpherical(spherical));
  } else {
    const offset = nav.offset.clone().multiplyScalar(Math.exp(dy * 0.006));
    offset.clampLength(controls.minDistance, controls.maxDistance);
    camera.position.copy(nav.pivot).add(offset);
  }
}

function endAltNav() {
  const nav = state.altNav;
  if (!nav) return;
  state.altNav = null;
  controls.enabled = true;
  // A click without movement is not navigation: the eyedropper stays on Alt.
  if (nav.mode === 'orbit' && nav.moved < 4) {
    pickColorAt(nav.x, nav.y);
    return;
  }
  controls.update();
}

function onPointerDown(event) {
  // Ручка точки трубки проверяется ПЕРВОЙ: у гизмо есть невидимые плоскости
  // захвата вокруг осей, и они съедают клик по шарику, который лежит рядом.
  // Шарик маленький и конкретный — он и должен выигрывать.
  if (event.button === 0 && !event.altKey && startTubePointDrag(event)) return;

  // A click on a gizmo handle belongs to TransformControls. Returning without
  // stopping the event is what lets it start the drag.
  if (event.button === 0 && !event.altKey && gizmoHasPointer(event)) return;

  // Alt + drag is camera navigation (Modeler's desktop scheme); Alt + click
  // without movement stays the eyedropper.
  if (event.altKey && (event.button === 0 || event.button === 1 || event.button === 2)) {
    startAltNav(event.button === 0 ? 'orbit' : event.button === 1 ? 'pan' : 'dolly', event);
    return;
  }

  // Right click opens the Actions menu; the pen barrel button keeps the radial
  // palette, which is the one that has to be reachable without a keyboard.
  if (event.button === 2) {
    event.preventDefault();
    event.stopImmediatePropagation();
    openActions(event.clientX, event.clientY);
    return;
  }
  if (event.button === 5) {
    event.preventDefault();
    event.stopImmediatePropagation();
    openRadial(event.clientX, event.clientY);
    return;
  }

  if (event.pointerType === 'mouse' && state.orbitTarget === 'object' && event.button === 0) {
    event.preventDefault();
    event.stopImmediatePropagation();
    if (startObjectOrbit(event)) return;
  }

  const isSculptPointer = event.pointerType === 'pen' || (event.pointerType === 'mouse' && state.allowMouseSculpt);
  if (!isSculptPointer || event.button !== 0 || state.tool === 'select') return;

  event.preventDefault();
  event.stopImmediatePropagation();
  controls.enabled = false;

  if (state.tool === 'mask' || state.tool === 'unmask') {
    focusNodeUnderPointer(event);
    applyMaskSample(event);
    controls.enabled = true;
    return;
  }
  if (state.tool === 'stamp') {
    focusNodeUnderPointer(event);
    placeStamp(event);
    controls.enabled = true;
    return;
  }
  if (state.tool === 'tube') {
    placeTubePoint(event);
    return;
  }
  if (state.tool === 'lathe' || state.tool === 'panel') {
    placePrimitive(event);
    controls.enabled = true;
    return;
  }

  if (state.stroke?.released) finishStroke();
  // Shift ставим ДО выбора узла под курсором: focusNodeUnderPointer сам
  // отказывается выбирать в этом режиме, но читает флаг. Пока присваивание
  // стояло ниже, он видел старое `false`, выбирал деталь под лучом — и штрих
  // по плоскости в пустоте уезжал в неё вместо того, чтобы создать новую.
  state.forcePlane = event.shiftKey;
  focusNodeUnderPointer(event);
  // Глубину плоскости запоминаем по касанию глины: следующий штрих «в воздухе»
  // начнётся на той глубине, где вы только что работали. Делаем это на нажатии,
  // а не на каждом сэмпле, иначе плоскость будет дёргаться под пером.
  const surfaceHit = state.forcePlane ? null : raycastNode(event.clientX, event.clientY);
  if (surfaceHit?.world) planeState.anchor.copy(surfaceHit.world);
  const node = currentNodeForSculpt();
  const pressure = readPressure(event);
  state.stroke = {
    node,
    lastPoint: null,
    warpPoint: null,
    warpOpId: null,
    count: 0,
    mode: state.strokeMode,
    point: null,
    target: null,
    pressure,
    released: false,
  };
  state.lastPointer = { x: event.clientX, y: event.clientY, pointerType: event.pointerType };
  updateBrushCursor(event.clientX, event.clientY, pressure);
  const samples = eventSamples(event);
  for (const sample of samples) applyBrushSample(sample, node, 'down');
}

function onPointerMove(event) {
  if (state.altNav) {
    event.preventDefault();
    event.stopImmediatePropagation();
    moveAltNav(event);
    return;
  }
  if (event.pointerType === 'pen' || (event.pointerType === 'mouse' && state.allowMouseSculpt)) {
    const pressure = event.pointerType === 'pen' ? readPressure(event) : 0.62;
    state.lastPressure = pressure;
    pressureBar.style.width = `${Math.round(pressure * 100)}%`;
    pressureText.textContent = pressure.toFixed(2);
    state.lastDevice = event.pointerType === 'pen'
      ? `Перо · наклон ${Math.round(event.tiltX || 0)}°/${Math.round(event.tiltY || 0)}°`
      : 'Мышь (демо-лепка)';
    deviceText.textContent = state.lastDevice;
    state.lastPointer = { x: event.clientX, y: event.clientY, pointerType: event.pointerType };
    updateBrushCursor(event.clientX, event.clientY, pressure);
  }

  if (state.objectOrbit) {
    event.stopImmediatePropagation();
    moveObjectOrbit(event);
    return;
  }
  if (tubeDrag.active) {
    moveTubePoint(event);
    return;
  }
  if (!state.stroke) return;

  event.preventDefault();
  event.stopImmediatePropagation();
  const samples = eventSamples(event);
  for (const sample of samples) applyBrushSample(sample, state.stroke.node, 'move');
}

function onPointerUp() {
  state.forcePlane = false;
  if (state.altNav) endAltNav();
  if (endTubePointDrag()) return;
  if (state.stroke) {
    const deferred = state.stroke.mode === 'lazy' || state.stroke.mode === 'steady';
    const trailing = deferred && state.stroke.point && state.stroke.target && state.stroke.point.distanceTo(state.stroke.target) > 0.0001;
    if (!trailing) finishStroke();
    else state.stroke.released = true;
  }
  if (state.objectOrbit) endObjectOrbit();
  controls.enabled = true;
}

canvas.addEventListener('pointerdown', onPointerDown, true);
window.addEventListener('pointermove', onPointerMove, true);
window.addEventListener('pointerup', onPointerUp, true);
canvas.addEventListener('pointerleave', () => {
  state.lastPointer = null;
  brushCursor.visible = false;
  brushOverlay.hidden = true;
});
canvas.addEventListener('contextmenu', (event) => event.preventDefault());

const controls = new OrbitControls(camera, canvas);
controls.enableDamping = true;
controls.dampingFactor = 0.08;
controls.rotateSpeed = orbitInvert.checked ? -0.8 : 0.8;
controls.target.set(0, 0.05, 0);
controls.minDistance = 1.2;
controls.maxDistance = 12;
// Without a polar limit a short vertical drag flips the camera under the floor:
// the grid ends up on edge and the model is seen from below.
controls.maxPolarAngle = Math.PI * 0.495;
controls.update();

// ---------------------------------------------------------------------------
// Gizmo, borrowed from Substance 3D Modeler's desktop gizmo. Modeler's whole
// precision workflow rests on it: cone = slide along one axis, ring = rotate
// around one axis, cube = scale. Without handles the only way to place anything
// precisely is a numeric field, which is not modelling but data entry.
// Orientation lives in the bottom bar there too — local, parent, global. A node
// group's local space already *is* its parent space, so the switch has two
// meaningful states here: local and global.
// ---------------------------------------------------------------------------
const gizmo = new TransformControls(camera, canvas);
gizmo.setSize(0.85);
const gizmoHelper = gizmo.getHelper();
gizmoHelper.visible = false;
scene.add(gizmoHelper);

// A primitive is a plain object, not an Object3D, so the gizmo drives a proxy
// that lives in node space; the op frame is recomposed from the proxy.
const opGizmoProxy = new THREE.Object3D();
opGizmoProxy.name = 'op-gizmo-proxy';

function gizmoActive() {
  return Boolean(state.gizmoMode && nodeScene.selectedNode);
}

function syncGizmo() {
  // While a handle is being dragged the proxy is the source of truth; writing
  // the frame back into it here would fight the pointer.
  if (gizmo.dragging) return;
  const node = nodeScene.selectedNode;
  const active = gizmoActive();
  gizmoHelper.visible = active;
  gizmo.enabled = active;
  if (!active) {
    gizmo.detach();
    state.gizmoTarget = 'node';
    return;
  }
  gizmo.setMode(state.gizmoMode);
  gizmo.setSpace(state.gizmoSpace);
  const found = selectedOpEntry();
  if (found) {
    if (opGizmoProxy.parent !== found.node.group) found.node.group.add(opGizmoProxy);
    const position = new THREE.Vector3();
    const quaternion = new THREE.Quaternion();
    const scale = new THREE.Vector3();
    found.op.frame.decompose(position, quaternion, scale);
    opGizmoProxy.position.copy(position);
    opGizmoProxy.quaternion.copy(quaternion);
    opGizmoProxy.scale.copy(scale);
    opGizmoProxy.updateMatrixWorld(true);
    state.gizmoTarget = 'op';
    gizmo.attach(opGizmoProxy);
  } else {
    if (opGizmoProxy.parent) opGizmoProxy.parent.remove(opGizmoProxy);
    state.gizmoTarget = 'node';
    gizmo.attach(node.group);
  }
}

// ---------------------------------------------------------------------------
// Точки трубки: тянуть за узел пути.
//
// Гизмо двигает операцию целиком, но труба живёт точками: удлинить колено,
// подтянуть конец к соседней трубе, согнуть под другим углом — это правка
// одной точки. Поэтому у выбранной трубки точки видны шариками, и за них
// можно тянуть. Близко к концу другой трубы точка прилипает: так трубки
// соединяются, а не «примерно стыкуются».
// ---------------------------------------------------------------------------
const tubeHandleGroup = new THREE.Group();
tubeHandleGroup.name = 'tube-handles';
scene.add(tubeHandleGroup);
const tubeHandleGeometry = new THREE.SphereGeometry(0.032, 12, 10);
const tubeHandleMaterial = new THREE.MeshBasicMaterial({ color: 0xe8863c, transparent: true, opacity: 0.85, depthTest: false });
const tubeHandleSnapMaterial = new THREE.MeshBasicMaterial({ color: 0x2f6df6, transparent: true, opacity: 0.95, depthTest: false });
const tubeHandles = [];

// Ручки нужны только выбранной трубке, только когда перо не рисует новую и
// только в режиме правки (включён гизмо). Иначе шарик на конце трубы
// перехватывал бы штрих у кисти — лепишь рядом с концом, а тянешь точку.
function tubeEditTarget() {
  if (state.tubeDraft || !gizmoActive()) return null;
  const node = nodeScene.selectedNode;
  if (!node || !state.selectedOpId) return null;
  const op = node.ops.find((item) => item.id === state.selectedOpId);
  if (!op || op.type !== 'tube' || !Array.isArray(op.points) || op.points.length < 2) return null;
  return { node, op };
}

// Точка пути в мире: координаты операции → рамка → узел.
function tubePointWorld(node, op, index) {
  const point = op.points[index].clone();
  if (op.frame) point.applyMatrix4(op.frame);
  return node.localToWorld(point);
}

function tubePointFromWorld(node, op, world) {
  const local = node.worldToLocal(world.clone());
  return op.frame ? local.applyMatrix4(op.frame.clone().invert()) : local;
}

function syncTubeHandles() {
  const target = tubeEditTarget();
  const count = target ? target.op.points.length : 0;
  while (tubeHandles.length < count) {
    const handle = new THREE.Mesh(tubeHandleGeometry, tubeHandleMaterial);
    handle.renderOrder = 999;
    handle.userData.tubeIndex = tubeHandles.length;
    tubeHandleGroup.add(handle);
    tubeHandles.push(handle);
  }
  for (let i = 0; i < tubeHandles.length; i += 1) {
    const handle = tubeHandles[i];
    const on = i < count;
    handle.visible = on;
    if (!on) continue;
    handle.position.copy(tubePointWorld(target.node, target.op, i));
  }
}

function tubeHandleAt(clientX, clientY) {
  const target = tubeEditTarget();
  if (!target) return null;
  raycaster.setFromCamera(getPointerNDC(clientX, clientY), camera);
  const visible = tubeHandles.filter((handle) => handle.visible);
  const hits = raycaster.intersectObjects(visible, false);
  if (!hits.length) return null;
  return { index: hits[0].object.userData.tubeIndex, target };
}

// Ближайший конец чужой трубы — цель для прилипания.
//
// Сравниваем по экрану, а не по расстоянию в мире. Точка тянется в плоскости
// перед камерой, поэтому конец, лежащий на другой глубине, в эту плоскость не
// попадает: до него физически нельзя дотянуться, и «прилипание по миру»
// никогда не срабатывало бы. Художник же целится курсором.
function nearestTubeEnd(node, skipOp, cursorNdc) {
  let best = null;
  let bestDistance = 0.05;
  const projected = new THREE.Vector3();
  for (const other of nodeScene.nodes) {
    if (!other.visible || !other.ops) continue;
    for (const op of other.ops) {
      if (op === skipOp || op.type !== 'tube' || !Array.isArray(op.points) || op.points.length < 2) continue;
      for (const index of [0, op.points.length - 1]) {
        const point = tubePointWorld(other, op, index);
        projected.copy(point).project(camera);
        const distance = Math.hypot(projected.x - cursorNdc.x, projected.y - cursorNdc.y);
        if (distance < bestDistance) {
          bestDistance = distance;
          best = { point, node: other, op, index, distance };
        }
      }
    }
  }
  return best;
}

const tubeDrag = { active: false, node: null, op: null, index: -1, plane: new THREE.Plane(), snap: null };

function startTubePointDrag(event) {
  const hit = tubeHandleAt(event.clientX, event.clientY);
  if (!hit) return false;
  const { node, op } = hit.target;
  const world = tubePointWorld(node, op, hit.index);
  const normal = camera.getWorldDirection(new THREE.Vector3()).negate();
  tubeDrag.active = true;
  tubeDrag.node = node;
  tubeDrag.op = op;
  tubeDrag.index = hit.index;
  tubeDrag.snap = null;
  tubeDrag.plane.setFromNormalAndCoplanarPoint(normal, world);
  event.preventDefault();
  event.stopImmediatePropagation();
  controls.enabled = false;
  status(`Точка ${hit.index + 1} из ${op.points.length} · тяните, у конца соседней трубы прилипнет`);
  return true;
}

function moveTubePoint(event) {
  if (!tubeDrag.active) return;
  event.preventDefault();
  event.stopImmediatePropagation();
  const cursorNdc = getPointerNDC(event.clientX, event.clientY);
  raycaster.setFromCamera(cursorNdc, camera);
  const snap = nearestTubeEnd(tubeDrag.node, tubeDrag.op, cursorNdc);
  const hitPoint = new THREE.Vector3();
  if (snap) {
    // Прилипание важнее плоскости: точка встаёт ровно на чужой конец, даже
    // если тот лежит на другой глубине.
    hitPoint.copy(snap.point);
  } else if (!raycaster.ray.intersectPlane(tubeDrag.plane, hitPoint)) {
    return;
  }
  tubeDrag.snap = snap;
  tubeDrag.op.points[tubeDrag.index] = tubePointFromWorld(tubeDrag.node, tubeDrag.op, hitPoint);
  // Кончик трубы может выйти за поле узла — там штампа просто нет.
  requestNodeRebuild(tubeDrag.node);
  syncTubeHandles();
  tubeHandles[tubeDrag.index].material = snap ? tubeHandleSnapMaterial : tubeHandleMaterial;
}

function endTubePointDrag() {
  if (!tubeDrag.active) return false;
  tubeDrag.active = false;
  controls.enabled = true;
  if (tubeHandles[tubeDrag.index]) tubeHandles[tubeDrag.index].material = tubeHandleMaterial;
  commitHistory();
  refreshProperties();
  syncGizmo();
  status(tubeDrag.snap
    ? 'Точка притянута к концу соседней трубы'
    : 'Точка перенесена');
  tubeDrag.snap = null;
  return true;
}

function refreshViewportBar() {
  for (const button of document.querySelectorAll('[data-gizmo]')) {
    button.classList.toggle('active', button.dataset.gizmo === state.gizmoMode);
  }
  const spaceButton = $('gizmoSpace');
  if (spaceButton) {
    spaceButton.textContent = state.gizmoSpace === 'local' ? 'Локально' : 'Глобально';
    spaceButton.classList.toggle('active', state.gizmoSpace === 'world');
  }
}

function setGizmoMode(mode) {
  state.gizmoMode = state.gizmoMode === mode ? null : mode;
  syncGizmo();
  refreshViewportBar();
  const names = { translate: 'Перемещение', rotate: 'Поворот', scale: 'Масштаб' };
  status(state.gizmoMode
    ? `Гизмо: ${names[mode]} · тяните ручки, оси в ${state.gizmoSpace === 'local' ? 'локальной' : 'глобальной'} системе`
    : 'Гизмо выключено');
}

function toggleGizmoSpace() {
  state.gizmoSpace = state.gizmoSpace === 'local' ? 'world' : 'local';
  syncGizmo();
  refreshViewportBar();
  status(state.gizmoSpace === 'local'
    ? 'Гизмо: локальная система (по объекту)'
    : 'Гизмо: глобальная система (по миру)');
}

// Modeler resets the gizmo with a double tap of R. Here the gizmo is bound to
// the object, so the useful equivalent is resetting the object itself: back to
// the origin with no rotation, without losing the sculpted clay.
function resetSelectedTransform() {
  const found = selectedOpEntry();
  if (found) {
    const position = new THREE.Vector3();
    const quaternion = new THREE.Quaternion();
    const scale = new THREE.Vector3();
    found.op.frame.decompose(position, quaternion, scale);
    found.op.frame.compose(new THREE.Vector3(), new THREE.Quaternion(), scale);
    found.op.euler = null;
    found.op.baseScale = null;
    ensureOpTransform(found.op);
    requestNodeRebuild(found.node);
    commitHistory();
    refreshProperties();
    status('Примитив возвращён в центр узла');
    return;
  }
  const node = nodeScene.selectedNode;
  if (!node) return status('Сбрасывать нечего: узел не выбран');
  node.group.position.set(0, 0, 0);
  node.group.quaternion.identity();
  updateSelectionHelper();
  syncGizmo();
  commitHistory();
  refreshPrecision();
  status(`${node.name}: трансформация сброшена`);
}

gizmo.addEventListener('dragging-changed', (event) => {
  controls.enabled = !event.value;
  if (event.value) return;
  commitHistory();
  refreshProperties();
  refreshPrecision();
  updateSelectionHelper();
  syncGizmo();
});

gizmo.addEventListener('objectChange', () => {
  if (state.gizmoTarget === 'op') {
    const found = selectedOpEntry();
    if (!found) return;
    found.op.frame.compose(opGizmoProxy.position, opGizmoProxy.quaternion, opGizmoProxy.scale);
    found.op.euler = null;
    found.op.baseScale = null;
    requestNodeRebuild(found.node);
    updateOpHelper();
    return;
  }
  updateSelectionHelper();
  if (nodeScene.platesVisible) nodeScene.refreshPlates();
});

// Our pointer handlers run in the capture phase, before TransformControls sees
// anything, so a click on a handle has to be recognised here and passed through.
function gizmoHasPointer(event) {
  if (!state.gizmoMode || !gizmoHelper.visible) return false;
  if (gizmo.dragging) return true;
  gizmo.pointerHover(getPointerNDC(event.clientX, event.clientY));
  return Boolean(gizmo.axis);
}

// ---------------------------------------------------------------------------
// Views and framing, borrowed from Substance 3D Modeler's desktop navigation
// (Numpad 1/3/7, Numpad 5, F). A concept artist checks the silhouette in
// orthographic views; without them a blockout that reads in perspective falls
// apart from the front.
// ---------------------------------------------------------------------------
const VIEW_DIRECTIONS = {
  right: new THREE.Vector3(1, 0, 0),
  left: new THREE.Vector3(-1, 0, 0),
  front: new THREE.Vector3(0, 0, 1),
  back: new THREE.Vector3(0, 0, -1),
  top: new THREE.Vector3(0, 1, 0),
  bottom: new THREE.Vector3(0, -1, 0),
};
const VIEW_LABELS = {
  right: 'справа', left: 'слева', front: 'спереди',
  back: 'сзади', top: 'сверху', bottom: 'снизу',
};

function sceneBounds(nodes) {
  const box = new THREE.Box3();
  const point = new THREE.Vector3();
  for (const node of nodes) {
    // Кадрирование идёт по поверхности, а в объёмном режиме сетка строится
    // только по требованию — здесь как раз такое требование.
    node.sparse?.ensureMesh?.();
    for (const field of node.fields) {
      field.updateWorldMatrix(true, false);
      const position = field.geometry.getAttribute('position');
      if (!position) continue;
      const count = Math.min(position.count, field.geometry.drawRange.count);
      for (let i = 0; i < count; i += 1) {
        box.expandByPoint(point.fromBufferAttribute(position, i).applyMatrix4(field.matrixWorld));
      }
    }
  }
  return box;
}

function frameSelection(all = false) {
  const target = nodeScene.selectedNode;
  const nodes = all || !target ? nodeScene.nodes : [target];
  const box = sceneBounds(nodes);
  if (box.isEmpty()) return status('Кадрировать нечего: нет видимой глины');
  const center = box.getCenter(new THREE.Vector3());
  const radius = Math.max(box.getBoundingSphere(new THREE.Sphere()).radius, 0.05);
  const direction = camera.position.clone().sub(controls.target).normalize();
  const distance = (radius / Math.sin(THREE.MathUtils.degToRad(camera.fov / 2))) * 1.25;
  controls.target.copy(center);
  camera.position.copy(center).addScaledVector(direction, distance);
  // OrbitControls clamps the distance, so the new framing has to raise the
  // limit first or the camera snaps back to the old radius.
  controls.maxDistance = Math.max(12, distance * 1.6);
  camera.far = Math.max(100, distance + radius * 12);
  camera.updateProjectionMatrix();
  controls.update();
  status(`Кадр: ${all || !target ? 'вся сцена' : target.name}`);
}

function setView(name) {
  const direction = VIEW_DIRECTIONS[name];
  if (!direction) return;
  const target = nodeScene.selectedNode;
  const box = sceneBounds(target ? [target] : nodeScene.nodes);
  const center = box.isEmpty() ? new THREE.Vector3(0, 0, 0) : box.getCenter(new THREE.Vector3());
  const radius = box.isEmpty() ? 1 : Math.max(box.getBoundingSphere(new THREE.Sphere()).radius, 0.1);
  const distance = (radius / Math.sin(THREE.MathUtils.degToRad(camera.fov / 2))) * 1.3;
  // Straight top/bottom views need a different up vector, otherwise lookAt is
  // degenerate and the camera spins around its own axis.
  camera.up.set(0, Math.abs(direction.y) > 0.5 ? 0 : 1, Math.abs(direction.y) > 0.5 ? -1 : 0);
  controls.target.copy(center);
  camera.position.copy(center).addScaledVector(direction, distance);
  camera.lookAt(center);
  controls.maxDistance = Math.max(12, distance * 1.6);
  camera.far = Math.max(100, distance + radius * 12);
  camera.updateProjectionMatrix();
  controls.update();
  status(`Вид: ${VIEW_LABELS[name]}`);
}

// Substance uses a real orthographic camera. Swapping the camera object under
// OrbitControls touches raycasting, skinning and the QA probes, so this is the
// honest approximation: an 8° telephoto keeps the framing and flattens
// perspective enough to judge a silhouette.
const PERSPECTIVE_FOV = 42;
const TELEPHOTO_FOV = 8;
const TELEPHOTO_PULL = Math.tan(THREE.MathUtils.degToRad(PERSPECTIVE_FOV / 2)) / Math.tan(THREE.MathUtils.degToRad(TELEPHOTO_FOV / 2));
let flatProjection = false;
const fogBase = { near: scene.fog ? scene.fog.near : 7, far: scene.fog ? scene.fog.far : 16 };

function toggleProjection() {
  flatProjection = !flatProjection;
  const direction = camera.position.clone().sub(controls.target);
  const distance = direction.length();
  direction.normalize();
  camera.fov = flatProjection ? TELEPHOTO_FOV : PERSPECTIVE_FOV;
  const next = flatProjection ? distance * TELEPHOTO_PULL : distance / TELEPHOTO_PULL;
  camera.position.copy(controls.target).addScaledVector(direction, next);
  if (scene.fog) {
    const scale = flatProjection ? TELEPHOTO_PULL : 1;
    scene.fog.near = fogBase.near * scale;
    scene.fog.far = fogBase.far * scale;
  }
  camera.far = Math.max(100, next * 4);
  controls.maxDistance = flatProjection ? Math.max(60, next * 1.6) : 12;
  camera.updateProjectionMatrix();
  controls.update();
  status(flatProjection ? 'Проекция: орто (телеобъектив 8°)' : 'Проекция: перспектива 42°');
}

function cameraFrustumPan(dx, dy) {
  const right = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 0);
  const up = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 1);
  const delta = right.multiplyScalar(-dx * 0.004).add(up.multiplyScalar(dy * 0.004));
  camera.position.add(delta);
  controls.target.add(delta);
}

canvas.addEventListener('wheel', (event) => {
  // Глубина рабочей плоскости: Shift + колесо. В режиме вращения объекта
  // Shift+колесо занято рысканием, там плоскость двигают скобками.
  if (event.shiftKey && !event.ctrlKey && state.orbitTarget !== 'object') {
    event.preventDefault();
    nudgePlane(event.deltaY > 0 ? 0.12 : -0.12);
    return;
  }
  if (event.ctrlKey) {
    event.preventDefault();
    const step = event.deltaY > 0 ? -0.05 : 0.05;
    state.brushRadius = THREE.MathUtils.clamp(state.brushRadius + step, 0.3, 2.5);
    brushRadiusInput.value = String(state.brushRadius);
    $('brushRadiusValue').textContent = state.brushRadius.toFixed(2);
    updateRadiusFact();
    return;
  }
  if (state.orbitTarget !== 'object') return;
  event.preventDefault();
  if (event.shiftKey) {
    rotateSelectedYaw(event.altKey ? 1 : 5);
    return;
  }
  const direction = camera.position.clone().sub(controls.target);
  direction.multiplyScalar(event.deltaY > 0 ? 1.08 : 0.92);
  camera.position.copy(controls.target).add(direction);
}, { passive: false });

function rotateSelectedYaw(degrees) {
  const node = nodeScene.selectedNode;
  if (!node) return;
  node.group.rotation.y += THREE.MathUtils.degToRad(degrees);
  commitHistory();
  refreshPrecision();
  status(`Поворот ${degrees > 0 ? '+' : ''}${degrees}°`);
}

// Ten slots, the same count Modeler's radial menu uses. Elastic and Crease are
// deliberately absent: they are variants of Warp and Carve and live in the tool
// list, so the ring stays a quick pick instead of a second menu.
const RADIAL_TOOLS = [
  { id: 'clay', label: 'Clay' },
  { id: 'carve', label: 'Carve' },
  { id: 'smooth', label: 'Smooth' },
  { id: 'inflate', label: 'Inflate' },
  { id: 'flatten', label: 'Flatten' },
  { id: 'warp', label: 'Warp' },
  { id: 'buildup', label: 'Build' },
  { id: 'paint', label: 'Paint' },
  { id: 'tube', label: 'Tube' },
  { id: 'lathe', label: 'Lathe' },
  { id: 'panel', label: 'Panel' },
];

// ---------------------------------------------------------------------------
// Actions menu on right click, after Modeler's Actions menu: the same commands
// the panels hold, but at the cursor and without hunting for the right panel.
// The shortcut is printed on the right of every row, so the menu doubles as a
// cheat sheet.
// ---------------------------------------------------------------------------
const actionsMenuEl = $('actionsMenu');

// Every primitive kind the kernel understands, so "add a primitive" is a real
// choice of shape rather than a box-or-sphere coin flip.
const STACK_PRIMITIVES = {
  box: { label: 'Коробка', build: () => ({ type: 'box', size: { w: 0.5, h: 0.3, d: 0.4 }, radius: 0.08, bevel: 0.045 }) },
  // Цилиндр — тело вращения с плоскими торцами. Прямое ядро, поэтому ступица
  // получается ступицей, а не кольцом: у `lathe` шарики идут по контуру
  // профиля, и прямая образующая даёт полую скорлупу.
  // Фаска 0 по умолчанию: читаемая фаска требует 2.5 ячейки (0.039 при 128³),
  // а это больше 32% полутолщины типового цилиндра 0.16/0.24 — то есть фаска
  // съела бы деталь. Острая кромка на таком размере читается лучше размытой.
  disc: { label: 'Цилиндр', build: () => ({ type: 'disc', radius: 0.16, height: 0.24, bevel: 0 }) },
  // Шов — это вычитание, а не глина: тонкая плита, которая режет канавку между
  // деталями. Без неё мех остаётся одним слитком: булевы операции есть, но
  // каждый шов приходилось бы собирать вручную из коробки в режиме «вычесть».
  // Толщина 0.04 — это 2.6 ячейки на 128³; тоньше сетка просто не разрешает,
  // и «шов» превращается в царапину.
  seam: {
    label: 'Шов',
    build: () => ({
      type: 'box',
      mode: 'subtract',
      sign: -1,
      hardness: 0.92,
      size: { w: 0.52, h: 0.52, d: 0.04 },
      radius: 0,
    }),
  },
  // Решётка — не набор тонких брусков, а одна коробка с прорезями в ядре.
  // Прорезь 0.024 = 1.5 ячейки на 128³; три прорези читаются как вентиляция,
  // а не как царапины. Если делать их отдельными операциями вычитания, они
  // исчезают в сетке и панель выглядит пустой (gibbon06/07).
  vent: {
    label: 'Решётка',
    build: () => ({
      type: 'box',
      size: { w: 0.36, h: 0.06, d: 0.22 },
      bevel: 0.01,
      slots: { axis: 'x', count: 3, width: 0.024, depth: 0.6, backing: '#1e2326' },
    }),
  },
  // Заклёпленная плита: ряд полусфер в ядре, а не сорок шариков в стеке.
  studplate: {
    label: 'Заклёпленная плита',
    build: () => ({
      type: 'box',
      size: { w: 0.34, h: 0.18, d: 0.08 },
      bevel: 0.008,
      studs: { face: 'z', rows: 5, cols: 6, radius: 0.014, color: '#838d92' },
    }),
  },
  blob: { label: 'Сфера', build: () => ({ type: 'blob', center: new THREE.Vector3(), radius: 0.28 }) },
  torus: { label: 'Тор', build: () => ({ type: 'torus', majorRadius: 0.26, minorRadius: 0.08 }) },
  tube: {
    label: 'Трубка',
    build: () => ({
      type: 'tube',
      // Универсальная трубка из наброска: раструбы на концах, ровный стержень
      // в середине, плоские торцы под рез. Ставится и сразу тянется гизмо.
      points: [new THREE.Vector3(-0.42, 0, 0), new THREE.Vector3(0, 0, 0), new THREE.Vector3(0.42, 0, 0)],
      radius: 0.11,
      ...TUBE_PRESETS.flare.apply(),
    }),
  },
  lathe: {
    label: 'Тело вращения',
    build: () => ({
      type: 'lathe',
      profile: [{ y: -0.3, r: 0.16 }, { y: -0.05, r: 0.24 }, { y: 0.2, r: 0.24 }, { y: 0.32, r: 0.12 }],
      radius: 0.06,
    }),
  },
  panel: { label: 'Панель', build: () => ({ type: 'panel', size: { w: 0.42, h: 0.3, d: 0.05 }, radius: 0.05 }) },
};

// Зеркальная копия операции для симметрии примитивов.
//
// Симметрия была только у кисти: лепишь одну половину — вторая появляется сама.
// У примитивов её не было, и симметричный мех приходилось собирать, ставя
// каждую деталь дважды. Это не «ещё одна кнопка», а половина работы.
//
// Математика: геометрия операции задана в её локальных координатах и переводится
// в координаты узла матрицей `frame`. Отражение — это M·(frame·p) =
// (M·frame·M)·(M·p), то есть отражаются И рамка, И локальные точки. Если
// отразить только рамку, деталь повернётся не в ту сторону и «уедет» по оси.
const MIRROR_AXIS = { x: 0, y: 1, z: 2 };

function mirrorOp(op, axis) {
  const i = MIRROR_AXIS[axis];
  if (i === undefined) return null;
  const p = new THREE.Vector3();
  const q = new THREE.Quaternion();
  const s = new THREE.Vector3();
  op.frame.decompose(p, q, s);
  p.setComponent(i, -p.getComponent(i));
  // У сопряжённого поворота знак меняют две компоненты — те, что не совпадают
  // с осью отражения.
  const qa = [q.x, q.y, q.z];
  qa[(i + 1) % 3] *= -1;
  qa[(i + 2) % 3] *= -1;

  const mirrorLocal = (v) => {
    const out = v.clone();
    out.setComponent(i, -out.getComponent(i));
    return out;
  };

  return {
    ...op,
    id: `op${Date.now()}${Math.round(Math.random() * 1000)}`,
    // Копия помнит, чья она: в инспекторе она сворачивается в родителя, а не
    // занимает отдельную строку. Имя и группа наследуются, иначе зеркало
    // выпадает из схемы сборки.
    mirrorOf: op.id,
    mirrorAxis: axis,
    frame: new THREE.Matrix4().compose(p, new THREE.Quaternion(qa[0], qa[1], qa[2], q.w), s),
    points: op.points ? op.points.map(mirrorLocal) : undefined,
    center: op.center ? mirrorLocal(op.center) : undefined,
    size: op.size ? { ...op.size } : undefined,
    profile: op.profile ? op.profile.map((point) => ({ ...point })) : undefined,
    pipe: op.pipe ? { ...op.pipe } : undefined,
    ribs: op.ribs ? { ...op.ribs } : undefined,
    ends: op.ends ? JSON.parse(JSON.stringify(op.ends)) : undefined,
  };
}

function addStackPrimitive(node, kind) {
  const definition = STACK_PRIMITIVES[kind];
  if (!node || !definition) return null;
  const op = {
    id: `op${Date.now()}${Math.round(Math.random() * 1000)}`,
    mode: 'union',
    sign: 1,
    hardness: 0.6,
    strengthFactor: 1.05,
    blend: 0,
    // Placed off the node centre: a primitive created inside existing clay looks
    // like a button that did nothing.
    frame: new THREE.Matrix4().makeTranslation(0.5, 0.15, 0),
    color: state.brushColor,
    ...definition.build(),
  };
  // Тонкая деталь на сетке 64 превращается в шестигранник: у трубки радиус
  // 0.055 — это 2.6 ячейки, и круглое сечение читается многогранником. Молча
  // поднимаем сетку под самую мелкую деталь примитива; художник получает то,
  // что заказал, а не «баг геометрии».
  const needed = neededResolution(op);
  let raised = 0;
  if (needed > node.resolution) {
    raised = node.resolution;
    node.resolution = Math.min(128, needed);
  }
  node.ops.push(op);
  // Симметрия примитивов: одна поставленная деталь — и её отражения по тем же
  // осям, что у кисти. Гизмо остаётся на исходной, чтобы тянуть было что.
  const twins = [];
  for (const axis of ['x', 'y', 'z']) {
    if (!state[`symmetry${axis.toUpperCase()}`]) continue;
    const twin = mirrorOp(op, axis);
    if (twin) {
      node.ops.push(twin);
      twins.push(twin);
    }
  }
  state.selectedOpId = op.id;
  requestNodeRebuild(node);
  commitHistory();
  refreshProperties();
  syncGizmo();
  const tail = twins.length ? ` · зеркало ×${twins.length + 1}` : '';
  status((raised
    ? `Примитив добавлен: ${definition.label} · сетка ${raised}³ → ${node.resolution}³ под толщину детали`
    : `Примитив добавлен: ${definition.label}`) + tail);
  return op;
}

// Самая мелкая деталь примитива и сколько ячеек ей нужно.
//
// Одной цифры мало: у гребня гофры и у кромки муфты разные требования. Гребень
// — это форма, ему нужно пять ячеек; муфта — мягкое утолщение, ей хватает трёх
// с половиной. Если валить всё в «пять ячеек», любая труба требует сетку 192.
function primitiveGridDemand(op) {
  if (!op || !op.type) return null;
  // Коробка, цилиндр и шов требуют сетки не меньше, чем трубка: у них мелкая
  // деталь — это фаска, высота или толщина реза, а не радиус кисти.
  if (op.type === 'disc') {
    const radius = Math.max(0.01, op.radius ?? 0.16);
    const height = Math.max(0.01, op.height ?? 0.24);
    const bevel = op.bevel ?? 0;
    // Фаска меряется по своей ширине, а не по удвоенной: видимая грань — это
    // полоса шириной `bevel`, и чтобы она читалась фасоном, а не скруглением,
    // поперёк неё нужно 2.5 ячейки. Раньше здесь стояло `bevel * 2`, и фаска
    // 0.022 на 128³ считалась достаточной, хотя это 1.4 ячейки: на рендере
    // робота №4 все плиты выглядели оплавленными.
    const feature = Math.min(radius * 2, height, bevel > 1e-5 ? bevel : Infinity);
    return { feature: Math.max(0.004, feature), cells: bevel > 1e-5 ? 2.5 : 4 };
  }
  if (op.type === 'box') {
    const size = op.size || { w: 0.5, h: 0.3, d: 0.4 };
    const thinnest = Math.max(0.004, Math.min(size.w, size.h, size.d));
    // У шва и плиты самая мелкая деталь — не габарит, а фаска: она задаёт,
    // читается кромка металлом или срезом.
    const bevel = op.bevel ?? 0;
    if (op.studs) {
      const radius = Math.max(0.004, op.studs.radius ?? 0.012);
      return { feature: Math.min(thinnest, radius), cells: 2.5 };
    }
    if (op.slots) {
      // Прорезь решётки — самая мелкая деталь: она обязана занимать не меньше
      // 2.5 ячейки, иначе превращается в сплошную плиту (ровно так gibbon07 потерял
      // вентиляцию на верхе горба).
      const slot = Math.max(0.004, op.slots.width ?? 0.024);
      return { feature: Math.min(thinnest, slot), cells: 2.5 };
    }
    return bevel > 1e-5
      ? { feature: Math.min(thinnest, bevel), cells: 2.5 }
      : { feature: thinnest, cells: 3.5 };
  }
  if (op.type !== 'tube') return null;
  const radius = Math.max(0.01, (op.radius ?? 0.075) * 0.5);
  let demand = { feature: radius * 2, cells: 5 };
  const tighter = (feature, cells) => {
    if (feature > 1e-6 && feature / cells < demand.feature / demand.cells) demand = { feature, cells };
  };
  const pts = (op.points || []).map((p) => p.clone().applyMatrix4(op.frame || new THREE.Matrix4()));
  const length = pts.length >= 2
    ? (op.pipe ? new PipePath(pts, op.pipe.fillet ?? 0.05) : new THREE.CatmullRomCurve3(pts)).getLength()
    : 1;
  const count = op.ribs?.count ?? 0;
  if (count > 0) tighter(length / count, 5);
  if (op.pipe) {
    // Посадка на стыке — самая мелкая деталь трубы. Каждая форма требует
    // своего: у муфты это её ширина, у фланца — коническая шейка, у хомута —
    // полоса и зазор между лентами.
    const halfWidth = Math.max(0.008, op.pipe.collar ?? 0.032);
    const fitting = op.pipe.fitting ?? 'collar';
    if (fitting === 'flange') tighter(halfWidth * 0.55, 3.5);
    else if (fitting === 'clamp') {
      tighter(halfWidth * 1.5, 3.5);
      const bands = Math.min(12, Math.round(op.pipe.bands ?? 0));
      if (bands > 0) tighter(length / bands, 4);
    } else tighter(halfWidth * 2, 3.5);
  }
  return demand;
}

// Ячейка узла: поле шире куба на FIELD_EXTENT, а сетка полного brick'а — res×1.2.
// В координатах узла это 2 / resolution.
function nodeCellSize(node) {
  return 2 / Math.max(32, node.resolution);
}

// Ступени сетки: произвольное 91³ в списке выглядело бы опечаткой.
const RESOLUTION_STEPS = [32, 48, 56, 64, 72, 80, 96, 112, 128];

function snapResolution(value) {
  return RESOLUTION_STEPS.find((step) => step >= value) ?? 128;
}

function neededResolution(op) {
  const demand = primitiveGridDemand(op);
  if (!demand) return 0;
  return snapResolution(Math.ceil((demand.cells * 2) / demand.feature));
}

// Плашка «сетка груба» — общая для всех примитивов. Раньше она жила только в
// панели трубки, и коробка с цилиндром молча читались гранями: художник ставил
// шов 0.016 на сетке 128 (это одна ячейка), не видел канавки и решал, что
// инструмент не работает.
function renderGridNote(el, node, op) {
  const demand = primitiveGridDemand(op);
  el.innerHTML = '';
  if (!demand) {
    el.hidden = true;
    return;
  }
  const cells = demand.feature / nodeCellSize(node);
  if (cells >= demand.cells) {
    el.hidden = true;
    return;
  }
  el.hidden = false;
  const text = document.createElement('span');
  text.className = 'tree-tag warn';
  text.textContent = `сетка груба: ${cells.toFixed(1)} ячейки на деталь`;
  text.title = 'Деталь мельче сетки узла — она читается гранями, а не формой';
  el.appendChild(text);
  const target = Math.min(128, neededResolution(op));
  if (target > node.resolution) {
    el.appendChild(rowButton(`${node.resolution}³ → ${target}³`, 'Поднять разрешение узла под мелкую деталь', () => {
      node.resolution = target;
      requestNodeRebuild(node);
      commitHistory();
      refreshProperties();
      status(`Resolution ${node.name}: ${target}³ под мелкую деталь`);
    }, 'mini'));
  } else {
    // Сетка уже на максимуме: честно говорим, что предел достигнут и почему.
    const cap = document.createElement('span');
    cap.className = 'hint';
    cap.textContent = `предел 128³: деталь ${demand.feature.toFixed(3)} — ${cells.toFixed(1)} ячейки`;
    el.appendChild(cap);
  }
}

function closeActions() {
  if (!actionsMenuEl || actionsMenuEl.hidden) return;
  actionsMenuEl.hidden = true;
  actionsMenuEl.innerHTML = '';
}

function menuRow(label, hint, onClick, glyph = '') {
  const button = document.createElement('button');
  button.className = 'menu-row';
  const glyphEl = document.createElement('span');
  glyphEl.className = 'menu-glyph';
  glyphEl.textContent = glyph;
  const labelEl = document.createElement('span');
  labelEl.className = 'menu-label';
  labelEl.textContent = label;
  const hintEl = document.createElement('span');
  hintEl.className = 'menu-hint';
  hintEl.textContent = hint;
  button.append(glyphEl, labelEl, hintEl);
  button.addEventListener('click', (event) => {
    event.stopPropagation();
    closeActions();
    onClick();
  });
  return button;
}

function menuTitle(text) {
  const title = document.createElement('div');
  title.className = 'menu-title';
  title.textContent = text;
  return title;
}

function menuSeparator() {
  const separator = document.createElement('div');
  separator.className = 'menu-sep';
  return separator;
}

function openActions(clientX, clientY) {
  const hit = raycastNode(clientX, clientY);
  if (hit?.node && hit.node !== nodeScene.selectedNode && !nodeScene.activeZone) {
    nodeScene.setSelected(hit.node);
    refreshAll();
  }
  const node = nodeScene.selectedNode;
  actionsMenuEl.innerHTML = '';

  actionsMenuEl.appendChild(menuTitle(node ? `Действия · ${node.name}` : 'Действия'));

  actionsMenuEl.appendChild(menuTitle('Добавить примитив'));
  for (const [kind, definition] of Object.entries(STACK_PRIMITIVES)) {
    const row = menuRow(definition.label, '', () => addStackPrimitive(node, kind), '＋');
    if (!node) row.disabled = true;
    actionsMenuEl.appendChild(row);
  }
  actionsMenuEl.appendChild(menuSeparator());

  const found = selectedOpEntry();
  const op = found?.op;
  const dup = menuRow('Дублировать примитив', 'Ctrl+D', () => duplicateSelectedOp(), '⧉');
  const mute = menuRow(op?.enabled === false ? 'Включить в вычисление' : 'Заглушить примитив', '', () => {
    if (!op) return;
    op.enabled = op.enabled === false;
    requestNodeRebuild(found.node);
    commitHistory();
    refreshProperties();
    syncGizmo();
  }, '◉');
  const del = menuRow('Удалить примитив', 'Del', () => deleteSelectedOp(), '✕');
  for (const row of [dup, mute, del]) {
    if (!op) row.disabled = true;
    actionsMenuEl.appendChild(row);
  }
  actionsMenuEl.appendChild(menuSeparator());

  actionsMenuEl.appendChild(menuTitle('Узел'));
  actionsMenuEl.appendChild(menuRow('Войти в зону проработки', 'S', () => {
    if (node) enterNodeZone(node);
  }, '↳'));
  actionsMenuEl.appendChild(menuRow('Выйти из зоны', 'Alt+S', () => exitZone(), '↑'));
  actionsMenuEl.appendChild(menuRow('Запечь в глину', '', () => bakeSelectedNode(), '▣'));
  // The tutorial's working loop: copy the part, try a variant, line the
  // variants up. All three are one click away because that is how often they
  // are used once the blockout is done.
  const nodeDup = menuRow('Дублировать деталь', 'Ctrl+Shift+D', () => duplicateNode(), '⧉');
  if (!node) nodeDup.disabled = true;
  actionsMenuEl.appendChild(nodeDup);
  actionsMenuEl.appendChild(menuRow('Разложить варианты в ряд', '', () => lineupParts(), '⋯'));
  actionsMenuEl.appendChild(menuRow(nodeScene.platesVisible ? 'Скрыть подставки' : 'Показать подставки', '', () => togglePlates(), '▭'));
  actionsMenuEl.appendChild(menuRow(node?.visible === false ? 'Показать узел' : 'Скрыть узел', 'H', () => {
    if (!node) return;
    node.visible = !node.visible;
    node.group.visible = node.visible;
    refreshTree();
    syncGizmo();
    status(`${node.name}: ${node.visible ? 'видим' : 'скрыт'}`);
  }, '◐'));
  actionsMenuEl.appendChild(menuRow('Сбросить трансформацию', 'Shift+R', () => resetSelectedTransform(), '⟲'));
  actionsMenuEl.appendChild(menuSeparator());
  actionsMenuEl.appendChild(menuRow('Вписать в кадр', 'F', () => frameSelection(false), '⌖'));

  const rect = viewport.getBoundingClientRect();
  actionsMenuEl.hidden = false;
  // Measure after unhiding, otherwise offsetWidth is 0 and the menu always
  // hangs off the right edge.
  const width = actionsMenuEl.offsetWidth;
  const height = actionsMenuEl.offsetHeight;
  const x = THREE.MathUtils.clamp(clientX - rect.left, 6, Math.max(6, rect.width - width - 6));
  const y = THREE.MathUtils.clamp(clientY - rect.top, 6, Math.max(6, rect.height - height - 6));
  actionsMenuEl.style.left = `${x}px`;
  actionsMenuEl.style.top = `${y}px`;
}

function bakeSelectedNode() {
  const node = nodeScene.selectedNode;
  if (!node) return status('Запекать нечего: узел не выбран');
  if (!node.ops.length) return status('В узле нет глины для запекания');
  nodeScene.bake(node);
  commitHistory();
  refreshAll();
  syncGizmo();
  status(`Запечено: ${node.name}`);
}

document.addEventListener('pointerdown', (event) => {
  if (actionsMenuEl && !actionsMenuEl.hidden && !actionsMenuEl.contains(event.target)) closeActions();
}, true);

function buildRadial() {
  radialEl.innerHTML = '';
  const center = 115;
  const ring = 88;
  RADIAL_TOOLS.forEach((tool, index) => {
    const button = document.createElement('button');
    button.textContent = tool.label;
    button.dataset.tool = tool.id;
    const angle = -Math.PI / 2 + (index * Math.PI * 2) / RADIAL_TOOLS.length;
    button.style.left = `${center + Math.cos(angle) * ring - 23}px`;
    button.style.top = `${center + Math.sin(angle) * ring - 23}px`;
    button.addEventListener('click', () => {
      setTool(tool.id);
      radialEl.hidden = true;
    });
    radialEl.appendChild(button);
  });
  const hub = document.createElement('div');
  hub.className = 'hub';
  hub.textContent = 'VC';
  radialEl.appendChild(hub);
}

function openRadial(clientX, clientY) {
  const rect = viewport.getBoundingClientRect();
  let x = clientX - rect.left;
  let y = clientY - rect.top;
  // Half of the 230 px ring plus a margin: clamping to the old 100 px let the
  // outer buttons hang off the viewport edge.
  x = THREE.MathUtils.clamp(x, 122, Math.max(122, rect.width - 122));
  y = THREE.MathUtils.clamp(y, 122, Math.max(122, rect.height - 122));
  radialEl.style.left = `${x}px`;
  radialEl.style.top = `${y}px`;
  radialEl.hidden = false;
  for (const button of radialEl.querySelectorAll('button')) {
    button.classList.toggle('active', button.dataset.tool === state.tool);
  }
}

function setTool(tool) {
  state.tool = tool;
  toolSelect.value = tool;
  brushCursor.visible = false;
  brushOverlay.hidden = true;
  syncBrushUI();
  status(`Инструмент: ${toolSelect.selectedOptions[0]?.text || tool}`);
}

// ---------------------------------------------------------------------------
// Workflow stages, after the order the VR tutorial works in: block out with
// big boxes, shape the mass, cut the details, paint, then present the variants
// on stands. This is a strip, not a wizard — the point is that the tool, the
// brush size and the falloff change together with one click, because switching
// from a 1.4-radius block brush to a 0.4-radius crease by hand is four
// controls and the moment is lost.
// ---------------------------------------------------------------------------
const STAGES = {
  block: {
    label: 'Блокинг',
    hint: 'Крупные блоки: сначала масса, потом силуэт. Коробка + ступенчатый спад = читаемый объём',
    brush: { tool: 'clay', shape: 'cube', radius: 1.45, depth: 1.2, softness: 0.3, falloff: 'smoothstep', stroke: 'direct', spacing: 0.4 },
  },
  form: {
    label: 'Форма',
    hint: 'Тяните и сглаживайте: Warp двигает уже стоящую глину, Smooth убирает шум блока',
    brush: { tool: 'warp', shape: 'sphere', radius: 1.15, depth: 1, softness: 0.6, falloff: 'smooth', stroke: 'direct', spacing: 0.35 },
  },
  detail: {
    label: 'Детали',
    hint: 'Мелкая кисть и жёсткий спад: канавки Crease, панели примитивами, фаски',
    brush: { tool: 'crease', shape: 'sphere', radius: 0.42, depth: 1.5, softness: 0.18, falloff: 'sharp', stroke: 'steady', spacing: 0.22 },
  },
  paint: {
    label: 'Краска',
    hint: 'Сначала крупные пятна цвета, потом акценты. Краска не меняет форму',
    brush: { tool: 'paint', shape: 'sphere', radius: 0.9, depth: 1, softness: 0.6, falloff: 'smooth', stroke: 'direct', spacing: 0.35, paintRate: 0.7 },
  },
  show: {
    label: 'Подача',
    hint: 'Подставки под деталями, дубли деталей и «В ряд» — линейка вариантов, как на подаче',
    brush: { tool: 'select' },
  },
};

function setStage(id) {
  const stage = STAGES[id];
  if (!stage) return;
  state.stage = id;
  const brush = stage.brush;
  if (brush.tool) setTool(brush.tool);
  if (brush.shape) state.brushShape = brush.shape;
  if (brush.radius != null) state.brushRadius = brush.radius;
  if (brush.depth != null) state.brushDepth = brush.depth;
  if (brush.softness != null) state.brushSoftness = brush.softness;
  if (brush.falloff) state.falloff = brush.falloff;
  if (brush.stroke) state.strokeMode = brush.stroke;
  if (brush.spacing != null) state.spacing = brush.spacing;
  if (brush.paintRate != null) state.paintRate = brush.paintRate;
  // Presentation hides the work grid; every other stage needs it back, because
  // a model with no ground reads as floating in the void.
  groundGrid.visible = id !== 'show';
  if (id === 'show') nodeScene.setPlatesVisible(true);
  syncBrushUI();
  refreshStageBar();
  if (stage.hint) status(stage.hint);
}

function refreshStageBar() {
  const hint = $('stageHint');
  for (const button of document.querySelectorAll('.stage-btn')) {
    button.classList.toggle('active', button.dataset.stage === state.stage);
  }
  if (hint) hint.textContent = STAGES[state.stage]?.hint || '';
  const platesButton = $('qaPlates');
  if (platesButton) platesButton.classList.toggle('active', nodeScene.platesVisible);
}

function duplicateNode() {
  const node = nodeScene.selectedNode;
  if (!node) return status('Дублировать нечего: узел не выбран');
  if (nodeScene.activeZone) return status('Выйдите из зоны, чтобы дублировать деталь');
  const copy = nodeScene.duplicate(node);
  if (!copy) return status('Не удалось дублировать');
  nodeScene.setSelected(copy);
  commitHistory();
  refreshAll();
  status(`Деталь продублирована: ${copy.name}`);
  return copy;
}

// Новая деталь в воздухе. В видео кусок набирают прямо перед собой, а не
// «создают объект и потом переносят» — поэтому деталь появляется в точке
// рабочей плоскости под курсором, уже выбранной и готовой к первому штриху.
function createDetailAt(point) {
  const node = nodeScene.createNode({
    name: nodeScene.uniqueName('Деталь'),
    type: 'clay',
    position: point.toArray(),
    scale: [1, 1, 1],
    resolution: 64,
    ops: [],
  });
  nodeScene.setSelected(node);
  planeState.anchor.copy(point);
  refreshTree();
  return node;
}

function addDetailAtPlane() {
  const point = state.lastPointer
    ? (planePointAt(state.lastPointer.x, state.lastPointer.y) || planeState.anchor.clone())
    : planeState.anchor.clone();
  if (nodeScene.activeZone) nodeScene.exitZone();
  const node = createDetailAt(point);
  commitHistory();
  refreshAll();
  status(`${node.name}: деталь на плоскости, рисуйте пером`);
  return node;
}

// Отбор вариантов по фиксированной рубрике — прямая реализация вывода из
// исследования: помогает не число проходов, а сравнение и откат. Художник
// решает, что красиво; рубрика отвечает на другой вопрос — не развалилась ли
// форма (масса, детали, замкнутость, бюджет).
let comparePanel = null;

function closeCompare() {
  if (comparePanel) {
    comparePanel.remove();
    comparePanel = null;
  }
}

function compareVariants() {
  closeCompare();
  const selected = nodeScene.selectedNode;
  if (!selected) return status('Выберите деталь, чтобы сравнить варианты');
  const base = NodeScene.baseName(selected.name);
  const ranked = nodeScene.rankVariants(base);
  if (ranked.length < 2) return status('Нужен второй вариант: Ctrl+Shift+D, затем «Сравнить»');

  const winner = ranked[0];
  const newest = ranked[ranked.length - 1];
  const margin = winner.metrics.score - (ranked[1]?.metrics.score ?? 0);

  const panel = document.createElement('div');
  panel.className = 'compare-panel';
  const rows = ranked.map((item, i) => `
    <tr class="${i === 0 ? 'cp-win' : ''}">
      <td>${i === 0 ? '★ ' : ''}${item.node.name}</td>
      <td>${item.metrics.score}</td>
      <td>${Math.round(item.metrics.tris / 100) / 10}k</td>
      <td>${item.metrics.fill}</td>
      <td>${item.metrics.open}</td>
    </tr>`).join('');

  panel.innerHTML = `
    <div class="cp-head">Отбор вариантов · ${base}</div>
    <div class="cp-rubric">Масса 25% · детали 30% · оболочка 25% · бюджет 10% · симметрия 10%</div>
    <table class="cp-table">
      <thead><tr><th>Вариант</th><th>Балл</th><th>Треуг.</th><th>Масса</th><th>Дыры</th></tr></thead>
      <tbody>${rows}</tbody>
    </table>
    <div class="cp-note">${winner.node.name} лучше на ${margin.toFixed(1)} балла${
  winner === newest ? ' — новый вариант принят' : ' — новый вариант откатывается'}</div>
    <div class="cp-foot">
      <button id="cpKeep" class="mini">Оставить ${winner.node.name}</button>
      <button id="cpClose" class="mini">Закрыть</button>
    </div>`;
  viewport.appendChild(panel);
  comparePanel = panel;
  panel.querySelector('#cpClose').addEventListener('click', closeCompare);
  panel.querySelector('#cpKeep').addEventListener('click', () => keepVariant(winner.node, ranked));
  status(`Отбор: лидер ${winner.node.name} (${winner.metrics.score})`);
}

function keepVariant(winner, ranked) {
  for (const item of ranked) {
    if (item.node === winner) continue;
    const node = item.node;
    nodeScene.nodes = nodeScene.nodes.filter((n) => n !== node);
    node.dispose();
  }
  nodeScene.setSelected(winner);
  closeCompare();
  commitHistory();
  refreshAll();
  status(`Оставлен ${winner.node.name}, остальные варианты удалены (Ctrl+Z вернёт)`);
}

function lineupParts() {
  const result = nodeScene.lineup();
  if (result.count < 2) {
    return status('Нужен хотя бы один вариант: продублируйте деталь (Ctrl+Shift+D) и повторите');
  }
  if (!nodeScene.platesVisible) nodeScene.setPlatesVisible(true);
  commitHistory();
  refreshAll();
  // The row lands in front of the model, which is usually outside the current
  // framing — a shelf the user has to hunt for is not a shelf. Frame the whole
  // scene so the figure and its variants are readable together, the way the
  // tutorial ends up.
  frameSelection(true);
  status(`В ряд: ${result.count} варианта на подставках`);
}

function togglePlates() {
  nodeScene.setPlatesVisible(!nodeScene.platesVisible);
  refreshStageBar();
  status(nodeScene.platesVisible ? 'Подставки включены' : 'Подставки выключены');
}

function rowButton(label, title, onClick, className = 'mini') {
  const button = document.createElement('button');
  button.className = className;
  button.textContent = label;
  button.title = title;
  button.addEventListener('click', (event) => {
    event.stopPropagation();
    onClick();
  });
  return button;
}

function refreshTree() {
  // Новые и восстановленные узлы (undo, дублирование, новый документ) приходят
  // без замера контакта — меряем один раз, при первом попадании в дерево.
  for (const node of nodeScene.nodes) {
    if (node.fields?.length && node.contact === undefined) nodeScene.measureContacts(node);
  }
  treeEl.innerHTML = '';
  const walk = (node, depth) => {
    const row = document.createElement('div');
    row.className = 'tree-row';
    if (node === nodeScene.selectedNode) row.classList.add('selected');
    if (!node.group.visible) row.classList.add('dim');
    row.style.paddingLeft = `${4 + depth * 12}px`;

    const name = document.createElement('span');
    name.className = 'tree-name';
    name.textContent = node.name;
    row.appendChild(name);

    const tag = document.createElement('span');
    tag.className = 'tree-tag';
    const typeLabels = { zone: 'зона', baked: 'запечено', clay: 'глина', group: 'группа' };
    tag.textContent = typeLabels[node.type] || node.type;
    row.appendChild(tag);

    // Деталь висит в воздухе — говорим об этом прямо в дереве. Без VR глубину
    // не видно: с одного ракурса часть кажется приставленной к корпусу, а
    // с другого между ними щель в две десятых.
    if (node.contact && node.contact.touching === false) {
      const warn = document.createElement('span');
      warn.className = 'tree-tag warn';
      const gap = node.contact.gap;
      warn.textContent = gap != null && gap > 0.005 ? `отрыв ${gap.toFixed(2)}` : 'отрыв';
      warn.title = node.contact.neighbour
        ? `Не соприкасается с «${node.contact.neighbour.name}» · C — притянуть`
        : 'Не соприкасается с остальными деталями · C — притянуть';
      row.classList.add('detached');
      row.appendChild(warn);
      row.appendChild(rowButton('⇥', 'Притянуть к ближайшей детали (C)', () => snapNode(node)));
    }

    row.appendChild(rowButton('↳', 'Войти в область проработки', () => enterNodeZone(node)));
    row.addEventListener('mouseenter', () => { state.hoverNodeId = node.id; });
    row.addEventListener('mouseleave', () => {
      if (state.hoverNodeId === node.id) state.hoverNodeId = null;
    });
    row.addEventListener('click', () => {
      nodeScene.setSelected(node);
      refreshAll();
    });
    treeEl.appendChild(row);

    for (const child of node.children) walk(child, depth + 1);
  };

  for (const node of nodeScene.nodes.filter((n) => !n.parent)) walk(node, 0);

  const zone = nodeScene.activeZone;
  breadcrumbEl.textContent = zone ? `Root / ${zone.name} · локальная система · ${zone.resolution}³` : 'Root · глобальная система';
  exitZoneButton.hidden = !zone;
}

// Притянуть деталь к ближайшей чужой до касания. Закрывает ровно ту проблему,
// из-за которой на плоском экране детали висят в воздухе: глубину не видно,
// а зазор закрывается одним действием.
function snapNode(node) {
  const target = node || nodeScene.selectedNode;
  if (!target) return;
  const shift = nodeScene.snapToNeighbours(target);
  if (!shift) {
    status(`${target.name}: притягивать некуда — рядом ничего нет`);
    return;
  }
  target.group.updateMatrixWorld(true);
  updateSelectionHelper();
  if (nodeScene.platesVisible) nodeScene.refreshPlates();
  refreshAll();
  commitHistory();
  status(`${target.name} притянута к ближайшей детали · сдвиг ${shift.length().toFixed(2)}`);
}

function enterNodeZone(node) {  if (node.type !== 'zone' && node.type !== 'clay') {
    status('Обычную группу нельзя открыть как область проработки');
    return;
  }
  nodeScene.enterZone(node);
  frameNode(node);
  refreshAll();
  status(`Вход в ${node.name} · ${node.resolution}³`);
}

function exitZone() {
  nodeScene.exitZone();
  refreshAll();
  status('Возврат к целому объекту');
}

function frameNode(node) {
  if (!node?.fields.length) return;
  node.group.updateWorldMatrix(true, true);
  const box = new THREE.Box3();
  for (const field of node.fields) {
    field.updateWorldMatrix(true, false);
    box.expandByObject(field);
  }
  if (box.isEmpty()) return;
  const center = box.getCenter(new THREE.Vector3());
  const size = box.getSize(new THREE.Vector3());
  const radius = Math.max(size.length() * 0.75, 0.35);
  const direction = camera.position.clone().sub(controls.target).normalize();
  controls.target.copy(center);
  camera.position.copy(center).addScaledVector(direction, radius * 2.4);
  controls.update();
}

function field(label, element) {
  const wrap = document.createElement('label');
  const text = document.createElement('span');
  text.textContent = label;
  wrap.append(text, element);
  return wrap;
}

// ---------------------------------------------------------------------------
// Трубка: пресеты, профиль толщины и торцы.
//
// Набросок художника сводится к двум окнам: сечение-торец (окно 1) и кривая
// толщины вдоль длины (окно 2). Поэтому в панели ровно две вещи, которые надо
// трогать руками: маленький редактор профиля и два торца. Остальное —
// пресеты, чтобы трубка ставилась одной кнопкой и сразу тянулась гизмо.
// ---------------------------------------------------------------------------

const PROFILE_T = [0, 0.33, 0.66, 1];

function ensureTubeProfile(op) {
  if (!Array.isArray(op.profile) || op.profile.length < 2) {
    op.profile = PROFILE_T.map((t) => ({ t, r: 1 }));
  }
  return op.profile;
}

function tubeProfileEditor(node, op) {
  const W = 172;
  const H = 56;
  const PAD = 7;
  const R_MAX = 2.6;
  const baseline = H - PAD;
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  svg.setAttribute('viewBox', `0 0 ${W} ${H}`);
  svg.setAttribute('class', 'tube-profile');
  svg.setAttribute('role', 'img');

  const yFor = (r) => baseline - (THREE.MathUtils.clamp(r, 0.1, R_MAX) / R_MAX) * (H - PAD * 2);
  const rFor = (y) => THREE.MathUtils.clamp(((baseline - y) / (H - PAD * 2)) * R_MAX, 0.1, R_MAX);

  const axis = document.createElementNS('http://www.w3.org/2000/svg', 'line');
  axis.setAttribute('x1', 2);
  axis.setAttribute('x2', W - 2);
  axis.setAttribute('y1', baseline);
  axis.setAttribute('y2', baseline);
  axis.setAttribute('class', 'tp-axis');
  svg.appendChild(axis);

  const curve = document.createElementNS('http://www.w3.org/2000/svg', 'path');
  curve.setAttribute('class', 'tp-curve');
  svg.appendChild(curve);

  const handles = [];
  const draw = () => {
    const profile = ensureTubeProfile(op);
    const steps = 60;
    let d = '';
    for (let i = 0; i <= steps; i += 1) {
      const t = i / steps;
      const r = tubeProfileAt(profile, t);
      const x = 2 + t * (W - 4);
      const y = yFor(r);
      d += `${i === 0 ? 'M' : 'L'}${x.toFixed(1)},${y.toFixed(1)}`;
    }
    // Зеркальная половина: трубка симметрична относительно оси, и художнику
    // понятнее видеть толщину, а не половину толщины.
    for (let i = steps; i >= 0; i -= 1) {
      const t = i / steps;
      const r = tubeProfileAt(profile, t);
      const x = 2 + t * (W - 4);
      const y = baseline + (baseline - yFor(r));
      d += `L${x.toFixed(1)},${Math.min(H - 1, y).toFixed(1)}`;
    }
    curve.setAttribute('d', `${d}Z`);
    handles.forEach((handle, index) => {
      const point = profile[index];
      if (!point) return;
      handle.setAttribute('cx', (2 + point.t * (W - 4)).toFixed(1));
      handle.setAttribute('cy', yFor(point.r).toFixed(1));
    });
  };

  ensureTubeProfile(op).forEach((point, index) => {
    const handle = document.createElementNS('http://www.w3.org/2000/svg', 'circle');
    handle.setAttribute('r', 4);
    handle.setAttribute('class', 'tp-handle');
    svg.appendChild(handle);
    handles.push(handle);

    const move = (event) => {
      const rect = svg.getBoundingClientRect();
      const y = ((event.clientY - rect.top) / rect.height) * H;
      op.profile[index].r = Number(rFor(y).toFixed(3));
      draw();
      requestNodeRebuild(node);
    };
    handle.addEventListener('pointerdown', (event) => {
      event.preventDefault();
      handle.setPointerCapture(event.pointerId);
      const up = () => {
        handle.releasePointerCapture(event.pointerId);
        handle.removeEventListener('pointermove', move);
        handle.removeEventListener('pointerup', up);
        commitHistory();
      };
      handle.addEventListener('pointermove', move);
      handle.addEventListener('pointerup', up);
      move(event);
    });
  });

  draw();
  const wrap = document.createElement('div');
  wrap.className = 'tube-profile-wrap';
  wrap.title = 'Толщина по длине: тяните точки вверх и вниз';
  wrap.appendChild(svg);
  const hint = document.createElement('div');
  hint.className = 'hint';
  hint.textContent = 'Толщина по длине — тяните точки';
  wrap.appendChild(hint);
  return wrap;
}

function tubeControls(node, op) {
  const wrap = document.createElement('div');
  wrap.className = 'tube-controls';

  const presets = document.createElement('div');
  presets.className = 'tube-presets';
  for (const [key, preset] of Object.entries(TUBE_PRESETS)) {
    const button = rowButton(preset.label, preset.hint, () => {
      Object.assign(op, preset.apply());
      // Профиль из пресета копируется, иначе пресеты делили бы один массив.
      if (op.profile) op.profile = op.profile.map((p) => ({ ...p }));
      requestNodeRebuild(node);
      commitHistory();
      refreshProperties();
      status(`Трубка: ${preset.label.toLowerCase()}`);
    }, 'mini tube-preset');
    button.dataset.preset = key;
    presets.appendChild(button);
  }
  wrap.appendChild(presets);

  // Труба: отвод, муфта и её выступ. Показываются только у прямого пути —
  // у сплайна отводов нет, и ползунки были бы враньём.
  if (op.pipe) {
    const addPipeRange = (label, min, max, step, key, title) => {
      const input = document.createElement('input');
      input.type = 'range';
      input.min = String(min);
      input.max = String(max);
      input.step = String(step);
      input.value = String(op.pipe[key] ?? min);
      input.title = title;
      input.dataset.pipe = key;
      input.addEventListener('input', () => {
        op.pipe[key] = Number(input.value);
        requestNodeRebuild(node);
        refreshGrid();
      });
      input.addEventListener('change', () => commitHistory());
      wrap.appendChild(field(label, input));
    };
    addPipeRange('Отвод', 0.006, 0.2, 0.002, 'fillet', 'Радиус скругления на повороте: меньше — круче отвод');
    addPipeRange('Посадка', 0.008, 0.08, 0.002, 'collar', 'Полуширина посадки на стыке');
    addPipeRange('Выступ', 0, 0.8, 0.02, 'bulge', 'Насколько посадка толще самой трубы');

    // Форма посадки. Это три разных предмета, а не три степени одного:
    // муфта — сварной шов, фланец — плита с шейкой, хомут — стальная лента.
    const fitting = document.createElement('select');
    for (const [value, text] of [['collar', 'Муфта — сварной стык'], ['flange', 'Фланец — плита с шейкой'], ['clamp', 'Хомут — стальная лента']]) {
      const option = document.createElement('option');
      option.value = value;
      option.textContent = text;
      fitting.appendChild(option);
    }
    fitting.value = op.pipe.fitting ?? 'collar';
    fitting.dataset.pipe = 'fitting';
    fitting.addEventListener('change', () => {
      op.pipe.fitting = fitting.value;
      requestNodeRebuild(node);
      refreshProperties();
      commitHistory();
      status(`Фитинг: ${fitting.options[fitting.selectedIndex].textContent.split(' —')[0].toLowerCase()}`);
    });
    wrap.appendChild(field('Фитинг', fitting));

    // Ленты по всей длине — только у хомута: у муфты и фланца посадка одна,
    // на стыке, и ползунок «сколько лент» был бы бессмысленным.
    if ((op.pipe.fitting ?? 'collar') === 'clamp') {
      addPipeRange('Ленты', 0, 12, 1, 'bands', 'Сколько хомутов по длине, кроме стыков');
    }
  }

  wrap.appendChild(tubeProfileEditor(node, op));

  // Сечение: 1 — круг, меньше — сплюснутая трубка.
  const flat = document.createElement('input');
  flat.type = 'range';
  flat.min = '0.3';
  flat.max = '1';
  flat.step = '0.02';
  flat.value = String(op.flatness ?? 1);
  flat.addEventListener('input', () => {
    op.flatness = Number(flat.value);
    requestNodeRebuild(node);
  });
  flat.addEventListener('change', () => commitHistory());
  wrap.appendChild(field('Сечение', flat));

  // Гофра.
  const ribs = op.ribs || { count: 0, depth: 0.3 };
  const ribCount = document.createElement('input');
  ribCount.type = 'range';
  ribCount.min = '0';
  ribCount.max = '24';
  ribCount.step = '1';
  ribCount.value = String(ribs.count || 0);
  ribCount.addEventListener('input', () => {
    op.ribs = { count: Number(ribCount.value), depth: Number(ribDepth.value) };
    requestNodeRebuild(node);
    refreshGrid();
  });
  ribCount.addEventListener('change', () => commitHistory());
  wrap.appendChild(field('Гофра', ribCount));

  const ribDepth = document.createElement('input');
  ribDepth.type = 'range';
  ribDepth.min = '0.05';
  ribDepth.max = '0.6';
  ribDepth.step = '0.01';
  ribDepth.value = String(ribs.depth ?? 0.3);
  ribDepth.addEventListener('input', () => {
    op.ribs = { count: Number(ribCount.value), depth: Number(ribDepth.value) };
    requestNodeRebuild(node);
  });
  ribDepth.addEventListener('change', () => commitHistory());
  wrap.appendChild(field('Глубина', ribDepth));

  // Сетка узла против самой мелкой детали. Радиус 0.055 на сетке 64 — это
  // 2.6 ячейки, и круглое сечение читается многогранником; гребень гофры при
  // шаге в две ячейки — зубцом; фаска в ячейку — срезом. Это не ошибка
  // геометрии, но художник видит именно её, поэтому говорим прямо и даём одну
  // кнопку. Плашка общая для всех примитивов, а не только для трубки: коробка,
  // цилиндр и шов проваливаются в ту же яму, и молчать про них — врать.
  const gridNote = document.createElement('div');
  gridNote.className = 'tube-grid-note';
  wrap.appendChild(gridNote);

  function refreshGrid() {
    renderGridNote(gridNote, node, op);
  }
  refreshGrid();

  // Торцы: плоскость реза и её угол. Угол 0 — поперёк, больше — косой срез.
  for (const [key, label] of [['a', 'Торец A'], ['b', 'Торец B']]) {
    op.ends = op.ends || { a: { cap: 'round' }, b: { cap: 'round' } };
    op.ends[key] = op.ends[key] || { cap: 'round' };
    const select = document.createElement('select');
    for (const [value, text] of [['round', 'Скруглённый'], ['flat', 'Плоскость']]) {
      const option = document.createElement('option');
      option.value = value;
      option.textContent = text;
      if ((op.ends[key].cap || 'round') === value) option.selected = true;
      select.appendChild(option);
    }
    const angle = document.createElement('input');
    angle.type = 'range';
    angle.min = '0';
    angle.max = '55';
    angle.step = '1';
    angle.value = String(op.ends[key].angle || 0);
    angle.disabled = (op.ends[key].cap || 'round') !== 'flat';
    angle.title = 'Угол среза торца: 0 — поперёк трубки';
    select.addEventListener('change', () => {
      op.ends[key].cap = select.value;
      requestNodeRebuild(node);
      commitHistory();
      refreshProperties();
    });
    angle.addEventListener('input', () => {
      op.ends[key].angle = Number(angle.value);
      requestNodeRebuild(node);
    });
    angle.addEventListener('change', () => commitHistory());
    wrap.appendChild(field(label, select));
    wrap.appendChild(field('Срез°', angle));
  }

  return wrap;
}

// ---------------------------------------------------------------------------
// Non-destructive primitives, after Substance 3D Modeler's primitive workflow:
// every shape stays a live operation, so its parameters, combine mode and place
// in the stack can be edited hours later instead of being frozen into the field.
// ---------------------------------------------------------------------------
const OP_LABELS = {
  blob: 'Сфера', tube: 'Трубка', lathe: 'Вращение', panel: 'Панель',
  box: 'Коробка', disc: 'Цилиндр', torus: 'Тор',
  smooth: 'Сглаживание', inflate: 'Раздувание',
};
const MODE_GLYPHS = { union: '∪', subtract: '−', intersect: '∩' };
const MODE_TITLES = {
  union: 'Объединить (добавить глину)',
  subtract: 'Вычесть (вырезать)',
  intersect: 'Пересечение (оставить общее)',
};

function opPosition(op) {
  const frame = op.frame;
  return new THREE.Vector3(frame.elements[12], frame.elements[13], frame.elements[14]);
}

function setOpPosition(op, axis, value) {
  const index = { x: 12, y: 13, z: 14 }[axis];
  op.frame.elements[index] = value;
}

// Bounds of a single primitive in node space, used to show what the selected
// boolean operand actually occupies. Without it the stack is a list of numbers
// with no link to the shape on screen.
function opLocalBox(op) {
  const box = new THREE.Box3();
  const frame = op.frame || new THREE.Matrix4();
  const add = (v) => box.expandByPoint(v.clone().applyMatrix4(frame));
  const corners = (center, rx, ry, rz) => {
    for (const sx of [-1, 1]) {
      for (const sy of [-1, 1]) {
        for (const sz of [-1, 1]) {
          add(new THREE.Vector3(center.x + sx * rx, center.y + sy * ry, center.z + sz * rz));
        }
      }
    }
  };
  const radius = op.radius || 0.05;
  if (op.type === 'blob') {
    corners(op.center || new THREE.Vector3(), radius, radius, radius);
  } else if (op.size) {
    corners(new THREE.Vector3(), op.size.w / 2, op.size.h / 2, op.size.d / 2);
  } else if (op.points?.length) {
    for (const p of op.points) corners(p, radius, radius, radius);
  } else if (op.profile?.length) {
    for (const p of op.profile) corners(new THREE.Vector3(0, p.y, 0), p.r + radius, radius, p.r + radius);
  } else if (op.majorRadius) {
    const outer = op.majorRadius + (op.minorRadius || radius);
    corners(new THREE.Vector3(), outer, radius, outer);
  } else {
    corners(new THREE.Vector3(), radius, radius, radius);
  }
  return box;
}

let opHelper = null;

function updateOpHelper() {
  if (opHelper) {
    scene.remove(opHelper);
    opHelper.geometry.dispose();
    opHelper.material.dispose();
    opHelper = null;
  }
  const found = selectedOpEntry();
  if (!found) return;
  const box = opLocalBox(found.op).applyMatrix4(found.node.group.matrixWorld);
  if (box.isEmpty()) return;
  opHelper = new THREE.Box3Helper(box, 0xff9f1c);
  opHelper.material.transparent = true;
  opHelper.material.opacity = 0.9;
  scene.add(opHelper);
}

function selectedOpEntry() {
  const node = nodeScene.selectedNode;
  if (!node || !state.selectedOpId) return null;
  const index = node.ops.findIndex((op) => op.id === state.selectedOpId);
  if (index < 0) return null;
  return { node, index, op: node.ops[index] };
}

function cloneOpForDuplicate(op) {
  const clone = { ...op, id: `op${Date.now()}${Math.round(Math.random() * 1000)}` };
  // Дубль — самостоятельная деталь: он не зеркало и не должен схлопываться в
  // родителя.
  delete clone.mirrorOf;
  clone.frame = op.frame.clone();
  if (op.center) clone.center = op.center.clone();
  if (op.points) clone.points = op.points.map((p) => p.clone());
  if (op.profile) clone.profile = op.profile.map((p) => ({ ...p }));
  if (op.size) clone.size = { ...op.size };
  return clone;
}

function duplicateSelectedOp() {
  const found = selectedOpEntry();
  if (!found) return status('Дублировать нечего: примитив не выбран');
  const clone = cloneOpForDuplicate(found.op);
  // Nudge the copy so it is visibly a second operand instead of hiding inside
  // the original.
  clone.frame.elements[12] += 0.06;
  found.node.ops.splice(found.index + 1, 0, clone);
  state.selectedOpId = clone.id;
  requestNodeRebuild(found.node);
  commitHistory();
  refreshProperties();
  status('Примитив продублирован');
}

function deleteSelectedOp() {
  const found = selectedOpEntry();
  if (!found) return status('Удалять нечего: примитив не выбран');
  found.node.ops.splice(found.index, 1);
  state.selectedOpId = null;
  requestNodeRebuild(found.node);
  commitHistory();
  refreshProperties();
  status('Примитив удалён');
}

// Rotation of a primitive: without it a boolean cut can only be axis-aligned,
// which rules out almost every hard-surface cut. The frame is decomposed once
// (a brush stamp may carry pen tilt), then recomposed from position + euler.
function ensureOpTransform(op) {
  if (op.euler) return;
  const position = new THREE.Vector3();
  const quaternion = new THREE.Quaternion();
  const scale = new THREE.Vector3();
  op.frame.decompose(position, quaternion, scale);
  const euler = new THREE.Euler().setFromQuaternion(quaternion);
  op.euler = {
    x: THREE.MathUtils.radToDeg(euler.x),
    y: THREE.MathUtils.radToDeg(euler.y),
    z: THREE.MathUtils.radToDeg(euler.z),
  };
  op.baseScale = scale.toArray();
}

function applyOpTransform(op) {
  const euler = new THREE.Euler(
    THREE.MathUtils.degToRad(op.euler.x),
    THREE.MathUtils.degToRad(op.euler.y),
    THREE.MathUtils.degToRad(op.euler.z),
  );
  const quaternion = new THREE.Quaternion().setFromEuler(euler);
  const position = new THREE.Vector3(op.frame.elements[12], op.frame.elements[13], op.frame.elements[14]);
  const scale = new THREE.Vector3().fromArray(op.baseScale || [1, 1, 1]);
  op.frame.compose(position, quaternion, scale);
}

// ---------------------------------------------------------------------------
// Стек как схема сборки, а не как лента.
//
// Робот №3 дал 67 операций, и инспектор выродился в список из 67 нумерованных
// строк: чтобы поправить ступицу колена, надо помнить, что она двадцать
// третья. Ни имён, ни частей — а ведь модуль робота пишет их блоками «нога»,
// «рука», «корпус». Значит, у операции должно быть имя и группа, а зеркальные
// копии — это одна деталь, а не две строки.
// ---------------------------------------------------------------------------
const collapsedGroups = new Set();
const expandedTwins = new Set();
let stackFilter = '';

function opDisplayName(op) {
  return op.name || OP_LABELS[op.type] || op.type;
}

// Полутолщина самой тонкой стороны: предел, за который фаска не имеет права
// заходить. У коробки это половина меньшего габарита, у цилиндра — меньшее из
// радиуса и полувысоты.
function opThinnestHalf(op) {
  if (!op) return 0;
  if (op.type === 'disc') {
    return Math.min(Math.max(op.radius ?? 0.16, 0.004), Math.max((op.height ?? 0.24) / 2, 0.004));
  }
  const size = op.size || { w: 0.5, h: 0.3, d: 0.4 };
  return Math.max(Math.min(size.w, size.h, size.d) / 2, 0.004);
}

// Зеркальные копии, поставленные симметрией. Копия помнит родителя в
// `mirrorOf`; если родителя удалили, копия становится обычной строкой, а не
// исчезает из списка навсегда.
function opTwins(node, op) {
  return node.ops.filter((other) => other.mirrorOf === op.id);
}

function opFamilyIds(node, op) {
  return [op.id, ...opTwins(node, op).map((twin) => twin.id)];
}

// Перестановка двигает деталь вместе с её отражениями: иначе зеркало остаётся
// на старом месте и булева последовательность меняется незаметно.
function moveOpFamily(node, op, delta) {
  const ids = new Set(opFamilyIds(node, op));
  const indices = [];
  node.ops.forEach((other, index) => {
    if (ids.has(other.id)) indices.push(index);
  });
  if (!indices.length) return false;
  const contiguous = indices[indices.length - 1] - indices[0] + 1 === indices.length;
  if (!contiguous) {
    // Семью уже разорвали (или это не семья) — двигаем одиночную операцию.
    const from = node.ops.indexOf(op);
    const to = from + delta;
    if (to < 0 || to >= node.ops.length) return false;
    node.ops.splice(from, 1);
    node.ops.splice(to, 0, op);
    return true;
  }
  const start = indices[0];
  const size = indices.length;
  if (delta < 0 && start === 0) return false;
  if (delta > 0 && start + size >= node.ops.length) return false;
  const block = node.ops.splice(start, size);
  node.ops.splice(delta < 0 ? start - 1 : start + 1, 0, ...block);
  return true;
}

// Имя и группа правятся прямо в строке: двойной клик по подписи — и можно
// вписать «ступица колена». Группа у всех операций одна и та же строка, так что
// переименование группы правит её целиком.
function beginInlineEdit(row, initial, commit) {
  const input = document.createElement('input');
  input.className = 'op-rename';
  input.type = 'text';
  input.value = initial;
  input.spellcheck = false;
  row.replaceChildren(input);
  input.focus();
  input.select();
  let done = false;
  const finish = (accept) => {
    if (done) return;
    done = true;
    if (accept) commit(input.value.trim());
    else refreshProperties();
  };
  input.addEventListener('keydown', (event) => {
    if (event.key === 'Enter') { event.preventDefault(); finish(true); }
    if (event.key === 'Escape') { event.preventDefault(); finish(false); }
    event.stopPropagation();
  });
  input.addEventListener('blur', () => finish(true));
  input.addEventListener('click', (event) => event.stopPropagation());
  input.addEventListener('pointerdown', (event) => event.stopPropagation());
}

function primitivesSection(node) {
  const wrap = document.createElement('div');
  wrap.className = 'ops-section';

  const head = document.createElement('div');
  head.className = 'panel-head';
  head.textContent = `Примитивы · ${node.ops.length}`;
  wrap.appendChild(head);

  // A stack you cannot add to is a viewer, not a modelling tool: these buttons
  // create a primitive at the node centre so the non-destructive flow can be
  // used without reaching for the pen placement tools.
  const addRow = document.createElement('div');
  addRow.className = 'op-add';
  addRow.appendChild(rowButton('＋ Коробка', 'Добавить коробку в стек', () => addStackPrimitive(node, 'box'), 'mini'));
  addRow.appendChild(rowButton('＋ Цилиндр', 'Добавить цилиндр в стек: ступицы, оси, поршни', () => addStackPrimitive(node, 'disc'), 'mini'));
  addRow.appendChild(rowButton('＋ Шов', 'Вырезать канавку между деталями (плита в режиме «вычесть»)', () => addStackPrimitive(node, 'seam'), 'mini'));
  addRow.appendChild(rowButton('＋ Сфера', 'Добавить сферу в стек', () => addStackPrimitive(node, 'blob'), 'mini'));
  addRow.appendChild(rowButton('＋ Тор', 'Добавить тор в стек', () => addStackPrimitive(node, 'torus'), 'mini'));
  addRow.appendChild(rowButton('＋…', 'Все примитивы: трубка, тело вращения, панель — в меню действий (ПКМ)', () => {
    const rect = viewport.getBoundingClientRect();
    openActions(rect.left + rect.width / 2, rect.top + rect.height / 2);
  }, 'mini'));
  wrap.appendChild(addRow);

  // Порядок вычисления. Пока операций мало, это читаемая строка; на семидесяти
  // она превращается в километр цифр и уже ничего не объясняет — тогда остаётся
  // сводка «сколько чего», а полная запись уходит в подсказку.
  const expr = document.createElement('div');
  expr.className = 'op-expr';
  const parts = node.ops.map((op, index) => `${index === 0 ? '' : ` ${MODE_GLYPHS[opMode(op)]} `}${index + 1}`);
  const tally = node.ops.reduce((acc, op) => {
    const mode = opMode(op);
    acc[mode] = (acc[mode] || 0) + 1;
    return acc;
  }, {});
  const tallyLine = Object.entries(tally)
    .map(([mode, count]) => `${MODE_GLYPHS[mode]} ${count}`)
    .join('  ');
  expr.title = 'Порядок вычисления: слева направо. ∪ объединяет, − вычитает, ∩ оставляет общее'
    + (parts.length > 8 ? `\n${parts.join('')}` : '');
  expr.textContent = !parts.length
    ? '∅'
    : parts.length <= 8
      ? parts.join('')
      : `${parts.slice(0, 8).join('')} … ${tallyLine}`;
  wrap.appendChild(expr);

  // Поиск по стеку. На 67 деталях «найди мне ступицу локтя» — это не роскошь:
  // без него правильная строка ищется глазами в прокрутке.
  const tools = document.createElement('div');
  tools.className = 'op-tools';
  const search = document.createElement('input');
  search.type = 'search';
  search.className = 'op-search';
  search.placeholder = 'Найти деталь…';
  search.value = stackFilter;
  search.spellcheck = false;
  tools.appendChild(search);
  wrap.appendChild(tools);

  const list = document.createElement('div');
  list.className = 'op-list';
  if (!node.ops.length) {
    const empty = document.createElement('div');
    empty.className = 'hint';
    empty.textContent = 'Пусто: лепите пером или поставьте примитив.';
    list.appendChild(empty);
  }

  const rebuild = (commit) => {
    requestNodeRebuild(node);
    if (commit) commitHistory();
    refreshProperties();
  };

  // Заголовки групп нужны только тогда, когда группы вообще есть: у документа
  // из двух деталей заголовок «Без группы» — это шум, а не порядок.
  const grouped = node.ops.some((op) => op.group);
  const rowRecords = [];
  const headerRecords = [];
  let lastGroup = null;

  const groupOf = (op) => op.group || 'Без группы';

  const applyFilter = () => {
    const needle = stackFilter.trim().toLowerCase();
    for (const record of rowRecords) {
      const hit = !needle || record.search.includes(needle);
      record.el.classList.toggle('filtered-out', !hit);
      // Пока идёт поиск, свёрнутые копии показываются: иначе найденная деталь
      // «есть», а глазами её нет.
      record.el.classList.toggle('folded', !needle && record.folded);
    }
    for (const header of headerRecords) {
      const any = rowRecords.some((r) => r.group === header.group
        && !r.el.classList.contains('filtered-out'));
      header.el.classList.toggle('filtered-out', !any);
    }
  };

  search.addEventListener('input', () => {
    stackFilter = search.value;
    applyFilter();
  });

  node.ops.forEach((op, index) => {
    const mode = opMode(op);
    const twins = opTwins(node, op);
    const orphanTwin = Boolean(op.mirrorOf) && !node.ops.some((other) => other.id === op.mirrorOf);
    const isTwin = Boolean(op.mirrorOf) && !orphanTwin;
    const group = grouped ? groupOf(op) : '';

    if (grouped && group !== lastGroup) {
      lastGroup = group;
      const header = document.createElement('div');
      header.className = 'op-group';
      const collapsed = collapsedGroups.has(group);
      const caret = document.createElement('span');
      caret.className = 'op-group-caret';
      caret.textContent = collapsed ? '▸' : '▾';
      const name = document.createElement('span');
      name.className = 'op-group-name';
      name.textContent = group;
      name.title = 'Двойной клик — переименовать группу';
      const count = document.createElement('span');
      count.className = 'op-group-count';
      count.textContent = String(node.ops.filter((other) => groupOf(other) === group).length);
      header.append(caret, name, count);
      header.title = 'Свернуть или развернуть часть';
      header.addEventListener('click', () => {
        if (collapsedGroups.has(group)) collapsedGroups.delete(group);
        else collapsedGroups.add(group);
        refreshProperties();
      });
      name.addEventListener('dblclick', (event) => {
        event.stopPropagation();
        beginInlineEdit(name, group, (value) => {
          if (!value || value === group) { refreshProperties(); return; }
          for (const other of node.ops) {
            if (groupOf(other) === group) other.group = value;
          }
          collapsedGroups.delete(group);
          commitHistory();
          refreshProperties();
        });
      });
      list.appendChild(header);
      headerRecords.push({ el: header, group });
    }

    const row = document.createElement('div');
    row.className = `op-row${state.selectedOpId === op.id ? ' active' : ''}`;
    row.dataset.index = String(index);
    row.dataset.op = op.id;
    row.title = 'Выбрать примитив для правки · двойной клик по имени — переименовать';
    if (isTwin) row.classList.add('mirrored');
    const folded = (grouped && collapsedGroups.has(group))
      || (isTwin && !expandedTwins.has(op.mirrorOf));
    if (folded) row.classList.add('folded');
    row.addEventListener('click', () => {
      state.selectedOpId = state.selectedOpId === op.id ? null : op.id;
      refreshProperties();
    });

    const label = document.createElement('span');
    label.className = 'op-label';
    label.textContent = `${index + 1}. ${opDisplayName(op)}${isTwin ? ' · зеркало' : ''}`;
    label.addEventListener('dblclick', (event) => {
      event.stopPropagation();
      beginInlineEdit(label, opDisplayName(op), (value) => {
        op.name = value && value !== (OP_LABELS[op.type] || op.type) ? value : undefined;
        for (const twin of twins) twin.name = op.name;
        commitHistory();
        refreshProperties();
      });
    });
    row.appendChild(label);

    // Одна деталь — одна строка: зеркальные копии сворачиваются в родителя и
    // раскрываются по требованию. Иначе симметрия удваивает длину стека.
    if (twins.length) {
      const fold = rowButton(`×${twins.length + 1}`,
        expandedTwins.has(op.id) ? 'Скрыть зеркальные копии' : 'Показать зеркальные копии',
        () => {
          if (expandedTwins.has(op.id)) expandedTwins.delete(op.id);
          else expandedTwins.add(op.id);
          refreshProperties();
        }, 'mini op-btn mirror-badge');
      fold.dataset.act = 'twins';
      row.appendChild(fold);
    }

    const badge = document.createElement('span');
    badge.className = `op-mode ${mode}`;
    badge.textContent = MODE_GLYPHS[mode] || '∪';
    badge.title = MODE_TITLES[mode] || '';
    row.appendChild(badge);

    const eye = rowButton(op.enabled === false ? '◌' : '◉',
      op.enabled === false ? 'Включить в вычисление' : 'Выключить из вычисления (не удаляя)',
      () => {
        op.enabled = op.enabled === false;
        rebuild(true);
      }, 'mini op-btn');
    eye.dataset.act = 'toggle';
    if (op.enabled === false) row.classList.add('muted');
    const dup = rowButton('⧉', 'Дублировать примитив', () => {
      state.selectedOpId = op.id;
      duplicateSelectedOp();
    }, 'mini op-btn');
    dup.dataset.act = 'dup';
    row.append(eye, dup);

    // Перестановка двигает деталь вместе с отражениями: иначе зеркало остаётся
    // на старом месте, и порядок булевых операций меняется незаметно.
    const up = rowButton('↑', 'Выше в стеке', () => {
      if (moveOpFamily(node, op, -1)) rebuild(true);
    }, 'mini op-btn');
    const down = rowButton('↓', 'Ниже в стеке', () => {
      if (moveOpFamily(node, op, 1)) rebuild(true);
    }, 'mini op-btn');
    up.dataset.act = 'up';
    down.dataset.act = 'down';
    const remove = rowButton('✕', 'Удалить примитив', () => {
      const at = node.ops.indexOf(op);
      if (at >= 0) node.ops.splice(at, 1);
      if (state.selectedOpId === op.id) state.selectedOpId = null;
      rebuild(true);
    }, 'mini op-btn danger');
    remove.dataset.act = 'del';
    row.append(up, down, remove);
    list.appendChild(row);

    rowRecords.push({
      el: row,
      group,
      folded,
      search: `${opDisplayName(op)} ${group} ${OP_LABELS[op.type] || op.type}`.toLowerCase(),
    });
  });

  if (grouped) {
    const foldAll = rowButton('⇕ Свернуть всё', 'Свернуть или развернуть все группы', () => {
      const allCollapsed = headerRecords.every((header) => collapsedGroups.has(header.group));
      for (const header of headerRecords) {
        if (allCollapsed) collapsedGroups.delete(header.group);
        else collapsedGroups.add(header.group);
      }
      refreshProperties();
    }, 'mini op-fold-all');
    foldAll.dataset.act = 'fold-all';
    tools.appendChild(foldAll);
  }

  wrap.appendChild(list);
  applyFilter();

  const selected = node.ops.find((op) => op.id === state.selectedOpId);
  if (!selected) {
    updateOpHelper();
    return wrap;
  }

  const editor = document.createElement('div');
  editor.className = 'op-editor';

  // Имя и группа — это и есть лекарство от «67 строк»: деталь получает имя, под
  // которым её искал художник, а части собираются в сворачиваемые группы.
  const nameInput = document.createElement('input');
  nameInput.type = 'text';
  nameInput.className = 'op-name';
  nameInput.value = selected.name || '';
  nameInput.placeholder = OP_LABELS[selected.type] || selected.type;
  nameInput.spellcheck = false;
  nameInput.addEventListener('change', () => {
    selected.name = nameInput.value.trim() || undefined;
    for (const twin of opTwins(node, selected)) twin.name = selected.name;
    commitHistory();
    refreshProperties();
  });
  editor.appendChild(field('Имя', nameInput));

  const groupInput = document.createElement('input');
  groupInput.type = 'text';
  groupInput.className = 'op-group-input';
  groupInput.value = selected.group || '';
  groupInput.placeholder = 'например: нога';
  groupInput.spellcheck = false;
  groupInput.addEventListener('change', () => {
    selected.group = groupInput.value.trim() || undefined;
    for (const twin of opTwins(node, selected)) twin.group = selected.group;
    commitHistory();
    refreshProperties();
  });
  editor.appendChild(field('Группа', groupInput));

  const modeSelect = document.createElement('select');
  for (const value of ['union', 'subtract', 'intersect']) {
    const option = document.createElement('option');
    option.value = value;
    option.textContent = MODE_TITLES[value];
    if (opMode(selected) === value) option.selected = true;
    modeSelect.appendChild(option);
  }
  modeSelect.addEventListener('change', () => {
    selected.mode = modeSelect.value;
    selected.sign = modeSelect.value === 'subtract' ? -1 : 1;
    rebuild(true);
  });
  editor.appendChild(field('Режим', modeSelect));

  // The base rule has to be visible, otherwise "Пересечение" on the first
  // operand looks broken: it silently behaves as union.
  if (node.ops.indexOf(selected) === 0 && opMode(selected) === 'intersect') {
    const hint = document.createElement('div');
    hint.className = 'hint';
    hint.textContent = 'Первый операнд задаёт базу: пересечение здесь работает как объединение.';
    editor.appendChild(hint);
  }

  if (typeof selected.radius === 'number') {
    const radius = document.createElement('input');
    radius.type = 'range';
    radius.min = '0.02';
    radius.max = '0.8';
    radius.step = '0.01';
    radius.value = String(selected.radius);
    radius.addEventListener('input', () => {
      selected.radius = Number(radius.value);
      requestNodeRebuild(node);
    });
    radius.addEventListener('change', () => commitHistory());
    editor.appendChild(field('Радиус', radius));
  }

  if (selected.size) {
    for (const axis of ['w', 'h', 'd']) {
      const input = document.createElement('input');
      input.type = 'range';
      input.min = '0.02';
      input.max = '1.6';
      input.step = '0.01';
      input.value = String(selected.size[axis]);
      input.addEventListener('input', () => {
        selected.size[axis] = Number(input.value);
        requestNodeRebuild(node);
      });
      input.addEventListener('change', () => commitHistory());
      editor.appendChild(field(`Размер ${axis.toUpperCase()}`, input));
    }
  }

  // Цилиндр: высота. Радиус приходит из общего ползунка выше — у диска
  // `radius` это радиус, а не радиус кисти, и путать их нельзя.
  if (selected.type === 'disc') {
    const height = document.createElement('input');
    height.type = 'range';
    height.min = '0.01';
    height.max = '1.2';
    height.step = '0.01';
    height.value = String(selected.height ?? 0.24);
    height.addEventListener('input', () => {
      selected.height = Number(height.value);
      requestNodeRebuild(node);
    });
    height.addEventListener('change', () => commitHistory());
    editor.appendChild(field('Высота', height));
  }

  // Фаска — общая для коробки и цилиндра, в единицах узла. Без неё плита
  // читается бруском: кромка ловит свет одной точкой.
  if (selected.type === 'disc' || selected.type === 'box') {
    const bevel = document.createElement('input');
    bevel.type = 'range';
    bevel.min = '0';
    bevel.max = '0.1';
    bevel.step = '0.002';
    bevel.value = String(selected.bevel ?? 0);
    bevel.title = 'Фаска кромки в единицах модели. Меньше двух ячеек сетки — не читается';
    // Живая подпись в ячейках и в доле детали: 0.022 звучит как фаска, а на
    // 128³ это 1.4 ячейки, то есть просто скругление. Но и «три ячейки» —
    // не универсальный ответ: на плите толщиной 0.09 три ячейки (0.047) съедают
    // её половину, и плита превращается в подушку. Фаска обязана быть и
    // читаемой, и мелкой относительно самой детали.
    const note = document.createElement('div');
    note.className = 'op-bevel-note';
    const syncNote = () => {
      const cell = nodeCellSize(node);
      const bevel = selected.bevel ?? 0;
      const cells = bevel / cell;
      const half = opThinnestHalf(selected);
      const share = half > 1e-6 ? bevel / half : 0;
      const readable = cells >= 2.5;
      const eats = share > 0.32;
      note.innerHTML = '';
      const tag = document.createElement('span');
      tag.className = bevel > 1e-5 && readable && !eats ? 'tree-tag' : 'tree-tag warn';
      tag.textContent = bevel > 1e-5
        ? `фаска ${cells.toFixed(1)} яч · ${Math.round(share * 100)}% детали`
        : 'острая кромка';
      tag.title = `Ячейка узла ${cell.toFixed(4)} при сетке ${node.resolution}³.\n`
        + 'Меньше 2.5 ячеек кромка не читается фасоном; больше 32% полутолщины — '
        + 'фаска съедает деталь и плита становится подушкой';
      note.appendChild(tag);
      if (eats) {
        // Тонкая деталь не может иметь читаемую фаску: три ячейки не влезают.
        // Честный ответ — острая кромка, она читается лучше размытой.
        const sharp = rowButton('0 — острая', 'Убрать фаску: на тонкой детали острая кромка читается лучше размытой', () => {
          selected.bevel = 0;
          for (const twin of opTwins(node, selected)) twin.bevel = 0;
          rebuild(true);
        }, 'mini');
        sharp.dataset.act = 'bevel-0';
        note.appendChild(sharp);
      } else if (!readable) {
        const fix = rowButton('3 ячейки', 'Поднять фаску до трёх ячеек сетки', () => {
          const target = Math.min(0.1, 3 * cell);
          selected.bevel = Number(target.toFixed(3));
          for (const twin of opTwins(node, selected)) twin.bevel = selected.bevel;
          rebuild(true);
        }, 'mini');
        fix.dataset.act = 'bevel-3';
        note.appendChild(fix);
      }
    };
    bevel.addEventListener('input', () => {
      selected.bevel = Number(bevel.value);
      for (const twin of opTwins(node, selected)) twin.bevel = selected.bevel;
      syncNote();
      requestNodeRebuild(node);
    });
    bevel.addEventListener('change', () => commitHistory());
    editor.appendChild(field('Фаска', bevel));
    editor.appendChild(note);
    syncNote();
  }

  // Прорези решётки: одна коробка вместо десятка невидимых брусков.
  // Ширина показана в ячейках — 0.012 на 128³ это меньше ячейки, и такая
  // «вентиляция» на рендере исчезает. Кнопка «2.5 ячейки» ставит честную ширину.
  if (selected.type === 'box') {
    if (!selected.slots) {
      const make = rowButton('Добавить прорези', 'Сделать коробку вентиляционной решёткой', () => {
        selected.slots = { axis: 'x', count: 3, width: 0.024, depth: 0.6 };
        rebuild(true);
      }, 'mini');
      make.dataset.act = 'slots-add';
      editor.appendChild(make);
    } else {
      const axisSel = document.createElement('select');
      for (const [value, label] of [['x', 'вдоль X'], ['y', 'вдоль Y'], ['z', 'вдоль Z']]) {
        const option = document.createElement('option');
        option.value = value;
        option.textContent = label;
        option.selected = (selected.slots.axis || 'x') === value;
        axisSel.appendChild(option);
      }
      axisSel.addEventListener('change', () => {
        selected.slots.axis = axisSel.value;
        rebuild(true);
      });
      editor.appendChild(field('Ось прорезей', axisSel));

      const count = document.createElement('input');
      count.type = 'number';
      count.min = '1';
      count.max = '16';
      count.step = '1';
      count.value = String(selected.slots.count ?? 3);
      count.addEventListener('change', () => {
        selected.slots.count = THREE.MathUtils.clamp(Math.round(Number(count.value) || 3), 1, 16);
        rebuild(true);
      });
      editor.appendChild(field('Число', count));

      const width = document.createElement('input');
      width.type = 'range';
      width.min = '0.012';
      width.max = '0.08';
      width.step = '0.002';
      width.value = String(selected.slots.width ?? 0.024);
      width.title = 'Ширина прорези; меньше 2.5 ячеек сетки не читается';
      const slotNote = document.createElement('div');
      slotNote.className = 'op-bevel-note';
      const syncSlot = () => {
        const cells = (selected.slots.width ?? 0.024) / nodeCellSize(node);
        slotNote.textContent = `прорезь ${cells.toFixed(1)} яч`;
        slotNote.classList.toggle('warn', cells < 2.5);
      };
      width.addEventListener('input', () => {
        selected.slots.width = Number(width.value);
        syncSlot();
        requestNodeRebuild(node);
      });
      width.addEventListener('change', () => commitHistory());
      editor.appendChild(field('Ширина прорези', width));
      editor.appendChild(slotNote);
      syncSlot();

      const depth = document.createElement('input');
      depth.type = 'range';
      depth.min = '0';
      depth.max = '0.9';
      depth.step = '0.05';
      depth.value = String(selected.slots.depth ?? 0.6);
      depth.addEventListener('input', () => {
        selected.slots.depth = Number(depth.value);
        requestNodeRebuild(node);
      });
      depth.addEventListener('change', () => commitHistory());
      editor.appendChild(field('Глубина прорези', depth));

      const backing = document.createElement('input');
      backing.type = 'color';
      backing.value = selected.slots.backing || '#1e2326';
      backing.title = 'Цвет утопления: без тёмной подложки прорезь не читается на светлой панели';
      backing.addEventListener('change', () => {
        selected.slots.backing = backing.value;
        rebuild(true);
      });
      editor.appendChild(field('Подложка прорезей', backing));
    }
  }

  // Заклёпки: тоже внутри ядра коробки. Радиус показан в ячейках — радиус
  // 0.008 при 128³ равен половине ячейки, и ряд таких шариков не читается.
  if (selected.type === 'box') {
    if (!selected.studs) {
      const make = rowButton('Добавить заклёпки', 'Сделать ряд полусферических заклёпок на грани', () => {
        selected.studs = { face: 'z', rows: 5, cols: 6, radius: 0.014 };
        rebuild(true);
      }, 'mini');
      make.dataset.act = 'studs-add';
      editor.appendChild(make);
    } else {
      const face = document.createElement('select');
      for (const [value, label] of [['x', 'грань X'], ['y', 'грань Y'], ['z', 'грань Z']]) {
        const option = document.createElement('option');
        option.value = value;
        option.textContent = label;
        option.selected = (selected.studs.face || 'z') === value;
        face.appendChild(option);
      }
      face.addEventListener('change', () => {
        selected.studs.face = face.value;
        rebuild(true);
      });
      editor.appendChild(field('Грань заклёпок', face));

      for (const [key, label, max] of [['rows', 'Ряды', 16], ['cols', 'Столбцы', 16]]) {
        const input = document.createElement('input');
        input.type = 'number';
        input.min = '1';
        input.max = String(max);
        input.step = '1';
        input.value = String(selected.studs[key] ?? (key === 'rows' ? 5 : 6));
        input.addEventListener('change', () => {
          selected.studs[key] = THREE.MathUtils.clamp(Math.round(Number(input.value) || 1), 1, max);
          rebuild(true);
        });
        editor.appendChild(field(label, input));
      }

      const radius = document.createElement('input');
      radius.type = 'range';
      radius.min = '0.008';
      radius.max = '0.05';
      radius.step = '0.002';
      radius.value = String(selected.studs.radius ?? 0.014);
      const studNote = document.createElement('div');
      studNote.className = 'op-bevel-note';
      const syncStud = () => {
        const cells = (selected.studs.radius ?? 0.014) / nodeCellSize(node);
        studNote.textContent = `заклёпка ${cells.toFixed(1)} яч`;
        studNote.classList.toggle('warn', cells < 2.5);
      };
      radius.addEventListener('input', () => {
        selected.studs.radius = Number(radius.value);
        syncStud();
        requestNodeRebuild(node);
      });
      radius.addEventListener('change', () => commitHistory());
      editor.appendChild(field('Радиус заклёпки', radius));
      editor.appendChild(studNote);
      syncStud();

      const studColor = document.createElement('input');
      studColor.type = 'color';
      studColor.value = selected.studs.color || '#838d92';
      studColor.title = 'Цвет полусфер: на тёмной плите заклёпки того же цвета не читаются';
      studColor.addEventListener('change', () => {
        selected.studs.color = studColor.value;
        rebuild(true);
      });
      editor.appendChild(field('Цвет заклёпок', studColor));
    }
  }

  const position = opPosition(selected);
  for (const axis of ['x', 'y', 'z']) {
    const input = document.createElement('input');
    input.type = 'number';
    input.step = '0.01';
    input.value = position[axis].toFixed(2);
    input.addEventListener('change', () => {
      setOpPosition(selected, axis, Number(input.value) || 0);
      rebuild(true);
    });
    editor.appendChild(field(`Поз ${axis.toUpperCase()}`, input));
  }

  ensureOpTransform(selected);
  for (const axis of ['x', 'y', 'z']) {
    const input = document.createElement('input');
    input.type = 'number';
    input.step = '5';
    input.value = String(Math.round(selected.euler[axis]));
    input.addEventListener('change', () => {
      selected.euler[axis] = Number(input.value) || 0;
      applyOpTransform(selected);
      rebuild(true);
    });
    editor.appendChild(field(`Пов ${axis.toUpperCase()}°`, input));
  }

  if (selected.type === 'tube') {
    editor.appendChild(tubeControls(node, selected));
  } else {
    // У остальных примитивов своей панели нет, но плашка про сетку нужна им
    // ровно так же: коробка с фаской в ячейку и шов в ячейку — это тот же
    // обман зрения, что и шестигранная трубка.
    const note = document.createElement('div');
    note.className = 'tube-grid-note';
    renderGridNote(note, node, selected);
    editor.appendChild(note);
  }

  const blend = document.createElement('input');
  blend.type = 'range';
  blend.min = '0';
  blend.max = '48';
  blend.step = '1';
  blend.value = String(selected.blend ?? 0);
  blend.title = 'Ширина плавного стыка: 0 — резкая граница, 48 — слияние как у глины';
  blend.addEventListener('input', () => {
    selected.blend = Number(blend.value);
    requestNodeRebuild(node);
  });
  blend.addEventListener('change', () => commitHistory());
  editor.appendChild(field('Стык', blend));

  // Эмиссия нужна отдельным деталям, а не всей модели: ядро и глаз читаются
  // только если светятся. Вершинный цвет такого не даёт — он освещается
  // общим материалом. Маркер рисуется аддитивным слоем поверх поля.
  const glow = selected.glow || { color: selected.color || '#ff7a1a', size: 0.05, strength: 1 };
  const glowToggle = document.createElement('input');
  glowToggle.type = 'checkbox';
  glowToggle.checked = !!selected.glow && selected.glow.strength !== 0;
  glowToggle.title = 'Самосветящийся маркер: не окрашивает поле, а добавляет ореол';
  const glowColor = document.createElement('input');
  glowColor.type = 'color';
  glowColor.value = glow.color;
  const glowSize = document.createElement('input');
  glowSize.type = 'range';
  glowSize.min = '0.01';
  glowSize.max = '0.2';
  glowSize.step = '0.005';
  glowSize.value = String(glow.size);
  const syncGlow = (commit) => {
    if (glowToggle.checked) {
      selected.glow = { color: glowColor.value, size: Number(glowSize.value), strength: 1 };
    } else {
      delete selected.glow;
    }
    requestNodeRebuild(node);
    if (commit) commitHistory();
  };
  glowToggle.addEventListener('change', () => syncGlow(true));
  glowColor.addEventListener('input', () => syncGlow(false));
  glowColor.addEventListener('change', () => syncGlow(true));
  glowSize.addEventListener('input', () => syncGlow(false));
  glowSize.addEventListener('change', () => syncGlow(true));
  glowToggle.dataset.act = 'glow-toggle';
  glowColor.dataset.act = 'glow-color';
  glowSize.dataset.act = 'glow-size';
  editor.appendChild(field('Свечение', glowToggle));
  editor.appendChild(field('Цвет свечения', glowColor));
  editor.appendChild(field('Ореол', glowSize));

  const freeze = rowButton('В глину', 'Слить примитив в штампы и потерять параметры', () => {
    // Converting to clay means re-sampling: the simplest honest version is to
    // bake the whole node, which is what "freeze" means for a single stack.
    nodeScene.bake(node);
    commitHistory();
    refreshAll();
    status('Примитивы слиты в глину');
  });
  editor.appendChild(freeze);

  wrap.appendChild(editor);
  updateOpHelper();
  return wrap;
}

function refreshProperties() {
  propertiesEl.innerHTML = '';
  const node = nodeScene.selectedNode;
  if (!node) {
    propertiesEl.textContent = 'Выберите узел';
    syncGizmo();
    return;
  }

  const name = document.createElement('input');
  name.value = node.name;
  name.addEventListener('change', () => {
    node.name = name.value || 'Узел';
    node.group.name = node.name;
    commitHistory();
    refreshAll();
  });
  propertiesEl.appendChild(field('Имя', name));

  const type = document.createElement('input');
  type.value = node.type;
  type.disabled = true;
  propertiesEl.appendChild(field('Тип', type));

  const resolution = document.createElement('select');
  // The list must contain the node's own resolution: a seed node at 80 used to
  // fall back to the first option and silently claim "32³" (and changing the
  // list would have dropped the node to 32).
  const resolutions = [...new Set([...RESOLUTION_STEPS, node.resolution])].sort((a, b) => a - b);
  for (const value of resolutions) {
    const option = document.createElement('option');
    option.value = String(value);
    option.textContent = `${value}³`;
    if (node.resolution === value) option.selected = true;
    resolution.appendChild(option);
  }
  resolution.value = String(node.resolution);
  resolution.addEventListener('change', () => {
    node.resolution = Number(resolution.value);
    requestNodeRebuild(node);
    commitHistory();
  });
  propertiesEl.appendChild(field('Resolution', resolution));

  const ops = document.createElement('input');
  ops.value = String(node.ops.length);
  ops.disabled = true;
  propertiesEl.appendChild(field('Операций', ops));

  // SDF cache: bricks are the unit of reuse. Showing the count and hit rate
  // makes the engine observable from the UI instead of a hidden optimisation.
  const cache = node.sparse?.engine?.brickStats?.();
  if (cache) {
    const cacheInput = document.createElement('input');
    const atlas = cache.atlas || {};
    cacheInput.value = `${atlas.slots ?? 0} кирпичей · ${atlas.hits ?? 0} попаданий`;
    cacheInput.disabled = true;
    cacheInput.title = `BVH: ${cache.bvh?.nodes ?? 0} узлов на ${cache.bvh?.ops ?? 0} операций\n`
      + `Атлас: ${atlas.writes ?? 0} записей, ${atlas.evictions ?? 0} вытеснений, ${Math.round((atlas.bytes ?? 0) / 1024)} КБ\n`
      + `Грязевых пересборок: ${cache.regionRebuilds ?? 0}, кирпичей: ${cache.bricks ?? 0}, `
      + `оценок: ${cache.evaluated ?? 0}, попаданий: ${cache.cacheHits ?? 0}`;
    propertiesEl.appendChild(field('SDF-кэш', cacheInput));
  }

  const visible = document.createElement('input');
  visible.type = 'checkbox';
  visible.checked = node.visible;
  visible.addEventListener('change', () => {
    node.visible = visible.checked;
    node.group.visible = visible.checked;
    refreshTree();
  });
  propertiesEl.appendChild(field('Видим', visible));

  const actions = document.createElement('div');
  actions.className = 'prop-actions';
  actions.appendChild(rowButton('Войти', 'Войти в область', () => enterNodeZone(node)));
  actions.appendChild(rowButton('Запечь', 'Объединить ветвь', () => {
    nodeScene.bake(node);
    commitHistory();
    refreshAll();
    status('Ветвь запечена');
  }));
  actions.appendChild(rowButton('Зеркало X', 'Отразить операции', () => {
    nodeScene.mirrorX(node);
    commitHistory();
    refreshTree();
    status('Отражение по X добавлено');
  }));
  actions.appendChild(rowButton('Показать', 'Навести камеру', () => frameNode(node)));
  propertiesEl.appendChild(actions);
  propertiesEl.appendChild(primitivesSection(node));
  // The panel is rebuilt whenever the selection changes, so this is the one
  // place that keeps the gizmo pointing at whatever is selected right now.
  syncGizmo();
}

function numericInput(value, step, onChange) {
  const input = document.createElement('input');
  input.type = 'number';
  input.step = String(step);
  input.value = Number(value).toFixed(step < 0.1 ? 2 : 0);
  input.addEventListener('change', () => {
    onChange(Number(input.value) || 0);
    commitHistory();
  });
  return input;
}

function refreshPrecision() {
  precisionEl.innerHTML = '';
  const node = nodeScene.selectedNode;
  if (!node) return;

  const p = node.group.position;
  for (const [axis, index] of [['X', 0], ['Y', 1], ['Z', 2]]) {
    precisionEl.appendChild(field(`Поз ${axis}`, numericInput(p.getComponent(index), 0.01, (v) => {
      p.setComponent(index, v);
      updateSelectionHelper();
    })));
  }

  const r = node.group.rotation;
  const values = [r.x, r.y, r.z];
  const keys = ['x', 'y', 'z'];
  values.forEach((value, index) => {
    precisionEl.appendChild(field(`Пов ${keys[index].toUpperCase()}°`, numericInput(THREE.MathUtils.radToDeg(value), 1, (v) => {
      r[keys[index]] = THREE.MathUtils.degToRad(v);
      updateSelectionHelper();
    })));
  });

  const hint = document.createElement('div');
  hint.className = 'hint';
  hint.textContent = 'Shift+колесо = 5° · Alt+Shift+колесо = 1°';
  precisionEl.appendChild(hint);
}

function refreshLayers() {
  layersEl.innerHTML = '';
  const node = nodeScene.selectedNode;
  if (!node) return;

  for (const layer of node.layers) {
    const row = document.createElement('div');
    row.className = `layer-row${layer.id === node.activeLayerId ? ' active' : ''}`;

    const radio = document.createElement('input');
    radio.type = 'radio';
    radio.name = 'activeLayer';
    radio.checked = layer.id === node.activeLayerId;
    radio.addEventListener('change', () => {
      node.activeLayerId = layer.id;
      refreshLayers();
    });

    const visible = document.createElement('input');
    visible.type = 'checkbox';
    visible.checked = layer.visible !== false;
    visible.addEventListener('change', () => {
      layer.visible = visible.checked;
      requestNodeRebuild(node);
    });

    const name = document.createElement('span');
    name.textContent = layer.name;
    name.style.flex = '1';

    row.append(radio, visible, name);
    layersEl.appendChild(row);
  }
}

function refreshRigPanel() {
  rigPanelEl.innerHTML = '';
  for (const bone of rig.bones) {
    const slider = document.createElement('input');
    slider.type = 'range';
    slider.min = '-45';
    slider.max = '45';
    slider.step = '1';
    slider.value = String(Math.round(THREE.MathUtils.radToDeg(bone.angle)));
    slider.addEventListener('input', () => rig.setAngle(bone.id, Number(slider.value)));
    rigPanelEl.appendChild(field(bone.name, slider));
  }
  const hint = document.createElement('div');
  hint.className = 'hint';
  hint.textContent = 'Кости управляют узлами, привязанными через boneId.';
  rigPanelEl.appendChild(hint);
}

function refreshAll() {
  refreshTree();
  refreshProperties();
  refreshPrecision();
  refreshLayers();
  refreshRigPanel();
  updateSelectionHelper();
  // Undo recreates the node objects, so the gizmo has to be re-attached or it
  // keeps driving a detached group that is no longer in the scene.
  syncGizmo();
  refreshViewportBar();
  refreshStageBar();
  // Plates are sized from the geometry, so they follow every rebuild: after a
  // stroke, after undo, after a move. Refreshing them here keeps the stands
  // honest without a per-frame cost.
  if (nodeScene.platesVisible) nodeScene.refreshPlates();
}

toolSelect.addEventListener('change', () => setTool(toolSelect.value));

for (const button of document.querySelectorAll('.stage-btn')) {
  button.addEventListener('click', () => setStage(button.dataset.stage));
}
$('qaNodeDuplicate').addEventListener('click', () => duplicateNode());
$('qaAddDetail').addEventListener('click', () => addDetailAtPlane());
$('qaCompare').addEventListener('click', () => compareVariants());
$('qaLineup').addEventListener('click', () => lineupParts());
$('qaPlates').addEventListener('click', () => togglePlates());

brushRadiusInput.addEventListener('input', () => {
  state.brushRadius = Number(brushRadiusInput.value);
  $('brushRadiusValue').textContent = state.brushRadius.toFixed(2);
  updateRadiusFact();
});
brushDepthInput.addEventListener('input', () => {
  state.brushDepth = Number(brushDepthInput.value);
  $('brushDepthValue').textContent = state.brushDepth.toFixed(2);
});
brushSoftnessInput.addEventListener('input', () => {
  state.brushSoftness = Number(brushSoftnessInput.value);
  $('brushSoftnessValue').textContent = state.brushSoftness.toFixed(2);
});
brushShapeSelect.addEventListener('change', () => {
  state.brushShape = brushShapeSelect.value;
  syncBrushUI();
  status(`Форма штампа: ${brushShapeSelect.selectedOptions[0]?.text || state.brushShape}`);
});
for (const [input, key] of [[cubeWInput, 'cubeW'], [cubeHInput, 'cubeH'], [cubeDInput, 'cubeD'], [torusRInput, 'torusR'], [torusTInput, 'torusT']]) {
  input.addEventListener('input', () => {
    state[key] = Number(input.value);
    syncBrushUI();
  });
}
brushColorInput.addEventListener('input', () => {
  state.brushColor = brushColorInput.value;
});
surfaceModeCheckbox.addEventListener('change', () => {
  state.surfaceMode = surfaceModeCheckbox.checked;
  status(state.surfaceMode ? 'Surface 2D включён' : 'Surface 2D выключен');
});
brushPresetSelect.addEventListener('change', () => {
  if (brushPresetSelect.value) applyBrushPreset(brushPresetSelect.value);
});
savePresetButton.addEventListener('click', () => {
  const suggested = `Custom ${Object.keys(loadCustomPresets()).length + 1}`;
  const name = window.prompt('Название пресета', suggested);
  if (!name) return;
  const custom = loadCustomPresets();
  custom[name] = {
    tool: state.tool,
    shape: state.brushShape,
    radius: state.brushRadius,
    depth: state.brushDepth,
    softness: state.brushSoftness,
    stroke: state.strokeMode,
    color: state.brushColor,
  };
  localStorage.setItem('voxelClayBrushPresets', JSON.stringify(custom));
  refreshPresetOptions();
  brushPresetSelect.value = name;
  status(`Пресет сохранён: ${name}`);
});
deletePresetButton.addEventListener('click', () => {
  const name = brushPresetSelect.value;
  const custom = loadCustomPresets();
  if (!name || !custom[name]) return status('Выберите пользовательский пресет');
  delete custom[name];
  localStorage.setItem('voxelClayBrushPresets', JSON.stringify(custom));
  refreshPresetOptions();
  brushPresetSelect.value = matchingPresetName();
  status(`Пресет удалён: ${name}`);
});
strokeModeSelect.addEventListener('change', () => {
  state.strokeMode = strokeModeSelect.value;
  status(`Режим штриха: ${strokeModeSelect.selectedOptions[0]?.text || state.strokeMode}`);
});
if (tubeStyleSelect) {
  tubeStyleSelect.addEventListener('change', () => {
    state.tubeStyle = tubeStyleSelect.value;
    status(state.tubeStyle === 'pipe'
      ? 'Стиль трубки: Труба · клики по точкам, Enter — завершить'
      : 'Стиль трубки: Сплайн · клики по точкам, Enter — завершить');
  });
}
falloffSelect.addEventListener('change', () => {
  state.falloff = falloffSelect.value;
  status(`Кривая спада: ${falloffSelect.selectedOptions[0]?.text || state.falloff}`);
});
warpModeSelect.addEventListener('change', () => {
  state.warpMode = warpModeSelect.value;
  status(`Деформация: ${warpModeSelect.selectedOptions[0]?.text || state.warpMode}`);
});
for (const [input, key] of [
  [spacingInput, 'spacing'],
  [compressInput, 'compressibility'],
  [paintRateInput, 'paintRate'],
]) {
  input.addEventListener('input', () => {
    state[key] = Number(input.value);
    syncBrushUI();
  });
}
brushCursorCheckbox.addEventListener('change', () => {
  if (!brushCursorCheckbox.checked) {
    brushCursor.visible = false;
    brushOverlay.hidden = true;
  }
});
for (const axis of ['x', 'y', 'z']) {
  const checkbox = $(`symmetry${axis.toUpperCase()}`);
  if (!checkbox) continue;
  checkbox.addEventListener('change', () => {
    state[`symmetry${axis.toUpperCase()}`] = checkbox.checked;
    const active = ['x', 'y', 'z'].filter((a) => state[`symmetry${a.toUpperCase()}`]);
    status(active.length ? `Симметрия: ${active.join(', ').toUpperCase()}` : 'Симметрия выключена');
  });
}

orbitInvert.addEventListener('change', () => {
  controls.rotateSpeed = orbitInvert.checked ? -0.8 : 0.8;
  status(orbitInvert.checked ? 'Вращение инвертировано' : 'Вращение обычное');
});

curvePresetSelect.addEventListener('change', () => {
  state.curvePreset = curvePresetSelect.value;
  status(`Кривая давления: ${curvePresetSelect.selectedOptions[0].text}`);
});
orbitTargetSelect.addEventListener('change', () => {
  state.orbitTarget = orbitTargetSelect.value;
  controls.enableRotate = state.orbitTarget === 'camera';
  status(`Цель вращения: ${state.orbitTarget === 'camera' ? 'камера' : 'объект'}`);
});
allowMouseSculpt.addEventListener('change', () => {
  state.allowMouseSculpt = allowMouseSculpt.checked;
  status(state.allowMouseSculpt ? 'Демо-лепка мышью включена' : 'Лепка только пером');
});
voxelDebugCheckbox.addEventListener('change', () => {
  state.showDebug = voxelDebugCheckbox.checked;
  nodeScene.setDebug(state.showDebug);
  status(state.showDebug ? 'Показаны точки изоповерхности' : 'Кожа сглажена');
});
$('workPlane').addEventListener('change', (event) => {
  planeState.on = event.target.checked;
  if (!planeState.on) planeState.highlight = 0;
  updateWorkPlane();
  status(planeState.on ? 'Рабочая плоскость включена: перо лепит и в пустоте' : 'Рабочая плоскость выключена');
});
skeletonCheckbox.addEventListener('change', () => rig.setVisible(skeletonCheckbox.checked));

// ---- Референс: проводка панели --------------------------------------------
const referenceFileInput = $('referenceFile');
$('referenceLoad').addEventListener('click', () => referenceFileInput.click());
referenceFileInput.addEventListener('change', (event) => {
  const file = event.target.files?.[0];
  if (!file) return;
  const url = URL.createObjectURL(file);
  loadReferenceImage(url, file.name);
  // Объектный URL живёт до перезагрузки страницы: текстура уже в памяти,
  // но освобождать его раньше загрузки нельзя — картинка не успеет прийти.
  setTimeout(() => URL.revokeObjectURL(url), 4000);
  event.target.value = '';
});
$('referenceClear').addEventListener('click', () => {
  clearReference();
  status('Референс убран');
});
$('referenceAxis').addEventListener('change', (event) => {
  reference.axis = event.target.value;
  referenceUpdate();
  status(`Референс: плоскость ${REFERENCE_AXES[reference.axis].label}`);
});
$('referenceWidth').addEventListener('change', (event) => {
  const width = Math.max(0.05, Number(event.target.value) || 1);
  // Ширина — калибровка, поэтому высота пересчитывается от пропорций картинки,
  // а не задаётся отдельно: иначе масштаб по осям разъедется.
  const aspect = reference.height / Math.max(reference.width, 1e-6);
  reference.width = width;
  reference.height = width * aspect;
  referenceUpdate();
  status(`Референс: ${width.toFixed(2)} ед. в ширину`);
});
$('referenceDepth').addEventListener('input', (event) => {
  reference.depth = Number(event.target.value);
  referenceUpdate();
});
$('referenceOpacity').addEventListener('input', (event) => {
  reference.opacity = Number(event.target.value);
  referenceUpdate();
});
$('referenceShow').addEventListener('change', (event) => {
  reference.visible = event.target.checked;
  referenceUpdate();
});
$('referenceFrame').addEventListener('click', frameReference);

exitZoneButton.addEventListener('click', exitZone);
$('undo').addEventListener('click', undo);
$('redo').addEventListener('click', redo);

$('save').addEventListener('click', () => {
  const blob = new Blob([JSON.stringify(nodeScene.serialize(), null, 2)], { type: 'application/json' });
  downloadBlob(blob, 'voxel-clay-project.json');
  status('Проект сохранён');
});

// A new document starts with one ball of clay rather than an empty node. With
// no surface under the cursor the first stroke has nothing to raycast, and
// "I click and nothing happens" is the worst possible first minute of a sculpt
// tool. The ball is also the honest start of the workflow: stage 1 blocks
// masses out of it.
function newDocument() {
  const hasWork = nodeScene.nodes.some((node) => node.fields.length);
  if (hasWork && !window.confirm('Начать новый документ? Несохранённая работа будет потеряна.')) return;
  if (nodeScene.activeZone) nodeScene.exitZone();
  // Disposed nodes must not stay in the rebuild queue: dispose() leaves the
  // sparse field attached, so a queued rebuild would run against freed grids.
  dirtyNodes.clear();
  nodeScene.clear();
  // Референс — часть рабочего листа, а не документа: картинку нельзя
  // сериализовать, и «новая деталь» с чужой подложкой только путает.
  clearReference();
  const node = nodeScene.createNode({
    name: 'Деталь',
    type: 'clay',
    position: [0, 0, 0],
    scale: [1, 1, 1],
    resolution: 64,
    ops: [blobOp([0, 0, 0], 0.42)],
  });
  nodeScene.setSelected(node);
  // A new document is a fresh sculpt, not a presentation: stands belong to
  // stage 5, and inheriting them from the previous scene put a plinth under a
  // ball of clay the user has not shaped yet.
  nodeScene.setPlatesVisible(false);
  // The rig is authored against the demo figure's node names, so a blank
  // document gets an empty skeleton instead of six bones pointing at nothing.
  rig.bones = [];
  rig.group.clear();
  rig.buildVisuals();
  wireSkinning();
  history.length = 0;
  historyIndex = -1;
  commitHistory();
  // Start the strip and the brush in agreement: a fresh document that says
  // "1 Блокинг" while the pen still holds the previous brush is the same lie
  // the panel used to tell.
  setStage('block');
  refreshAll();
  frameSelection(true);
  status('Новый документ: деталь и шар глины. Демо-фигура — F5');
}

$('newProject').addEventListener('click', newDocument);
$('load').addEventListener('click', () => $('fileInput').click());
$('fileInput').addEventListener('change', async (event) => {
  const file = event.target.files?.[0];
  if (!file) return;
  nodeScene.deserialize(JSON.parse(await file.text()));
  rig.bones = [];
  rig.group.clear();
  rig.buildVisuals();
  wireSkinning();
  commitHistory();
  refreshAll();
  status('Проект загружен');
});

$('export').addEventListener('click', () => {
  const blob = new Blob([nodeScene.exportOBJ()], { type: 'text/plain' });
  downloadBlob(blob, 'voxel-clay-concept.obj');
  status('OBJ экспортирован');
});

$('exportGlb').addEventListener('click', async () => {
  status('Сборка GLB…');
  try {
    const buffer = await nodeScene.exportGLB();
    if (!buffer) return status('Нечего экспортировать: нет видимой глины');
    const blob = new Blob([buffer], { type: 'model/gltf-binary' });
    downloadBlob(blob, 'voxel-clay-concept.glb');
    status(`GLB экспортирован · ${(blob.size / 1024 / 1024).toFixed(1)} МБ`);
  } catch (error) {
    console.error(error);
    status(`GLB не собран: ${error.message}`);
  }
});

for (const button of document.querySelectorAll('[data-place]')) {
  button.addEventListener('click', () => {
    const action = button.dataset.place;
    if (action === 'mirror') {
      const node = nodeScene.selectedNode;
      if (!node) return;
      nodeScene.mirrorX(node);
      commitHistory();
      refreshTree();
      status('Отражение по X добавлено');
    } else {
      setTool(action);
      status('Кликните пером по форме, чтобы поставить примитив');
    }
  });
}

for (const button of document.querySelectorAll('[data-stamp]')) {
  button.addEventListener('click', () => {
    state.stampKind = button.dataset.stamp;
    setTool('stamp');
    status(`Штамп выбран: ${state.stampKind} · кликните по форме`);
  });
}

// Примитивы в стек одной кнопкой: цилиндр и шов не ставятся пером — у них нет
// «места на поверхности», их место задаёт гизмо после вставки.
for (const button of document.querySelectorAll('[data-stack]')) {
  button.addEventListener('click', () => {
    const node = nodeScene.selectedNode;
    if (!node) return status('Сначала выберите деталь в дереве');
    addStackPrimitive(node, button.dataset.stack);
  });
}

addLayerButton.addEventListener('click', () => {
  const node = nodeScene.selectedNode;
  if (!node) return;
  const id = `layer${Date.now().toString(36)}`;
  node.layers.push({ id, name: `Слой ${node.layers.length + 1}`, visible: true });
  node.activeLayerId = id;
  refreshLayers();
  commitHistory();
  status('Слой добавлен');
});

// Viewport bottom bar: gizmo mode, gizmo orientation, quick actions.
for (const button of document.querySelectorAll('[data-gizmo]')) {
  button.addEventListener('click', () => setGizmoMode(button.dataset.gizmo));
}
$('gizmoSpace').addEventListener('click', toggleGizmoSpace);
$('qaPrimitive').addEventListener('click', (event) => {
  const rect = event.currentTarget.getBoundingClientRect();
  openActions(rect.left, rect.top - 4);
});
$('qaDuplicate').addEventListener('click', () => duplicateSelectedOp());
$('qaDelete').addEventListener('click', () => deleteSelectedOp());
$('qaBake').addEventListener('click', () => bakeSelectedNode());

window.addEventListener('keydown', (event) => {
  const target = event.target;
  if (target instanceof HTMLInputElement || target instanceof HTMLSelectElement || target instanceof HTMLTextAreaElement) return;

  if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === 'z') {
    event.preventDefault();
    if (event.shiftKey) redo();
    else undo();
    return;
  }
  if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === 'y') {
    event.preventDefault();
    redo();
    return;
  }

  if (event.key === 'Tab') {
    event.preventDefault();
    setTool(state.tool === 'clay' ? 'carve' : 'clay');
    return;
  }
  // Numpad views come first: with NumLock on, Numpad1 also reports key "1",
  // which would otherwise be swallowed by the tool shortcuts below.
  const numpadViews = { Numpad1: 'right', Numpad3: 'front', Numpad7: 'top' };
  if (numpadViews[event.code]) {
    event.preventDefault();
    const base = numpadViews[event.code];
    const opposite = { right: 'left', front: 'back', top: 'bottom' };
    setView(event.ctrlKey ? opposite[base] : base);
    return;
  }
  if (event.code === 'Numpad5') {
    event.preventDefault();
    toggleProjection();
    return;
  }
  if (event.key === 'f' || event.key === 'F') {
    frameSelection(event.shiftKey);
    return;
  }
  // Ctrl+Shift+D copies the whole part, Ctrl+D copies the selected primitive.
  // Two different things, two shortcuts: duplicating a part by accident while
  // trying to duplicate an operand is a confusing way to lose a minute.
  if ((event.ctrlKey || event.metaKey) && event.shiftKey && event.key.toLowerCase() === 'd') {
    event.preventDefault();
    duplicateNode();
    return;
  }
  if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === 'd' && state.selectedOpId) {
    event.preventDefault();
    duplicateSelectedOp();
    return;
  }
  if ((event.key === 'Delete' || event.key === 'Backspace') && state.selectedOpId) {
    event.preventDefault();
    deleteSelectedOp();
    return;
  }
  if (event.key === 'h' || event.key === 'H') {
    const node = nodeScene.selectedNode;
    if (!node) return status('Скрыть нечего: узел не выбран');
    node.visible = !node.visible;
    node.group.visible = node.visible;
    refreshTree();
    status(`${node.name}: ${node.visible ? 'видим' : 'скрыт'}`);
    return;
  }
  // Глубина рабочей плоскости: скобки двигают её по взгляду, как руку в VR.
  if (event.key === '[') {
    nudgePlane(-0.15);
    return;
  }
  if (event.key === ']') {
    nudgePlane(0.15);
    return;
  }
  if ((event.key === 'n' || event.key === 'N') && !event.ctrlKey && !event.metaKey) {
    addDetailAtPlane();
    return;
  }
  if ((event.ctrlKey || event.metaKey) && (event.key === '=' || event.key === '+' || event.key === '-' || event.key === '_')) {
    const node = nodeScene.selectedNode;
    if (!node) return;
    event.preventDefault();
    const step = event.key === '-' || event.key === '_' ? -8 : 8;
    node.resolution = THREE.MathUtils.clamp(Math.round(node.resolution + step), 32, 128);
    requestNodeRebuild(node);
    commitHistory();
    refreshAll();
    status(`Resolution ${node.name}: ${node.resolution}³`);
    return;
  }
  const toolKeys = {
    1: 'clay', 2: 'carve', 3: 'smooth', 4: 'inflate', 5: 'tube', 6: 'lathe', 7: 'panel',
    8: 'warp', 9: 'buildup', 0: 'select',
  };
  if (toolKeys[event.key]) {
    setTool(toolKeys[event.key]);
    return;
  }
  // Letters for the tools that do not fit on the number row, matching Modeler
  // where it can (X crease, P paint). E and R stay with the gizmo, so Erase
  // keeps Tab / 2 instead of Modeler's E.
  const letterTools = { p: 'paint', x: 'crease', i: 'elastic', b: 'buildup', w: 'warp' };
  if (!event.ctrlKey && !event.metaKey && letterTools[event.key.toLowerCase()]) {
    setTool(letterTools[event.key.toLowerCase()]);
    return;
  }

  if (event.code === 'Space') {
    event.preventDefault();
    openRadial(event.clientX || viewport.clientWidth / 2, event.clientY || viewport.clientHeight / 2);
    return;
  }
  // Gizmo modes, same letters as the buttons in the viewport bar.
  if ((event.key === 'g' || event.key === 'G') && !event.shiftKey) {
    setGizmoMode('translate');
    return;
  }
  if ((event.key === 'r' || event.key === 'R') && !event.shiftKey) {
    setGizmoMode('rotate');
    return;
  }
  if ((event.key === 'e' || event.key === 'E') && !event.shiftKey) {
    setGizmoMode('scale');
    return;
  }
  if (event.shiftKey && (event.key === 'r' || event.key === 'R')) {
    resetSelectedTransform();
    return;
  }
  // Scope, after Modeler: hover a layer and tap S to focus it, Alt+S to step
  // back out. Navigating the hierarchy from the viewport beats aiming at a
  // small arrow button in the tree.
  if ((event.key === 'c' || event.key === 'C') && !event.ctrlKey && !event.metaKey) {
    const loose = nodeScene.selectedNode
      || nodeScene.detachedNodes()[0];
    if (loose && loose.contact && loose.contact.touching === false) {
      snapNode(loose);
      return;
    }
  }

  if (event.key === 's' || event.key === 'S') {
    if (event.altKey) {
      exitZone();
      return;
    }
    const hovered = nodeScene.nodes.find((n) => n.id === state.hoverNodeId);
    if (!hovered) {
      status('Наведите курсор на узел в иерархии и нажмите S');
      return;
    }
    enterNodeZone(hovered);
    return;
  }
  if (event.key === 'Enter') {
    finishTube();
    return;
  }
  if (event.key === 'Escape') {
    if (!actionsMenuEl.hidden) {
      closeActions();
      return;
    }
    if (state.tubeDraft) {
      finishTube();
      return;
    }
    if (nodeScene.activeZone) exitZone();
  }
});

const spaceMouse = new SpaceMouse(
  (axes) => {
    const scale = state.precisionMode ? 0.0008 : 0.004;
    const rotateSign = orbitInvert.checked ? -1 : 1;
    if (state.orbitTarget === 'camera') {
      const offset = camera.position.clone().sub(controls.target);
      const spherical = new THREE.Spherical().setFromVector3(offset);
      spherical.theta -= axes.rx * scale * rotateSign;
      spherical.phi = THREE.MathUtils.clamp(spherical.phi - axes.ry * scale * rotateSign, 0.08, Math.PI - 0.08);
      camera.position.copy(controls.target).add(new THREE.Vector3().setFromSpherical(spherical));

      const right = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 0);
      const up = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 1);
      const delta = right.multiplyScalar(-axes.x * scale * 0.5).add(up.multiplyScalar(axes.y * scale * 0.5));
      camera.position.add(delta);
      controls.target.add(delta);
      const zoomDir = camera.position.clone().sub(controls.target);
      zoomDir.multiplyScalar(1 + axes.z * scale * 0.4);
      camera.position.copy(controls.target).add(zoomDir);
      camera.lookAt(controls.target);
    } else {
      const node = nodeScene.selectedNode;
      if (!node) return;
      rotateNodeScreenSpace(node, axes.rx, -axes.ry, scale);
      const rollAxis = camera.getWorldDirection(new THREE.Vector3());
      const roll = new THREE.Quaternion().setFromAxisAngle(rollAxis, axes.rz * scale * (orbitInvert.checked ? -1 : 1));
      node.group.quaternion.premultiply(roll).normalize();
      const right = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 0);
      const up = new THREE.Vector3().setFromMatrixColumn(camera.matrixWorld, 1);
      const forward = camera.getWorldDirection(new THREE.Vector3());
      node.group.position
        .addScaledVector(right, -axes.x * scale * 0.5)
        .addScaledVector(up, axes.y * scale * 0.5)
        .addScaledVector(forward, -axes.z * scale * 0.5);
      updateSelectionHelper();
    }
  },
  (button) => {
    if (button === 0) {
      state.precisionMode = !state.precisionMode;
      status(state.precisionMode ? 'Точный режим 3D-мыши' : 'Быстрый режим 3D-мыши');
    } else if (button === 1) {
      frameNode(nodeScene.selectedNode);
      status('Камера на выбранном узле');
    }
  },
  (message) => {
    hidDiag.textContent = message;
    status(message);
  },
);

const wacomPen = new WacomPen(
  (pressure, info) => {
    state.rawPressure = pressure;
    state.lastPressure = pressure;
    pressureBar.style.width = `${Math.round(pressure * 100)}%`;
    pressureText.textContent = pressure.toFixed(2);
    state.lastDevice = 'Перо · RAW HID';
    deviceText.textContent = state.lastDevice;
    hidWords.textContent = `pressure=${info.raw} words=[${info.words.slice(0, 12).join(', ')}]`;
  },
  (message) => {
    hidDiag.textContent = message;
    status(message);
  },
);

pressureChannelSelect.addEventListener('change', () => {
  wacomPen.setChannel(pressureChannelSelect.value);
  status(`Канал давления: ${pressureChannelSelect.value}`);
});

$('connectPen').addEventListener('click', async () => {
  try {
    await wacomPen.connect();
    $('connectPen').textContent = 'Перо подключено';
  } catch (error) {
    status(error.message);
  }
});

$('connect3d').addEventListener('click', async () => {
  try {
    await spaceMouse.connect();
    $('connect3d').textContent = '3D-мышь подключена';
  } catch (error) {
    status(error.message);
  }
});

const resizeObserver = new ResizeObserver(() => {
  const width = viewport.clientWidth;
  const height = viewport.clientHeight;
  if (!width || !height) return;
  camera.aspect = width / height;
  camera.updateProjectionMatrix();
  renderer.setSize(width, height);
});
resizeObserver.observe(viewport);

function animate() {
  requestAnimationFrame(animate);
  if (dirtyNodes.size) {
    // Тормозил не способ хранить форму, а способ её пересчитывать: каждый
    // сэмпл штриха переигрывал весь стек операндов с нуля. Теперь штрих
    // дописывает новые штампы в готовый буфер: 20 шаров r=0.42 — 25 мс против
    // 188 (qa/bench-realistic.mjs, секция 7), и это ещё до таблицы профиля.
    // Сетку трогаем только у очень крупных узлов, где даже дописывание не
    // укладывается в кадр.
    const live = state.stroke && !state.stroke.released;
    const strokeNode = live ? state.stroke.node : null;
    const cap = strokeNode && strokeNode.resolution > LIVE_CAP_LIMIT
      ? Math.min(LIVE_CAP_RESOLUTION, strokeNode.resolution)
      : null;
    for (const node of dirtyNodes) {
      const mode = live && node === strokeNode
        ? 'append'
        : (!live && sealNodes.has(node) ? 'seal' : 'full');
      node.rebuild(state.showDebug, cap, mode);
    }
    // Контакт меряем только на отпускании: во время штриха деталь ещё растёт,
    // и «отрыв» на каждом кадре был бы и шумом, и лишней работой (перебор
    // пересечения полей двух узлов).
    if (!live) {
      const rebuilt = [...dirtyNodes];
      for (const node of rebuilt) nodeScene.measureContacts(node);
      refreshTree();
      const loose = rebuilt.find((node) => node.contact && node.contact.touching === false);
      if (loose) {
        const gap = loose.contact.gap;
        status(`${loose.name} не соединена с остальными${gap != null && gap > 0.005 ? ` · зазор ${gap.toFixed(2)}` : ''} · C — притянуть`);
      }
    }
    dirtyNodes.clear();
    sealNodes.clear();
    rebuildCounter += 1;
    updateSelectionHelper();
    // The stands are sized from the geometry, so they have to be re-measured
    // whenever a node rebuilds — otherwise a part grows out of its plate.
    if (nodeScene.platesVisible) nodeScene.refreshPlates();
  }
  controls.update();
  updateWorkPlane();
  // Ручки точек следуют за операцией: гизмо двигает рамку, панель — точки.
  syncTubeHandles();
  advanceDeferredStroke();
  if (state.lastPointer) {
    updateBrushCursor(state.lastPointer.x, state.lastPointer.y, state.rawPressure ?? state.lastPressure);
  }
  renderer.render(scene, camera);
}

// Конструктор существ: если лепка — это работа с поверхностью, то здесь
// источник формы — граф суставов. Узлы POSE_LAB совместимы с нашим форматом,
// поэтому описание существа можно принести из студии почти без перевода.
const creatureTemplateSel = $('creatureTemplate');
const creaturePrompt = $('creaturePrompt');
const creatureNote = $('creatureNote');
const creatureProportionsEl = $('creatureProportions');
let creatureSpec = null;

function applyCreature(spec, note) {
  const node = nodeScene.selectedNode;
  if (!node) { status('Сначала выберите узел'); return; }
  creatureSpec = normalizeSpec(spec);
  state.creatureBase = structuredClone(creatureSpec);
  state.creatureBones = creatureBones(creatureSpec);
  state.creatureSliders = {};
  node.ops.length = 0;
  node.maskOps.length = 0;
  node.resolution = 128;
  node.ops.push(...buildCreatureOps(creatureSpec));
  state.selectedOpId = null;
  requestNodeRebuild(node);
  commitHistory();
  refreshProperties();
  for (const input of creatureProportionsEl.querySelectorAll('input')) input.value = '1';
  refreshBoneSelect();
  creatureNote.textContent = note
    || `${creatureSpec.name}: ${creatureSpec.nodes.length} узлов, ${state.creatureBones.length} звеньев, ${node.ops.length} деталей`;
  status(`Существо: ${creatureSpec.name}`);
}

function rebuildCreatureFromSliders(commit) {
  if (!state.creatureBase) return;
  const spec = structuredClone(state.creatureBase);
  for (const [key, k] of Object.entries(state.creatureSliders || {})) {
    if (Math.abs(k - 1) > 1e-6) PROPORTIONS[key].apply(spec, k);
  }
  const node = nodeScene.selectedNode;
  if (!node) return;
  node.ops.length = 0;
  node.ops.push(...buildCreatureOps(spec));
  requestNodeRebuild(node);
  if (commit) commitHistory();
  refreshProperties();
}

for (const [key, prop] of Object.entries(PROPORTIONS)) {
  const label = document.createElement('label');
  const name = document.createElement('span');
  name.textContent = prop.name;
  const range = document.createElement('input');
  range.type = 'range';
  range.min = '0.6';
  range.max = '1.6';
  range.step = '0.05';
  range.value = '1';
  range.dataset.creature = key;
  const readout = document.createElement('span');
  readout.textContent = '1.00';
  range.addEventListener('input', () => {
    const k = Number(range.value);
    state.creatureSliders = state.creatureSliders || {};
    state.creatureSliders[key] = k;
    readout.textContent = k.toFixed(2);
    rebuildCreatureFromSliders(false);
  });
  range.addEventListener('change', () => rebuildCreatureFromSliders(true));
  label.append(name, range, readout);
  creatureProportionsEl.appendChild(label);
}

$('creatureBuild').addEventListener('click', () => {
  const prompt = creaturePrompt.value.trim();
  if (!prompt) {
    applyCreature(TEMPLATES[creatureTemplateSel.value].make(),
      `${TEMPLATES[creatureTemplateSel.value].name}: граф суставов готов`);
    return;
  }
  const { spec, notes } = specFromDescription(prompt);
  applyCreature(spec, `${spec.name}: ${notes.join(', ')}`);
});
$('creatureWeird').addEventListener('click', () => {
  const seed = 1 + Math.floor(Math.random() * 9973);
  creaturePrompt.value = '';
  applyCreature(weirdCreature(seed), `Странное существо №${seed}:другой план тела`);
});

// Автоскин заменяет графовые операции одной оболочкой, привязанной к костям.
// Детали механизма (`source !== 'graph'`) остаются в поле — otherwise тело
// собиралось бы дважды: скин плюс те же самые капсулы.
function applyCreatureSkin(spec = creatureSpec) {
  const node = nodeScene.selectedNode;
  if (!node || !spec) { status('Сначала соберите существо'); return null; }
  if (node.creatureSkin) {
    disposeCreatureSkin(node.creatureSkin);
    node.creatureSkin = null;
  }
  const skin = buildCreatureSkin(spec, { resolution: 112, blend: 0.018, smooth: 2 });
  if (!skin) { status('Автоскин: нечего сливать'); return null; }
  applyCreaturePose(skin, spec);
  node.group.add(skin.mesh);
  node.creatureSkin = skin;
  node.ops = node.ops.filter((op) => op.source !== 'graph');
  for (const op of node.ops) attachSculptToBone(skin, spec, op);
  reposeSculptOps(node, spec);
  requestNodeRebuild(node);
  commitHistory();
  refreshProperties();
  const metrics = skinMetrics(skin);
  creatureNote.textContent = `Скин: ${skin.triangles} треугольников, ${metrics.open} открытых рёбер, ${skin.bones.length} костей`;
  $('creatureSkin').textContent = 'Снять скин';
  status(`Автоскин готов: ${skin.bones.length} костей, ${skin.triangles} треугольников`);
  return skin;
}

function removeCreatureSkin() {
  const node = nodeScene.selectedNode;
  if (!node?.creatureSkin) return;
  disposeCreatureSkin(node.creatureSkin);
  node.creatureSkin = null;
  $('creatureSkin').textContent = 'Автоскин';
  applyCreature(creatureSpec || state.creatureBase);
}

function poseCreature(boneId, degrees, axis = [0, 0, 1]) {
  const node = nodeScene.selectedNode;
  const skin = node?.creatureSkin;
  if (!skin || !creatureSpec) return;
  poseCreatureSkin(skin, creatureSpec, boneId, degrees, axis);
  reposeSculptOps(node, creatureSpec);
  requestNodeRebuild(node);
  status(`Поза: ${boneId} · ${degrees}°`);
}

function applyPosePreset(key) {
  if (!creatureSpec) return;
  const node = nodeScene.selectedNode;
  creatureSpec.pose = structuredClone(POSE_PRESETS[key]?.pose || {});
  const skin = node?.creatureSkin;
  if (skin) {
    applyCreaturePose(skin, creatureSpec);
    reposeSculptOps(node, creatureSpec);
  }
  requestNodeRebuild(node);
  commitHistory();
  refreshProperties();
  poseRange.value = '0';
  creatureNote.textContent = `Поза: ${POSE_PRESETS[key]?.name || 'исходная'}`;
  status(`Поза графа: ${POSE_PRESETS[key]?.name || 'исходная'}`);
}

const boneSelect = $('creatureBone');
const poseRange = $('creaturePose');
function refreshBoneSelect() {
  boneSelect.innerHTML = '';
  for (const bone of state.creatureBones || []) {
    const option = document.createElement('option');
    option.value = bone.id;
    option.textContent = bone.name;
    boneSelect.appendChild(option);
  }
}
refreshBoneSelect();
$('creatureSkin').addEventListener('click', () => {
  if (nodeScene.selectedNode?.creatureSkin) removeCreatureSkin();
  else applyCreatureSkin();
});
const axisSelect = $('creatureAxis');
boneSelect.addEventListener('change', () => { poseRange.value = '0'; });
poseRange.addEventListener('input', () => {
  if (!boneSelect.value) return;
  const key = axisSelect.value;
  const axis = key === 'x' ? [1, 0, 0] : key === 'y' ? [0, 1, 0] : [0, 0, 1];
  poseCreature(boneSelect.value, Number(poseRange.value), axis);
});
poseRange.addEventListener('change', () => commitHistory());
$('poseRest').addEventListener('click', () => applyPosePreset('rest'));
$('poseGibbon').addEventListener('click', () => applyPosePreset('gibbon'));
$('poseReach').addEventListener('click', () => applyPosePreset('reach'));

window.__voxelDebug = { nodeScene, state, history, rig, camera, controls, raycaster, canvas, scene, spaceMouse, wacomPen, brushCursor, brushRing, brushSquare, brushTorus, brushDisc, rotateNodeScreenSpace, gizmo, gizmoHelper, setGizmoMode, openActions, addStackPrimitive, newDocument, tubeHandles, tubeDrag, syncTubeHandles, planeState, addDetailAtPlane, nudgePlane, workPlane, planePointAt, reference, loadReferenceImage, clearReference, frameReference, REFERENCE_AXES, refreshProperties, moveOpFamily, requestNodeRebuild, syncTwins, applyCreature, applyCreatureSkin, removeCreatureSkin, poseCreature, applyPosePreset, creatureSpec: () => creatureSpec, creatureSkin: () => nodeScene.selectedNode?.creatureSkin, engineStats: () => nodeScene.selectedNode?.sparse?.engine?.brickStats?.() ?? null };

buildRadial();
refreshPresetOptions();
syncBrushUI();
refreshViewportBar();
commitHistory();
refreshAll();
status('Прототип готов · перо лепит, мышь/3D-мышь вращает');
animate();
