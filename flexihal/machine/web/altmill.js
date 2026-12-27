// The body of the virtual machine: frame, gantry, Z axis and spindle, styled after the
// AltMill by Sienci Labs (https://sienci.com, CAD published under CC BY-SA). It is drawn
// from pictures of it and is not their CAD. The travels are those of ../machine.h.
import {
  Group, Mesh, MeshStandardMaterial, BoxGeometry, CylinderGeometry, ExtrudeGeometry, Shape, Path
} from './lib/three.min.js';

// ── Materials and helpers ────────────────────────────────────────────────────
export const metal = (color, roughness = 0.55, metalness = 0.35) => new MeshStandardMaterial({ color, roughness, metalness });
export const mat = {
  black: metal(0x23272a, 0.6, 0.15), motor: metal(0x17191b, 0.5, 0.2), alu: metal(0xcbd0d3, 0.45, 0.15), groove: metal(0x9aa2a7, 0.6, 0.2),
  rail: metal(0xb9c0c4, 0.25, 0.5), screw: metal(0xa7afb4, 0.3, 0.5), wood: metal(0xb99d7a, 0.9, 0), slot: metal(0x33383c),
  frame: metal(0x39434b), spindle: metal(0xd9dde0, 0.35, 0.5), steel: metal(0xa9b1b6, 0.3, 0.75), carbide: metal(0x59636a, 0.35, 0.6),
  nut: metal(0x343c42, 0.45, 0.5), fork: metal(0xd9812b, 0.6, 0.05), fixture: metal(0x7fa3b5, 0.6, 0.3), setter: metal(0x2f3a41),
  probe: metal(0x23546b, 0.5, 0.2), ruby: metal(0xb3123b, 0.2, 0.1), box: metal(0x3a4147)
};
export const lamp = color => new MeshStandardMaterial({ color: 0x59636a, emissive: color, emissiveIntensity: 0, roughness: 0.5 });

export function mesh(geometry, material, x = 0, y = 0, z = 0) {
  const m = new Mesh(geometry, material);
  m.position.set(x, y, z);
  m.castShadow = m.receiveShadow = true;
  return m;
}
export const box = (w, h, d, material, x, y, z) => mesh(new BoxGeometry(w, h, d), material, x, y, z);
export const rod = (r, h, material, x, y, z, top = r) => mesh(new CylinderGeometry(top, r, h, 32), material, x, y, z);

// Rods along X and Z of the scene
export function rodX(r, l, material, x, y, z) {
  const m = rod(r, l, material, x, y, z);
  m.rotation.z = Math.PI / 2;
  return m;
}
export function rodZ(r, l, material, x, y, z) {
  const m = rod(r, l, material, x, y, z);
  m.rotation.x = Math.PI / 2;
  return m;
}

// A plate cut to an outline, with holes
export function plate(points, holes, thickness, material) {
  const at = ([x, y]) => ({ x, y }), shape = new Shape(points.map(at));
  for (const h of holes) shape.holes.push(new Path(h.map(at)));
  return mesh(new ExtrudeGeometry(shape, { depth: thickness, bevelEnabled: false }), material);
}

export function limitSwitch(parent, x, y, z) {
  const material = lamp(0xff2a12);
  parent.add(box(16, 12, 12, mat.box, x, y, z), box(8, 3, 8, material, x, y + 7.5, z));
  return material;
}

// Cable chain: from a fixed point on `floor` to its bend, and back above itself to the part that
// moves. `place(link, along, height, angle)` puts a link, `slack` is the length of both runs
function chain(parent, slack, radius, size, place) {
  const pitch = 20, bend = Math.PI * radius, links = [];
  for (let s = pitch / 2; s < slack + bend; s += pitch) {
    const link = box(...size, mat.motor, 0, 0, 0);
    parent.add(link);
    links.push([link, s]);
  }
  return (fixed, moving) => {
    const turn = (slack + fixed + moving) / 2, lower = turn - fixed;
    for (const [link, s] of links) {
      const a = (s - lower) / radius;
      if (a <= 0) place(link, fixed + s, 0, 0);
      else if (a < Math.PI) place(link, turn + radius * Math.sin(a), radius * (1 - Math.cos(a)), a);
      else place(link, turn - (s - lower - bend), 2 * radius, Math.PI);
    }
  };
}

// ── Machine ──────────────────────────────────────────────────────────────────
// Fills in parts.gantry, .carriage, .head, .rotor, .piston, .drawbarLamp and .switches, and
// parts.chains(x, y) that lays the cable chains and parts.move(x, y, z)
export function buildBody(M, scene, parts) {
  const [tx, ty] = M.travel, cx = -tx / 2;
  const side = 115, outer = side + 40;                 // Y extrusions, from the ends of the X travel
  const back = -185, front = ty + 130, depth = front - back, cz = (front + back) / 2;
  const left = -tx - outer, right = outer, width = right - left;
  const ends = [[right - 40, 1], [left + 40, -1]];

  // Table: wasteboard with slots on cross beams, between the extrusions of the Y axis
  scene.add(box(width - 160, 18, depth - 30, mat.wood, cx, -9, cz));
  for (let x = -tx - 50; x <= 50; x += 100) scene.add(box(9, 0.6, depth - 30, mat.slot, x, 0.1, cz));
  for (let i = 0; i < 4; i++) {
    const z = back + 20 + i * (depth - 40) / 3;
    scene.add(box(width - 160, 76, 40, mat.alu, cx, -56, z), box(width - 160, 7, 40.6, mat.groove, cx, -38, z), box(width - 160, 7, 40.6, mat.groove, cx, -74, z));
  }

  for (const [x, dir] of ends) {
    const face = x + dir * 40;
    scene.add(box(76, 140, depth, mat.alu, x, -30, cz), box(77, 5, depth, mat.groove, x, -2, cz), box(77, 5, depth, mat.groove, x, -76, cz));
    scene.add(box(8, 15, depth - 10, mat.rail, face + dir * 2, 18, cz), rodZ(8, depth, mat.screw, face + dir * 10, -38, cz));
    for (const [z, out] of [[back, -1], [front, 1]]) {
      scene.add(box(104, 118, 10, mat.black, x + dir * 10, -26, z + out * 5), box(38, 40, 30, mat.black, face + dir * 4, -38, z - out * 16));
    }
    scene.add(box(57, 57, 84, mat.motor, face - dir * 4, -38, back - 52), box(57, 57, 12, mat.groove, face - dir * 4, -38, back - 16));
  }

  // Legs: two cut plates in a corner, on a levelling foot
  const leg = [[0, 0], [130, 0], [130, -105], [55, -215], [42, -440], [0, -440]];
  const holes = [[[38, -45], [38, -88], [78, -88], [78, -45]], [[38, -125], [38, -205], [84, -125]]];
  for (const [x, dir] of [[right, -1], [left, 1]]) for (const [z, out] of [[front, 1], [back, -1]]) {
    const facing = plate(leg.map(([a, b]) => [a * dir, b]), holes.map(h => h.map(([a, b]) => [a * dir, b])), 6, mat.black);
    facing.position.set(x, -62, z + (out > 0 ? 10 : -16));
    const flank = plate(leg.map(([a, b]) => [a * out, b]), holes.map(h => h.map(([a, b]) => [a * out, b])), 6, mat.black);
    flank.position.set(x + (dir > 0 ? 0 : -6), -100, z + out * 10);
    flank.scale.y = 402 / 440;
    flank.rotation.y = Math.PI / 2;
    const fx = x + dir * 22, fz = z - out * 12;
    scene.add(facing, flank, rod(5, 40, mat.screw, fx, -510, fz), rod(22, 12, mat.motor, fx, -534, fz, 14));
  }
  // Controller, at the front left leg
  scene.add(box(46, 170, 100, mat.black, left - 24, -205, front - 60), box(4, 160, 90, mat.alu, left - 49, -205, front - 60));

  // Gantry: moves in Y. The beam is behind the spindle
  const gantry = parts.gantry = new Group();
  const beam = { y: 262, h: 150, z: -134, d: 76 }, face = beam.z + beam.d / 2, long = width + 16;
  const cheek = [[96, 344], [172, 344], [178, 325], [178, 180], [110, 25], [110, -62], [28, -62], [0, -20], [-20, -8], [-20, 48], [60, 180], [96, 215]];
  for (const [, dir] of ends) {
    // Cut in the Y-Z plane, the outline has the distance behind the spindle first
    const p = plate(cheek, [[[112, 120], [55, 45], [82, 45]]], 12, mat.black);
    p.rotation.y = Math.PI / 2;
    p.position.set(dir > 0 ? right + 14 : left - 26, 0, 0);
    gantry.add(p);
    for (const z of [-85, -10]) gantry.add(box(14, 34, 60, mat.black, dir > 0 ? right + 8 : left - 8, 18, z));
  }
  gantry.add(box(long, beam.h, beam.d, mat.alu, cx, beam.y, beam.z));
  for (const y of [beam.y - 40, beam.y + 40]) gantry.add(box(long, 4, beam.d + 1, mat.groove, cx, y, beam.z));
  for (const y of [beam.y - 60, beam.y + 60]) gantry.add(box(long, 15, 9, mat.rail, cx, y, face + 4));
  gantry.add(rodX(8, long, mat.screw, cx, beam.y, face + 16));
  for (const x of [right - 8, left + 8]) gantry.add(box(26, 48, 34, mat.black, x, beam.y, face + 14));
  gantry.add(box(84, 57, 57, mat.motor, left - 80, beam.y, face + 4), box(12, 57, 57, mat.groove, left - 32, beam.y, face + 4));
  parts.switches[0] = [limitSwitch(gantry, 82, 344, face - 8), limitSwitch(gantry, -tx - 82, 344, face - 8)];
  scene.add(gantry);
  parts.switches[1] = [limitSwitch(scene, side, 46, back + 9), limitSwitch(scene, side, 46, front - 16)];

  // Carriage: moves in X, with the rails, screw and motor of the Z axis
  const carriage = parts.carriage = new Group();
  carriage.add(box(128, 156, 12, mat.black, 0, beam.y, -78), box(112, 290, 10, mat.black, 0, 300, -76));
  for (const x of [-40, 40]) carriage.add(box(15, 278, 10, mat.rail, x, 296, -66));
  carriage.add(rod(6, 260, mat.screw, 0, 300, -66));
  carriage.add(box(66, 34, 40, mat.black, 0, 424, -62), rod(13, 22, mat.screw, 0, 452, -66), box(66, 8, 66, mat.black, 0, 466, -66));
  for (const x of [-29, 29]) carriage.add(box(8, 40, 50, mat.black, x, 446, -70));
  carriage.add(box(57, 84, 57, mat.motor, 0, 512, -66), box(57.5, 5, 57.5, mat.groove, 0, 478, -66));
  parts.switches[2] = [limitSwitch(carriage, 50, 452, -66)];
  gantry.add(carriage);

  // Head: moves in Z. An 80 mm spindle in its clamp
  const head = parts.head = new Group();
  head.add(box(116, 130, 12, mat.black, 0, 155, -54), box(104, 46, 74, mat.black, 0, 118, -14));
  head.add(rod(40, 150, mat.spindle, 0, 115, 0), rod(40.5, 24, mat.black, 0, 202, 0));
  head.add(rod(27, 12, mat.spindle, 0, 34, 0, 38), rod(25, 22, mat.motor, 0, 17, 0));
  parts.drawbarLamp = lamp(0xffa51f);
  head.add(rod(24, 20, mat.spindle, 0, 224, 0), rod(24.6, 5, parts.drawbarLamp, 0, 222, 0));
  parts.piston = rod(8, 18, mat.rail, 0, 0, 0);
  head.add(parts.piston);
  parts.rotor = new Group();
  // A flat on the nose, to see it turn
  parts.rotor.add(rod(20, 4, mat.steel, 0, 2, 0), box(6, 4.5, 6, mat.nut, 21, 2, 0), box(6, 4.5, 6, mat.nut, -21, 2, 0));
  head.add(parts.rotor);
  carriage.add(head);

  // Cable chains, on the beam and on the left extrusion. Their first half never moves
  const top = beam.y + beam.h / 2 + 11, half = cx - left;
  gantry.add(box(half, 18, 34, mat.motor, left + half / 2, top, beam.z));
  carriage.add(box(70, 12, 60, mat.black, 20, top + 90, beam.z + 30));
  const alongX = chain(gantry, tx / 2 + 160, 45, [18.5, 18, 34], (link, at, h, angle) => {
    link.position.set(at, top + h, beam.z);
    link.rotation.z = angle;
  });
  const chainX = left + 40, floor = 51;
  scene.add(box(34, 18, ty / 2 - back - 20, mat.motor, chainX, floor, (ty / 2 + back + 20) / 2));
  gantry.add(box(60, 10, 40, mat.black, left + 10, floor + 70, -45));
  const alongY = chain(scene, ty / 2 + 90, 35, [34, 18, 18.5], (link, at, h, angle) => {
    link.position.set(chainX, floor + h, at);
    link.rotation.x = -angle;
  });
  parts.chains = (x, y) => {
    alongX(cx, x + 45);
    alongY(ty / 2, -y - 50);
  };
  parts.pistonHeight = 240;
  parts.move = (x, y) => {
    gantry.position.z = -y;
    carriage.position.x = x;
    parts.chains(x, y);
  };
}
