// The body of the Bill Mill: concrete frame, moving table, Z axis and the carousel. Drawn after
// a photo and the main dimensions of https://github.com/Expatria-Technologies/bootstrap-bill-mill
// (Bill the Bootstrap Mill, copyright Expatria Technologies, CERN-OHL-S-2.0), it is not their CAD.
// The wheel, its cover and its slide are drawn after a video of the machine, their sizes are estimates. The travels are those of ../machine.c.
import { Group, Vector3 } from './lib/three.min.js';
import { mat, metal, lamp, box, rod, rodX, rodZ, plate, limitSwitch } from './altmill.js';

const paint = metal(0x8b8f93, 0.75, 0.05), plastic = metal(0xf0641e, 0.55, 0), white = metal(0xe4e6e6, 0.6, 0), skin = metal(0xb9b4b1, 0.8, 0);

// Origins as in ../machine.h: X0 is 400 mm to the right of the centre of the frame, the heights are above
// the table. The spindle is at Y0 of the scene, as it is the table that moves
const CENTRE = -400, BOTTOM = -155, BACK = -308, FRONT = 292;

// Fills in parts.table, .carriage, .head, .rotor, .piston, .drawbarLamp, .switches, .wheel and .cover, and
// parts.move(x, y, z) and parts.turn(slide, angle)
export function buildBody(M, scene, parts) {
  const cx = CENTRE, up = h => h + BOTTOM;

  // Base, wide under the bridge, and the bridge on its two columns
  const base = plate([[-300, -BACK], [300, -BACK], [300, 60], [210, -40], [210, -FRONT], [-210, -FRONT], [-210, -40], [-300, 60]], [], 100, paint);
  base.rotation.x = -Math.PI / 2;
  base.position.set(cx, BOTTOM, 0);
  scene.add(base);
  const arch = [[-300, 0], [-300, 500], [300, 500], [300, 0], [185, 0], [215, 190], [165, 250], [-165, 250], [-215, 190], [-185, 0]];
  const bridge = plate(arch, [], 148, paint);
  bridge.position.set(cx, up(100), BACK);
  scene.add(bridge);

  // Panel on the right column, and the box over the carousel
  const panel = plate([[302, 70], [338, 70], [338, 276], [496, 276], [496, 320], [302, 320]], [], 136, skin);
  panel.position.set(cx, up(100 - 32), -296);
  scene.add(panel);
  for (const h of [391, 570]) scene.add(box(200, 14, 136, mat.alu, cx + 400, up(h), -228));
  scene.add(box(200, 180, 10, paint, cx + 400, up(480), -285), box(15, 194, 144, mat.alu, cx + 507, up(480), -204));

  // X rails, screw and motor
  for (const h of [390, 570]) scene.add(box(800, 20, 18, mat.rail, cx + 100, up(h), -151));
  scene.add(rodX(8, 850, mat.screw, cx + 120, up(475), -154), box(46, 70, 60, plastic, cx - 325, up(475), -165), box(12, 86, 127, mat.alu, cx - 306, up(475), -195));
  parts.switches[0] = [limitSwitch(scene, cx + 485, up(592), -205), limitSwitch(scene, cx - 285, up(610), -165)];

  // Y rails, screw and motor on the base
  for (const x of [-100, 100]) scene.add(box(20, 18, 600, mat.rail, cx + x, up(109), -8));
  scene.add(rodZ(8, 650, mat.screw, cx, up(106), -4), box(70, 36, 46, plastic, cx, up(112), -250), box(86, 150, 14, mat.alu, cx, up(60), FRONT + 7), box(74, 130, 40, plastic, cx, up(20), FRONT + 34));
  parts.switches[1] = [limitSwitch(scene, cx + 160, up(107), FRONT - 20), limitSwitch(scene, cx + 160, up(107), BACK + 190)];

  // Table: moves in Y. Its back edge is at Y0
  const table = parts.table = new Group();
  table.add(box(400, 25, 300, mat.alu, cx, -12.5, 150));
  for (let x = -175; x <= 175; x += 50) for (let z = 25; z < 300; z += 50) table.add(rod(4, 0.6, mat.slot, cx + x, 0.1, z));
  for (const x of [-100, 100]) for (const z of [70, 230]) table.add(box(44, 14, 70, mat.black, cx + x, -30, z));
  for (const x of [-150, 150]) table.add(box(10, 70, 50, mat.black, cx + x, -45, 318));
  table.add(rodX(10, 300, white, cx, -14, 330));
  scene.add(table);

  // Stand
  const silver = mat.alu, floor = BOTTOM - 40;
  for (const z of [-360, 340]) scene.add(box(930, 38, 38, silver, cx + 90, floor - 19, z), box(930, 38, 38, silver, cx + 90, floor - 330, z));
  for (const x of [-356, 536]) {
    scene.add(box(38, 38, 700, silver, cx + x, floor - 19, -10), box(38, 38, 700, silver, cx + x, floor - 330, -10));
    for (const z of [-360, 340]) scene.add(box(40, 550, 40, silver, cx + x, floor - 275, z));
  }
  for (const z of [-190, 160]) scene.add(box(690, 38, 38, silver, cx - 11, BOTTOM - 20, z));

  // Toolsetter post, beside the base
  scene.add(rod(12, 160, mat.black, M.setter.x, -80, 0), box(60, 12, 40, mat.black, M.setter.x - 40, -120, 0));

  // Carriage: moves in X
  const carriage = parts.carriage = new Group();
  carriage.add(box(180, 232, 19, mat.alu, 0, up(480), -120.5));
  for (const h of [390, 570]) for (const x of [-55, 55]) carriage.add(box(64, 44, 26, mat.black, x, up(h), -142));
  for (const x of [-57, 57]) for (const h of [420, 540]) carriage.add(box(50, 62, 22, mat.black, x, up(h), -100));
  parts.switches[2] = [limitSwitch(carriage, 104, up(585), -110)];
  scene.add(carriage);

  // Head: moves in Z with its rails and motor. Heights are from the spindle nose
  const head = parts.head = new Group();
  head.add(box(150, 400, 19, mat.black, 0, 213, -71));
  for (const x of [-57, 57]) head.add(box(20, 400, 18, mat.rail, x, 213, -89));
  for (const x of [-84, 84]) {
    head.add(box(12, 340, 70, mat.alu, x, 213, -36), rodX(35, 12, mat.alu, x, 383, -36), rodX(35, 12, mat.alu, x, 43, -36));
  }
  head.add(box(148, 79, 60, paint, 0, 67, -32), rod(53, 79, paint, 0, 67, 0));
  head.add(rod(40, 210, mat.spindle, 0, 135, 0), rod(41, 22, mat.black, 0, 246, 0), rod(35, 74, mat.black, 0, 294, 0));
  head.add(rod(30, 14, mat.steel, 0, 21, 0, 38), rod(25, 12, mat.motor, 0, 10, 0));
  parts.drawbarLamp = lamp(0xffa51f);
  head.add(rod(35.6, 5, parts.drawbarLamp, 0, 300, 0));
  head.add(box(34, 34, 22, white, -84, 215, 10), rodZ(13, 8, mat.black, -84, 215, 25), rodZ(9, 5, parts.drawbarLamp, -84, 215, 31));
  parts.piston = rod(8, 18, mat.rail, 0, 0, 0);
  parts.pistonHeight = 338;
  head.add(parts.piston);
  parts.rotor = new Group();
  parts.rotor.add(rod(20, 4, mat.steel, 0, 2, 0), box(6, 4.5, 6, mat.nut, 21, 2, 0), box(6, 4.5, 6, mat.nut, -21, 2, 0));
  head.add(parts.rotor);
  head.add(box(66, 50, 66, mat.black, 0, 440, -80), box(60, 110, 60, mat.motor, 0, 520, -80), box(61, 6, 61, mat.groove, 0, 462, -80));
  head.add(box(110, 22, 60, mat.black, 70, 500, -70), rod(34, 40, mat.black, 110, 520, -70));
  carriage.add(head);

  // Hose from the head to the top of the bridge, as rings along a curve
  const rings = Array.from({ length: 64 }, (_, i) => rod(i % 2 ? 29 : 27, 14, mat.motor, 0, 0, 0)), Y = new Vector3(0, 1, 0);
  scene.add(...rings, box(90, 16, 90, mat.alu, cx + 255, up(608), -225));
  const hose = (x, z) => {
    const a = new Vector3(x + 110, M.nose + z + 535, -70), d = new Vector3(cx + 255, up(610), -225);
    const b = a.clone(), c = d.clone(), rise = 380;
    b.y += rise; c.y += rise + 120; c.x += 90;
    const at = t => {
      const u = 1 - t, p = new Vector3();
      return p.addScaledVector(a, u * u * u).addScaledVector(b, 3 * u * u * t).addScaledVector(c, 3 * u * t * t).addScaledVector(d, t * t * t);
    };
    rings.forEach((ring, i) => {
      const t = (i + 0.5) / rings.length, along = at(Math.min(1, t + 0.01)).sub(at(Math.max(0, t - 0.01)));
      ring.position.copy(at(t));
      ring.scale.y = along.length() / 0.02 / rings.length / 14 * 1.02;
      ring.quaternion.setFromUnitVectors(Y, along.normalize());
    });
  };

  // Carousel: an upright wheel at the end of X. The slide brings it to the front, under the spindle
  const c = M.rack, top = M.nose + c.z, r = c.pitch, disc = c.x + 42, centre = top - r;
  const rail = disc + 62;
  for (const h of [-24, 24]) scene.add(box(38, 38, 780, silver, rail + 24, centre + h, -c.slide / 2 - 40), box(9, 14, 780, mat.rail, rail, centre + h, -c.slide / 2 - 40));
  for (const z of [-c.slide / 2 - 380, -c.slide / 2 + 300]) scene.add(box(38, centre - floor + 60, 38, silver, rail + 24, (centre + floor - 60) / 2, z));
  const slide = parts.slide = new Group();
  slide.position.set(0, centre, 0);
  slide.add(box(16, 110, 150, mat.alu, rail - 14, 0, 0), rodX(16, 60, mat.steel, disc + 26, 0, 0));
  slide.add(box(100, 60, 60, mat.motor, rail + 4, 95, -40), rodX(17, 22, mat.black, disc + 20, 95, -40), box(8, 90, 70, mat.alu, rail - 20, 70, -40));
  const wheel = parts.wheel = new Group();
  wheel.add(rodX(138, 10, mat.alu, disc, 0, 0), rodX(110, 16, white, disc + 14, 0, 0), rodX(24, 8, mat.black, disc - 8, 0, 0));
  parts.pockets = Array.from({ length: c.pockets }, (_, i) => {
    // Origin where the spindle nose is, the taper of the tool points away from the axis
    const pocket = new Group();
    pocket.rotation.x = -i * 2 * Math.PI / c.pockets;
    const seat = new Group();
    seat.position.set(c.x, r, 0);
    for (const side of [-1, 1]) seat.add(box(44, 5, 5, white, 4, -4, side * 19.5));
    seat.add(box(12, 5, 44, white, 25, -4, 0), box(8, 52, 34, white, 33, -30, 0));
    for (const [h, side] of [[-22, 0], [-40, -8], [-40, 8]]) seat.add(rodX(3.5, 2, mat.black, 28.5, h, side));
    pocket.add(seat);
    wheel.add(pocket);
    return seat;
  });
  slide.add(wheel);

  // Cover over the front half of the wheel. It ends just in front of the spindle, and moves with the slide
  const cover = parts.cover = new Group(), R = 232, rear = 62, left = c.x - 38, right = disc + 40;
  const arc = (radius, from, to) => Array.from({ length: 33 }, (_, i) => {
    const a = from + (to - from) * i / 32;
    return [radius * Math.cos(a), radius * Math.sin(a)];
  });
  const start = radius => Math.acos(rear / radius), end = -0.9;
  const shell = plate([...arc(R, start(R), end), ...arc(R - 5, end, start(R - 5))], [], right - left, skin);
  const side = plate([...arc(R, start(R), end), [rear, R * Math.sin(end)]], [], 5, skin);
  for (const part of [shell, side]) part.rotation.y = -Math.PI / 2;
  shell.position.x = right;
  side.position.x = left + 5;
  cover.add(shell, side);
  slide.add(cover);
  scene.add(slide);

  parts.move = (x, y, z) => {
    table.position.z = y;
    carriage.position.x = x;
    hose(x, z);
  };
  parts.turn = (open, angle) => {
    slide.position.z = -(1 - open) * c.slide;
    wheel.rotation.x = angle * Math.PI / 180;
  };
}
