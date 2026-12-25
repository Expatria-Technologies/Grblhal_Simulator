// 3D view of the virtual machine. It only draws what the simulator reports: the
// machine itself, its sizes and its rules are in ../machine.h and ../machine.c.
import {
  Scene, PerspectiveCamera, WebGLRenderer, Color, Group, Mesh, MeshStandardMaterial, BoxGeometry, CylinderGeometry,
  SphereGeometry, ConeGeometry, ExtrudeGeometry, Shape, Path, HemisphereLight, DirectionalLight, BufferGeometry, BufferAttribute,
  LineSegments, LineBasicMaterial, Sprite, SpriteMaterial, CanvasTexture, Vector3, PCFShadowMap, SRGBColorSpace, OrbitControls
} from './lib/three.min.js';

const $ = id => document.getElementById(id);
const KIND = { ENDMILL: 0, BALL: 1, VBIT: 2, DRILL: 3, FACEMILL: 4, PROBE: 5 };
const SENSORS = ['X limit switch', 'Y limit switch', 'Z limit switch', 'Probe', 'Toolsetter', 'Drawbar closed', 'Tool present'];
const S = { PROBE: 3, SETTER: 4 };
const IN_DRAWER = 0, IN_SPINDLE = -1;

let M = null;            // sizes of the machine, sent once
let state = null;        // latest report
let socket = null;
const shown = { p: null, drawbar: 0 };   // what is drawn, follows the reports

// ── Materials and helpers ────────────────────────────────────────────────────
const metal = (color, roughness = 0.55, metalness = 0.35) => new MeshStandardMaterial({ color, roughness, metalness });
const mat = {
  frame: metal(0x39434b), plate: metal(0x8d979e), rail: metal(0xc9d0d4, 0.3, 0.7), table: metal(0x6d777e), slot: metal(0x4b545a),
  spindle: metal(0xd9dde0, 0.35, 0.6), motor: metal(0x2a3136), steel: metal(0xa9b1b6, 0.3, 0.75), carbide: metal(0x59636a, 0.35, 0.6),
  nut: metal(0x343c42, 0.45, 0.5), fork: metal(0xd9812b, 0.6, 0.05), fixture: metal(0x7fa3b5, 0.6, 0.3), setter: metal(0x2f3a41),
  probe: metal(0x23546b, 0.5, 0.2), ruby: metal(0xb3123b, 0.2, 0.1), box: metal(0x20262a)
};
const lamp = color => new MeshStandardMaterial({ color: 0x59636a, emissive: color, emissiveIntensity: 0, roughness: 0.5 });
const light = (material, on) => { material.emissiveIntensity = on ? 1.6 : 0; };

function mesh(geometry, material, x = 0, y = 0, z = 0) {
  const m = new Mesh(geometry, material);
  m.position.set(x, y, z);
  m.castShadow = m.receiveShadow = true;
  return m;
}
const box = (w, h, d, material, x, y, z) => mesh(new BoxGeometry(w, h, d), material, x, y, z);
const rod = (r, h, material, x, y, z, top = r) => mesh(new CylinderGeometry(top, r, h, 32), material, x, y, z);

// Machine X is to the right, Y to the back and Z up. three.js has Y up
const V = (x, y, height) => new Vector3(x, height, -y);

function label(text) {
  const c = document.createElement('canvas');
  c.width = c.height = 64;
  const g = c.getContext('2d');
  g.fillStyle = '#1d252b';
  g.beginPath(); g.arc(32, 32, 30, 0, 7); g.fill();
  g.fillStyle = '#fff';
  g.font = '600 38px system-ui, sans-serif';
  g.textAlign = 'center'; g.textBaseline = 'middle';
  g.fillText(text, 32, 35);
  const map = new CanvasTexture(c);
  map.colorSpace = SRGBColorSpace;
  const s = new Sprite(new SpriteMaterial({ map }));
  s.scale.setScalar(20);
  return s;
}

// ── Scene ────────────────────────────────────────────────────────────────────
const renderer = new WebGLRenderer({ canvas: $('canvas'), antialias: true });
renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
renderer.shadowMap.enabled = true;
renderer.shadowMap.type = PCFShadowMap;
const scene = new Scene();
scene.background = new Color(0xdde3e6);
const camera = new PerspectiveCamera(35, 1, 10, 6000);
const controls = new OrbitControls(camera, $('canvas'));
controls.enableDamping = true;
controls.maxPolarAngle = Math.PI * 0.52;

scene.add(new HemisphereLight(0xffffff, 0x8d979e, 2.2));
const sun = new DirectionalLight(0xffffff, 2.4);
sun.position.set(150, 900, 650);
sun.target.position.set(-300, 0, 200);
sun.castShadow = true;
sun.shadow.mapSize.set(2048, 2048);
Object.assign(sun.shadow.camera, { left: -600, right: 600, top: 600, bottom: -600, near: 100, far: 2200 });
sun.shadow.bias = -0.0005;
sun.shadow.normalBias = 1;
scene.add(sun, sun.target);

const parts = { tools: new Map(), switches: [] };

// A tool with its origin where the spindle nose meets it, the tip is l below
function buildTool(t) {
  const g = new Group(), r = t.d / 2;
  g.add(rod(9, 38, mat.steel, 0, 19, 0, 5));           // taper, inside the spindle
  g.add(rod(5, 8, mat.steel, 0, 42, 0));               // pull stud
  g.add(rod(18, 8, mat.steel, 0, -4, 0));              // flange, held by the fork
  if (t.kind === KIND.PROBE) {
    const body = 30;
    g.add(rod(17, body, mat.probe, 0, -8 - body / 2, 0, 18));
    const ring = lamp(0x23d160);
    g.add(rod(18.6, 5, ring, 0, -22, 0));
    g.add(rod(3, 5, mat.steel, 0, -8 - body - 2.5, 0));
    const top = 8 + body + 5, end = t.l - r;
    g.add(rod(r - 0.2, end - top, mat.steel, 0, -(top + end) / 2, 0));
    g.add(mesh(new SphereGeometry(r, 24, 16), mat.ruby, 0, -end, 0));
    g.userData.ring = ring;
    return g;
  }
  g.add(rod(13, 18, mat.nut, 0, -17, 0, 15));
  if (t.kind === KIND.FACEMILL) {
    g.add(rod(6, t.l - 34, mat.steel, 0, -(26 + t.l - 8) / 2, 0));
    g.add(rod(r, 8, mat.carbide, 0, -t.l + 4, 0));
  } else {
    const point = t.kind === KIND.VBIT ? r : t.kind === KIND.DRILL ? r * 0.6 : t.kind === KIND.BALL ? r : 0;
    const length = t.l - 26 - point;
    g.add(rod(r, length, mat.carbide, 0, -26 - length / 2, 0));
    if (t.kind === KIND.BALL) g.add(mesh(new SphereGeometry(r, 24, 16), mat.carbide, 0, -t.l + r, 0));
    else if (point) {
      const cone = mesh(new ConeGeometry(r, point, 32), mat.carbide, 0, -t.l + point / 2, 0);
      cone.rotation.x = Math.PI;
      g.add(cone);
    }
  }
  return g;
}

function limitSwitch(parent, x, y, z) {
  const material = lamp(0xff2a12);
  parent.add(box(16, 12, 12, mat.box, x, y, z), box(8, 3, 8, material, x, y + 7.5, z));
  return material;
}

function build() {
  const [tx, ty] = M.travel, cx = -tx / 2, cy = -ty / 2;

  // Bed
  scene.add(box(tx + 100, 40, ty + 100, mat.frame, cx, -34, -cy), box(tx + 60, 14, ty + 60, mat.table, cx, -7, -cy));
  for (let y = -ty; y <= 0; y += 50) scene.add(box(tx + 60, 0.6, 7, mat.slot, cx, 0.1, -y));
  for (const x of [-tx - 66, 66]) {
    scene.add(box(24, 50, ty + 180, mat.frame, x, -4, -cy + 40), box(12, 8, ty + 180, mat.rail, x, 25, -cy + 40));
    for (const [dx, dz] of [[0, 60], [0, -ty - 60]]) scene.add(box(40, 60, 40, mat.frame, x + dx, -60, -dz - 10));
  }

  // Gantry: moves in Y. The beam is behind the spindle
  const gantry = parts.gantry = new Group();
  for (const x of [-tx - 66, 66]) gantry.add(box(22, 330, 110, mat.plate, x, 195, -95), box(26, 16, 130, mat.frame, x, 37, -95));
  gantry.add(box(tx + 154, 90, 50, mat.frame, cx, 310, -105));
  gantry.add(box(tx + 110, 9, 8, mat.rail, cx, 338, -77), box(tx + 110, 9, 8, mat.rail, cx, 282, -77));
  parts.switches[0] = [limitSwitch(gantry, 46, 363, -95), limitSwitch(gantry, -tx - 46, 363, -95)];
  scene.add(gantry);
  parts.switches[1] = [limitSwitch(scene, 66, 35, -138), limitSwitch(scene, 66, 35, ty + 48)];

  // Carriage: moves in X, and the head in Z
  const carriage = parts.carriage = new Group();
  carriage.add(box(110, 130, 14, mat.plate, 0, 310, -66), box(10, 200, 8, mat.rail, -32, 330, -55), box(10, 200, 8, mat.rail, 32, 330, -55));
  parts.switches[2] = [limitSwitch(carriage, 0, 436, -60)];
  carriage.add(box(70, 8, 30, mat.plate, 0, 426, -60));
  gantry.add(carriage);

  const head = parts.head = new Group();
  head.add(box(96, 120, 12, mat.plate, 0, 100, -46), box(90, 22, 50, mat.plate, 0, 60, -22), box(90, 22, 50, mat.plate, 0, 130, -22));
  head.add(rod(40, 130, mat.spindle, 0, 95, 0), rod(25, 30, mat.motor, 0, 15, 0, 38));
  parts.drawbarLamp = lamp(0xffa51f);
  head.add(rod(26, 26, mat.motor, 0, 173, 0), rod(27, 5, parts.drawbarLamp, 0, 163, 0));
  parts.piston = rod(9, 26, mat.rail, 0, 190, 0);
  head.add(parts.piston);
  parts.rotor = new Group();
  // A flat on the nose, to see it turn
  parts.rotor.add(rod(20, 4, mat.steel, 0, 2, 0), box(6, 4.5, 6, mat.nut, 21, 2, 0), box(6, 4.5, 6, mat.nut, -21, 2, 0));
  head.add(parts.rotor);
  carriage.add(head);

  // Rack
  const rack = M.rack, h = M.nose + rack.z;
  const first = rack.y, last = rack.y + rack.pitch * (rack.pockets - 1), middle = (first + last) / 2;
  scene.add(box(12, h + 6, Math.abs(last - first) + 50, mat.frame, rack.x - 32, (h + 6) / 2, -middle));
  for (let i = 0; i < rack.pockets; i++) {
    const y = rack.y + rack.pitch * i;
    for (const side of [-1, 1]) scene.add(box(44, 5, 5, mat.fork, rack.x - 4, h - 4, -y + side * 19.5));
    scene.add(box(10, 5, 42, mat.fork, rack.x - 24, h - 4, -y));
    const n = label(i + 1);
    n.position.copy(V(rack.x - 32, y, h + 18));
    scene.add(n);
  }

  // Toolsetter
  const s = M.setter;
  parts.setterLamp = lamp(0xff2a12);
  scene.add(rod(19, s.height - 14, mat.setter, s.x, (s.height - 14) / 2, -s.y), rod(19.4, 4, parts.setterLamp, s.x, s.height - 20, -s.y));
  parts.plunger = rod(s.radius, 14, mat.steel, s.x, s.height - 7, -s.y);
  scene.add(parts.plunger);

  // Fixture plate
  const f = M.fixture, fixture = parts.fixture = new Group(), floor = f.h - f.featureDepth;
  fixture.add(box(f.w, floor, f.d, mat.fixture, 0, floor / 2, 0));
  const outline = new Shape([[-1, -1], [1, -1], [1, 1], [-1, 1]].map(([x, y]) => ({ x: x * f.w / 2, y: y * f.d / 2 })));
  const round = new Path();
  round.absarc(f.roundX, f.pocketY, f.round / 2, 0, Math.PI * 2, true);
  const q = f.square / 2;
  outline.holes.push(round, new Path([[-1, -1], [-1, 1], [1, 1], [1, -1]].map(([x, y]) => ({ x: f.squareX + x * q, y: f.pocketY + y * q }))));
  const top = mesh(new ExtrudeGeometry(outline, { depth: f.featureDepth, bevelEnabled: false, curveSegments: 48 }), mat.fixture, 0, floor, 0);
  top.rotation.x = -Math.PI / 2;
  fixture.add(top, rod(f.round / 2, f.featureH, mat.fixture, f.roundX, f.h + f.featureH / 2, -f.bossY),
    box(f.square, f.featureH, f.square, mat.fixture, f.squareX, f.h + f.featureH / 2, -f.bossY));
  scene.add(fixture);

  for (const t of M.tools) parts.tools.set(t.id, buildTool(t));

  // Path of the tool tip
  parts.trail = { points: new Float32Array(3 * 16000), count: 0, last: null };
  const g = parts.trail.geometry = new BufferGeometry();
  g.setAttribute('position', new BufferAttribute(parts.trail.points, 3));
  g.setDrawRange(0, 0);
  const line = new LineSegments(g, new LineBasicMaterial({ color: 0x0b6b8a }));
  line.frustumCulled = false;
  scene.add(line);
}

// ── Cameras ──────────────────────────────────────────────────────────────────
let follow = false;
function setCamera(name) {
  const [tx, ty] = M.travel, narrow = Math.max(1, 1.35 / camera.aspect);
  const views = {
    machine: [V(-tx / 2 + 320, -ty / 2 - 1250, 760), V(-tx / 2, -ty / 2, 150)],
    rack: [V(M.rack.x + 330, -ty - 420, 380), V(M.rack.x + 40, -ty / 2 - 10, 110)],
    work: [V(-230, -640, 330), V(-290, -200, 30)],
    top: [V(-tx / 2, -ty / 2 - 1, 1500), V(-tx / 2, -ty / 2, 0)]
  };
  follow = name === 'follow';
  if (follow) {
    const target = V(shown.p[0], shown.p[1], M.nose + shown.p[2] - 40);
    controls.target.copy(target);
    camera.position.copy(target).add(V(130, -330, 150));
  } else {
    const [from, to] = views[name];
    controls.target.copy(to);
    camera.position.copy(to).add(from.sub(to).multiplyScalar(narrow));
  }
  for (const b of $('cameras').children) b.classList.toggle('on', b.dataset.camera === name);
}
$('cameras').addEventListener('click', e => { if (M && shown.p && e.target.dataset.camera) setCamera(e.target.dataset.camera); });

function resize() {
  const { clientWidth: w, clientHeight: h } = $('view');
  renderer.setSize(w, h, false);
  camera.aspect = w / h;
  camera.updateProjectionMatrix();
}
new ResizeObserver(resize).observe($('view'));
resize();

// ── Drawing ──────────────────────────────────────────────────────────────────
// Only while cutting or probing: the moves to the rack and back would hide the rest
function addToTrail(tip, working) {
  const t = parts.trail;
  if (!working) { t.last = null; return; }
  if (t.last && t.last.distanceTo(tip) < 0.4) return;
  if (t.last) {
    const max = t.points.length / 3;
    if (t.count === max) { t.points.copyWithin(0, 3 * max / 4); t.count -= max / 4; }
    t.last.toArray(t.points, 3 * t.count++);
    tip.toArray(t.points, 3 * t.count++);
    t.geometry.attributes.position.needsUpdate = true;
    t.geometry.setDrawRange(0, t.count);
  }
  t.last = tip.clone();
}

let before = performance.now();
function draw(now) {
  requestAnimationFrame(draw);
  const dt = Math.min(0.1, (now - before) / 1000);
  before = now;
  if (!M || !state) return;

  // Reports come about as often as frames, but not in step with them
  const k = 1 - Math.exp(-dt * 40), old = [...shown.p];
  state.p.forEach((v, i) => { shown.p[i] = Math.abs(v - shown.p[i]) < 0.002 ? v : shown.p[i] + (v - shown.p[i]) * k; });
  shown.drawbar += (state.drawbar - shown.drawbar) * k;
  const [x, y, z] = shown.p, nose = M.nose + z;

  parts.gantry.position.z = -y;
  parts.carriage.position.x = x;
  parts.head.position.y = nose;
  parts.piston.position.y = 190 - 8 * shown.drawbar;
  light(parts.drawbarLamp, state.drawbar > 0.5);
  // Slower than in reality, a real speed would look like it stands still
  parts.rotor.rotation.y -= dt * Math.sign(state.rpm) * Math.min(25, Math.abs(state.rpm) / 60);

  let tip = 0, probe = false;
  M.tools.forEach((t, i) => {
    const model = parts.tools.get(t.id), at = state.at[i];
    if (at === IN_SPINDLE) {
      if (model.parent !== parts.rotor) parts.rotor.add(model);
      model.position.set(0, state.loose ? -3 * shown.drawbar : 0, 0);
      tip = t.l;
      probe = t.kind === KIND.PROBE;
    } else if (at === IN_DRAWER) model.removeFromParent();
    else {
      if (model.parent !== scene) scene.add(model);
      model.position.copy(V(M.rack.x, M.rack.y + M.rack.pitch * (at - 1), M.nose + M.rack.z));
    }
    if (model.userData.ring) {
      const ring = model.userData.ring, touching = state.sensors[S.PROBE];
      ring.emissive.set(touching ? 0xff2a12 : 0x23d160);
      light(ring, at === IN_SPINDLE && (state.link || now % 1000 < 120));
    }
  });

  const s = M.setter, over = Math.hypot(x - s.x, y - s.y) < s.radius + 12;
  parts.plunger.position.y = s.height - 7 - (over ? Math.max(0, Math.min(6, s.height - nose + tip)) : 0);
  light(parts.setterLamp, state.sensors[S.SETTER]);

  // Both ends of an axis are on one input. The end that is closer is the one that tripped
  parts.switches.forEach((ends, i) => {
    const far = ends.length > 1 && state.p[i] < -M.travel[i] / 2 ? 1 : 0;
    ends.forEach((lampMaterial, end) => light(lampMaterial, state.sensors[i] && end === far));
  });

  parts.fixture.position.copy(V(state.fixture[0], state.fixture[1], 0));
  parts.fixture.rotation.y = state.fixture[2] * Math.PI / 180;

  addToTrail(V(x, y, nose - tip), state.rpm || (probe && x > M.rack.x + 100 && nose - tip < M.fixture.h + 30));
  if (follow) {
    const move = V(x - old[0], y - old[1], z - old[2]);
    controls.target.add(move);
    camera.position.add(move);
  }
  controls.update();
  renderer.render(scene, camera);
}
requestAnimationFrame(draw);

// ── Panel ────────────────────────────────────────────────────────────────────
const send = text => { if (socket && socket.readyState === WebSocket.OPEN) socket.send(text); };
const setText = (el, text) => { if (el.textContent !== text) el.textContent = text; };

function options(select, items) {
  for (const [value, text] of items) select.add(new Option(text, value));
}

function buildPanel() {
  $('sensors').replaceChildren(...SENSORS.map((name, i) => {
    const row = document.createElement('div'), led = document.createElement('span'), text = document.createElement('span'), select = document.createElement('select');
    row.className = 'row'; led.className = 'led'; text.className = 'name';
    text.textContent = name;
    select.setAttribute('aria-label', name);
    options(select, [[-1, 'Normal'], [0, 'Stuck off'], [1, 'Stuck on']]);
    select.onchange = () => send(`force ${i} ${select.value}`);
    row.append(led, text, select);
    return row;
  }));

  $('tools').replaceChildren(...M.tools.map(t => {
    const row = document.createElement('div'), id = document.createElement('span'), text = document.createElement('span'), select = document.createElement('select');
    row.className = 'row'; id.className = 'id'; text.className = 'name';
    id.textContent = 'T' + t.id;
    text.textContent = text.title = t.name;
    select.setAttribute('aria-label', `Place of T${t.id}`);
    options(select, [[IN_SPINDLE, 'Spindle'], [IN_DRAWER, 'Drawer'], ...Array.from({ length: M.rack.pockets }, (_, i) => [i + 1, 'Pocket ' + (i + 1)])]);
    // The simulator may refuse, so show the real place again right away
    select.onchange = () => { send(`tool ${t.id} ${select.value}`); select.blur(); setTimeout(updatePanel, 150); };
    row.append(id, text, select);
    return row;
  }));

  const f = M.fixture;
  $('fixtureNote').textContent = `${f.w} × ${f.d} mm plate. Bosses and pockets: ${f.round} mm round and ${f.square} × ${f.square} mm. X and Y are the centre, in machine coordinates.`;
}

function updatePanel() {
  if (!state) return;
  setText($('state'), state.state);
  $('state').className = state.state;
  setText($('sender'), state.sender ? 'Sender connected' : 'No sender');
  ['X', 'Y', 'Z'].forEach((axis, i) => setText($('pos' + axis), state.p[i].toFixed(3)));

  const tool = M.tools.find(t => t.id === state.tool);
  let text = tool ? `T${tool.id} ${tool.name}${state.loose ? ', loose' : ''}` : 'None';
  if (state.ctool !== state.tool) text += ` (controller: T${state.ctool})`;
  setText($('tool'), text);
  setText($('rpm'), state.rpm ? `${Math.abs(state.rpm)} rpm ${state.rpm < 0 ? 'CCW' : 'CW'}` : 'Stopped');
  setText($('drawbar'), state.drawbar > 0.9 ? 'Open' : state.drawbar > 0.1 ? 'Moving' : state.tool ? 'Closed' : 'Closed, no tool');
  $('button').classList.toggle('on', !!state.button);
  setText($('button'), state.button ? 'Release the drawbar button' : 'Press the drawbar button');
  $('air').checked = !!state.air;
  $('link').checked = !!state.link;

  [...$('sensors').children].forEach((row, i) => {
    row.firstChild.classList.toggle('on', !!state.sensors[i]);
    const select = row.lastChild;
    if (document.activeElement !== select) select.value = state.forced[i];
    select.classList.toggle('forced', state.forced[i] !== -1);
  });
  [...$('tools').children].forEach((row, i) => {
    if (document.activeElement !== row.lastChild) row.lastChild.value = state.at[i];
    row.classList.toggle('used', state.at[i] === IN_SPINDLE);
  });
  ['X', 'Y', 'A'].forEach((name, i) => {
    const input = $('fixture' + name);
    if (document.activeElement !== input) input.value = +state.fixture[i].toFixed(2);
  });
}

function logEvent(text, crash) {
  const li = document.createElement('li'), time = document.createElement('time');
  time.textContent = new Date().toLocaleTimeString([], { hour12: false });
  li.append(time, text);
  li.classList.toggle('crash', !!crash);
  $('log').prepend(li);
  while ($('log').children.length > 50) $('log').lastChild.remove();
  if (crash) {
    $('crashText').textContent = text;
    $('crash').hidden = false;
  }
}

$('crashClose').onclick = () => { $('crash').hidden = true; };
document.querySelectorAll('[data-control]').forEach(b => { b.onclick = () => send('control ' + b.dataset.control); });
$('air').onchange = e => send('air ' + +e.target.checked);
$('link').onchange = e => send('link ' + +e.target.checked);
for (const name of ['X', 'Y', 'A']) {
  $('fixture' + name).onchange = () => {
    const values = ['X', 'Y', 'A'].map(n => $('fixture' + n).valueAsNumber);
    if (values.every(Number.isFinite)) send('fixture ' + values.join(' '));
  };
}
// Stays pressed until the next click, so that a tool can be put in with the other hand
$('button').onclick = () => send('button ' + +!state.button);

// ── Connection ───────────────────────────────────────────────────────────────
function connect() {
  socket = new WebSocket(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/machine`);
  socket.onmessage = e => {
    const message = JSON.parse(e.data);
    if (message.machine) {
      // After a restart of the simulator with other sizes, the page has to be built again
      if (M && JSON.stringify(M) !== JSON.stringify(message.machine)) { location.reload(); return; }
      if (!M) { M = message.machine; build(); buildPanel(); }
      $('offline').hidden = true;
    } else if (message.event) logEvent(message.event, message.crash);
    else {
      const firstReport = !state;
      state = message;
      if (firstReport) { shown.p = [...state.p]; setCamera('machine'); }
      updatePanel();
    }
  };
  socket.onclose = () => {
    $('offline').textContent = 'The simulator is not running. Waiting for it…';
    $('offline').hidden = false;
    setTimeout(connect, 1000);
  };
}
connect();
