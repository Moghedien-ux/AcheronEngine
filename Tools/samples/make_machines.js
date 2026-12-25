// T16.8: makes the two animated machines of the scene "Valley": Content/Valley/Ram.gltf (a ram on four legs, 2.3 m) and Wader.gltf (a
// long-legged bird, 13 m). Everything is computed here: hulls lofted from cross-sections, armour plates cut from the same hulls and set
// off from them, one rigid bone per part, and gaits solved from the paths of the feet.
//   node Tools/samples/make_machines.js
// Metres, in glTF's axes (y up, the front towards +z), so the front is the engine's -z like that of every other model.
const fs = require('fs'), path = require('path');
const ROOT = path.resolve(__dirname, '../..') + '/', HOME = 'Content/Valley/';
const lerp = (a, b, t) => a + (b - a) * t, clamp = (v, a = 0, b = 1) => Math.min(b, Math.max(a, v)), TAU = Math.PI * 2;
const add = (a, b) => [a[0] + b[0], a[1] + b[1], a[2] + b[2]], sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]], mulv = (a, s) => [a[0] * s, a[1] * s, a[2] * s];
const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2], cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
const norm = a => { const l = Math.hypot(...a) || 1; return [a[0] / l, a[1] / l, a[2] / l]; };

const MATERIALS = [
  { name: 'Armour', texture: 'blue_metal_plate', color: [2.3, 2.2, 2.0], metal: 0.05 },
  { name: 'Frame', texture: 'metal_plate_02', color: [0.2, 0.27, 0.37], metal: 0.9 },
  { name: 'Accent', texture: 'green_metal_rust', color: [1.5, 0.75, 0.32], metal: 0.2 },
  { name: 'Cable', color: [0.018, 0.019, 0.022], metal: 0, rough: 0.55 },
  { name: 'Glow', color: [0.02, 0.05, 0.06], metal: 0, rough: 0.25, glow: [0.12, 0.75, 1] },
];
const [ARMOUR, FRAME, ACCENT, CABLE, GLOW] = [0, 1, 2, 3, 4];

class Machine {
  constructor(name, texel) { Object.assign(this, { name, texel, bones: [], tris: MATERIALS.map(() => []) }); }
  bone(name, parent, at) { this.bones.push({ name, parent: this.bones.findIndex(b => b.name === parent), at }); return this.bones.length - 1; }
  id(name) { const i = this.bones.findIndex(b => b.name === name); if (i < 0) throw new Error('no bone ' + name); return i; }
  // A closed solid from rings of points (each ring the same count, seen from outside it runs counter-clockwise around the way ahead).
  rings(bone, material, rings, caps = true) {
    const out = this.tris[material], b = this.id(bone), n = rings[0].length;
    const tri = (p, q, r) => { if (Math.hypot(...cross(sub(q, p), sub(r, p))) > 1e-9) out.push({ b, p: [p, q, r] }); };
    for (let i = 0; i + 1 < rings.length; ++i) for (let k = 0; k < n; ++k) { const l = (k + 1) % n, [a, c, d, e] = [rings[i][k], rings[i][l], rings[i + 1][l], rings[i + 1][k]]; tri(a, c, d); tri(a, d, e); }
    if (caps) for (const [ring, back] of [[rings[0], true], [rings.at(-1), false]]) {
      const m = mulv(ring.reduce(add), 1 / n);
      for (let k = 0; k < n; ++k) { const l = (k + 1) % n; back ? tri(m, ring[l], ring[k]) : tri(m, ring[k], ring[l]); }
    }
  }
  // A tube along points with a radius each; `shape` presses its cross-section: [x scale, y scale, exponent (2 round, 6 a box)].
  tube(bone, material, points, radius, sides = 14, shape = [1, 1, 2], up = [0, 1, 0]) {
    const r = k => Array.isArray(radius) ? radius[k] : radius;
    this.rings(bone, material, points.map((p, k) => {
      const ahead = norm(sub(points[Math.min(k + 1, points.length - 1)], points[Math.max(k - 1, 0)]));
      let side = cross(up, ahead); if (Math.hypot(...side) < 0.05) side = cross([0, 0, 1], ahead); side = norm(side); const top = cross(ahead, side);
      return Array.from({ length: sides }, (_, i) => { const a = (i + 0.5) / sides * TAU, [x, y] = oval(a, shape[2]); return add(p, add(mulv(side, x * r(k) * shape[0]), mulv(top, y * r(k) * shape[1]))); });
    }));
  }
  // A box with rounded edges, turned by `basis` (three axes).
  box(bone, material, at, size, bevel = 0.12, basis = [[1, 0, 0], [0, 1, 0], [0, 0, 1]], taper = [1, 1]) {
    const e = Math.min(...size) * bevel, rings = [], half = mulv(size, 0.5);
    for (const [z, inset] of [[-half[2], e], [-half[2] + e, 0], [half[2] - e, 0], [half[2], e]]) {
      const t = (z / size[2] + 0.5), w = half[0] * lerp(1, taper[0], t) - inset, h = half[1] * lerp(1, taper[1], t) - inset, c = Math.max(e - inset * 0.5, e * 0.3), ring = [];
      for (const [x, y] of [[w, -h + c], [w, h - c], [w - c, h], [-w + c, h], [-w, h - c], [-w, -h + c], [-w + c, -h], [w - c, -h]]) ring.push(add(at, add(mulv(basis[0], x), add(mulv(basis[1], y), mulv(basis[2], z)))));
      rings.push(ring);
    }
    this.rings(bone, material, rings);
  }
  joint(bone, at, radius, width, axis = [1, 0, 0]) {  // a bearing: rim, disc, cap, and a lit ring on large ones
    const p = t => add(at, mulv(axis, t * width));
    this.tube(bone, FRAME, [p(-0.5), p(-0.46), p(0.46), p(0.5)], [radius * 0.9, radius, radius, radius * 0.9], 28);
    for (const s of [-1, 1]) {
      this.tube(bone, ARMOUR, [p(s * 0.5), p(s * 0.5 + s * 0.05), p(s * 0.5 + s * 0.09)].sort((a, b) => dot(sub(a, b), axis)), s > 0 ? [radius * 0.72, radius * 0.7, radius * 0.6] : [radius * 0.6, radius * 0.7, radius * 0.72], 24);
      this.tube(bone, FRAME, [p(s * 0.55), p(s * 0.64)].sort((a, b) => dot(sub(a, b), axis)), radius * 0.28, 6);
    }
  }
  piston(bone, from, to, r) { this.tube(bone, FRAME, [from, add(from, mulv(sub(to, from), 0.58))], r, 14); this.tube(bone, ARMOUR, [add(from, mulv(sub(to, from), 0.5)), to], r * 0.55, 12); this.tube(bone, CABLE, [add(from, mulv(sub(to, from), 0.55)), add(from, mulv(sub(to, from), 0.61))], r * 1.15, 14); }
}
const oval = (a, e) => { const c = Math.cos(a), s = Math.sin(a), k = Math.pow(Math.pow(Math.abs(c), e) + Math.pow(Math.abs(s), e), -1 / e); return [c * k, s * k]; };

// A body: cross-sections along a line, [z, y, half width, half height, exponent]. at(u, v, out): u 0..1 along, v 0..1 around from the right
// side over the top, `out` metres off the skin.
function hull(sections) {
  const s = t => { const f = clamp(t) * (sections.length - 1), i = Math.min(Math.floor(f), sections.length - 2), k = f - i, get = j => sections[clamp(i + j, 0, sections.length - 1)];
    return sections[0].map((_, c) => { const [a, b, d, e] = [get(-1)[c], get(0)[c], get(1)[c], get(2)[c]]; return b + 0.5 * k * (d - a + k * (2 * a - 5 * b + 4 * d - e + k * (3 * (b - d) + e - a))); }); };
  const at = (u, v, out = 0) => { const [z, y, w, h, e] = s(u), [cx, cy] = oval(v * TAU, e); return [cx * (w + out), y + cy * (h + out), z]; };
  return { at, s };
}
function skin(m, bone, material, h, u0 = 0, u1 = 1, inset = 0, sides = 36, steps = 28) {
  m.rings(bone, material, Array.from({ length: steps + 1 }, (_, i) => Array.from({ length: sides }, (_, k) => h.at(lerp(u0, u1, i / steps), k / sides, -inset))));
}
// A plate: the part u0..u1, v0..v1 of a hull, `lift` metres off it, `thick` thick, its edges bevelled; `cut` slants its rear corners.
function plate(m, bone, material, h, u0, u1, v0, v1, lift = 0.02, thick = 0.02, cut = 0, flare = 0) {
  const nu = Math.max(3, Math.ceil((u1 - u0) * 26)), nv = Math.max(3, Math.ceil((v1 - v0) * 40)), e = 0.12;
  const at = (i, j, out) => { const a = i / nu, b = j / nv, side = Math.abs(b - 0.5) * 2; return h.at(lerp(u0, u1, a) + cut * side * (a - 0.5) * (u1 - u0) * -1, lerp(v0, v1, b), out + flare * a * a); };
  const pos = (i, j, top) => { const ii = clamp(i, top ? e : 0, nu - (top ? e : 0)), jj = clamp(j, top ? e : 0, nv - (top ? e : 0)); return at(ii, jj, lift + (top ? thick : 0)); };
  const out = m.tris[material], b = m.id(bone);
  const middle = h.at((u0 + u1) / 2, 0).map((v, k) => k === 0 ? 0 : k === 1 ? h.s((u0 + u1) / 2)[1] : v);
  const quad = (p, q, r, s, away) => { const n = cross(sub(q, p), sub(r, p)); const f = dot(n, away) >= 0; for (const t of f ? [[p, q, r], [p, r, s]] : [[p, r, q], [p, s, r]]) if (Math.hypot(...cross(sub(t[1], t[0]), sub(t[2], t[0]))) > 1e-10) out.push({ b, p: t }); };
  for (let i = 0; i < nu; ++i) for (let j = 0; j < nv; ++j) for (const top of [true, false]) { const p = pos(i, j, top), away = mulv(sub(p, [0, middle[1], p[2]]), top ? 1 : -1); quad(p, pos(i + 1, j, top), pos(i + 1, j + 1, top), pos(i, j + 1, top), away); }
  const centre = at(nu / 2, nv / 2, lift);
  for (let i = 0; i < nu; ++i) for (const j of [0, nv]) quad(pos(i, j, false), pos(i + 1, j, false), pos(i + 1, j, true), pos(i, j, true), sub(pos(i, j, false), at(i, nv / 2, lift)));
  for (let j = 0; j < nv; ++j) for (const i of [0, nu]) quad(pos(i, j, false), pos(i, j + 1, false), pos(i, j + 1, true), pos(i, j, true), [0, 0, pos(i, j, false)[2] - centre[2]]);
}
const both = f => { f(1); f(-1); };
const arc = (from, over, to, n = 12) => Array.from({ length: n + 1 }, (_, i) => { const t = i / n; return add(add(mulv(from, (1 - t) ** 2), mulv(over, 2 * t * (1 - t))), mulv(to, t * t)); });

// ---- the ram ------------------------------------------------------------------------------------------------------------
function ram() {
  const m = new Machine('Ram', 0.9);
  m.bone('Root', '', [0, 0, 0]); m.bone('Hips', 'Root', [0, 1.42, -0.55]); m.bone('Chest', 'Hips', [0, 1.46, 0.1]);
  m.bone('Neck', 'Chest', [0, 1.62, 0.78]); m.bone('Head', 'Neck', [0, 2.02, 1.18]); m.bone('Jaw', 'Head', [0, 1.9, 1.24]); m.bone('Tail', 'Hips', [0, 1.52, -1.12]);
  const LEG = { F: [[0.33, 1.3, 0.55], [0.35, 0.78, 0.4], [0.35, 0.13, 0.52]], B: [[0.32, 1.3, -0.72], [0.35, 0.8, -0.5], [0.35, 0.13, -0.84]] };
  for (const [k, [a, b, c]] of Object.entries(LEG)) for (const [s, x] of [['L', 1], ['R', -1]]) { const f = p => [p[0] * x, p[1], p[2]]; m.bone(k + s + 'Upper', k === 'F' ? 'Chest' : 'Hips', f(a)); m.bone(k + s + 'Lower', k + s + 'Upper', f(b)); m.bone(k + s + 'Foot', k + s + 'Lower', f(c)); }

  // z, y, half width, half height, exponent
  const rear = hull([[-1.12, 1.46, 0.1, 0.14, 2.4], [-0.98, 1.45, 0.27, 0.3, 2.6], [-0.7, 1.43, 0.34, 0.37, 2.8], [-0.38, 1.42, 0.31, 0.33, 2.8], [-0.12, 1.42, 0.25, 0.27, 2.4]]);
  const front = hull([[-0.16, 1.43, 0.26, 0.28, 2.4], [0.1, 1.46, 0.34, 0.37, 2.8], [0.42, 1.5, 0.39, 0.45, 2.9], [0.7, 1.55, 0.33, 0.4, 2.6], [0.88, 1.6, 0.19, 0.24, 2.3]]);
  skin(m, 'Hips', FRAME, rear, 0, 1, 0.035); skin(m, 'Chest', FRAME, front, 0, 1, 0.035);
  for (let i = 0; i < 5; ++i) m.tube(i < 3 ? 'Hips' : 'Chest', CABLE, Array.from({ length: 25 }, (_, k) => { const a = k / 24 * TAU; return [Math.cos(a) * 0.25, 1.42 + Math.sin(a) * 0.27, -0.2 + i * 0.045]; }), 0.024, 8, [1, 1, 2], [0, 0, 1]);
  // armour: rows of plates that overlap towards the tail, a gap along the flank that glows
  for (const [u0, u1, lift] of [[0.62, 0.99, 0.028], [0.36, 0.68, 0.04], [0.1, 0.42, 0.052]]) { plate(m, 'Hips', ARMOUR, rear, u0, u1, 0.06, 0.225, lift, 0.022, 0.25); plate(m, 'Hips', ARMOUR, rear, u0, u1, 0.275, 0.44, lift, 0.022, 0.25); }
  for (const [u0, u1, lift] of [[0.7, 0.95, 0.03], [0.4, 0.74, 0.042], [0.08, 0.46, 0.055]]) { plate(m, 'Chest', ARMOUR, front, u0, u1, 0.05, 0.222, lift, 0.024, 0.25); plate(m, 'Chest', ARMOUR, front, u0, u1, 0.278, 0.45, lift, 0.024, 0.25); }
  for (const [h, b] of [[rear, 'Hips'], [front, 'Chest']]) { plate(m, b, ACCENT, h, 0.14, 0.86, 0.232, 0.268, 0.05, 0.05, 0.1); both(s => plate(m, b, ARMOUR, h, 0.12, 0.8, s > 0 ? -0.115 : 0.51, s > 0 ? -0.01 : 0.615, 0.02, 0.02, 0.35)); plate(m, b, FRAME, h, 0.1, 0.9, 0.66, 0.84, 0.01, 0.03, 0.2);
    both(s => plate(m, b, GLOW, h, 0.2, 0.78, s > 0 ? 0.012 : 0.478, s > 0 ? 0.022 : 0.488, -0.012, 0.012)); }
  for (let i = 0; i < 7; ++i) { const z = 0.62 - i * 0.24, bone = z > -0.1 ? 'Chest' : 'Hips', y = z > -0.1 ? 1.93 + 0.03 * Math.sin(i) : 1.78; m.box(bone, i % 2 ? ACCENT : FRAME, [0, y, z], [0.05, 0.15 - 0.008 * i, 0.16], 0.3, [[1, 0, 0], [0, 0.85, -0.5], [0, 0.5, 0.85]], [1, 0.5]); }
  // canisters on the rump
  both(s => { m.tube('Hips', FRAME, [[0.2 * s, 1.83, -0.92], [0.2 * s, 1.85, -0.88], [0.21 * s, 1.88, -0.42], [0.21 * s, 1.88, -0.38]], [0.075, 0.095, 0.095, 0.075], 22); for (const z of [-0.8, -0.65, -0.5]) m.tube('Hips', GLOW, [[0.205 * s, 1.865, z - 0.02], [0.205 * s, 1.866, z + 0.02]], 0.0975, 22);
    m.tube('Chest', CABLE, arc([0.24 * s, 1.75, 0.0], [0.34 * s, 2.02, 0.4], [0.12 * s, 1.92, 0.86]), 0.026, 10); m.tube('Hips', CABLE, arc([0.3 * s, 1.35, -0.2], [0.42 * s, 1.18, -0.5], [0.3 * s, 1.3, -0.9]), 0.022, 10); });
  // neck
  const neck = Array.from({ length: 8 }, (_, i) => { const t = i / 7; return [0, lerp(1.58, 2.02, t) + 0.05 * Math.sin(t * Math.PI), lerp(0.74, 1.2, t)]; });
  m.tube('Neck', CABLE, neck, neck.map((_, i) => 0.17 - 0.01 * i), 20);
  neck.slice(1, 7).forEach((p, i) => { const d = norm([0, 0.44, 0.46]), up = [0, d[2], -d[1]], w = 0.4 - 0.022 * i; m.box('Neck', i % 2 ? ARMOUR : FRAME, add(p, mulv(up, 0.13)), [w, 0.1, 0.1], 0.35, [[1, 0, 0], up, d], [0.92, 1]); both(s => m.box('Neck', ARMOUR, add(p, [s * w * 0.46, -0.02, 0]), [0.05, 0.2, 0.09], 0.3, [[1, 0, 0], up, d])); });
  both(s => m.piston('Neck', [0.1 * s, 1.44, 0.86], [0.09 * s, 1.86, 1.2], 0.03));
  // head
  const face = hull([[1.0, 2.12, 0.11, 0.12, 2.6], [1.12, 2.13, 0.165, 0.17, 3], [1.3, 2.08, 0.155, 0.16, 3.4], [1.5, 1.98, 0.105, 0.11, 3.2], [1.66, 1.9, 0.075, 0.075, 3], [1.71, 1.88, 0.05, 0.05, 2.6]]);
  skin(m, 'Head', FRAME, face, 0, 1, 0.012, 32, 26);
  plate(m, 'Head', ARMOUR, face, 0.06, 0.52, 0.1, 0.4, 0.012, 0.018, 0.3); plate(m, 'Head', ARMOUR, face, 0.5, 0.95, 0.09, 0.41, 0.02, 0.016, 0.3); plate(m, 'Head', ACCENT, face, 0.2, 0.62, 0.215, 0.285, 0.036, 0.02, 0.5);
  both(s => { plate(m, 'Head', ARMOUR, face, 0.1, 0.48, s > 0 ? -0.1 : 0.53, s > 0 ? -0.03 : 0.6, 0.012, 0.016, 0.3);
    m.tube('Head', FRAME, [[0.135 * s, 2.1, 1.3], [0.178 * s, 2.1, 1.31]].sort((a, b) => a[0] - b[0]), 0.052, 20); m.tube('Head', GLOW, [[0.17 * s, 2.1, 1.31], [0.187 * s, 2.1, 1.312]].sort((a, b) => a[0] - b[0]), 0.036, 20);
    m.box('Head', ACCENT, [0.2 * s, 2.22, 1.06], [0.03, 0.09, 0.2], 0.3, [norm([1, 0.3 * s, 0.2 * s]), norm([-0.3 * s, 1, 0]), norm([0.2 * -s, 0, -1])], [1, 0.3]);
    // the horns: a spiral outwards, with rings
    const horn = Array.from({ length: 46 }, (_, i) => { const t = i / 45, a = 1.9 - t * 5.6, r = lerp(0.27, 0.13, t); return [s * (0.13 + 0.05 * t + 0.34 * t * t), 2.13 + r * Math.sin(a) - 0.02, 1.02 + r * Math.cos(a) * 1.05]; });
    m.tube('Head', FRAME, horn, horn.map((_, i) => lerp(0.07, 0.014, (i / 45) ** 1.2) * (i % 3 === 0 ? 1.0 : 0.88)), 16); for (let i = 8; i < 34; i += 6) m.tube('Head', GLOW, horn.slice(i, i + 2), lerp(0.076, 0.03, (i / 45) ** 1.2), 16);
  });
  m.box('Jaw', FRAME, [0, 1.87, 1.44], [0.13, 0.05, 0.4], 0.3, [[1, 0, 0], norm([0, 1, 0.42]), norm([0, -0.42, 1])], [0.6, 0.8]); m.box('Jaw', ACCENT, [0, 1.83, 1.5], [0.09, 0.02, 0.24], 0.3, [[1, 0, 0], norm([0, 1, 0.42]), norm([0, -0.42, 1])], [0.6, 0.8]);
  // tail
  for (let i = 0; i < 6; ++i) m.box('Tail', i % 2 ? FRAME : ARMOUR, [0, 1.52 - i * 0.05 - i * i * 0.004, -1.14 - i * 0.062], [0.1 - i * 0.008, 0.07, 0.085], 0.3);
  m.tube('Tail', GLOW, [[0, 1.19, -1.44], [0, 1.06, -1.5]], [0.03, 0.012], 14);
  // legs
  for (const [k, [a, b, c]] of Object.entries(LEG)) both(s => {
    const n = k + (s > 0 ? 'L' : 'R'), f = (p, dx = 0) => [(p[0] + dx) * s, p[1], p[2]], [A, B, C] = [f(a), f(b), f(c)], thick = k === 'B' ? 1.15 : 1;
    m.joint(n + 'Upper', A, 0.15 * thick, 0.16); m.tube(n + 'Upper', FRAME, [A, add(A, mulv(sub(B, A), 0.5)), B], [0.1 * thick, 0.085, 0.06], 18, [0.8, 1.2, 3]);
    const thigh = d => add(A, add(mulv(sub(B, A), d), [0.055 * s, 0, 0])), dir = norm(sub(B, A)), fwd = norm(cross([1, 0, 0], dir));
    m.box(n + 'Upper', ARMOUR, thigh(0.42), [0.09, 0.3 * thick, 0.42], 0.35, [[1, 0, 0], fwd, dir], [0.8, 0.5]); m.box(n + 'Upper', ACCENT, add(thigh(0.3), [0.05 * s, 0, 0]), [0.02, 0.1, 0.26], 0.3, [[1, 0, 0], fwd, dir], [1, 0.5]);
    m.piston(n + 'Upper', add(A, add(mulv(fwd, 0.1), mulv(dir, 0.12))), add(B, mulv(fwd, 0.075)), 0.028);
    m.joint(n + 'Lower', B, 0.078, 0.13); m.tube(n + 'Lower', FRAME, [B, add(B, mulv(sub(C, B), 0.5)), C], [0.055, 0.042, 0.038], 16, [0.85, 1.15, 3]);
    const d2 = norm(sub(C, B)), f2 = norm(cross([1, 0, 0], d2));
    m.box(n + 'Lower', ARMOUR, add(add(B, mulv(sub(C, B), 0.42)), mulv(f2, k === 'F' ? -0.03 : 0.03)), [0.11, 0.1, 0.4], 0.3, [[1, 0, 0], f2, d2], [0.7, 0.6]); m.tube(n + 'Lower', CABLE, arc(add(B, mulv(f2, 0.05)), add(add(B, mulv(sub(C, B), 0.5)), mulv(f2, 0.11)), add(C, mulv(f2, 0.03))), 0.012, 8);
    m.box(n + 'Lower', GLOW, add(add(B, mulv(sub(C, B), 0.3)), [0.058 * s, 0, 0]), [0.008, 0.018, 0.16], 0.2, [[1, 0, 0], f2, d2]);
    m.joint(n + 'Foot', C, 0.052, 0.1); m.box(n + 'Foot', FRAME, [C[0], 0.055, C[2] + 0.045], [0.13, 0.11, 0.19], 0.3, undefined, [0.8, 0.7]); both(q => m.box(n + 'Foot', ARMOUR, [C[0] + q * 0.036, 0.04, C[2] + 0.1], [0.055, 0.08, 0.14], 0.35, undefined, [0.7, 0.5]));
  });

  const legs = [['FL', 0.0], ['BR', 0.06], ['FR', 0.5], ['BL', 0.56]];
  m.clips = [
    clip(m, 'walk', 1.5, 30, t => {
      const w = t * TAU, lift = 0.018 * Math.cos(2 * w), pose = { Hips: { move: [0, lift - 0.03, 0], turn: [1.4 * Math.sin(2 * w), 2.5 * Math.sin(w), 2 * Math.cos(w)] }, Chest: { turn: [-1.6 * Math.sin(2 * w), -4 * Math.sin(w), -3 * Math.cos(w)] }, Neck: { turn: [3 * Math.sin(2 * w + 0.8) + 6, 2 * Math.sin(w), 0] }, Head: { turn: [-3 * Math.sin(2 * w + 0.4) - 4, 0, 0] }, Tail: { turn: [4 * Math.sin(2 * w), 14 * Math.sin(w), 0] } };
      return { pose, feet: legs.map(([n, phase]) => step(m, n, (t + phase) % 1, 1.65, 0.62, 0.17)) };
    }),
    clip(m, 'graze', 6, 90, t => {
      const w = t * TAU, down = 0.5 - 0.5 * Math.cos(Math.min(1, Math.max(0, (t < 0.5 ? t / 0.18 : (1 - t) / 0.18))) * Math.PI);
      return { pose: { Hips: { move: [0, -0.02 - 0.03 * down + 0.006 * Math.sin(3 * w), 0], turn: [-3 * down, 0.8 * Math.sin(w), 0] }, Chest: { turn: [7 * down, 1.5 * Math.sin(w), 0] }, Neck: { turn: [58 * down + 1.5 * Math.sin(2 * w), 9 * (1 - down) * Math.sin(2 * w) + 5 * down * Math.sin(4 * w), 0] }, Head: { turn: [-8 * down + 3 * down * Math.sin(16 * w), 10 * (1 - down) * Math.sin(2 * w - 0.4), 0] }, Jaw: { turn: [down * (6 + 6 * Math.sin(16 * w)), 0, 0] }, Tail: { turn: [6 * Math.sin(3 * w), 22 * Math.sin(5 * w) * (0.5 + 0.5 * Math.sin(w)), 0] } }, feet: legs.map(([n]) => step(m, n, 0.31, 0, 0.62, 0)) };
    }),
  ];
  return m;
}

// ---- the wader ----------------------------------------------------------------------------------------------------------
function wader() {
  const m = new Machine('Wader', 0.3);
  m.bone('Root', '', [0, 0, 0]); m.bone('Hips', 'Root', [0, 8.6, 0]);
  const LEG = [[1.05, 8.3, -0.2], [1.15, 4.7, -1.5], [1.15, 0.45, 0.1]];
  for (const [s, x] of [['L', 1], ['R', -1]]) { const f = p => [p[0] * x, p[1], p[2]]; m.bone(s + 'Upper', 'Hips', f(LEG[0])); m.bone(s + 'Lower', s + 'Upper', f(LEG[1])); m.bone(s + 'Foot', s + 'Lower', f(LEG[2])); m.bone('Wing' + s, 'Hips', [1.0 * x, 9.5, 0.7]); }
  const curve = [[0, 9.1, 1.5], [0, 9.7, 2.3], [0, 10.6, 2.6], [0, 11.5, 2.4], [0, 12.3, 2.5], [0, 12.8, 3.0]];
  curve.slice(0, 5).forEach((p, i) => m.bone('Neck' + (i + 1), i ? 'Neck' + i : 'Hips', p)); m.bone('Head', 'Neck5', curve[5]); m.bone('Jaw', 'Head', [0, 12.7, 3.2]); m.bone('Tail', 'Hips', [0, 8.9, -2.0]);

  const body = hull([[-2.5, 8.75, 0.12, 0.16, 2.4], [-1.9, 8.8, 0.55, 0.5, 2.5], [-1.0, 8.75, 0.95, 0.85, 2.7], [0.1, 8.8, 1.1, 1.0, 2.8], [1.0, 8.95, 0.88, 0.85, 2.6], [1.7, 9.15, 0.45, 0.5, 2.3]]);
  skin(m, 'Hips', FRAME, body, 0, 1, 0.09, 44, 40);
  for (const [u0, u1, lift] of [[0.76, 0.97, 0.05], [0.56, 0.8, 0.08], [0.36, 0.6, 0.11], [0.14, 0.4, 0.14]]) { plate(m, 'Hips', ARMOUR, body, u0, u1, 0.06, 0.235, lift, 0.05, 0.25, 0); plate(m, 'Hips', ARMOUR, body, u0, u1, 0.265, 0.44, lift, 0.05, 0.25, 0); both(s => plate(m, 'Hips', ARMOUR, body, u0 + 0.03, u1 - 0.02, s > 0 ? -0.14 : 0.505, s > 0 ? -0.005 : 0.64, lift * 0.6, 0.045, 0.3)); }
  plate(m, 'Hips', FRAME, body, 0.12, 0.92, 0.66, 0.84, 0.0, 0.08, 0.2); both(s => plate(m, 'Hips', GLOW, body, 0.2, 0.85, s > 0 ? 0.02 : 0.47, s > 0 ? 0.03 : 0.48, -0.04, 0.03)); plate(m, 'Hips', GLOW, body, 0.35, 0.65, 0.71, 0.79, 0.06, 0.05);
  for (let i = 0; i < 9; ++i) m.box('Hips', i % 2 ? ACCENT : FRAME, [0, 9.98 - 0.02 * (i - 3) ** 2, 1.2 - i * 0.36], [0.09, 0.42 - 0.02 * Math.abs(i - 3), 0.3], 0.3, [[1, 0, 0], [0, 0.85, -0.5], [0, 0.5, 0.85]], [1, 0.45]);
  both(s => { for (let i = 0; i < 3; ++i) m.tube('Hips', CABLE, arc([0.75 * s, 8.4 - i * 0.1, 0.9 - i * 0.3], [(1.3 + 0.1 * i) * s, 7.9, 0.2], [0.6 * s, 8.3, -1.2]), 0.045, 10);
    // wings folded at the sides: rows of long plates like feathers
    const n = 'Wing' + (s > 0 ? 'L' : 'R'); m.joint(n, [1.02 * s, 9.45, 0.7], 0.32, 0.26);
    for (let i = 0; i < 9; ++i) { const y = 9.75 - i * 0.145, len = 3.6 - Math.abs(i - 2) * 0.22, z = 0.55 - i * 0.1; m.box(n, i % 4 === 1 ? ACCENT : ARMOUR, [(1.27 + 0.03 * Math.sin(i * 0.9)) * s, y, z - len / 2], [0.045, 0.19, len], 0.35, [norm([1, 0.25 * s, 0]), norm([-0.25 * s, 1, 0.06]), norm([-0.05 * s, 0.09, -1])].map((v, k) => k === 2 ? mulv(v, 1) : v), [0.6, 0.45]); if (i % 3 === 0) m.tube(n, GLOW, [[(1.31 + 0.03 * Math.sin(i * 0.9)) * s, y, z - 0.5], [(1.31) * s, y, z - 0.8]], 0.022, 10); } });
  for (let i = 0; i < 7; ++i) { const a = (i - 3) * 0.16; m.box('Tail', i % 2 ? ARMOUR : ACCENT, [Math.sin(a) * 1.1, 8.9 - 0.04 * Math.abs(i - 3), -2.1 - Math.cos(a) * 0.95], [0.26, 0.045, 1.9], 0.35, [[Math.cos(a), 0, Math.sin(a)], [0, 1, 0], [-Math.sin(a) * -1, 0.05, -Math.cos(a)]].map(norm), [0.55, 0.6]); }
  // neck: vertebrae along a curve
  const at = t => { const f = clamp(t) * 5, i = Math.min(4, Math.floor(f)), k = f - i, g = j => curve[clamp(i + j, 0, 5)]; return [0, 1, 2].map(c => { const [a, b, d, e] = [g(-1)[c], g(0)[c], g(1)[c], g(2)[c]]; return b + 0.5 * k * (d - a + k * (2 * a - 5 * b + 4 * d - e + k * (3 * (b - d) + e - a))); }); };
  for (let i = 0; i < 5; ++i) { const n = 'Neck' + (i + 1), ts = Array.from({ length: 7 }, (_, k) => (i + k / 6) / 5); m.tube(n, CABLE, ts.map(at), ts.map(t => lerp(0.33, 0.14, t)), 20, [1, 1, 2], [1, 0, 0]);
    for (let k = 0; k < 4; ++k) { const t = (i + (k + 0.5) / 4) / 5, p = at(t), d = norm(sub(at(t + 0.02), at(t - 0.02))), up = norm(cross(d, [1, 0, 0])), r = lerp(0.36, 0.16, t); m.box(n, k % 2 ? FRAME : ARMOUR, sub(p, mulv(up, r * 0.55)), [r * 2.1, r * 1.0, 0.19], 0.3, [[1, 0, 0], up, d], [0.92, 0.95]); both(s => m.box(n, k === 1 ? ACCENT : ARMOUR, add(p, [s * r * 1.0, 0, 0]), [r * 0.28, r * 1.35, 0.17], 0.3, [[1, 0, 0], up, d])); } m.tube(n, GLOW, [at((i + 0.46) / 5), at((i + 0.54) / 5)], lerp(0.37, 0.17, (i + 0.5) / 5), 24, [1, 1, 2], [1, 0, 0]); }
  // head: a long bill, a crest, one large eye on each side
  const face = hull([[2.7, 12.95, 0.12, 0.14, 2.5], [2.92, 12.98, 0.27, 0.27, 2.8], [3.25, 12.92, 0.26, 0.24, 3.2], [3.7, 12.78, 0.15, 0.13, 3.2], [4.6, 12.52, 0.075, 0.065, 3], [5.5, 12.24, 0.02, 0.02, 2.5]]);
  skin(m, 'Head', FRAME, face, 0, 1, 0.012, 30, 34); plate(m, 'Head', ARMOUR, face, 0.05, 0.44, 0.06, 0.44, 0.02, 0.03, 0.3); plate(m, 'Head', ACCENT, face, 0.42, 0.95, 0.08, 0.42, 0.006, 0.02, 0.2);
  both(s => { m.tube('Head', FRAME, [[0.2 * s, 12.96, 3.2], [0.305 * s, 12.96, 3.22]].sort((a, b) => a[0] - b[0]), 0.115, 26); m.tube('Head', GLOW, [[0.29 * s, 12.96, 3.22], [0.33 * s, 12.96, 3.224]].sort((a, b) => a[0] - b[0]), 0.082, 26);
    for (let i = 0; i < 4; ++i) m.box('Head', i % 2 ? ACCENT : ARMOUR, [0.1 * s, 13.2 + 0.05 * i, 2.45 - i * 0.28], [0.04, 0.13 - 0.018 * i, 1.0 - 0.1 * i], 0.3, [norm([1, 0.3 * s, 0]), norm([-0.3 * s, 1, 0.25]), norm([0.12 * s, 0.25, -1])], [0.6, 0.3]); });
  m.tube('Jaw', FRAME, [[0, 12.7, 3.1], [0, 12.62, 3.7], [0, 12.41, 4.5], [0, 12.18, 5.35]], [0.17, 0.1, 0.055, 0.015], 18, [1, 0.6, 3]);
  // legs
  both(s => {
    const n = s > 0 ? 'L' : 'R', [A, B, C] = LEG.map(p => [p[0] * s, p[1], p[2]]), dir = norm(sub(B, A)), fwd = norm(cross([1, 0, 0], dir)), d2 = norm(sub(C, B)), f2 = norm(cross([1, 0, 0], d2)), on = (p, q, t) => add(p, mulv(sub(q, p), t));
    m.joint(n + 'Upper', A, 0.52, 0.5); m.tube(n + 'Upper', FRAME, [A, on(A, B, 0.35), on(A, B, 0.7), B], [0.36, 0.33, 0.2, 0.17], 22, [0.85, 1.15, 3]);
    m.box(n + 'Upper', ARMOUR, add(on(A, B, 0.33), [0.22 * s, 0, 0]), [0.22, 0.95, 1.9], 0.35, [[1, 0, 0], fwd, dir], [0.7, 0.42]); m.box(n + 'Upper', ACCENT, add(on(A, B, 0.3), [0.34 * s, 0, 0]), [0.06, 0.3, 1.2], 0.3, [[1, 0, 0], fwd, dir], [1, 0.4]); m.box(n + 'Upper', ARMOUR, add(on(A, B, 0.72), mulv(fwd, 0.1)), [0.44, 0.3, 1.0], 0.3, [[1, 0, 0], fwd, dir], [0.8, 0.7]);
    both(q => m.piston(n + 'Upper', add(on(A, B, 0.2), [q * 0.12, 0, 0].map((v, i) => v - fwd[i] * 0.42)), add(on(A, B, 0.95), [q * 0.1, 0, 0].map((v, i) => v - fwd[i] * 0.2)), 0.07));
    m.joint(n + 'Lower', B, 0.3, 0.42); m.tube(n + 'Lower', FRAME, [B, on(B, C, 0.3), on(B, C, 0.8), C], [0.19, 0.14, 0.115, 0.13], 20, [0.85, 1.15, 3]);
    m.box(n + 'Lower', ARMOUR, add(on(B, C, 0.26), mulv(f2, -0.08)), [0.34, 0.26, 1.7], 0.3, [[1, 0, 0], f2, d2], [0.65, 0.7]); m.box(n + 'Lower', ARMOUR, add(on(B, C, 0.72), mulv(f2, -0.05)), [0.25, 0.2, 1.3], 0.3, [[1, 0, 0], f2, d2], [0.8, 0.8]);
    both(q => m.box(n + 'Lower', GLOW, add(on(B, C, 0.28), [q * 0.155, 0, 0]), [0.02, 0.05, 0.9], 0.2, [[1, 0, 0], f2, d2])); both(q => m.tube(n + 'Lower', CABLE, arc(add(on(B, C, 0.03), [q * 0.1, 0, 0]), add(on(B, C, 0.4), mulv(f2, 0.42)), add(on(B, C, 0.85), [q * 0.06, 0, 0])), 0.035, 8));
    m.joint(n + 'Foot', C, 0.19, 0.32); for (const [a, l] of [[-0.42, 1.25], [0, 1.45], [0.42, 1.25], [Math.PI, 0.8]]) { const d = [Math.sin(a), 0, Math.cos(a)], p = k => add([C[0], 0, C[2]], mulv(d, k)); m.tube(n + 'Foot', FRAME, [add(p(0), [0, 0.42, 0]), add(p(l * 0.4), [0, 0.26, 0]), add(p(l * 0.75), [0, 0.13, 0]), add(p(l), [0, 0.05, 0])], [0.12, 0.1, 0.085, 0.03], 14); m.box(n + 'Foot', ARMOUR, add(p(l * 0.45), [0, 0.32, 0]), [0.2, 0.07, l * 0.55], 0.3, [[d[2], 0, -d[0]], norm([d[0] * 0.35, 1, d[2] * 0.35]), norm([d[0], -0.35, d[2]])], [0.6, 0.6]); }
  });
  const legs = [['L', 0], ['R', 0.5]];
  m.clips = [
    clip(m, 'walk', 4.2, 60, t => {
      const w = t * TAU, pose = { Hips: { move: [0.16 * Math.cos(w), -0.35 + 0.1 * Math.cos(2 * w), 0], turn: [1.2 * Math.sin(2 * w), 2 * Math.sin(w), -1.6 * Math.cos(w)] }, Tail: { turn: [3 * Math.sin(2 * w), 4 * Math.sin(w), 0] }, WingL: { turn: [1.5 * Math.sin(2 * w), 0, 0] }, WingR: { turn: [1.5 * Math.sin(2 * w), 0, 0] }, Head: { turn: [2 * Math.sin(2 * w + 1), 14 * Math.sin(w - 0.6), 0] }, Jaw: { turn: [2 + 2 * Math.sin(w), 0, 0] } };
      for (let i = 1; i <= 5; ++i) pose['Neck' + i] = { turn: [(i % 2 ? 1 : -1) * 3 * Math.sin(2 * w + 0.4 * i), 1.5 * Math.sin(w - 0.3 * i), 0] };
      return { pose, feet: legs.map(([n, phase]) => step(m, n, (t + phase) % 1, 4.2 * 1.5, 0.62, 1.5)) };
    }),
    clip(m, 'look', 12, 100, t => {
      const w = t * TAU, pose = { Hips: { move: [0, -0.2 + 0.03 * Math.sin(3 * w), 0], turn: [0, 0, 0] }, Head: { turn: [4 * Math.sin(2 * w), 22 * Math.sin(w), 0] }, Tail: { turn: [2 * Math.sin(3 * w), 3 * Math.sin(2 * w), 0] }, Jaw: { turn: [1 + 1 * Math.sin(4 * w), 0, 0] } };
      for (let i = 1; i <= 5; ++i) pose['Neck' + i] = { turn: [1.5 * Math.sin(2 * w + i), 6 * Math.sin(w - 0.2 * i), 0] };
      return { pose, feet: legs.map(([n]) => step(m, n, 0.31, 0, 0.62, 0)) };
    }),
  ];
  return m;
}

// ---- motion ---------------------------------------------------------------------------------------------------------------
const qmul = (a, b) => [a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0], a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]];
const euler = ([x, y, z]) => { const h = Math.PI / 360, q = (i, a) => { const v = [0, 0, 0, Math.cos(a * h)]; v[i] = Math.sin(a * h); return v; }; return qmul(qmul(q(1, y), q(0, x)), q(2, z)); };
const rotate = (q, v) => { const u = q.slice(0, 3), t = mulv(cross(u, v), 2); return add(add(v, mulv(t, q[3])), cross(u, t)); };
const conj = q => [-q[0], -q[1], -q[2], q[3]];

// Where a foot is at phase p (0..1) of a step: on the ground for `stay` of it, moving back as fast as the machine goes ahead.
function step(m, leg, p, stride, stay, lift) {
  const at = m.bones[m.id(leg + 'Foot')].at;
  if (p < stay) return { leg, at: add(at, [0, 0, stride * (0.5 - p / stay) * stay]), tilt: 0 };
  const t = (p - stay) / (1 - stay), s = t * t * (3 - 2 * t);
  return { leg, at: add(at, [0, lift * Math.sin(Math.PI * Math.pow(t, 0.8)), stride * (s - 0.5) * stay]), tilt: 38 * Math.sin(Math.PI * t) * (t < 0.5 ? 1 : 0.4) };
}
function clip(m, name, seconds, frames, f) {
  const keys = m.bones.map(() => []), moves = [];
  for (let i = 0; i <= frames; ++i) {
    const { pose, feet } = f(i / frames % 1), local = m.bones.map(b => euler(pose[b.name]?.turn || [0, 0, 0])), world = [], place = [];
    const solve = k => { const b = m.bones[k], p = b.parent; if (p < 0) { world[k] = local[k]; place[k] = add(b.at, pose[b.name]?.move || [0, 0, 0]); return; } world[k] = qmul(world[p], local[k]); place[k] = add(place[p], rotate(world[p], add(sub(b.at, m.bones[p].at), pose[b.name]?.move || [0, 0, 0]))); };
    m.bones.forEach((_, k) => solve(k));
    for (const { leg, at, tilt } of feet) {  // two bones to the foot, bent in the plane they rest in
      const [u, l, t] = ['Upper', 'Lower', 'Foot'].map(n => m.id(leg + n)), [a, b, c] = [u, l, t].map(k => m.bones[k].at), A = Math.hypot(...sub(b, a)), B = Math.hypot(...sub(c, b));
      const hip = place[u], to = sub(at, hip), d = Math.min(Math.hypot(...to), (A + B) * 0.9995), n = norm(to), rest = norm(sub(c, a)), bend = sub(sub(b, a), mulv(rest, dot(sub(b, a), rest)));
      let side = norm(bend); side = norm(sub(side, mulv(n, dot(side, n))));
      const x = (A * A - B * B + d * d) / (2 * d), knee = add(hip, add(mulv(n, x), mulv(side, Math.sqrt(Math.max(0, A * A - x * x)))));
      const aim = (from, dir) => { const v = norm(from), w = norm(dir), q = [...cross(v, w), 1 + dot(v, w)], s = Math.hypot(...q); return q.map(e => e / s); };
      world[u] = aim(sub(b, a), sub(knee, hip)); world[l] = aim(sub(c, b), sub(add(hip, mulv(n, d)), knee)); world[t] = euler([tilt, 0, 0]);
      local[u] = qmul(conj(world[m.bones[u].parent]), world[u]); local[l] = qmul(conj(world[u]), world[l]); local[t] = qmul(conj(world[l]), world[t]);
    }
    local.forEach((q, k) => { const last = keys[k].at(-1); keys[k].push(last && last.reduce((s, v, e) => s + v * q[e], 0) < 0 ? q.map(v => -v) : q); });
    moves.push(add(sub(m.bones[1].at, m.bones[0].at), pose.Hips?.move || [0, 0, 0]));
  }
  return { name, times: moves.map((_, i) => i * seconds / frames), keys, moves };
}

// ---- glTF -------------------------------------------------------------------------------------------------------------------
function write(m) {
  const chunks = [], views = [], accessors = []; let size = 0;
  const put = (array, type, componentType, n, extra = {}) => { const b = Buffer.from(array.buffer, array.byteOffset, array.byteLength); views.push({ buffer: 0, byteOffset: size, byteLength: b.length }); chunks.push(b); size += b.length; if (size % 4) { chunks.push(Buffer.alloc(4 - size % 4)); size += 4 - size % 4; } accessors.push({ bufferView: views.length - 1, componentType, count: array.length / n, type, ...extra }); return accessors.length - 1; };
  const primitives = [], total = [];
  m.tris.forEach((tris, material) => {
    if (!tris.length) return;
    // normals: faces that meet at less than 38 degrees are one smooth surface; texture from the side a face looks to
    const key = p => p.map(v => Math.round(v * 2e4)).join(), around = new Map();
    for (const t of tris) { t.n = cross(sub(t.p[1], t.p[0]), sub(t.p[2], t.p[0])); t.u = norm(t.n); for (const p of t.p) { const k = t.b + ':' + key(p); if (!around.has(k)) around.set(k, []); around.get(k).push(t); } }
    const index = new Map(), P = [], N = [], T = [], J = [], I = [];
    for (const t of tris) { const a = t.u.map(Math.abs), axis = a[0] > a[1] && a[0] > a[2] ? 0 : a[1] > a[2] ? 1 : 2;
      for (const p of t.p) { let n = [0, 0, 0]; for (const o of around.get(t.b + ':' + key(p))) if (dot(o.u, t.u) > 0.788) n = add(n, o.n); n = norm(n);
        const uv = (axis === 0 ? [p[2], p[1]] : axis === 1 ? [p[0], p[2]] : [p[0], p[1]]).map((v, i) => v * m.texel + t.b * 0.37 * (i + 1)), k = [t.b, axis, key(p), n.map(v => Math.round(v * 200))].join('|');
        if (!index.has(k)) { index.set(k, P.length / 3); P.push(...p); N.push(...n); T.push(...uv); J.push(t.b, 0, 0, 0); } I.push(index.get(k)); } }
    const lo = [0, 1, 2].map(c => { let v = 1e9; for (let i = c; i < P.length; i += 3) v = Math.min(v, Math.fround(P[i])); return v; }), hi = [0, 1, 2].map(c => { let v = -1e9; for (let i = c; i < P.length; i += 3) v = Math.max(v, Math.fround(P[i])); return v; });
    const W = new Float32Array(P.length / 3 * 4); for (let i = 0; i < W.length; i += 4) W[i] = 1;
    primitives.push({ material, attributes: { POSITION: put(new Float32Array(P), 'VEC3', 5126, 3, { min: lo, max: hi }), NORMAL: put(new Float32Array(N), 'VEC3', 5126, 3), TEXCOORD_0: put(new Float32Array(T), 'VEC2', 5126, 2), JOINTS_0: put(new Uint8Array(J), 'VEC4', 5121, 4), WEIGHTS_0: put(W, 'VEC4', 5126, 4) }, indices: put(new Uint32Array(I), 'SCALAR', 5125, 1) }); total.push(tris.length);
  });
  const inverse = put(new Float32Array(m.bones.flatMap(b => [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -b.at[0], -b.at[1], -b.at[2], 1])), 'MAT4', 5126, 16);
  const animations = m.clips.map(c => { const input = put(new Float32Array(c.times), 'SCALAR', 5126, 1, { min: [0], max: [Math.fround(c.times.at(-1))] }), samplers = [], channels = [];
    c.keys.forEach((k, i) => { samplers.push({ input, output: put(new Float32Array(k.flat()), 'VEC4', 5126, 4) }); channels.push({ sampler: samplers.length - 1, target: { node: i, path: 'rotation' } }); });
    samplers.push({ input, output: put(new Float32Array(c.moves.flat()), 'VEC3', 5126, 3) }); channels.push({ sampler: samplers.length - 1, target: { node: 1, path: 'translation' } }); return { name: c.name, samplers, channels }; });
  const nodes = m.bones.map((b, i) => { const kids = m.bones.map((c, k) => c.parent === i ? k : -1).filter(k => k >= 0); return { name: b.name, translation: b.parent < 0 ? b.at : sub(b.at, m.bones[b.parent].at), ...(kids.length ? { children: kids } : {}) }; });
  nodes.push({ name: m.name, mesh: 0, skin: 0 });
  const textures = [], images = [], tex = (t, k) => { images.push({ uri: `../External/PolyHaven/${t}/${t}_${k}_2k.jpg` }); textures.push({ source: images.length - 1 }); return { index: textures.length - 1 }; };
  const materials = MATERIALS.map(d => ({ name: d.name, pbrMetallicRoughness: { baseColorFactor: [...d.color.map(v => Math.min(v, 1)), 1], metallicFactor: d.metal, roughnessFactor: d.rough ?? 1, ...(d.texture ? { baseColorTexture: tex(d.texture, 'diff'), metallicRoughnessTexture: tex(d.texture, 'arm') } : {}) }, ...(d.texture ? { normalTexture: tex(d.texture, 'nor_gl') } : {}), ...(d.glow ? { emissiveFactor: d.glow } : {}) }));
  fs.writeFileSync(ROOT + HOME + m.name + '.bin', Buffer.concat(chunks));
  fs.writeFileSync(ROOT + HOME + m.name + '.gltf', JSON.stringify({ asset: { version: '2.0', generator: 'Tools/samples/make_machines.js' }, scene: 0, scenes: [{ nodes: [0, m.bones.length] }], nodes, meshes: [{ name: m.name, primitives }], skins: [{ name: m.name, joints: m.bones.map((_, i) => i), inverseBindMatrices: inverse, skeleton: 0 }], animations, materials, textures, images, accessors, bufferViews: views, buffers: [{ uri: m.name + '.bin', byteLength: size }] }));
  console.log(m.name, m.bones.length, 'bones,', total.reduce((a, b) => a + b), 'triangles', total.join('/'), 'clips', m.clips.map(c => c.name).join(' '));
}
write(ram()); write(wader());
module.exports = { MATERIALS };
