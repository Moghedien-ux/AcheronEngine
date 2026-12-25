// T16.8: makes the test world "Valley": Content/Scenes/Valley.achscene, its height and layer maps and its ground materials (Content/Valley).
// The results are in the repository; run this only to change the layout:  node Tools/samples/make_valley.js
// Models and textures: Tools/samples/fetch_valley.ps1 (Poly Haven, CC0).
// Metres; x right (east), y up, z north. The river runs from north to south; glTF has z the other way round.
const fs = require('fs'), path = require('path'), zlib = require('zlib');
const ROOT = path.resolve(__dirname, '../..') + '/', LIB = 'Content/External/PolyHaven/', HOME = 'Content/Valley/';

// ---- random numbers and noise, the same every time --------------------------------------------------------------------
let seed = 20261224;
const rnd = () => { seed = (seed + 0x6D2B79F5) | 0; let t = Math.imul(seed ^ (seed >>> 15), 1 | seed); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 4294967296; };
const between = (a, b) => a + (b - a) * rnd(), pick = a => a[Math.floor(rnd() * a.length)];
const lerp = (a, b, t) => a + (b - a) * t, clamp = (v, a = 0, b = 1) => Math.min(b, Math.max(a, v));
const smooth = (a, b, v) => { const t = clamp((v - a) / (b - a)); return t * t * (3 - 2 * t); };
const cell = (x, z) => { let h = Math.imul(x | 0, 374761393) + Math.imul(z | 0, 668265263); h = Math.imul(h ^ (h >>> 13), 1274126177); return ((h ^ (h >>> 16)) >>> 0) / 4294967296; };
const noise = (x, z) => { const i = Math.floor(x), j = Math.floor(z), u = smooth(0, 1, x - i), v = smooth(0, 1, z - j); return lerp(lerp(cell(i, j), cell(i + 1, j), u), lerp(cell(i, j + 1), cell(i + 1, j + 1), u), v) * 2 - 1; };
const fbm = (x, z, n = 4) => { let s = 0, a = 0.5; for (let i = 0; i < n; ++i, a *= 0.5) { s += a * noise(x, z); [x, z] = [1.63 * x - 1.23 * z + 17.1, 1.23 * x + 1.63 * z + 5.7]; } return s; };
const ridged = (x, z, n = 6) => { let s = 0, a = 0.5, w = 1; for (let i = 0; i < n; ++i, a *= 0.5) { const r = (1 - Math.abs(noise(x, z))) ** 2; s += a * r * w; w = clamp(r * 1.7); [x, z] = [1.63 * x - 1.23 * z + 31.7, 1.23 * x + 1.63 * z + 9.1]; } return s; };

// ---- the land ---------------------------------------------------------------------------------------------------------
const SIZE = 4096, HALF = SIZE / 2, TOP = 900, SEED = 7, FALL = 524;
const riverX = z => 95 * Math.sin(z * 0.0043 + 0.4) + 38 * Math.sin(z * 0.0109 + 1.3);
const riverHalf = z => 9 + 2.5 * Math.sin(z * 0.013) + 3 * smooth(-300, -900, z);
const water = z => 36 + 0.0075 * (z + HALF) + 15 * smooth(FALL - 3, FALL + 3, z) + 1.6 * smooth(180, 215, z);  // the river's surface
const VILLAGE = { x: 118, z: -40, r: 62 }, RUINS = { x: -128, z: 40, r: 120 };

function land(x, z) {  // before erosion and the river bed
  const away = Math.abs(x - 0.75 * riverX(z)), half = 200 + 70 * noise(z / 330, 3.3) + 60 * noise(x / 500 + 8, z / 260);
  const bend = 60 * fbm(x / 420, z / 420 + 7, 3), t = Math.max(0, away + bend - half);
  const crest = ridged(x / 760 + 3.1, z / 760 + 1.7), fine = ridged(x / 210, z / 210 + 4, 5);
  let rise = 170 * (1 - Math.exp(-t / 260)) * (0.45 + 0.9 * crest) + 38 * fine * smooth(20, 260, t);
  rise += 560 * smooth(520, 1750, away) * (0.25 + 1.05 * crest);
  rise += 620 * smooth(780, 1850, z) * (0.2 + 1.1 * ridged(x / 620 + 9, z / 620, 6)) * smooth(0, 260, away + 0.18 * Math.max(0, z - 700));
  rise += 190 * smooth(-1150, -1950, z) * (0.4 + 0.9 * crest) * smooth(20, 260, away);
  rise = 830 * (1 - Math.exp(-rise / 830));
  const cliff = FALL + 26 * noise(x / 60, 1) * smooth(10, 60, Math.abs(x - riverX(FALL)));
  const step = water(z) - 15 * smooth(FALL - 3, FALL + 3, z) + 15 * smooth(cliff - 5, cliff + 5, z);
  return step + 1.6 + 4.5 * smooth(12, 190, away) + 2.6 * fbm(x / 95, z / 95) * smooth(14, 60, away) + rise;
}

function erode(h, n, step, drops) {  // rain, drop by drop: runs downhill, carries soil along (after Beyer 2015)
  const at = (x, z) => { const i = Math.floor(x), j = Math.floor(z), u = x - i, v = z - j, k = j * n + i, a = h[k], b = h[k + 1], c = h[k + n], d = h[k + n + 1];
    return [a * (1 - u) * (1 - v) + b * u * (1 - v) + c * (1 - u) * v + d * u * v, (b - a) * (1 - v) + (d - c) * v, (c - a) * (1 - u) + (d - b) * u]; };
  const add = (x, z, m) => { const i = Math.floor(x), j = Math.floor(z), u = x - i, v = z - j, k = j * n + i; h[k] += m * (1 - u) * (1 - v); h[k + 1] += m * u * (1 - v); h[k + n] += m * (1 - u) * v; h[k + n + 1] += m * u * v; };
  for (let d = 0; d < drops; ++d) {
    let x = between(2, n - 3), z = between(2, n - 3), dx = 0, dz = 0, speed = 1, wet = 1, soil = 0;
    for (let s = 0; s < 64; ++s) {
      const [y, gx, gz] = at(x, z);
      dx = dx * 0.08 - gx * 0.92; dz = dz * 0.08 - gz * 0.92;
      const l = Math.hypot(dx, dz); if (l < 1e-4) break;
      dx /= l; dz /= l;
      const nx = x + dx, nz = z + dz;
      if (nx < 2 || nz < 2 || nx > n - 3 || nz > n - 3) break;
      const fall = at(nx, nz)[0] - y, room = Math.max(-fall / step, 0.01) * speed * wet * 5;
      const m = soil > room || fall > 0 ? (fall > 0 ? Math.min(fall, soil) : (soil - room) * 0.3) : -Math.min((room - soil) * 0.3, -fall);
      add(x, z, m); soil -= m;
      speed = Math.sqrt(Math.max(0, speed * speed - fall * 0.35)); speed = Math.min(speed, 4); wet *= 0.975;
      x = nx; z = nz;
    }
  }
}

const N = 2049, SPACING = SIZE / (N - 1), H = new Float32Array(N * N);
function makeLand() {
  const n = 1025, s = SIZE / (n - 1), a = new Float32Array(n * n);
  for (let j = 0; j < n; ++j) for (let i = 0; i < n; ++i) a[j * n + i] = land(i * s - HALF, j * s - HALF);
  const before = a.slice();
  erode(a, n, s, 420000);
  const w = t => [(1 - t) ** 3 / 6, (4 - 6 * t * t + 3 * t ** 3) / 6, (1 + 3 * t + 3 * t * t - 3 * t ** 3) / 6, t ** 3 / 6];
  for (let j = 0; j < N; ++j) for (let i = 0; i < N; ++i) {
    const x = i * SPACING - HALF, z = j * SPACING - HALF, gi = i / 2, gj = j / 2, i0 = Math.floor(gi), j0 = Math.floor(gj), wx = w(gi - i0), wz = w(gj - j0);
    let e = 0;
    for (let q = 0; q < 4; ++q) for (let p = 0; p < 4; ++p) { const k = clamp(j0 + q - 1, 0, n - 1) * n + clamp(i0 + p - 1, 0, n - 1); e += wx[p] * wz[q] * (a[k] - before[k]); }
    const away = Math.abs(x - riverX(z)), hw = riverHalf(z);
    let y = land(x, z) + clamp(e, -30, 25) * smooth(60, 160, away);
    for (const [c, level] of [[VILLAGE, 4.2], [RUINS, 3.4]]) {  // places to build on: nearly flat
      const d = Math.hypot(x - c.x, z - c.z); y = lerp(water(c.z) + level + 0.9 * fbm(x / 40, z / 40, 2), y, smooth(c.r * 0.8, c.r * 1.35, d));
    }
    const surface = water(z), bank = surface + 0.55 + 0.35 * noise(x / 7, z / 7) + 0.035 * Math.max(0, away - hw);
    y = lerp(bank, y, smooth(hw + 3, hw + 26, away));
    if (away < hw + 3) y = lerp(surface - 1.35 - 0.35 * noise(x / 9, z / 9), bank, smooth(hw * 0.45, hw + 2, away));  // the bed
    H[j * N + i] = clamp(y, 0, TOP);
  }
}
// The surface as TerrainGen.hlsl makes it from the map (GroundAt with Fine Relief 1 and no erosion), so that things stand on it.
const spline = (() => { const f = (x, z) => {
  const u = (x + HALF) / SPACING, v = (z + HALF) / SPACING, i = Math.floor(u), j = Math.floor(v), a = u - i, b = v - j;
  const w = t => [(1 - t) ** 3 / 6, (4 - 6 * t * t + 3 * t ** 3) / 6, (1 + 3 * t + 3 * t * t - 3 * t ** 3) / 6, t ** 3 / 6], wx = w(a), wz = w(b);
  let s = 0; for (let q = 0; q < 4; ++q) for (let p = 0; p < 4; ++p) s += wx[p] * wz[q] * H[clamp(j + q - 1, 0, N - 1) * N + clamp(i + p - 1, 0, N - 1)];
  return s; }; return f; })();
const gpuNoise = (x, y, salt) => {
  const i = Math.floor(x), j = Math.floor(y), f = x - i, g = y - j, fade = t => t * t * t * (t * (t * 6 - 15) + 10), v = [];
  for (let c = 0; c < 4; ++c) {
    const ox = c & 1, oy = c >> 1;
    let a = (Math.imul(i + ox, 1664525) + 1013904223) | 0, b = (Math.imul(j + oy, 1664525) + 1013904223) | 0, d = (Math.imul(SEED * 31 + salt, 1664525) + 1013904223) | 0;
    a = (a + Math.imul(b, d)) | 0; b = (b + Math.imul(d, a)) | 0; d = (d + Math.imul(a, b)) | 0;
    a ^= a >>> 16; b ^= b >>> 16; d ^= d >>> 16;
    a = (a + Math.imul(b, d)) | 0; b = (b + Math.imul(d, a)) | 0; d = (d + Math.imul(a, b)) | 0;
    const t = ((a ^ d) & 0xFFFF) * (6.2831853 / 65536); v.push(Math.cos(t) * (f - ox) + Math.sin(t) * (g - oy));
  }
  return lerp(lerp(v[0], v[1], fade(f)), lerp(v[2], v[3], fade(f)), fade(g)) * 1.5;
};
const height = (x, z) => {  // exact on gentle ground; on faces steeper than about 30 degrees the rock relief is left out
  let px = (x + HALF) * 2 / 19, pz = (z + HALF) * 2 / 19, s = 0, a = 0.5;
  for (let i = 0; i < 4; ++i, a *= 0.5) { s += a * gpuNoise(px, pz, 340 + i); px = px * 2.03 + 17.3; pz = pz * 2.03 + 17.3; }
  return spline(x, z) + 0.22 * s;
};
const slope = (x, z) => Math.hypot(spline(x + 2, z) - spline(x - 2, z), spline(x, z + 2) - spline(x, z - 2)) / 4;

function png(file, w, h, channels, bits, rows) {
  const crcs = Array.from({ length: 256 }, (_, n) => { for (let k = 0; k < 8; ++k) n = n & 1 ? 0xEDB88320 ^ (n >>> 1) : n >>> 1; return n >>> 0; });
  const chunk = (type, data) => { const b = Buffer.concat([Buffer.from(type), data]), o = Buffer.alloc(b.length + 8); let c = 0xFFFFFFFF; for (const v of b) c = crcs[(c ^ v) & 255] ^ (c >>> 8); o.writeUInt32BE(data.length, 0); b.copy(o, 4); o.writeUInt32BE((c ^ 0xFFFFFFFF) >>> 0, b.length + 4); return o; };
  const stride = w * channels * bits / 8, raw = Buffer.alloc((stride + 1) * h), bpp = channels * bits / 8;
  for (let j = 0; j < h; ++j) { const o = j * (stride + 1); raw[o] = 1; for (let i = 0; i < stride; ++i) raw[o + 1 + i] = rows[j * stride + i] - (i >= bpp ? rows[j * stride + i - bpp] : 0); }
  const head = Buffer.alloc(13); head.writeUInt32BE(w, 0); head.writeUInt32BE(h, 4); head[8] = bits; head[9] = channels === 1 ? 0 : 6;
  fs.writeFileSync(file, Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', head), chunk('IDAT', zlib.deflateSync(raw, { level: 9 })), chunk('IEND', Buffer.alloc(0))]));
}
function writeMaps() {
  const h = Buffer.alloc(N * N * 2);
  for (let k = 0; k < N * N; ++k) { const v = Math.round(H[k] / TOP * 65535); h.writeUInt16BE(v, k * 2); H[k] = v / 65535 * TOP; }
  png(ROOT + HOME + 'Height.png', N, N, 1, 16, h);
  const n = 1025, s = SIZE / (n - 1), l = Buffer.alloc(n * n * 4);
  for (let j = 0; j < n; ++j) for (let i = 0; i < n; ++i) {  // red rock, green dirt, blue snow; alpha: how much this picture decides
    const x = i * s - HALF, z = j * s - HALF, away = Math.abs(x - riverX(z)) - riverHalf(z), k = (j * n + i) * 4;
    const shore = 1 - smooth(0.5, 7 + 5 * noise(x / 16, z / 16), away), yard = 0.85 * (1 - smooth(VILLAGE.r * 0.1, VILLAGE.r * 0.7, Math.hypot(x - VILLAGE.x, z - VILLAGE.z) + 26 * fbm(x / 22, z / 22)));
    const a = Math.max(shore, yard); l[k + 1] = 255 * a; l[k + 3] = 255 * smooth(0, 0.15, a);
  }
  png(ROOT + HOME + 'Layers.png', n, n, 4, 8, l);
}

// ---- entities -------------------------------------------------------------------------------------------------------------
let uid = 0xa11e0000;
const r3 = a => a.map(v => +v.toFixed(4));
const entity = (name, components, children = []) => ({ name, uuid: (uid++).toString(16).padStart(16, '0'), components, children });
const place = (p, q, s) => ({ position: r3(p), ...(q ? { rotation: q.map(v => +v.toFixed(6)) } : {}), ...(s && s !== 1 ? { scale: Array.isArray(s) ? r3(s) : [s, s, s] } : {}) });
const mul = (a, b) => [a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0], a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]];
const turn = (yaw, pitch = 0, roll = 0) => { const h = Math.PI / 360, a = yaw * h, b = pitch * h, c = roll * h; return mul(mul([0, Math.sin(a), 0, Math.cos(a)], [Math.sin(b), 0, 0, Math.cos(b)]), [0, 0, Math.sin(c), Math.cos(c)]); };
const files = {}, open = id => files[id] ??= JSON.parse(fs.readFileSync(ROOT + LIB + id + '/' + id + '.gltf'));
const scene = [], group = (name, list, components = {}) => { const e = entity(name, { Transform: {}, ...components }, list); scene.push(e); return e; };
group.quiet = (name, list) => entity(name, { Transform: {} }, list);

const started = Date.now();
makeLand(); writeMaps();
console.log('land', ((Date.now() - started) / 1000).toFixed(1), 's; heights', Math.min(...[0, 1, 2, 3].map(q => H[q * N])).toFixed(0), '..', H.reduce((a, b) => Math.max(a, b), 0).toFixed(0));

// ---- the ground's materials ----
const LAYERS = { lushGrass: 'forrest_ground_01', dryGrass: 'leafy_grass', moss: 'forest_leaves_02', litter: 'forest_leaves_03', crackedRock: 'rock_boulder_dry', layeredRock: 'dark_rock_02', scree: 'gray_rocks', lichenRock: 'aerial_rocks_02',
  soil: 'forest_ground_04', pebbles: 'rocks_ground_01', mud: 'mud_forest', sand: 'coast_sand_01', track: 'dirt', gravel: 'gravel_floor', cobbles: 'mossy_cobblestone', asphalt: 'worn_asphalt' };
const EXTRA = ['thatch_roof_angled', 'wooden_rough_planks', 'concrete_moss', 'cracked_concrete_wall', 'pine_bark', 'fabric_pattern_05', 'hessian_230'], grounds = [...Object.values(LAYERS), ...EXTRA];
fs.writeFileSync(ROOT + HOME + 'Grounds.gltf', JSON.stringify({
  asset: { version: '2.0', generator: 'Tools/samples/make_valley.js' },
  materials: grounds.map((t, i) => ({ name: t, normalTexture: { index: i * 3 + 1 }, pbrMetallicRoughness: { metallicFactor: 0, baseColorTexture: { index: i * 3 }, metallicRoughnessTexture: { index: i * 3 + 2 } } })),
  textures: grounds.flatMap((_, i) => [0, 1, 2].map(k => ({ source: i * 3 + k }))), images: grounds.flatMap(t => ['diff', 'nor_gl', 'arm'].map(m => ({ uri: `../External/PolyHaven/${t}/${t}_${m}_2k.jpg` }))),
}));
const ground = t => `${HOME}Grounds.gltf#material${grounds.indexOf(t)}`;
const TINT = { forrest_ground_01: [0.5, 0.72, 0.34], leafy_grass: [0.62, 0.72, 0.4], forest_leaves_02: [0.8, 1, 0.6], rock_boulder_dry: [0.5, 0.52, 0.54], dark_rock_02: [2.2, 2.2, 2.2], aerial_rocks_02: [0.8, 0.85, 0.75], wooden_rough_planks: [0.8, 0.62, 0.5], thatch_roof_angled: [1.35, 1.1, 0.72], pine_bark: [1.2, 1.05, 0.9], fabric_pattern_05: [0.62, 0.2, 0.13], cracked_concrete_wall: [0.85, 0.83, 0.78] };
const materials = grounds.map(t => ({ path: ground(t), data: { ...(TINT[t] ? { baseColor: TINT[t] } : {}), ...(fs.existsSync(`${ROOT}${LIB}${t}/${t}_disp_2k.jpg`) ? { heightTexture: `${LIB}${t}/${t}_disp_2k.jpg#linear` } : {}) } }));

// ---- sky, sun, camera, land, river ----
const EYE = [-22, 0, -165]; EYE[1] = height(EYE[0], EYE[2]) + 2.1;
scene.push(entity('Environment', { Transform: {}, Environment: { cloudCoverage: 0.38, cirrusCoverage: 0.35, exposure: 0.55, godRayDensity: 0.0025, fogDensityV: 0.0007, fogBase: water(0), mie: 1, shadowDistance: 300 } }));
scene.push(entity('Sun', { Transform: place([0, 40, 0], turn(222, 24)), Light: { type: 0, color: [1, 0.87, 0.7], intensity: 7, castShadows: true } }));
scene.push(entity('Camera', { Transform: place(EYE, turn(8, 0)), Camera: { fov: 58, primary: true, far: 9000 } }));
scene.push(entity('Land', { Transform: {}, LargeTerrain: { size: 1, seed: SEED, maxHeight: TOP, erosion: 0, detail: 1, snowLine: 560, heightmap: HOME + 'Height.png', layerMap: HOME + 'Layers.png', snowDepth: 0.2 },
  GroundTextures: Object.fromEntries(Object.entries(LAYERS).map(([k, t]) => [k, ground(t)])) }));
const knots = [];
for (let z = 1500; z >= -2040; z -= Math.abs(z - FALL) < 30 ? 100 : 40) { if (Math.abs(z - FALL) < 28) continue; knots.push(z); }
knots.push(FALL + 14, FALL + 3.4, FALL - 3.4, FALL - 14);
knots.sort((a, b) => b - a);
scene.push(entity('River', { Transform: {}, River: { width: 20, depth: 1.4, speed: 1.6, absorption: [0.62, 0.34, 0.4], crestGlow: 0.35 } }, knots.map((z, i) => entity('Point ' + (i + 1), { Transform: { ...place([riverX(z), water(z), z]), scale: [+(riverHalf(z) * 2.25 / 20).toFixed(3), 1, 1] } }))));

// ---- forest, undergrowth, meadow: the biome's species ----
const species = [];
const grow = (id, variant, layer, spacing, density, more) => {
  const g = open(id), n = g.nodes.find(n => n.name === `${id}_${variant}` || n.name === `${id}_${variant}_LOD0`), file = `${LIB}${id}/${id}.gltf`;
  if (!n) throw new Error(`${id}: no ${variant}`);
  const parts = g.meshes[n.mesh].primitives.map((p, k) => ({ k, m: p.material, t: g.accessors[p.indices].count, bark: /bark|trunk|branch(?!.*dead)/.test(g.materials[p.material].name) && !/dead/.test(g.materials[p.material].name) }));
  parts.sort((a, b) => (b.bark - a.bark) || (/trunk/.test(g.materials[b.m].name) - /trunk/.test(g.materials[a.m].name)));  // the trunk first
  const c = { layer, spacing, density, ...more };
  parts.slice(0, 4).forEach((p, i) => { const e = i ? i + 1 : ''; c['mesh' + e] = `${file}#mesh${n.mesh}/${p.k}`; c['material' + e] = `${file}#material${p.m}`; });
  species.push(entity(`${id} ${variant}`, { Transform: {}, BiomeSpecies: c }));
};
const L = 0, M = 1, S = 2;  // large, medium, small
const TREE = { tree: true, grass: 1, dirt: 0, rock: 0, snow: 0.1, maxSlopeDegrees: 38, minScale: 0.85, maxScale: 1.45, windStrength: 0.6, cullDistance: 4000, sink: 0.12 };
grow('fir_tree_01', 'b', L, 5.2, 0.75, { ...TREE, clusterSize: 128, clustering: 0.7 });
grow('fir_tree_01', 'a', L, 5.2, 0.5, { ...TREE, clusterSize: 160, clustering: 0.75 });
grow('fir_tree_01', 'c', L, 5.2, 0.12, { ...TREE, clusterSize: 128, clustering: 0.75 });
grow('pine_tree_01', 'c', L, 5.2, 0.3, { ...TREE, clusterSize: 192, clustering: 0.85, minMoisture: 0, maxMoisture: 0.7 });
grow('fir_sapling_medium', 'a', L, 5.2, 0.35, { ...TREE, clusterSize: 64, clustering: 0.6, minScale: 0.7, maxScale: 1.2 });
const twig = (id, material, baseColor) => materials.push({ path: `${LIB}${id}/${id}.gltf#material${material}`, data: { baseColor } });
twig('pine_tree_01', 2, [0.9, 1.15, 0.7]);
for (const id of ['fir_tree_01', 'fir_sapling_medium', 'searsia_lucida', 'searsia_burchellii', 'shrub_02']) open(id).materials.forEach((m, i) => { if (!/bark|trunk|branch/.test(m.name)) twig(id, i, [0.68, 0.92, 0.66]); });
grow('fir_sapling_medium', 'c', M, 3.4, 0.16, { ...TREE, clusterSize: 64, clustering: 0.75, minScale: 0.6, maxScale: 1.2, cullDistance: 1500 });
const ROCK = { inWater: true, grass: 0.1, rock: 1, dirt: 0.55, snow: 0.4, maxSlopeDegrees: 50, alignToNormal: 0.8, windStrength: 0, clusterSize: 64, clustering: 0.55, cullDistance: 2000 };
grow('rock_moss_set_01', 'rock01', M, 3.4, 0.1, { ...ROCK, minScale: 0.5, maxScale: 1.8, sink: 0.2 });
grow('rock_moss_set_01', 'rock04', M, 3.4, 0.1, { ...ROCK, minScale: 0.5, maxScale: 1.9, sink: 0.2 });
grow('rock_moss_set_02', 'rock11', M, 3.4, 0.1, { ...ROCK, minScale: 0.5, maxScale: 1.6, sink: 0.15 });
const BUSH = { grass: 1, dirt: 0, rock: 0, snow: 0, maxSlopeDegrees: 34, minScale: 0.7, maxScale: 1.4, windStrength: 0.5, clusterSize: 32, clustering: 0.7, cullDistance: 600, sink: 0.05 };
grow('shrub_02', 'a', M, 3.4, 0.22, BUSH); grow('shrub_02', 'c', M, 3.4, 0.2, BUSH); grow('searsia_lucida', 'a', M, 3.4, 0.3, BUSH); grow('searsia_burchellii', 'medium', M, 3.4, 0.3, BUSH);
const SMALL = { grass: 1, dirt: 0.15, rock: 0, snow: 0, maxSlopeDegrees: 35, minScale: 0.9, maxScale: 1.9, windStrength: 0.6, clustering: 0.75, clusterSize: 16, cullDistance: 70, impostor: false, castShadows: false, sink: 0.01, alignToNormal: 0.6 };
grow('fern_02', 'b', S, 1.5, 0.5, { ...SMALL, minMoisture: 0.35, clusterSize: 24 }); grow('fern_02', 'c', S, 1.5, 0.4, { ...SMALL, minMoisture: 0.35, clusterSize: 24 });
grow('periwinkle_plant', '01', S, 1.5, 0.3, SMALL); grow('nettle_plant', 'tall_a', S, 1.5, 0.3, { ...SMALL, minScale: 1.6, maxScale: 3 });
grow('flower_heliophila', 'medium', S, 1.5, 0.35, { ...SMALL, clusterSize: 32, clustering: 0.85 }); grow('flower_ursinia', 'a', S, 1.5, 0.4, { ...SMALL, clusterSize: 32, clustering: 0.85 });
grow('celandine_01', 'a', S, 1.5, 0.35, SMALL); grow('grass_medium_02', 'e', S, 1.5, 0.6, { ...SMALL, minScale: 1, maxScale: 2.2 });
group('Plants', species);
const clear = (name, x, z, r) => entity(name, { Transform: place([x, height(x, z), z]), BiomeClearing: { radius: r } });
group('Clearings', [clear('Village', VILLAGE.x, VILLAGE.z, 52), clear('View', EYE[0], EYE[2] + 14, 17), clear('Meadow South', -3, -140, 18), clear('Meadow', 14, -122, 22), clear('Pasture', 36, -120, 23), clear('Landing', 45, -84, 13), clear('Far Landing', 2, -76, 9), clear('Landing West', 6, -94, 13)]);
scene.push(entity('Meadow', { Transform: {}, Grass: { material: 'builtin://material/Grass Blades', density: 1, height: 0.5, width: 0.011, reach: 130, tipColor: [0.17, 0.25, 0.085], baseColor: [0.045, 0.085, 0.024] } }));

// ---- pictures and effects of what is in the air, drawn here ---------------------------------------------------------------------
const inside = (p, poly) => { let c = false; for (let i = 0, j = poly.length - 1; i < poly.length; j = i++) { const [ax, ay] = poly[i], [bx, by] = poly[j]; if (ay > p[1] !== by > p[1] && p[0] < (bx - ax) * (p[1] - ay) / (by - ay) + ax) c = !c; } return c; };
const edge = (p, poly) => { let d = 9; for (let i = 0, j = poly.length - 1; i < poly.length; j = i++) { const a = poly[j], b = poly[i], ux = b[0] - a[0], uy = b[1] - a[1], t = clamp(((p[0] - a[0]) * ux + (p[1] - a[1]) * uy) / (ux * ux + uy * uy)); d = Math.min(d, Math.hypot(p[0] - a[0] - ux * t, p[1] - a[1] - uy * t)); } return d; };
const rounded = poly => poly.flatMap((b, i) => { const a = poly[(i + poly.length - 1) % poly.length], c = poly[(i + 1) % poly.length], d = poly[(i + 2) % poly.length]; return [0, 0.25, 0.5, 0.75].map(k => [0, 1].map(e => b[e] + 0.5 * k * (c[e] - a[e] + k * (2 * a[e] - 5 * b[e] + 4 * c[e] - d[e] + k * (3 * (b[e] - c[e]) + d[e] - a[e]))))); });
function sheet(name, cells, size, paint) {  // paint(frame, x, y) in -1..1, y up: [r, g, b, a]; 3 x 3 samples a texel, colours kept under the clear parts
  const n = cells * size, out = Buffer.alloc(n * n * 4);
  for (let j = 0; j < n; ++j) for (let i = 0; i < n; ++i) { const f = Math.floor(j / size) * cells + Math.floor(i / size), c = [0, 0, 0, 0]; let rgb = [0.3, 0.3, 0.3];
    for (let q = 0; q < 9; ++q) { const x = ((i % size) + (q % 3 + 0.5) / 3) / size * 2 - 1, y = 1 - ((j % size) + (Math.floor(q / 3) + 0.5) / 3) / size * 2, v = paint(f, x, y); for (let k = 0; k < 3; ++k) c[k] += v[k] * v[3]; c[3] += v[3]; }
    if (c[3] > 0) rgb = c.slice(0, 3).map(v => v / c[3]); for (let k = 0; k < 3; ++k) out[(j * n + i) * 4 + k] = 255 * clamp(rgb[k]); out[(j * n + i) * 4 + 3] = 255 * c[3] / 9; }
  png(ROOT + HOME + name, n, n, 4, 8, out);
}
const TAU = Math.PI * 2, none = [0, 0, 0, 0];
const FORE = rounded([[0.03, 0.12], [0.3, 0.42], [0.66, 0.74], [0.9, 0.72], [0.88, 0.48], [0.7, 0.16], [0.36, 0.0], [0.04, 0.0]]), HIND = rounded([[0.04, 0.05], [0.4, 0.06], [0.68, -0.08], [0.7, -0.32], [0.5, -0.58], [0.28, -0.62], [0.1, -0.36]]);
sheet('Butterfly.png', 4, 128, (f, x, y) => {  // white wings with dark borders, to be tinted; a beat of the wings in 16 pictures
  if (((x / 0.045) ** 2 + ((y - 0.02) / 0.3) ** 2) < 1 || Math.hypot(x, y - 0.33) < 0.05) return [0.05, 0.04, 0.035, 1];
  if (y > 0.33 && y < 0.62 && Math.abs(Math.abs(x) - (y - 0.33) * 0.45 - 0.01) < 0.011) return [0.05, 0.04, 0.035, 1];
  const open = Math.cos(1.28 * (0.5 - 0.5 * Math.cos(f / 16 * TAU))), p = [Math.abs(x) / open, y - 0.12 * (1 - open)];
  for (const wing of [FORE, HIND]) if (inside(p, wing)) { const d = edge(p, wing), a = Math.atan2(p[1], p[0]), r = Math.hypot(...p), shade = 0.72 + 0.28 * open; if (d < 0.085) return [...(Math.hypot((a * 11 % 1 + 1) % 1 - 0.5, (d - 0.045) * 14) < 0.32 ? [0.9, 0.88, 0.82] : [0.045, 0.035, 0.03]).map(v => v * shade), 1]; if (Math.abs(((a * 3.2 + 9) % 1) - 0.5) < 0.035 / Math.max(r, 0.15) * 0.45) return [0.08, 0.05, 0.03, 1]; const g = (0.78 + 0.22 * Math.min(1, r / 0.5)) * shade; return [g, g, g, 1]; }
  return none;
});
const WING = rounded([[0.05, 0.22], [0.36, 0.34], [0.7, 0.22], [0.98, -0.08], [0.74, 0.0], [0.42, 0.02], [0.05, -0.12]]), TAIL = [[0, -0.3], [0.13, -0.66], [0, -0.6], [-0.13, -0.66]];
sheet('Bird.png', 4, 128, (f, x, y) => {
  const w = f < 12 ? Math.sin(f / 12 * TAU) : 0.12 * Math.sin((f - 12) / 4 * Math.PI), open = 1 - 0.5 * Math.abs(w), p = [Math.abs(x) / open, y + 0.22 * w * Math.abs(x)], dark = 0.1 + 0.05 * w;
  if (((x / 0.085) ** 2 + (y / 0.36) ** 2) < 1 || Math.hypot(x, y - 0.33) < 0.07 || inside([x, y], TAIL)) return [0.17, 0.15, 0.13, 1];
  return inside(p, WING) ? (edge(p, WING) < 0.035 || p[0] > 0.75 ? [dark * 0.6, dark * 0.55, dark * 0.5, 1] : [dark + 0.08, dark + 0.065, dark + 0.05, 1]) : none;
});
const LEAF = rounded([[0, 0.85], [0.3, 0.5], [0.42, 0.05], [0.24, -0.45], [0, -0.7], [-0.24, -0.45], [-0.42, 0.05], [-0.3, 0.5]]);
sheet('Leaf.png', 4, 64, (f, x, y) => { const k = Math.cos(f / 16 * TAU), p = [x / (Math.abs(k) * 0.92 + 0.08), y]; if (Math.abs(x) < 0.025 && y < -0.6 && y > -0.95) return [0.3, 0.2, 0.1, 1]; if (!inside(p, LEAF)) return none; const vein = Math.abs(p[0]) < 0.03 || Math.abs(((p[1] - Math.abs(p[0]) * 0.8) * 5 % 1 + 1) % 1 - 0.5) < 0.06, s = (k > 0 ? 1 : 0.7) * (vein ? 0.7 : 0.95 + 0.05 * p[0]); return [s, s, s, 1]; });

const fade = { curve: [[0, 0], [0.06, 1], [0.94, 1], [1, 0]] };
const layer = (name, most, blocks) => ({ name, on: true, most, blocks: blocks.map(([block, v]) => ({ block, ...v })) });
const save = (name, prewarm, range, layers) => fs.writeFileSync(ROOT + HOME + name + '.achfx', JSON.stringify({ format: 'AcheronEffect', version: 1, duration: 4, loops: true, prewarm, range, parameters: [], layers }, null, 1) + '\n');
const picture = (texture, frames, n = 4) => ['sprite', { blend: 'Smoke', lit: true, texture: texture ? HOME ? `Content/Valley/${texture}` : '' : '', columns: n, rows: n, frames }];
const flutter = (name, perSecond, colour, size) => layer(name, 160, [['rate', { perSecond }], ['life', { seconds: { random: [9, 16] } }], ['size', { metres: { random: size } }], ['box', { size: [22, 1.6, 22] }], ['push', { speed: { random: [[-1, 0, -1], [1, 0.4, 1]] } }],
  ['noise', { strength: 6.5, detail: 0.45, change: 0.8 }], ['movecode', { code: 'const float r = FxRandom(p.seed, 4u); force.y += sin(p.age * (7.0 + 3.0 * r) + r * 6.28) * 7.0 + (fx.at.y + 0.1 + 1.5 * r - p.position.y) * 3.0;' }], ['drag', { amount: 1.6 }], ['limit', { most: 1.7 }],
  picture('Butterfly.png', 150), ['colour', { is: colour }], ['opacity', { is: fade }], ['stretch', { seconds: 0.0005 }]]);
save('Butterflies', 10, 90, [flutter('Orange', 3.2, [1, 0.34, 0.05], [0.035, 0.05]), flutter('Blue', 1.6, [0.2, 0.42, 0.95], [0.028, 0.04]), flutter('Pale', 2.2, [0.95, 0.9, 0.62], [0.026, 0.036])]);
save('Birds', 60, 900, [layer('Birds', 64, [['rate', { perSecond: 0.24 }], ['life', { seconds: { random: [90, 140] } }], ['size', { metres: { random: [0.42, 0.62] } }], ['sphere', { radius: 45, shell: 0 }],
  ['movecode', { code: 'const float a = FxRandom(p.seed, 5u), b = FxRandom(p.seed, 6u); const float2 d = p.position.xz - fx.at.xz - 14.0 * float2(sin(fx.time * 0.11), cos(fx.time * 0.13)); const float r = length(d) + 0.001; const float2 v = float2(-d.y, d.x) / r * (8.0 + 2.5 * a) - d / r * clamp((r - 26.0 - 34.0 * b) * 0.5, -5.0, 5.0); force.xz += (v - p.velocity.xz) * 1.1; force.y += (fx.at.y + 20.0 * (a - 0.5) + 3.0 * sin(fx.time * 0.35 + b * 6.28) - p.position.y) * 0.35 - p.velocity.y * 0.9;' }],
  picture('Bird.png', 34), ['opacity', { is: fade }], ['stretch', { seconds: 0.0005 }]])]);
save('Pollen', 8, 70, [layer('Pollen', 1400, [['rate', { perSecond: 95 }], ['life', { seconds: { random: [7, 12] } }], ['size', { metres: { random: [0.003, 0.007] } }], ['box', { size: [38, 6, 38] }], ['noise', { strength: 0.5, detail: 0.5, change: 0.5 }], ['drag', { amount: 0.8 }], ['wind', { catches: 0.12 }],
  ['sprite', { blend: 'Glow', lit: true, texture: '', columns: 1, rows: 1, frames: 0 }], ['colour', { is: [1, 0.86, 0.55] }], ['brightness', { is: 0.9 }], ['opacity', { is: { curve: [[0, 0], [0.2, 1], [0.8, 1], [1, 0]] } }], ['flicker', { amount: 0.4, speed: 2 }]])]);
save('Leaves', 8, 120, [layer('Leaves', 300, [['rate', { perSecond: 9 }], ['life', { seconds: { random: [9, 14] } }], ['size', { metres: { random: [0.03, 0.055] } }], ['box', { size: [30, 3, 30] }], ['gravity', { pull: [0, -1.3, 0] }], ['noise', { strength: 2.4, detail: 0.5, change: 0.7 }], ['drag', { amount: 1.3 }], ['wind', { catches: 0.35 }], ['collide', { bounce: 0.05, friction: 0.9, ends: 0, thickness: 0.4 }],
  picture('Leaf.png', 15), ['colour', { is: [0.62, 0.4, 0.1] }], ['opacity', { is: fade }], ['turn', { start: { random: [0, 360] }, speed: { random: [-120, 120] } }]])]);

// ---- helpers for placed things --------------------------------------------------------------------------------------------
const isPiece = (id, n, piece) => [`${id}_${piece}`, `${id}_${piece}_LOD0`, piece].includes(n.name);
const firstOf = (id, i) => { const l = open(id).scenes[0].nodes.map(n => open(id).nodes[n].name.replace(id + '_', '').replace('_LOD0', '')); return l[i % l.length]; };
const facing = (nx, nz) => Math.atan2(-nx, -nz) * 180 / Math.PI;  // the yaw that shows a front (-z) towards (nx, nz)
const turned = (x, z, yaw) => { const a = yaw * Math.PI / 180, c = Math.cos(a), s = Math.sin(a); return [x * c + z * s, -x * s + z * c]; };
// A model, or with `only` some of its pieces moved to the origin; `skip` leaves out primitives by the name of their material.
function model(id, name, p, q, s, only, skip = /_glass/) {
  const g = open(id), file = `${LIB}${id}/${id}.gltf`;
  const node = (i, top) => {
    const n = g.nodes[i], t = top && only ? [0, 0, 0] : n.translation || [0, 0, 0], o = top && only ? undefined : n.rotation;
    const c = { Transform: place([t[0], t[1], -t[2]], o && [-o[0], -o[1], o[2], o[3]], n.scale && n.scale[0]) }, kids = (n.children || []).map(k => node(k, false));
    if (n.mesh !== undefined) {
      const of = k => ({ mesh: `${file}#mesh${n.mesh}/${k}`, material: `${file}#material${g.meshes[n.mesh].primitives[k].material}` }), ks = g.meshes[n.mesh].primitives.map((_, k) => k).filter(k => !skip.test(g.materials[g.meshes[n.mesh].primitives[k].material].name));
      if (ks.length === 1) c.MeshRenderer = of(ks[0]); else for (const k of ks) kids.push(entity(`${n.name} ${k}`, { Transform: {}, MeshRenderer: of(k) }));
    }
    return entity(n.name, c, kids);
  };
  const roots = g.scenes[0].nodes.filter(i => !only || only.some(w => isPiece(id, g.nodes[i], w)));
  if (!roots.length) throw new Error(`${id}: no piece ${only}`);
  const list = roots.map(i => node(i, true));
  if (list.length === 1 && only) { const e = list[0]; e.components.Transform = place(p, q, s); e.name = name; return e; }
  return entity(name, { Transform: place(p, q, s) }, list);
}
const onGround = (id, x, z, yaw, s = 1, sink = 0, only, pitch = 0, roll = 0) => model(id, id, [x, height(x, z) - sink, z], turn(yaw, pitch, roll), s, only);
const block = (name, p, q, size, material, more = {}, holes = []) => entity(name, { Transform: place(p, q), Block: { shape: 0, size: r3(size), tile: 2, ...more }, MeshRenderer: { material: ground(material) } },
  holes.map(([x, y, w, h]) => entity('Opening', { Transform: place([x, y, 0]), BlockOpening: { width: w, height: h } })));
const lamp = (name, p, color, intensity, range, shadows = false) => entity(name, { Transform: place(p), Light: { type: 1, color, intensity, range, castShadows: shadows } });
const effect = (name, p, file, scale = 1, more = {}) => entity(name, { Transform: place(p), Effect: { effect: `Content/${file}.achfx`, scale, ...more } });
const skinned = (file, name, clip, transform, more = {}, rate = 1) => { const g = files[file] ??= JSON.parse(fs.readFileSync(ROOT + file));
  return entity(name, { Transform: transform, ...more }, g.meshes[0].primitives.map(p => entity(`${name} ${g.materials[p.material].name}`, { Transform: {}, MeshRenderer: { mesh: `${file}#mesh0/${g.meshes[0].primitives.indexOf(p)}`, material: `${file}#material${p.material}` }, SkinnedMesh: { skeleton: `${file}#skin0`, clip: `${file}#anim${clip}`, useAnimGraph: false, playing: true, playRate: rate } }))); };
// What walks: a curve on the ground, and followers whose fronts look ahead.
const curve = (name, points, closed, y = height) => entity(name, { Transform: {}, Spline: { closed } }, points.map(([x, z], i) => entity('Point ' + (i + 1), { Transform: place([x, y(x, z), z]), SplinePoint: {} })));
const follow = (path, name, speed, distance, child, offset = [0, 0, 0]) => entity(name, { Transform: place([path.children[0].components.Transform.position[0], path.children[0].components.Transform.position[1], path.children[0].components.Transform.position[2]]), SplineFollower: { spline: path.uuid, speed, distance, atEnd: 1, upright: true, offset } }, [child]);
const road = (name, surface, width, points, more = {}) => entity(name, { Transform: {}, Road: { surface, width, ...more } }, points.map(([x, z], i) => entity('Point ' + (i + 1), { Transform: place([x, height(x, z), z]) })));

// ---- the ruins: a street of brick houses, their walls broken at the top ------------------------------------------------------
const STREET = 14, sd = turned(0, 1, STREET), sr = turned(1, 0, STREET);  // along, to the right
const inTown = (along, right) => [RUINS.x + sd[0] * along + sr[0] * right, RUINS.z + sd[1] * along + sr[1] * right];
const KITS = { modular_factory_facade: { plain: 'wall_standard_standard_01', doors: ['door_centered_large_01', 'door_centered_small_01'], windows: { centered_large_01: [1.5, 0.6, 2.16, 1.72], centered_large_02: [1.5, 0.5, 2.0, 1.6], centered_medium_01: [1.5, 0.6, 1.5, 1.72], tall_large_01: [1.5, 1.05, 2.6, 1.9] }, crown: ['cornice01_standard_standard_01'], base: 'base_standard_standard_01' },
  modular_urban_apartments_facade: { plain: 'wall_standard_standard_01', doors: ['door_centered_large_01', 'door_centered_small_01'], windows: { centered_large_01: 0, centered_double_01: 0, centered_small_01: 0 }, crown: ['cornice_standard_standard_01'], base: 'dado_standard_standard_01' } };
const has = (id, piece) => open(id).nodes.some(n => isPiece(id, n, piece));
const opening = (id, piece) => {  // of a window or door, from its own frame: [middle from the piece's left end, sill, width, height]
  const g = open(id), n = g.nodes.find(n => isPiece(id, n, piece)), lo = [9, 9], hi = [-9, -9];
  for (const p of g.meshes[n.mesh].primitives) { const a = g.accessors[p.attributes.POSITION]; for (let k = 0; k < 2; ++k) { lo[k] = Math.min(lo[k], a.min[k]); hi[k] = Math.max(hi[k], a.max[k]); } }
  return [(lo[0] + hi[0]) / 2, Math.max(0, lo[1]), Math.min(2.8, hi[0] - lo[0] - 0.02), Math.min(2.9, hi[1]) - Math.max(0, lo[1]) - 0.02];
};
const THICK = 0.28;
function house(name, id, along, side, wide, deep, floors, ruin) {
  const kit = KITS[id], names = Object.keys(kit.windows).filter(w => has(id, 'window_' + w) && has(id, 'wall_window_' + w)), style = Array.from({ length: floors }, () => pick(names)), parts = [];
  const yaw = STREET + (side > 0 ? 90 : -90), W = wide * 3, D = deep * 3, [ox, oz] = turned(W / 2, 0, yaw), [cx, cz] = inTown(along, side * 7.6), x0 = cx - ox, z0 = cz - oz;
  const [mx, mz] = turned(W / 2, D / 2, yaw), base = Math.min(height(x0, z0), height(cx + ox, cz + oz), height(x0 + mx, z0 + mz)) - 0.05, wave = rnd() * 40;
  const top = (u, v) => clamp(Math.round(floors - ruin * Math.max(0, 1.5 * noise(u * 0.31 + wave, v * 0.31) + 0.75 * noise(u * 0.9 + wave, v * 0.9 + 7) + 0.35)), 1, floors);
  const wall = (x, z, turnBy, u, v, front) => {
    const high = top(u, v);
    for (let f = 0; f < high; ++f) {
      if (f > 0 && rnd() < 0.05 * ruin) continue;
      const door = f === 0 && front && rnd() < 0.3, window = !door && (front || rnd() < 0.4), w = style[f], piece = door ? pick(kit.doors) : window ? 'window_' + w : null, q = turn(turnBy), at = [x, f * 3, z];
      parts.push(model(id, 'Wall', at, q, 1, [piece ? 'wall_' + piece : kit.plain]));
      const [bx, bz] = turned(-1.5, THICK / 2 + 0.012, turnBy);
      let hole = [];
      if (piece && has(id, piece)) { const o = opening(id, piece); hole = [[o[0] + 1.5, o[1], o[2], o[3]]]; if (!door && rnd() < 0.8 - 0.3 * ruin * 0.3) parts.push(model(id, 'Frame', at, q, 1, [piece])); }
      parts.push(block('Inner Wall', [x + bx, f * 3, z + bz], q, [3, 3, THICK], 'cracked_concrete_wall', { tile: 3 }, hole));
      if (f === 0 && !door) parts.push(model(id, 'Base', at, q, 1, [kit.base]));
      if (f === floors - 1) parts.push(model(id, 'Cornice', [x, f * 3 + 2.86, z], q, 1, kit.crown));
    }
  };
  for (let i = 0; i < wide; ++i) { wall(3 * (i + 1), 0, 0, i, 0, true); wall(3 * i, D, 180, i, deep, false); }
  for (let j = 0; j < deep; ++j) { wall(0, 3 * j, 90, 0, j, false); wall(W, 3 * (j + 1), -90, wide, j, false); }
  for (let i = 0; i < wide; ++i) for (let j = 0; j < deep; ++j) { const high = Math.min(top(i, 0), top(i, deep), top(0, j), top(wide, j)); for (let f = 1; f <= high; ++f) if (rnd() > 0.13 * ruin) parts.push(block('Floor', [3 * i + 1.5, f * 3 - 0.24, 3 * j + 1.5], null, [3, 0.24, 3], 'cracked_concrete_wall', { tile: 3 })); else if (rnd() < 0.6) parts.push(block('Hanging Floor', [3 * i + 1.5, f * 3 - 1.3, 3 * j + 1.5], turn(0, between(22, 40)), [2.8, 0.22, 3], 'cracked_concrete_wall', { tile: 3 })); }
  // what grows on it, and what fell off it
  const green = [], put = (gid, x, y, z, s, only, sink = 0) => green.push(model(gid, 'Overgrowth', [x, y - sink, z], turn(between(0, 360)), s, only));
  for (let i = 0; i < wide * deep; ++i) { const a = Math.floor(rnd() * wide), b = Math.floor(rnd() * deep), high = Math.min(top(a, 0), top(a, deep), top(0, b), top(wide, b)); if (rnd() < 0.75) put('shrub_02', 3 * a + between(0.4, 2.6), high * 3, 3 * b + between(0.4, 2.6), between(0.8, 1.7), [pick(['a', 'b', 'c', 'd'])], 0.08); if (rnd() < 0.5) put('searsia_burchellii', 3 * a + between(0.4, 2.6), high * 3, 3 * b + between(0.4, 2.6), between(0.7, 1.3), [pick(['medium', 'small'])], 0.08); }
  for (let i = 0; i < wide * 2; ++i) { const x = between(0, W), out = between(0.2, 1.1); put('fern_02', x, 0.04, -out, between(1, 1.8), [pick(['a', 'b', 'c', 'd'])]); if (rnd() < 0.5) put('searsia_lucida', x, 0, -out, between(0.6, 1.1), [pick(['a', 'b', 'c', 'd', 'e'])], 0.05); }
  for (let i = 0; i < 9 * ruin; ++i) parts.push(block('Rubble', [between(0, W), between(-0.1, 0.25), between(-2.4, 0.6)], turn(between(0, 360), between(-35, 35), between(-30, 30)), [between(0.3, 1.5), between(0.15, 0.4), between(0.3, 1.1)], 'cracked_concrete_wall', { tile: 1.5 }));
  return entity(name, { Transform: place([x0, base, z0], turn(yaw)) }, [entity('Walls', { Transform: {} }, parts), entity('Overgrowth', { Transform: {} }, green)]);
}
const FAB = 'modular_factory_facade', APT = 'modular_urban_apartments_facade', houses = [];
for (const [side, row] of [[-1, [[FAB, 6, 4, 4, 1.5], [APT, 4, 3, 6, 1.3], [FAB, 5, 4, 3, 1.8], [APT, 5, 4, 5, 1.6], [FAB, 7, 4, 5, 1.2]]], [1, [[APT, 5, 4, 5, 1.5], [FAB, 7, 4, 4, 1.3], [APT, 4, 4, 7, 1.7], [FAB, 6, 4, 4, 1.7]]]]) {
  let at = -86 + (side > 0 ? 6 : 0);
  for (const [id, wide, deep, floors, ruin] of row) { houses.push(house('House ' + (houses.length + 1), id, at + wide * 1.5, side, wide, deep, floors, ruin)); at += wide * 3 + pick([0.6, 5, 8]) + 3; }
}
const street = [];
const inStreet = (id, along, right, yaw, s = 1, sink = 0.02, only, pitch, roll) => street.push(onGround(id, ...inTown(along, right), STREET + yaw, s, sink, only, pitch, roll));
for (const [a, r, y] of [[-70, -2.4, 4], [-61, 2.6, 176], [-38, -2.2, -9], [-31, -2.5, 3], [-12, 1.9, 150], [4, 2.8, 182], [22, -2.6, 12], [41, 2.5, 171], [47, -0.4, 74], [68, -2.5, -3]]) inStreet('covered_car', a, r, y, 1, 0.04, undefined, between(-1, 1), between(-2, 2));
for (let i = 0; i < 6; ++i) { inStreet('concrete_road_barrier', -90 + between(-1, 1), -4.2 + i * 1.7, between(-14, 14)); inStreet('concrete_road_barrier_02', 84 + between(-1, 1), -4.2 + i * 1.7, between(-10, 10)); }
for (let i = 0; i < 7; ++i) inStreet('street_lamp_01', -78 + i * 26, i % 2 ? 5 : -5, i % 2 ? 90 : -90, 1.35, 0.1, undefined, i === 3 ? 24 : between(-3, 3), between(-4, 4));
for (let i = 0; i < 22; ++i) inStreet(pick(['old_tyre', 'old_tyre', 'rusted_wheel_rim_01']), between(-80, 80), pick([-1, 1]) * between(3.4, 5.6), between(0, 360), 1, -0.1, undefined, 0, 90);
inStreet('old_military_compressor', -48, 4.5, 80); inStreet('old_military_compressor', 33, -4.6, 260);
for (let i = 0; i < 26; ++i) { const id = pick(['namaqualand_boulder_02', 'namaqualand_boulder_03', 'namaqualand_boulder_04']); inStreet(id, between(-88, 88), pick([-1, 1]) * between(4.6, 7), between(0, 360), between(0.3, 0.9), 0.1, undefined, between(-20, 20), between(-20, 20)); }
for (let i = 0; i < 150; ++i) { const edge = pick([-1, 1]) * (3.2 + 3.4 * Math.sqrt(rnd())), a = between(-90, 90), [id, parts] = pick([['fern_02', 'a b c d'], ['shrub_02', 'a b c d'], ['searsia_lucida', 'a b c d e'], ['periwinkle_plant', '01 02'], ['nettle_plant', 'tall_a']]); inStreet(id, a, edge, between(0, 360), between(0.7, 1.5), 0.03, [pick(parts.split(' ').filter(v => open(id).nodes.some(n => n.name.startsWith(`${id}_${v}`))))]); }
// telegraph poles, each a set of small parts
function pole(which, x, z, yaw, lean) { const id = 'modular_electricity_poles', g = open(id), all = g.scenes[0].nodes.filter(i => g.nodes[i].name.includes(`preset_0${which}_`)), foot = g.nodes[all.find(i => /_pole$/.test(g.nodes[i].name))].translation, file = `${LIB}${id}/${id}.gltf`;
  return entity('Pole', { Transform: place([x, height(x, z) - 0.2, z], turn(yaw, lean, lean / 2), 1.35) }, all.filter(i => !/bolt|nail|ring/.test(g.nodes[i].name)).map(i => { const n = g.nodes[i], t = n.translation.map((v, k) => v - foot[k]), o = n.rotation, m = g.meshes[n.mesh].primitives[0]; return entity(n.name, { Transform: place([t[0], t[1], -t[2]], o && [-o[0], -o[1], o[2], o[3]]), MeshRenderer: { mesh: `${file}#mesh${n.mesh}/0`, material: `${file}#material${m.material}` } }); })); }
for (let i = 0; i < 8; ++i) street.push(pole(1 + i % 3, ...inTown(-92 + i * 26, 5.9), STREET + 90, between(-7, 7)));
group('Ruins', [...houses, group.quiet('Street', street)]);

// ---- the village ------------------------------------------------------------------------------------------------------------
const V = (x, z) => [VILLAGE.x + 0.8 * x, VILLAGE.z + 0.8 * z], village = [], PLANK = 'wooden_rough_planks', LOG = 'pine_bark', CLOTH = 'fabric_pattern_05', SACK = 'hessian_230', THATCH = 'thatch_roof_angled';
function hut(x, z, yaw, w, d, stilts = 0.7) {
  const [gx, gz] = V(x, z), y = height(gx, gz), P = [], wallH = 2.25, t = 0.12, F = stilts;
  for (const u of [-1, 0, 1]) for (const v of [-1, 1]) P.push(block('Post', [u * (w / 2 - 0.1), -0.8, v * (d / 2 - 0.1)], turn(u * 8), [0.26, F + wallH + 0.95, 0.26], LOG, { shape: 4, sides: 12, tile: 0.9 }));
  P.push(block('Floor', [0, F - 0.14, -0.5], null, [w + 0.7, 0.14, d + 1.9], PLANK, { tile: 1.8 }));
  P.push(block('Front', [0, F, -d / 2], null, [w, wallH, t], PLANK, { tile: 1.8 }, [[w * 0.12, 0, 1.05, 1.95], [-w * 0.3, 0.95, 0.7, 0.7]]), block('Back', [0, F, d / 2], null, [w, wallH, t], PLANK, { tile: 1.8 }, [[0, 1, 0.8, 0.6]]));
  for (const s of [-1, 1]) P.push(block('Side', [s * w / 2, F, 0], turn(90), [d, wallH, t], PLANK, { tile: 1.8 }, [[0, 0.95, 0.9, 0.7]]));
  P.push(block('Roof', [0, F + wallH - 0.12, -0.25], null, [w + 1.5, 1.9 + d * 0.16, d + 2.0], THATCH, { shape: 3, tile: 2.6 }), block('Ridge', [0, F + wallH + 1.68 + d * 0.16, -0.25], null, [0.22, 0.2, d + 2.4], PLANK, { tile: 1.2 }));
  for (const s of [-1, 1]) P.push(block('Porch Post', [s * (w / 2 + 0.15), F - 0.8, -d / 2 - 1.25], null, [0.17, wallH + 0.95, 0.17], LOG, { shape: 4, sides: 12, tile: 0.9 }));
  P.push(block('Steps', [w * 0.12, -0.12, -d / 2 - 1.95], turn(180), [1.3, F + 0.1, 1.1], PLANK, { shape: 1, steps: 3, tile: 1.2 }));
  P.push(model('wooden_lantern_01', 'Lantern', [-w / 2 + 0.5, F, -d / 2 - 0.85], turn(between(0, 360))), lamp('Lantern Light', [-w / 2 + 0.5, F + 0.35, -d / 2 - 0.9], [1, 0.58, 0.25], 3, 6), lamp('Hearth', [0, F + 1.1, 0.3], [1, 0.5, 0.2], 6, 7));
  return entity('Hut', { Transform: place([gx, y, gz], turn(yaw)) }, P);
}
const HUTS = [[-17, 20, 5.4, 4.4], [4, 27, 6.4, 4.8], [23, 19, 5, 4.2], [31, -2, 6, 4.6], [22, -23, 5.2, 4.4], [1, -30, 6.6, 5], [-21, -22, 5, 4.2]];
for (const [x, z, w, d] of HUTS) village.push(hut(x, z, facing(-x, -z) + between(-9, 9), w, d, between(0.5, 1)));
{ // a watch tower
  const [tx, tz] = V(-31, 3), P = [], h = 8.2; for (const u of [-1, 1]) for (const v of [-1, 1]) P.push(block('Leg', [u * 1.7, -1, v * 1.7], turn(0, -v * 4, u * 4), [0.32, h + 3.4, 0.32], LOG, { shape: 4, sides: 12, tile: 0.9 }));
  for (const y of [2.6, 5.2]) for (const s of [-1, 1]) P.push(block('Brace', [0, y, s * 1.75], turn(0, 0, s * 32), [4.2, 0.16, 0.12], PLANK), block('Brace', [s * 1.75, y, 0], turn(90, 0, s * 32), [4.2, 0.16, 0.12], PLANK));
  P.push(block('Deck', [0, h, 0], null, [4.4, 0.16, 4.4], PLANK)); for (const s of [-1, 1]) P.push(block('Rail', [0, h + 1, s * 2.05], null, [4.2, 0.12, 0.1], PLANK), block('Rail', [s * 2.05, h + 1, 0], turn(90), [4.2, 0.12, 0.1], PLANK));
  P.push(block('Roof', [0, h + 2.35, 0], null, [5.4, 2.2, 5.4], THATCH, { shape: 3, tile: 2.6 }), model('wooden_ladder', 'Ladder', [0, 0, -2.6], turn(0, 12), 2.4)); village.push(entity('Watch Tower', { Transform: place([tx, height(tx, tz), tz], turn(20)) }, P)); }
for (let i = 0; i < 118; ++i) { const a = i / 118 * 360; if ((a > 168 && a < 196) || (a > 262 && a < 280) || rnd() < 0.04) continue; const r = 45 + 1.6 * noise(i / 6, 2), [x, z] = V(r * Math.cos(a * Math.PI / 180), r * Math.sin(a * Math.PI / 180)); village.push(block('Palisade', [x, height(x, z) - 0.7, z], turn(between(0, 360), between(-4, 4), between(-4, 4)), [0.4, between(3.1, 3.9), 0.4], LOG, { shape: 4, sides: 12, tile: 0.9 })); }
const put = (id, x, z, yaw = between(0, 360), s = 1, sink = 0.02, only, pitch, roll) => village.push(onGround(id, ...V(x, z), yaw, s, sink, only, pitch, roll));
put('stone_fire_pit', 0, 0, 0, 1.35, 0);
{ const [x, z] = V(0, 0), y = height(x, z); village.push(effect('Fire', [x, y + 0.15, z], 'Effects/Fire', 1.15), lamp('Fire Light', [x, y + 0.9, z], [1, 0.46, 0.16], 14, 16, true)); }
for (const [a, r] of [[20, 2.9], [100, 3], [200, 2.9], [290, 3.1]]) put('dead_tree_trunk', r * Math.cos(a * Math.PI / 180), r * Math.sin(a * Math.PI / 180), -a, 0.75, 0.05);
for (const [id, x, z, s] of [['wooden_table_02', 9, 9, 1], ['wooden_stool_02', 8, 8, 1], ['wooden_stool_02', 10.2, 9.8, 1], ['wicker_basket_01', 10.4, 7.6, 1], ['wicker_basket_02', 7.6, 10.2, 1], ['wicker_basket_01', -12, 14, 1.1], ['spinning_wheel_01', 17, 14, 1], ['wooden_barrels_01', 24, 4, 1], ['wine_barrel_01', 25, -7, 1], ['wine_barrel_01', 25.9, -6.4, 1], ['wooden_crate_01', -14, -14, 1], ['wooden_crate_02', -13, -15, 1], ['wooden_crate_02', 15, -18, 1], ['wooden_bucket_01', 6, -21, 1], ['wooden_bucket_01', -9, 20, 1], ['tree_stump_01', -8, -10, 0.8], ['tree_stump_02', 13, -8, 0.8], ['brass_pot_01', 2.2, 1.4, 1], ['ceramic_vase_01', 12, 18.5, 1], ['dry_branches_medium_01', -5, -7, 1.3], ['dry_branches_medium_01', 4, 5.5, 1.1], ['Barrel_01', 18, -14, 1], ['wooden_crate_01', 12.4, 13, 1], ['wooden_crate_02', 13.3, 12.4, 1], ['wicker_basket_02', 10.8, 13.1, 1], ['wine_barrel_01', 14.6, 9.4, 1], ['wooden_barrels_01', -18, 14, 1], ['wooden_crate_01', -20, 13, 1.1], ['wooden_bucket_01', -3, 9, 1], ['wooden_table_02', -9, -5, 1], ['wooden_stool_02', -8, -4, 1], ['wooden_stool_02', -10, -6.2, 1], ['tree_stump_01', 5, -8, 0.7], ['ceramic_vase_01', 26, -5.6, 1], ['ceramic_vase_01', 26.6, -6.2, 0.8], ['wicker_basket_01', 18.4, 12.6, 1], ['tree_stump_02', -11, 3, 0.7]]) put(id, x, z, undefined, s);
{ const [x, z] = V(-8, -10); village.push(model('wooden_axe', 'Axe', [x, height(x, z) + 0.42, z], turn(30, 0, 70))); }
// a stall under sackcloth, racks with cloth that swings, stacked wood, hay, a small field, fences
const banner = (x, y, z, yaw, s) => entity('Banner', { Transform: place([x, y, z], turn(yaw), s), MeshRenderer: { mesh: 'builtin://mesh/cloth_sheet', material: ground(CLOTH) }, Cloth: { pinned: 0, windStrength: 0.45 } });
{ const [x, z] = V(12, 11), y = height(x, z), P = []; for (const u of [-1, 1]) for (const v of [-1, 1]) P.push(block('Post', [u * 1.9, -0.5, v * 1.5], turn(u * 20), [0.16, 2.75 + v * 0.2, 0.16], LOG, { shape: 4, sides: 12, tile: 0.9 })); for (let i = 0; i < 4; ++i) P.push(block('Awning', [0, 2.3 + 0.1 * i - (i % 2) * 0.05, -1.45 + i * 0.95], turn(0, -7 + 4 * Math.cos(i * 2)), [4.4, 0.035, 1.0], SACK, { tile: 1.1 })); village.push(entity('Stall', { Transform: place([x, y, z], turn(facing(-12, -11))) }, P)); }
for (const [x, z, yaw] of [[-14, 9, 40], [15, -15, 130], [-6, -19, 10], [24, 9, 80]]) { const [a, b] = V(x, z), y = height(a, b), [ux, uz] = turned(1, 0, yaw); for (const s of [-1.35, 1.35]) village.push(block('Rack Post', [a + ux * s, y - 0.4, b + uz * s], null, [0.12, 2.9, 0.12], LOG, { shape: 4, sides: 12, tile: 0.9 })); village.push(block('Rack Beam', [a, y + 2.35, b], turn(yaw), [3.1, 0.1, 0.1], PLANK), banner(a - ux * 0.62, y + 0.55, b - uz * 0.62, yaw, 0.98), banner(a + ux * 0.66, y + 0.9, b + uz * 0.66, yaw, 0.78)); }
for (const s of [-1, 1]) { const [a, b] = V(-54, -3 + s * 3.6), y = height(a, b); village.push(block('Gate Post', [a, y - 0.8, b], null, [0.42, 6, 0.42], LOG, { shape: 4, sides: 14, tile: 0.9 }), banner(a - 0.3, y + 2.9, b, 90, 1.25), model('kite_shield', 'Shield', [a - 0.28, y + 2.1, b], turn(90), 1.1)); }
{ const [a, b] = V(-54, -3), y = height(a, b); village.push(block('Gate Beam', [a, y + 4.75, b], turn(90), [7.6, 0.34, 0.34], PLANK)); }
for (const [x, z, yaw, n] of [[-24, 13, 70, 5], [29, 9, 10, 6], [7, -24, 95, 5]]) { const [a, b] = V(x, z), y = height(a, b), [ux, uz] = turned(0, 1, yaw); for (let r = 0; r < n - 1; ++r) for (let i = 0; i < n - r; ++i) { const o = (i - (n - r - 1) / 2) * 0.27; village.push(block('Firewood', [a + ux * o, y + 0.1 + r * 0.235, b + uz * o], turn(yaw, 0, 90), [between(0.22, 0.27), between(1.5, 1.8), 0.25], LOG, { shape: 4, sides: 12, tile: 0.9 })); } }
for (const [x, z, s] of [[-27, -9, 1], [-25, -12, 0.8], [27, 14, 1.1]]) { const [a, b] = V(x, z), y = height(a, b); village.push(block('Hay', [a, y - 0.2, b], turn(between(0, 360)), [2.4 * s, 1.5 * s, 2.2 * s], THATCH, { shape: 3, tile: 1.6 }), block('Hay', [a, y - 0.1, b], turn(between(0, 90)), [2.1 * s, 0.7 * s, 1.9 * s], THATCH, { tile: 1.6 })); }
for (let r = 0; r < 6; ++r) for (let i = 0; i < 15; ++i) { const [a, b] = [V(0, 0)[0] - 20 + r * 1.25, V(0, 0)[1] + 9 + i * 0.75]; if (rnd() < 0.9) village.push(onGround(r % 2 ? 'nettle_plant' : 'shrub_sorrel_01', a + between(-0.1, 0.1), b + between(-0.1, 0.1), between(0, 360), between(0.8, 1.2) * (r % 2 ? 1.5 : 1), 0.02, [firstOf(r % 2 ? 'nettle_plant' : 'shrub_sorrel_01', i)])); }
for (const [x0, z0, x1, z1] of [[-26.8, 9.5, -26.8, 26], [-26.8, 26, -14, 26], [22, -29, 34, -18], [34, -18, 37, -9]]) { const n = Math.round(Math.hypot(x1 - x0, z1 - z0) / 2.4); for (let i = 0; i < n; ++i) { const [a, b] = V(lerp(x0, x1, i / n), lerp(z0, z1, i / n)), [c, d] = V(lerp(x0, x1, (i + 1) / n), lerp(z0, z1, (i + 1) / n)), y = height(a, b), e = height(c, d), l = Math.hypot(c - a, d - b); village.push(block('Fence Post', [a, y - 0.4, b], turn(i * 50), [0.13, 1.55, 0.13], LOG, { shape: 4, sides: 12, tile: 0.9 })); for (const h of [0.45, 0.9]) village.push(block('Fence Rail', [(a + c) / 2, (y + e) / 2 + h, (b + d) / 2], turn(-Math.atan2(d - b, c - a) * 57.3, 0, Math.atan2(e - y, l) * 57.3 + between(-2, 2)), [l + 0.2, 0.08, 0.06], PLANK, { tile: 1.4 })); } }
for (let i = 0; i < 90; ++i) { const a = rnd() * TAU, r = 8 + 27 * Math.sqrt(rnd()), [x, z] = [VILLAGE.x + r * Math.cos(a), VILLAGE.z + r * Math.sin(a)], [id, parts] = pick([['fern_02', 'a b c d'], ['shrub_02', 'a b c'], ['searsia_lucida', 'a b c d'], ['flower_ursinia', 'a b']]); if (r > 14 || rnd() < 0.3) village.push(onGround(id, x, z, between(0, 360), between(0.7, 1.4), 0.03, [pick(parts.split(' ').filter(v => has(id, v)))])); }

const PEOPLE = HOME + 'People/', who = (name, x, z, yaw, rate) => { const [a, b] = V(x, z); return skinned(PEOPLE + name + '.gltf', name, 0, place([a, height(a, b), b], turn(yaw)), {}, rate); }, cove = (name, x, z, yaw) => { const [a, b] = V(x, z); return skinned('Content/Cove/People/' + name + '.gltf', name, 0, place([a, height(a, b), b], turn(yaw))); };
village.push(who('Cook', 9.2, 10, facing(0, -1)), who('Smith', 12.8, -7.1, facing(0.2, -1)), who('Elder', -2.1, 1.6, facing(0.8, -0.55)), who('Weaver', 16.2, 13.3, facing(-0.5, -0.8)), cove('Explorer', 2, -1.5, facing(-0.8, 0.6)), cove('Researcher', 1.7, 2.3, facing(-0.75, -0.6)), cove('Sailor', -28, 0.5, facing(-1, -0.2)), who('Weaver', -11, 13, facing(-0.4, 0.9)), who('Elder', 23, -15, facing(0.1, -1)), who('Smith', -15.2, -12.6, facing(0.6, -0.8)));
const rounds = curve('Village Round', [[-9, 7], [-6, 17], [7, 19], [17, 8], [21, -5], [12, -16], [-3, -20], [-14, -9]].map(p => V(...p)), true); village.push(rounds);
[['Scout', 1.25, 0], ['Hunter', 1.3, 24], ['Hunter', 1.3, 62], ['Scout', 1.25, 88]].forEach(([n, v, at], i) => village.push(follow(rounds, `${n} ${i + 1}`, v, at, skinned(PEOPLE + n + '.gltf', n, 0, place([0, 0, 0], turn(180))), [i % 2 ? 0.5 : -0.5, 0, 0])));
[[4, 27], [31, -2], [-21, -22]].forEach(([x, z], i) => { const [a, b] = V(x, z); village.push(effect('Hearth Smoke', [a, height(a, b) + 5.4, b], 'Effects/Smoke', 0.95)); });
group('Village', village);

// ---- a bridge over the river, and ways ---------------------------------------------------------------------------------------
const BZ = -78, bx = riverX(BZ), bw = riverHalf(BZ) + 8, bridge = [], left = height(bx - bw, BZ), right = height(bx + bw, BZ), deckAt = t => lerp(left, right, t) + 0.25 + 1.5 * Math.sin(Math.PI * t);
for (let i = 0, n = Math.floor(bw * 2 / 0.27); i <= n; ++i) { const t = i / n; bridge.push(block('Plank', [bx - bw + 2 * bw * t, deckAt(t), BZ + between(-0.05, 0.05)], turn(between(-1.5, 1.5), 0, (deckAt(t + 0.01) - deckAt(t - 0.01)) / (0.04 * bw) * 57.3), [0.24, 0.07, 2.5 + between(-0.15, 0.15)], PLANK, { tile: 1.6 })); }
for (let i = 0; i <= 8; ++i) for (const s of [-1, 1]) { const t = i / 8, x = bx - bw + 2 * bw * t, z = BZ + s * 1.2, y = deckAt(t), foot = Math.min(height(x, z), y) - 0.8; bridge.push(block('Post', [x, foot, z], turn(between(0, 360)), [0.24, y + 1.15 - foot, 0.24], LOG, { shape: 4, sides: 12, tile: 0.9 }));
  if (i < 8) { const u = (i + 1) / 8, rise = deckAt(u) - y, run = 2 * bw / 8, l = Math.hypot(rise, run); for (const h of [0.55, 1.05]) bridge.push(block('Rail', [x + run / 2, (y + deckAt(u)) / 2 + h, z], turn(0, 0, Math.atan2(rise, run) * 57.3), [l, 0.09, 0.09], PLANK, { tile: 1.2 })); if (s > 0) for (const q of [-0.9, 0.9]) bridge.push(block('Beam', [x + run / 2, (y + deckAt(u)) / 2 - 0.22, BZ + q], turn(0, 0, Math.atan2(rise, run) * 57.3), [l + 0.1, 0.2, 0.2], PLANK)); } }
group('Bridge', bridge);
const way = (a, b, n, bend) => Array.from({ length: n + 1 }, (_, i) => { const t = i / n, dx = b[0] - a[0], dz = b[1] - a[1], l = Math.hypot(dx, dz), o = bend * Math.sin(Math.PI * t) + 2.5 * Math.sin(t * 17); return [a[0] + dx * t - dz / l * o, a[1] + dz * t + dx / l * o]; });
group('Ways', [road('Street', 3, 8.6, Array.from({ length: 11 }, (_, i) => inTown(-100 + i * 20, 0)), { edge: 0.9, opacity: 0.94 }),
  road('Way to the Ruins', 0, 2.6, way([bx - bw, BZ], inTown(-100, 0), 8, 9)), road('Way to the Village', 0, 2.6, way([bx + bw, BZ], V(-42, -3), 4, -4)), road('Way to the View', 0, 1.9, way([bx - bw - 3, BZ], [EYE[0] - 4, EYE[2] + 6], 6, -7)), road('Village Square', 0, 5, [[-42, -3], [-22, 0], [-7, 1], [8, 4], [22, 6]].map(p => V(...p)), { edge: 1.6 })]);

// ---- machines, and what flies ---------------------------------------------------------------------------------------------------
const RAM = HOME + 'Ram.gltf', WADER = HOME + 'Wader.gltf', beasts = [];
for (const f of [RAM, WADER]) materials.push({ path: f + '#material0', data: { baseColor: [1.7, 1.55, 1.4] } }, { path: f + '#material2', data: { baseColor: [1.5, 0.75, 0.32] } }, { path: f + '#material4', data: { emissive: [0.12, 0.75, 1], emissiveIntensity: 6 } });
const dry = (x, z) => Math.abs(x - riverX(z)) > riverHalf(z) + 5;
const HERD = [30, -122], ring = Array.from({ length: 10 }, (_, i) => { const a = i / 10 * TAU; return [HERD[0] + 17 * Math.cos(a) + 2 * Math.sin(3 * a), HERD[1] + 12 * Math.sin(a)]; }), herd = curve('Herd Round', ring, true); beasts.push(herd);
for (const [at, o] of [[0, -0.8], [5, 0.9], [11, -0.4]]) beasts.push(follow(herd, 'Ram Walking', 1.1, at, skinned(RAM, 'Ram', 0, place([0, 0, 0], turn(180), between(0.95, 1.1))), [o, 0, 0]));
for (const [x, z, y] of [[-3, 1, 20], [3.5, -2.5, 140], [1, 5, 250], [-9, -4, 80], [24, 8, 300], [27, 3, 200]]) { const a = HERD[0] + x, b = HERD[1] + z; if (dry(a, b)) beasts.push(skinned(RAM, 'Ram Grazing', 1, place([a, height(a, b), b], turn(y), between(0.9, 1.1)), {}, between(0.85, 1.15))); }
const bed = z => water(z) - 1.25, stream = Array.from({ length: 16 }, (_, i) => { const z = -60 + i * 22; return [riverX(z) + 2 * Math.sin(i), z]; }), wade = curve('River Walk', [...stream, ...stream.slice().reverse().map(([x, z]) => [x + 5, z + 3])], true, (x, z) => bed(z)); beasts.push(wade);
beasts.push(follow(wade, 'Wader Walking', 1.5, 120, skinned(WADER, 'Wader', 0, place([0, 0, 0], turn(180)))), follow(wade, 'Wader Walking', 1.5, 560, skinned(WADER, 'Wader', 0, place([0, 0, 0], turn(180), 0.8))));
for (const [z, off, y, s] of [[-118, 3, 200, 0.62], [455, -4, 20, 1.05]]) { const x = riverX(z) + off; beasts.push(skinned(WADER, 'Wader', 1, place([x, bed(z), z], turn(y), s))); }
group('Machines', beasts);
const air = [], over = (file, x, z, up, scale = 1, more) => air.push(effect(file, [x, height(x, z) + up, z], 'Valley/' + file, scale, more));
for (const [x, z] of [[EYE[0] + 3, EYE[2] + 13], [HERD[0] - 4, HERD[1]], V(-8, 10), V(18, -10), [bx + bw + 6, BZ + 10], [-60, -40], [10, 210]]) { over('Butterflies', x, z, 0.6); over('Pollen', x, z, 2.5); }
for (const a of [-60, -20, 20, 60]) { over('Pollen', ...inTown(a, 0), 3); over('Leaves', ...inTown(a, a % 40 ? 3 : -3), 9); } over('Leaves', EYE[0] - 6, EYE[2] + 12, 9);
air.push(effect('Birds', [riverX(20), water(20) + 46, 20], 'Valley/Birds'), effect('Birds', [RUINS.x, height(RUINS.x, RUINS.z) + 34, RUINS.z], 'Valley/Birds'), effect('Birds', [riverX(420), water(420) + 60, 420], 'Valley/Birds'));
for (let z = -260; z < 520; z += 65) air.push(entity('River Mist', { Transform: place([riverX(z), water(z) + 1.4, z], turn(Math.atan2(riverX(z + 20) - riverX(z - 20), 40) * 57.3)), FogVolume: { shape: 0, extents: [15, 1.9, 36], density: 0.016, albedo: [0.92, 0.95, 1], falloff: 0.85, noiseScale: 11, noiseAmount: 0.8 } }));
group('Air', air);
// ---- the flight: a camera of its own that passes everything, once around in two and a half minutes ------------------------------
const FLIGHT = [[EYE[0], EYE[2] - 6, 2.2], [-8, -146, 2], [12, -134, 2.4], [22, -108, 3], [8, -92, 2.6], [bx - bw - 4, BZ - 2, 3], [bx, BZ - 0.3, 4.4], [bx + bw + 10, BZ + 3, 3.2], [...V(-66, -4), 2.6], [...V(-44, -3), 2.4], [...V(-18, -2), 2.2], [...V(-4, -8), 2.4], [...V(12, 3), 3], [...V(8, 22), 6], [...V(-24, 40), 16], [78, 30, 24], [riverX(80) + 4, 80, 14], [riverX(130), 130, 6], [riverX(190), 190, 5.5], [riverX(260), 260, 6.5], [riverX(330), 330, 6], [riverX(400), 400, 7], [riverX(455) - 6, 455, 12], [riverX(490) - 40, 484, 30], [riverX(490) - 105, 450, 44], [-120, 370, 46], [-125, 280, 38], [...inTown(150, 0), 24], [...inTown(112, 0), 11], [...inTown(80, 1), 4], [...inTown(40, 0.5), 2.6], [...inTown(0, -0.5), 2.4], [...inTown(-40, 0.8), 2.6], [...inTown(-74, 0), 3], [...inTown(-100, 0), 5], [-140, -96, 9], [-112, -140, 13], [-72, -166, 9], [-44, -178, 5]];
const flightPath = entity('Flight', { Transform: {}, Spline: { closed: true, color: [0.4, 0.8, 1] } }, FLIGHT.map(([x, z, up], i) => entity('Point ' + (i + 1), { Transform: place([x, Math.max(height(x, z), water(z)) + up, z]), SplinePoint: {} })));
scene.push(flightPath, entity('Flight Camera', { Transform: place([FLIGHT[0][0], height(FLIGHT[0][0], FLIGHT[0][1]) + 2.2, FLIGHT[0][1]]), Camera: { fov: 62, priority: 1, far: 9000 }, SplineFollower: { spline: flightPath.uuid, speed: 12, distance: 0, atEnd: 1, upright: false } }));

// ---- the map (T26.15): Studio, File > Take the Map of This Level, or --make-map
const mark = (name, [x, z], kind, more = {}) => entity(name, { Transform: place([x, height(x, z), z]), MapMark: { label: name, kind, ...more } });
scene.push(entity('World Map', { Transform: {}, WorldMap: { picture: 'Content/Maps/Valley.png', size: [4096, 0, 4096], seeRadius: 90, cell: 16 } }),
  mark('Village', V(0, 0), 'Place', { alwaysKnown: true }), mark('Ruins', [RUINS.x, RUINS.z], 'Place'), mark('Bridge', [bx, BZ], 'Place'));

const count = l => l.reduce((n, e) => n + 1 + count(e.children), 0);
fs.writeFileSync(ROOT + 'Content/Scenes/Valley.achscene', `{"format":"AcheronScene","version":1,"materials":${JSON.stringify(materials)},"entities":[\n${scene.map(e => JSON.stringify(e)).join(',\n')}\n]}\n`);
console.log(count(scene), 'entities; camera', EYE.map(v => v.toFixed(1)).join(' '), 'water', water(-165).toFixed(1));
