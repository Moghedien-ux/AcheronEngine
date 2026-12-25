// T16.7: makes the sample scene "Cove": Content/Scenes/Cove.achscene and its ground, Content/Cove/Beach.gltf.
// The results are in the repository; run this only to change the layout:  node Tools/samples/make_cove.js
// Models: Tools/samples/fetch_cove.ps1 (Poly Haven, CC0) and Content/Cove/People (Microsoft Rocketbox, MIT).
// Metres; x right, y up, z towards the sea. glTF has z the other way round.
const fs = require('fs'), path = require('path');
const ROOT = path.resolve(__dirname, '../..') + '/', LIB = 'Content/External/PolyHaven/', HOME = 'Content/Cove/';

// ---- random numbers and noise, the same every time --------------------------------------------------------------------
let seed = 20261224;
const rnd = () => { seed = (seed + 0x6D2B79F5) | 0; let t = Math.imul(seed ^ (seed >>> 15), 1 | seed); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 4294967296; };
const between = (a, b) => a + (b - a) * rnd(), pick = a => a[Math.floor(rnd() * a.length)];
const lerp = (a, b, t) => a + (b - a) * t, clamp = (v, a = 0, b = 1) => Math.min(b, Math.max(a, v));
const smooth = (a, b, v) => { const t = clamp((v - a) / (b - a)); return t * t * (3 - 2 * t); };
const cell = (x, z) => { let h = Math.imul(x | 0, 374761393) + Math.imul(z | 0, 668265263); h = Math.imul(h ^ (h >>> 13), 1274126177); return ((h ^ (h >>> 16)) >>> 0) / 4294967296; };
const noise = (x, z) => { const i = Math.floor(x), j = Math.floor(z), u = smooth(0, 1, x - i), v = smooth(0, 1, z - j); return lerp(lerp(cell(i, j), cell(i + 1, j), u), lerp(cell(i, j + 1), cell(i + 1, j + 1), u), v) * 2 - 1; };
const fbm = (x, z) => noise(x, z) * 0.55 + noise(x * 2.1 + 9, z * 2.1) * 0.28 + noise(x * 4.3, z * 4.3 + 5) * 0.17;

// ---- the ground ---------------------------------------------------------------------------------------------------------
const BAY = 58, HEAD = 104;  // half the width of the bay; where the headlands end
const ring = (x, z) => Math.hypot(x / BAY, Math.min(z - 12, 0) / 62);  // 1 at the foot of the cliffs
const upland = (x, z) => smooth(1.09, 1.19, ring(x, z)) * (1 - smooth(HEAD - 5, HEAD + 5, z));
const beach = (x, z) => {
  const s = z - (4 * Math.sin(x * 0.055 + 0.6) + 2 * fbm(x * 0.05, 3));  // metres from the water's edge, the sea positive
  let h = s < 0 ? 3.4 * (1 - Math.exp(s * 0.026)) + 0.16 * fbm(x * 0.22, z * 0.22) * smooth(0, -8, s) + 0.9 * smooth(0, 1, fbm(x * 0.045, z * 0.045)) * smooth(-14, -32, s) : -9 * (1 - Math.exp(-s * 0.02));
  return lerp(h, Math.max(h, -0.9 + 0.5 * fbm(x * 0.1, z * 0.1)), smooth(0.8, 0.97, ring(x, z)) * (1 - smooth(HEAD - 8, HEAD + 8, z)));
};
const height = (x, z) => {
  const top = 12.6 + 1.3 * fbm(x * 0.03, z * 0.03) + 9 * smooth(1.25, 2.4, ring(x, z)) * (0.6 + 0.4 * fbm(x * 0.02 + 7, z * 0.02));
  return lerp(beach(x, z), top, upland(x, z));
};

function makeGround() {
  const N = 257, SIZE = 330, step = SIZE / (N - 1), at = i => i * step - SIZE / 2;
  const pos = new Float32Array(N * N * 3), nrm = new Float32Array(N * N * 3), uv = new Float32Array(N * N * 2), lift = new Float32Array(N * N * 3);
  const sand = [], grass = [], min = [1e9, 1e9, 1e9], max = [-1e9, -1e9, -1e9];
  for (let j = 0; j < N; ++j) for (let i = 0; i < N; ++i) {
    const k = j * N + i, x = at(i), z = at(j), y = height(x, z), e = 0.4;
    const n = [height(x - e, z) - height(x + e, z), 2 * e, height(x, z - e) - height(x, z + e)], l = Math.hypot(...n);
    [x, y, -z].forEach((v, a) => { pos[k * 3 + a] = v; lift[k * 3 + a] = v + (a === 1 ? 0.03 : 0); min[a] = Math.min(min[a], pos[k * 3 + a]); max[a] = Math.max(max[a], lift[k * 3 + a]); });
    nrm.set([n[0] / l, n[1] / l, -n[2] / l], k * 3);
    uv.set([x / 9, -z / 9], k * 2);
    if (i + 1 < N && j + 1 < N) {
      const quad = [k, k + 1, k + N, k + 1, k + N + 1, k + N];
      (upland(x + step / 2, z + step / 2) > 0.7 ? grass : sand).push(...quad);
    }
  }
  const parts = [pos, lift, nrm, uv, new Uint32Array(sand), new Uint32Array(grass)].map(a => Buffer.from(a.buffer));
  let offset = 0;
  const views = parts.map((b, i) => { const v = { buffer: 0, byteOffset: offset, byteLength: b.length, target: i < 4 ? 34962 : 34963 }; offset += b.length; return v; });
  const f = (view, type) => ({ bufferView: view, componentType: 5126, count: N * N, type });
  const tex = ['coast_sand_01', 'aerial_grass_rock'];
  const images = tex.flatMap(t => ['diff', 'nor_gl', 'arm'].map(m => ({ uri: `../External/PolyHaven/${t}/${t}_${m}_4k.jpg` })));
  fs.writeFileSync(ROOT + HOME + 'Beach.bin', Buffer.concat(parts));
  fs.writeFileSync(ROOT + HOME + 'Beach.gltf', JSON.stringify({
    asset: { version: '2.0', generator: 'Tools/samples/make_cove.js' }, scene: 0, scenes: [{ nodes: [0] }], nodes: [{ name: 'Beach', mesh: 0 }],
    meshes: [{ name: 'Beach', primitives: [{ attributes: { POSITION: 0, NORMAL: 2, TEXCOORD_0: 3 }, indices: 4, material: 0 }, { attributes: { POSITION: 1, NORMAL: 2, TEXCOORD_0: 3 }, indices: 5, material: 1 }] }],
    materials: tex.map((t, i) => ({ name: t, normalTexture: { index: i * 3 + 1, scale: 0.7 }, pbrMetallicRoughness: { baseColorFactor: i ? [0.6, 0.66, 0.5, 1] : [1, 1, 1, 1], baseColorTexture: { index: i * 3 }, metallicRoughnessTexture: { index: i * 3 + 2 }, metallicFactor: 0 } })),
    textures: images.map((_, i) => ({ source: i })), images, buffers: [{ uri: 'Beach.bin', byteLength: offset }], bufferViews: views,
    accessors: [{ ...f(0, 'VEC3'), min, max }, { ...f(1, 'VEC3'), min, max }, f(2, 'VEC3'), f(3, 'VEC2'),
      { bufferView: 4, componentType: 5125, count: sand.length, type: 'SCALAR' }, { bufferView: 5, componentType: 5125, count: grass.length, type: 'SCALAR' }],
  }));
}

// ---- entities -------------------------------------------------------------------------------------------------------------
let uid = 0xc0e0000;
const r3 = a => a.map(v => +v.toFixed(4));
const entity = (name, components, children = []) => ({ name, uuid: (uid++).toString(16).padStart(16, '0'), components, children });
const place = (p, q, s) => ({ position: r3(p), ...(q ? { rotation: q.map(v => +v.toFixed(6)) } : {}), ...(s && s !== 1 ? { scale: [s, s, s] } : {}) });
const mul = (a, b) => [a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0], a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]];
const turn = (yaw, pitch = 0, roll = 0) => { const h = Math.PI / 360, a = yaw * h, b = pitch * h, c = roll * h; return mul(mul([0, Math.sin(a), 0, Math.cos(a)], [Math.sin(b), 0, 0, Math.cos(b)]), [0, 0, Math.sin(c), Math.cos(c)]); };
const facing = (nx, nz) => Math.atan2(-nx, -nz) * 180 / Math.PI;  // the yaw that shows a model's front (-z) towards (nx, nz)

const files = {}, open = id => files[id] ??= JSON.parse(fs.readFileSync(ROOT + LIB + id + '/' + id + '.gltf'));
function box(id) {  // in the engine's axes
  const g = open(id), lo = [1e9, 1e9, 1e9], hi = [-1e9, -1e9, -1e9];
  for (const i of g.scenes[0].nodes) { const n = g.nodes[i], t = n.translation || [0, 0, 0]; if (n.mesh !== undefined) for (const p of g.meshes[n.mesh].primitives) { const a = g.accessors[p.attributes.POSITION]; for (let k = 0; k < 3; ++k) { const [u, v] = k === 2 ? [-a.max[2] - t[2], -a.min[2] - t[2]] : [a.min[k] + t[k], a.max[k] + t[k]]; lo[k] = Math.min(lo[k], u); hi[k] = Math.max(hi[k], v); } } }
  return { lo, hi };
}
// A model, or with `only` some of its pieces moved to the origin.
function model(id, name, p, q, s, only) {
  const g = open(id), file = `${LIB}${id}/${id}.gltf`;
  const node = (i, top) => {
    const n = g.nodes[i], t = top && only ? [0, 0, 0] : n.translation || [0, 0, 0], o = n.rotation;
    const c = { Transform: place([t[0], t[1], -t[2]], o && [-o[0], -o[1], o[2], o[3]], n.scale && n.scale[0]) }, kids = (n.children || []).map(k => node(k, false));
    if (n.mesh !== undefined) {
      const of = k => ({ mesh: `${file}#mesh${n.mesh}/${k}`, material: `${file}#material${g.meshes[n.mesh].primitives[k].material}` }), count = g.meshes[n.mesh].primitives.length;
      if (count === 1) c.MeshRenderer = of(0); else for (let k = 0; k < count; ++k) kids.push(entity(`${n.name} ${k}`, { Transform: {}, MeshRenderer: of(k) }));
    }
    return entity(n.name, c, kids);
  };
  const roots = g.scenes[0].nodes.filter(i => !only || only.some(w => g.nodes[i].name === `${id}_${w}` || g.nodes[i].name === `${id}_${w}_LOD0`));
  if (!roots.length) throw new Error(`${id}: no piece ${only}`);
  return entity(name, { Transform: place(p, q, s) }, roots.map(i => node(i, true)));
}
const people = {}, person = (name, x, z, yaw) => {
  const file = `${HOME}People/${name}.gltf`, g = people[name] ??= JSON.parse(fs.readFileSync(ROOT + file));
  return entity(name, { Transform: place([x, height(x, z), z], turn(yaw)) }, g.meshes[0].primitives.map((p, i) => entity(`${name} ${g.materials[p.material].name.split('_')[1].split('.')[0]}`,
    { Transform: {}, MeshRenderer: { mesh: `${file}#mesh0/${i}`, material: `${file}#material${p.material}` }, SkinnedMesh: { skeleton: `${file}#skin0`, clip: `${file}#anim0`, useAnimGraph: false, playing: true } })));
};
const lamp = (name, p, color, intensity, range, shadows = false) => entity(name, { Transform: place(p), Light: { type: 1, color, intensity, range, castShadows: shadows } });
const onGround = (id, x, z, yaw, s = 1, sink = 0, only, pitch = 0, roll = 0) => model(id, id, [x, height(x, z) - sink, z], turn(yaw, pitch, roll), s, only);

makeGround();
const scene = [], group = (name, list) => scene.push(entity(name, { Transform: {} }, list));

// ---- sky, sun, sea, camera ----
scene.push(entity('Environment', { Transform: {}, Environment: { cloudCoverage: 0.42, cirrusCoverage: 0.3, exposure: 0.55, godRayDensity: 0.0045, fogDensityV: 0.0032, mie: 1.6, shadowDistance: 260 } }));
scene.push(entity('Sun', { Transform: place([0, 40, 0], turn(207, 15)), Light: { type: 0, color: [1, 0.83, 0.62], intensity: 6.5, castShadows: true } }));
scene.push(entity('Ocean', { Transform: {}, Ocean: { seaLevel: 0, wind: 4.5, heading: 200, choppiness: 1.1, absorption: [0.42, 0.09, 0.055] } }));
scene.push(entity('Camera', { Transform: place([-3.2, height(-3.2, -23) + 1.75, -23], turn(6, 1)), Camera: { fov: 55, primary: true } }));

group('Ground', [0, 1].map(i => entity(['Sand', 'Meadow'][i], { Transform: {}, MeshRenderer: { mesh: `${HOME}Beach.gltf#mesh0/${i}`, material: `${HOME}Beach.gltf#material${i}` } })));

// ---- cliffs around the bay: each piece with the middle of its face on the ring ----
function cliff(id, x, z, nx, nz, s, y = -0.9) {
  const b = box(id), l = Math.hypot(nx, nz), yaw = facing(nx / l, nz / l), a = yaw * Math.PI / 180, ox = -(b.lo[0] + b.hi[0]) / 2 * s, oz = -(b.lo[2] + 2) * s;
  return model(id, id, [x + ox * Math.cos(a) + oz * Math.sin(a), y, z - ox * Math.sin(a) + oz * Math.cos(a)], turn(yaw), s);
}
const cliffs = [cliff('coastal_cliff_04', -BAY + 13, 46, 1, 0.05, 1.35), cliff('coastal_cliff_02', -BAY + 1, 82, 1, 0.2, 1.45), cliff('coastal_cliff_01', BAY + 1, 44, -1, 0.05, 1.4)];
for (const deg of [195, 228, 262, 296, 330, 352]) { const a = deg * Math.PI / 180, x = BAY * Math.cos(a), z = 12 + 62 * Math.sin(a); cliffs.push(cliff('coastal_cliff_02', x, z, -x, 12 - z, 1.4 + 0.12 * Math.sin(deg), -1.1 + 0.5 * Math.cos(deg))); }
for (const side of [-1, 1]) cliffs.push(cliff('coastal_cliff_02', side * (BAY + 46), HEAD + 4, 0, 1, 1.5));
group('Cliffs', cliffs);

// ---- rocks ----
const rocks = [
  model('coast_rocks_01', 'Reef Left', [-42, -0.5, 30], turn(80), 0.9), model('coast_rocks_02', 'Reef Right', [45, -1.0, 38], turn(-70), 0.9),
  model('coast_rocks_03', 'Reef Near', [30, -0.25, 7], turn(25), 0.8), model('coast_rocks_03', 'Reef Far', [-24, -0.6, 21], turn(190), 0.75),
  onGround('coast_land_rocks_02', -17, -9, 35, 1, 0.1), onGround('coast_land_rocks_03', 13, -22, 110, 1, 0.12), onGround('coast_land_rocks_04', -31, -20, 200, 1, 0.05),
  onGround('sand_rocks_small_01', -7.5, -8, 20, 1, 0.06), onGround('sand_rocks_small_01', 7.5, -13, 160, 0.9, 0.06), onGround('sand_rocks_small_01', -12, -18, 260, 1.1, 0.07),
];
for (let i = 0; i < 60; ++i) {  // boulders where the cliffs meet the sand
  const a = between(188, 352) * Math.PI / 180, r = between(0.8, 0.965), x = BAY * r * Math.cos(a), z = 12 + 62 * r * Math.sin(a);
  rocks.push(onGround(pick(['namaqualand_boulder_02', 'namaqualand_boulder_03', 'namaqualand_boulder_04']), x, z, between(0, 360), 0.5 + 1.5 * rnd() ** 2, 0.25, undefined, between(-12, 12), between(-12, 12)));
}
for (const side of [-1, 1]) for (let i = 0; i < 9; ++i) {  // and where the headlands run into the sea
  const x = side * (BAY + between(2, 26)), z = HEAD + between(-6, 5);
  rocks.push(onGround(pick(['namaqualand_boulder_03', 'namaqualand_boulder_04']), x, z, between(0, 360), between(2, 3.5), 1.2, undefined, between(-20, 20), between(-20, 20)));
}
group('Rocks', rocks);

// ---- ship, pier, fort ----
scene.push(entity('Ship', { Transform: place([-9, 0.1, 58], turn(158)), Oscillator: { amplitude: [0, 0.22, 0], frequency: 0.11 } }, [model('dutch_ship_large_01', 'Hull', [-box('dutch_ship_large_01').lo[0] - 17, 0, 0])]));
const pier = [], PX = 17, deck = 1.15, sections = ['section_01', 'section_02', 'section_03'];
for (let i = 0; i < 15; ++i) pier.push(model('modular_wooden_pier', `Pier ${i + 1}`, [PX - 1 + 0.05 * noise(i, 1), deck - 2.62, -4 + i * 2.89], turn(180 + 1.2 * noise(i * 0.7, 4)), 1, [i === 14 ? 'section_04' : sections[i % 3]]));
pier.push(model('modular_wooden_pier', 'Pier Gate', [PX - 1, deck - 2.62, -3.6], turn(180), 1, ['section_05']));
group('Pier', pier);
const FX = -BAY - 13, fortY = height(FX - 3, 62) - 0.6, wall = (part, x, z, yaw) => model('modular_fort_01', 'Fort ' + part, [x, fortY, z], turn(yaw), 1, [part]);
group('Fort', [wall('tower_round', FX - 1, 74, 0), wall('wall_thick_straight_01', FX, 68, 0), wall('wall_thick_straight_02', FX, 53.6, 0), wall('wall_thick_end_01', FX, 39.2, 0), wall('wall_thick_straight_01', FX - 9, 78, 90), wall('wall_thick_corner_01', FX - 23, 78, 90)]);

// ---- the camp ----
const G = (x, z) => height(x, z), camp = [];
const put = (id, x, z, yaw, s, sink, only, pitch, roll) => camp.push(onGround(id, x, z, yaw, s, sink, only, pitch, roll));
const FIRE = [0.6, -13.2];
put('stone_fire_pit', ...FIRE, 0, 1, -0.02);
camp.push(entity('Fire', { Transform: place([FIRE[0], G(...FIRE) + 0.12, FIRE[1]], null, 0.8), Effect: { effect: 'Content/Effects/Fire.achfx' } }));
camp.push(lamp('Fire Light', [FIRE[0], G(...FIRE) + 0.65, FIRE[1]], [1, 0.48, 0.17], 9, 12, true));
const chest = onGround('treasure_chest', -2.6, -14.6, 24, 1, 0.03);
chest.children.find(c => /lid/.test(c.name)).components.Transform.rotation = turn(0, 105).map(v => +v.toFixed(6));
camp.push(chest);
put('brass_goblets', -1.7, -15.2, 30, 1, 0);
put('wooden_crate_02', -4.1, -13.6, 70, 1, 0.02); put('wooden_crate_01', -4.0, -12.4, 15, 1, 0.02);
camp.push(model('wooden_lantern_01', 'Lantern', [-4.1, G(-4.1, -13.6) + 0.45, -13.6], turn(20)), lamp('Lantern Light', [-4.1, G(-4.1, -13.6) + 0.68, -13.6], [1, 0.6, 0.28], 3.5, 6));
put('wine_barrel_01', 4.6, -11.2, 0, 1, 0.03); put('wine_barrel_01', 5.5, -10.7, 140, 1, 0.05); put('wine_barrel_01', 5.2, -12.2, 60, 1, -0.32, undefined, 90);
camp.push(model('vintage_oil_lamp', 'Oil Lamp', [4.6, G(4.6, -11.2) + 0.84, -11.2], turn(0)), lamp('Oil Lamp Light', [4.6, G(4.6, -11.2) + 1.25, -11.2], [1, 0.62, 0.3], 3, 6));
put('wooden_bucket_01', 3.6, -12.0, 40, 1, 0.02); put('dry_branches_medium_01', 1.9, -14.4, 60, 1, 0); put('dead_tree_trunk', 0.4, -10.9, 8, 1, 0.02); put('dead_tree_trunk', 2.9, -14.6, 118, 0.9, 0.02);
put('cannon_01', -8.6, -13.6, 205, 1.15, 0.12, undefined, 0, 6); put('wooden_barrels_01', 9.8, -7.2, 70, 1, 0.06); put('dead_tree_trunk_02', -10.4, -4.8, 28, 1.2, 0.12);
put('wooden_ladder', 13.7, -5.2, 100, 1.1, 0.05); put('dry_branches_medium_01', -6.1, -10.4, 130, 1.4, 0.02);
camp.push(person('Explorer', -3.65, -15.35, facing(0.95, 0.45)), person('Sailor', 1.9, -11.5, facing(-0.75, -0.6)), person('Researcher', -0.7, -11.6, facing(0.75, -0.35)));
group('Camp', camp);
group('Pier Cargo', [model('wine_barrel_01', 'Barrel', [PX - 0.9, deck, 14], turn(30)), model('wooden_crate_02', 'Crate', [PX + 0.6, deck, 19], turn(12)), model('wooden_lantern_01', 'Pier Lantern', [PX + 0.6, deck + 0.45, 19], turn(60)), lamp('Pier Lantern Light', [PX + 0.6, deck + 0.72, 19], [1, 0.6, 0.28], 4, 8), model('wine_barrel_01', 'Barrel', [PX - 0.8, deck, 33], turn(200))]);

// ---- plants ----
const trees = [], shrubs = [], grass = [], TREES = ['island_tree_01', 'island_tree_02', 'island_tree_03'];
for (const [id, x, z, yaw, s] of [[0, -15.5, -19, 20, 1.5], [1, 12.5, -20.5, 200, 1.6], [2, -21, -12, 80, 1.6], [0, 24, -23, 130, 1.55], [1, -29, -26, 300, 1.7], [2, 31, -11, 10, 1.6], [0, 2, -38, 250, 1.6], [1, -38, -8, 60, 1.5]]) trees.push(onGround(TREES[id], x, z, yaw, s, 0.12));
for (let i = 0; i < 40; ++i) {  // along the edge of the cliffs and behind it
  const a = between(150, 390) * Math.PI / 180, r = between(1.14, 1.5), z = 12 + 62 * r * Math.sin(a), x = BAY * r * Math.cos(a) * (z > 12 ? 1.02 : 1);
  if (x < -BAY && z > 30) continue;
  trees.push(onGround(pick(TREES), x, z, between(0, 360), between(1.2, 2.2), 0.15));
}
const BUSH = [['searsia_lucida', 'a b c d e'], ['searsia_burchellii', 'medium small'], ['shrub_02', 'a b c d']];
for (let i = 0; i < 150; ++i) {
  const back = i < 70, a = (back ? between(192, 348) : between(150, 390)) * Math.PI / 180, r = back ? between(0.62, 0.95) : between(1.1, 1.35), x = BAY * r * Math.cos(a), z = 12 + 62 * r * Math.sin(a);
  if (back && z > -20) continue;
  const [id, parts] = pick(BUSH);
  shrubs.push(onGround(id, x, z, between(0, 360), between(0.8, 1.35), 0.04, [pick(parts.split(' '))]));
}
const BLADES = 'large_a large_b large_c mid_a mid_b mid_c tall_a tall_b tall_c small_a'.split(' ');
for (let i = 0; i < 9000 && grass.length < 2600; ++i) {  // tussocks: thick near the back of the beach, thinning towards the camp
  const x = between(-46, 46), z = between(-48, -6), r = ring(x, z), y = height(x, z);
  if (r > 0.96 || y < 1.15 || Math.hypot(x - FIRE[0], (z - FIRE[1]) * 1.3) < 6 || fbm(x * 0.16 + 3, z * 0.16) < lerp(0.42, -0.25, smooth(1.2, 3.4, y))) continue;
  const n = 1 + Math.floor(rnd() * 3);
  for (let k = 0; k < n; ++k) { const u = x + between(-0.35, 0.35), v = z + between(-0.35, 0.35); grass.push(onGround('grass_medium_01', u, v, between(0, 360), between(1.3, 2.6), 0.01, [pick(BLADES)])); }
}
for (let i = 0; i < 900; ++i) {  // and on the rim of the cliffs
  const a = between(150, 390) * Math.PI / 180, r = between(1.13, 1.27), x = BAY * r * Math.cos(a), z = 12 + 62 * r * Math.sin(a);
  grass.push(onGround('grass_medium_01', x, z, between(0, 360), between(2.4, 4.2), 0.03, [pick(BLADES)]));
}
// One entity per tussock is enough: the piece itself, placed.
const flat = list => list.map(e => { const c = e.children[0]; if (c.children.length) return e; c.components.Transform = e.components.Transform; return c; });
group('Trees', trees); group('Shrubs', flat(shrubs)); group('Grass', flat(grass));

// The desert boulders are orange; here they are the grey of the cliffs. A scene may change the values of any material it uses.
const materials = ['namaqualand_boulder_02', 'namaqualand_boulder_03', 'namaqualand_boulder_04'].map(id => ({ path: `${LIB}${id}/${id}.gltf#material0`, data: { baseColor: [0.5, 0.66, 0.85] } }));

const count = l => l.reduce((n, e) => n + 1 + count(e.children), 0);
fs.writeFileSync(ROOT + 'Content/Scenes/Cove.achscene', `{"format":"AcheronScene","version":1,"materials":${JSON.stringify(materials)},"entities":[\n${scene.map(e => JSON.stringify(e)).join(',\n')}\n]}\n`);
console.log(count(scene), 'entities,', trees.length, 'trees,', shrubs.length, 'shrubs,', grass.length, 'tussocks');
