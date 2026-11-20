import * as THREE from 'three';
import { OrbitControls } from 'three/addons/controls/OrbitControls.js';
import { parseCast, castMeta, buildModel, buildAnimation, bindAnimation, applyAnimation } from './cast.js';

const $ = (id) => document.getElementById(id);
const view = $('view');

// ---------------------------------------------------------------- scene
const renderer = new THREE.WebGLRenderer({ antialias: true });
renderer.setPixelRatio(window.devicePixelRatio);
renderer.outputColorSpace = THREE.SRGBColorSpace;
view.appendChild(renderer.domElement);

const scene = new THREE.Scene();
scene.background = new THREE.Color(0x24272d);
const camera = new THREE.PerspectiveCamera(40, 1, 0.01, 2000);
camera.position.set(3, 2.5, 5);
const controls = new OrbitControls(camera, renderer.domElement);
controls.target.set(0, 1.4, 0);
controls.enableDamping = true;

scene.add(new THREE.HemisphereLight(0xdfe8ff, 0x3a3530, 1.6));
const sun = new THREE.DirectionalLight(0xffffff, 2.2);
sun.position.set(4, 8, 6);
scene.add(sun);
const fillLight = new THREE.DirectionalLight(0x9fb7ff, 0.7);
fillLight.position.set(-5, 3, -4);
scene.add(fillLight);

let grid = new THREE.GridHelper(20, 20, 0x5a6270, 0x353a43);
scene.add(grid);
const axes = new THREE.AxesHelper(0.5);
scene.add(axes);

// Cast exports are Z-up in centimetres; the stage converts to Y-up metres.
const stage = new THREE.Group();
scene.add(stage);

function resize() {
  const w = view.clientWidth, h = view.clientHeight;
  renderer.setSize(w, h);
  camera.aspect = w / Math.max(h, 1);
  camera.updateProjectionMatrix();
}
window.addEventListener('resize', resize);
resize();

// ---------------------------------------------------------------- state
const state = {
  items: [],
  models: [],          // { path, model, wrapper, helper }
  anim: null,          // { path, data }
  bound: [],           // per model binding
  playing: false,
  time: 0,             // frames
  speed: 1,
};

function status(msg, isError) {
  $('status').textContent = msg || '';
  $('status').style.color = isError ? '#ff7070' : '';
}

async function fetchCast(path) {
  const res = await fetch('/assets/' + path.split('/').map(encodeURIComponent).join('/'));
  if (!res.ok) throw new Error(`${path}: HTTP ${res.status}`);
  return parseCast(await res.arrayBuffer());
}

// ---------------------------------------------------------------- lists
// Virtualised list: only the visible rows exist in the DOM, so tens of thousands of entries stay fast.
const ROW_H = 24;
class VirtualList {
  constructor(el) {
    this.el = el;
    this.rows = [];
    this.inner = document.createElement('div');
    this.inner.className = 'vinner';
    el.appendChild(this.inner);
    el.addEventListener('scroll', () => this.draw());
    new ResizeObserver(() => this.draw()).observe(el);
  }
  set(rows, keepScroll = true) {
    this.rows = rows;
    if (!keepScroll) this.el.scrollTop = 0;
    this.inner.style.height = rows.length * ROW_H + 'px';
    this.draw(true);
  }
  draw(force) {
    const top = this.el.scrollTop, h = this.el.clientHeight;
    const a = Math.max(0, Math.floor(top / ROW_H) - 5), b = Math.min(this.rows.length, Math.ceil((top + h) / ROW_H) + 5);
    if (!force && a === this.a && b === this.b) return;
    this.a = a; this.b = b;
    this.inner.textContent = '';
    for (let i = a; i < b; i++) {
      const r = this.rows[i];
      const div = document.createElement('div');
      div.className = 'vrow ' + (r.cls || '');
      div.style.top = i * ROW_H + 'px';
      if (r.badge) { const b = document.createElement('b'); b.className = 'badge'; b.textContent = r.badge; div.appendChild(b); }
      div.appendChild(document.createTextNode(r.text));
      if (r.extra) { const sm = document.createElement('small'); sm.textContent = r.extra; div.appendChild(sm); }
      if (r.title) div.title = r.title;
      if (r.onclick) div.onclick = r.onclick;
      this.inner.appendChild(div);
    }
  }
}
const modelList = new VirtualList($('models'));
const animList = new VirtualList($('anims'));
const collapsed = new Set();
const mb = (n) => (n / 1048576).toFixed(1) + ' MB';
const CAT_ORDER = ["Player (Na'vi)", 'NPCs & characters', 'Creatures & mounts', 'Gear & outfits', 'Other'];

async function refreshList(rescan = false) {
  const res = await fetch('/api/list' + (rescan ? '?rescan=1' : ''));
  const data = await res.json();
  state.items = data.items;
  state.byPath = new Map(data.items.map((i) => [i.path, i]));
  state.indexing = data.indexing;
  renderModels();
  await refreshCompatible();
  if (!data.items.length) status(data.indexing ? 'Indexing exported files...' : 'No .cast files in ' + data.root + ' (export some with Hunter, see README).');
  if (data.indexing) setTimeout(() => refreshList(false), 4000);
}

function renderModels() {
  const q = $('filter').value.trim().toLowerCase();
  const loaded = new Set(state.models.map((m) => m.path));
  const groups = new Map();
  for (const it of state.items) {
    if (it.kind !== 'model' || (q && !it.path.toLowerCase().includes(q))) continue;
    if (!groups.has(it.cat)) groups.set(it.cat, []);
    groups.get(it.cat).push(it);
  }
  const rows = [];
  let total = 0;
  for (const cat of [...CAT_ORDER, ...[...groups.keys()].filter((c) => !CAT_ORDER.includes(c))]) {
    const list = groups.get(cat);
    if (!list) continue;
    total += list.length;
    const closed = collapsed.has(cat) && !q;
    rows.push({ text: (closed ? '▸ ' : '▾ ') + cat, extra: String(list.length), cls: 'vhead',
      onclick: () => { collapsed.has(cat) ? collapsed.delete(cat) : collapsed.add(cat); renderModels(); } });
    if (closed) continue;
    for (const it of list) {
      rows.push({ text: it.name, extra: `${it.bones} bones · ${mb(it.size)}`, title: it.path,
        cls: loaded.has(it.path) ? (state.models[0]?.path === it.path ? 'active' : 'added') : '',
        onclick: (e) => loadModel(it.path, e.ctrlKey || e.metaKey || e.shiftKey) });
    }
  }
  $('model-count').textContent = `(${total})`;
  modelList.set(rows);
}

async function refreshCompatible() {
  const models = state.models.map((m) => m.path);
  if (!models.length || $('show-all').checked) { state.compat = null; renderAnims(); return; }
  const qs = models.map((m) => 'model=' + encodeURIComponent(m)).join('&');
  const res = await fetch('/api/compatible?min=0.6&' + qs);
  const data = await res.json();
  state.compat = data.items;
  renderAnims();
}

function renderAnims() {
  const q = $('anim-filter').value.trim().toLowerCase();
  const rows = [];
  const push = (path, extra, badge) => {
    const it = state.byPath.get(path);
    if (!it || (q && !path.toLowerCase().includes(q))) return;
    rows.push({ text: it.name, extra, badge, title: path + (it.dup ? `\n(two rigs: ${it.dup} duplicate curves)` : ''),
      cls: state.anim?.path === path ? 'active' : '', onclick: () => loadAnimation(path) });
  };
  if (state.compat) {
    for (const c of state.compat) push(c.path, `${c.matched} bones`, `${Math.round(c.score * 100)}%`);
    $('anim-scope').textContent = `compatible with ${state.models.map((m) => m.path.split('/').pop().replace('.cast', '')).join(' + ')}`;
  } else {
    for (const it of state.items) if (it.kind === 'animation') push(it.path, mb(it.size));
    $('anim-scope').textContent = state.models.length ? 'all animations' : 'select a model to filter';
  }
  $('anim-count').textContent = `(${rows.length})`;
  animList.set(rows);
}

$('filter').addEventListener('input', renderModels);
$('anim-filter').addEventListener('input', renderAnims);
$('show-all').onchange = refreshCompatible;
$('refresh').onclick = () => refreshList(true);

// ---------------------------------------------------------------- models
function clearModels() {
  for (const m of state.models) {
    stage.remove(m.wrapper);
    if (m.helper) scene.remove(m.helper);
    m.wrapper.traverse((o) => { if (o.geometry) o.geometry.dispose(); });
  }
  state.models = [];
}

async function loadModel(path, add = false) {
  status('Loading ' + path + ' ...');
  try {
    const roots = await fetchCast(path);
    const meta = castMeta(roots);
    const model = buildModel(roots, { resolveTexture: true });
    if (!add) clearModels();
    else if (state.models.some((m) => m.path === path)) { status(''); return; }
    const wrapper = new THREE.Group();
    if (meta.up === 'z') wrapper.rotation.x = -Math.PI / 2;
    wrapper.scale.setScalar(0.01);
    wrapper.add(model.group);
    stage.add(wrapper);
    const helper = model.bones.length ? new THREE.SkeletonHelper(model.group) : null;
    if (helper) { helper.visible = $('t-skel').checked; scene.add(helper); }
    const entry = { path, model, wrapper, helper, up: meta.up === 'y' ? 'y' : 'z' };
    state.models.push(entry);
    loadTextures(model, path);
    applyToggles();
    if (state.anim) rebind();
    else applyFrame();
    if (!add) frameModel();
    status('');
    updateInfo();
    renderModels();
    refreshCompatible();
  } catch (e) {
    console.error(e);
    status('Failed: ' + e.message, true);
  }
}

function loadTextures(model, castPath) {
  const dir = castPath.split('/').slice(0, -1).join('/');
  const loader = new THREE.TextureLoader();
  for (const { mat, path } of model.textureLoads) {
    // Paths in the cast file are relative to the model file.
    const rel = path.replace(/\\/g, '/');
    const url = '/assets/' + (dir ? dir + '/' : '') + rel;
    loader.load(url, (tex) => {
      tex.colorSpace = THREE.SRGBColorSpace;
      tex.flipY = false;
      mat.map = tex; mat.color.set(0xffffff); mat.needsUpdate = true;
    }, undefined, () => {});
  }
}

function frameModel() {
  if (!state.models.length) return;
  stage.updateMatrixWorld(true);
  const box = new THREE.Box3();
  for (const m of state.models) box.expandByObject(m.wrapper);
  if (box.isEmpty()) return;
  const size = box.getSize(new THREE.Vector3());
  const center = box.getCenter(new THREE.Vector3());
  const radius = Math.max(size.x, size.y, size.z) * 0.5 || 1;
  const dist = radius / Math.sin(THREE.MathUtils.degToRad(camera.fov) / 2) * 1.35;
  const dir = (state.viewDir || new THREE.Vector3(0.55, 0.35, 1)).clone().normalize();
  controls.target.copy(center);
  camera.position.copy(center).addScaledVector(dir, dist);
  camera.near = dist / 200; camera.far = dist * 50;
  camera.updateProjectionMatrix();
  const cells = Math.max(10, Math.ceil(radius * 4));
  scene.remove(grid);
  grid = new THREE.GridHelper(cells, cells, 0x5a6270, 0x353a43);
  grid.visible = $('t-grid').checked;
  scene.add(grid);
}

// ---------------------------------------------------------------- animations
async function loadAnimation(path) {
  status('Loading ' + path + ' ...');
  try {
    const roots = await fetchCast(path);
    const data = buildAnimation(roots);
    state.anim = { path, data };
    state.time = 0;
    $('timeline').max = Math.max(data.frameCount - 1, 0);
    $('timeline').disabled = false;
    $('play').disabled = false;
    $('loop').checked = true;
    rebind();
    setPlaying(true);
    status('');
    renderAnims();
  } catch (e) {
    console.error(e);
    status('Failed: ' + e.message, true);
  }
}

function rebind() {
  state.bound = state.models.map((m) => bindAnimation(state.anim.data, m.model));
  applyFrame();
  updateInfo();
}

// Added models (head, gear) often carry only part of the rig, e.g. the head skeleton starts at
// C_spine_03. Every bone that also exists in the first model follows that model's bone, so parts
// stay attached whatever the animation does.
const _m = new THREE.Matrix4(), _inv = new THREE.Matrix4();
function syncAttachments() {
  if (state.models.length < 2) return;
  const primary = state.models[0].model;
  stage.updateMatrixWorld(true);
  for (const m of state.models.slice(1)) {
    m.model.group.traverse((b) => {
      if (!b.isBone) return;
      const src = primary.boneByName.get(b.name);
      if (!src) return;
      _inv.copy(b.parent.matrixWorld).invert();
      _m.multiplyMatrices(_inv, src[0].matrixWorld);
      _m.decompose(b.position, b.quaternion, b.scale);
      b.updateMatrixWorld(true);
    });
  }
}

function applyFrame() {
  if (!state.anim) {
    for (const m of state.models) for (const [b, r] of m.model.rest) { b.position.copy(r.p); b.quaternion.copy(r.q); b.scale.copy(r.s); }
    syncAttachments();
    return;
  }
  const inPlace = $('t-inplace').checked;
  state.models.forEach((m, i) => applyAnimation(state.bound[i], m.model, state.time, { inPlace, upAxis: m.up }));
  syncAttachments();
  const a = state.anim.data;
  $('timeline').value = state.time;
  $('frame').textContent = `${state.time.toFixed(1)} / ${a.frameCount - 1}  (${(state.time / a.fps).toFixed(2)}s)`;
}

function setPlaying(p) {
  state.playing = p && !!state.anim;
  $('play').textContent = state.playing ? 'Pause' : 'Play';
}

$('play').onclick = () => setPlaying(!state.playing);
$('timeline').oninput = (e) => { setPlaying(false); state.time = parseFloat(e.target.value); applyFrame(); };
$('speed').onchange = (e) => { state.speed = parseFloat(e.target.value); };
$('t-rest').onclick = () => {
  setPlaying(false);
  state.anim = null; state.bound = [];
  $('timeline').disabled = true; $('play').disabled = true; $('frame').textContent = '-';
  applyFrame(); updateInfo(); renderAnims();
};
$('t-frame').onclick = frameModel;

function applyToggles() {
  const skel = $('t-skel').checked, wire = $('t-wire').checked, mesh = $('t-mesh').checked;
  grid.visible = $('t-grid').checked;
  axes.visible = grid.visible;
  for (const m of state.models) {
    if (m.helper) m.helper.visible = skel;
    m.wrapper.traverse((o) => {
      if (o.isMesh) {
        o.visible = mesh;
        o.material.wireframe = wire;
      }
    });
  }
}
for (const id of ['t-skel', 't-wire', 't-grid', 't-mesh']) $(id).onchange = applyToggles;
$('t-inplace').onchange = applyFrame;

window.addEventListener('keydown', (e) => {
  if (e.target.tagName === 'INPUT' && e.target.type === 'search') return;
  if (e.code === 'Space') { setPlaying(!state.playing); e.preventDefault(); }
  if (e.code === 'ArrowRight' && state.anim) { setPlaying(false); state.time = Math.min(state.time + 1, state.anim.data.frameCount - 1); applyFrame(); }
  if (e.code === 'ArrowLeft' && state.anim) { setPlaying(false); state.time = Math.max(state.time - 1, 0); applyFrame(); }
  if (e.key === 'f') frameModel();
});

function updateInfo() {
  const lines = [];
  for (const m of state.models) {
    const s = m.model.stats;
    lines.push(`${m.path.split('/').pop()}  meshes ${s.meshes}  verts ${s.vertices}  tris ${s.triangles}  bones ${s.bones}`);
  }
  if (state.anim) {
    const a = state.anim.data;
    lines.push(`${state.anim.path.split('/').pop()}  ${a.frameCount} frames @ ${+a.fps.toFixed(2)} fps  curves ${a.tracks.length}`);
    state.bound.forEach((b, i) => {
      lines.push(`  model ${i + 1}: ${b.matched}/${b.total} anim nodes matched` + (b.duplicates ? `, ${b.duplicates} duplicate curves skipped` : ''));
    });
  }
  $('info').textContent = lines.join('\n');
}

// ---------------------------------------------------------------- loop
const clock = new THREE.Clock();
function tick() {
  const dt = clock.getDelta();
  if (state.playing && state.anim) {
    const a = state.anim.data;
    state.time += dt * a.fps * state.speed;
    const last = Math.max(a.frameCount - 1, 0);
    if (state.time > last) {
      if ($('loop').checked && last > 0) state.time %= last;
      else { state.time = last; setPlaying(false); }
    }
    applyFrame();
  }
  for (const m of state.models) if (m.helper) m.helper.updateMatrixWorld(true);
  controls.update();
  renderer.render(scene, camera);
  requestAnimationFrame(tick);
}
requestAnimationFrame(tick);

// ---------------------------------------------------------------- startup
window.viewer = { state, loadModel, loadAnimation, setPlaying, frameModel };
(async () => {
  await refreshList();
  const params = new URLSearchParams(location.search);
  if (params.get('dir')) state.viewDir = new THREE.Vector3(...params.get('dir').split(',').map(Number));
  const models = params.getAll('model');
  for (let i = 0; i < models.length; i++) await loadModel(models[i], i > 0);
  if (params.get('anim')) await loadAnimation(params.get('anim'));
  if (params.get('skel') === '1') { $('t-skel').checked = true; applyToggles(); }
  if (params.get('inplace') === '0') { $('t-inplace').checked = false; applyFrame(); }
  if (params.get('t')) { setPlaying(false); state.time = parseFloat(params.get('t')); applyFrame(); }
  if (models.length) frameModel();
})();
