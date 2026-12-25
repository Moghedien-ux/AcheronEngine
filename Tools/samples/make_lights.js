// T26.8: the pictures and light profiles in Content/Lights and the scene Content/Scenes/Lights.achscene. node Tools/samples/make_lights.js
// Everything is made here. The profiles have the shape such lamps usually have; no real lamp was measured for them.
const fs = require("fs"), zlib = require("zlib"), path = require("path");
const root = path.join(__dirname, "..", ".."), out = path.join(root, "Content", "Lights");
fs.mkdirSync(out, { recursive: true });
let seed = 7; const rnd = () => { seed = (seed * 1664525 + 1013904223) >>> 0; return seed / 4294967296; };
const clamp = x => Math.min(1, Math.max(0, x)), step = (a, b, x) => { const t = clamp((x - a) / (b - a)); return t * t * (3 - 2 * t); };

const table = [...Array(256)].map((_, n) => { for (let k = 0; k < 8; k++) n = n & 1 ? 0xedb88320 ^ (n >>> 1) : n >>> 1; return n >>> 0; });
const crc = b => { let c = 0xffffffff; for (const x of b) c = table[(c ^ x) & 255] ^ (c >>> 8); return (c ^ 0xffffffff) >>> 0; };
function png(name, size, f) {
    const raw = Buffer.alloc(size * (size * 3 + 1));
    for (let y = 0; y < size; y++) for (let x = 0; x < size; x++) {
        const c = f((x + 0.5) / size, (y + 0.5) / size);
        for (let i = 0; i < 3; i++) raw[y * (size * 3 + 1) + 1 + x * 3 + i] = Math.round(255 * Math.pow(clamp(Array.isArray(c) ? c[i] : c), 1 / 2.2));
    }
    const chunk = (type, data) => { const t = Buffer.concat([Buffer.from(type), data]), l = Buffer.alloc(4), e = Buffer.alloc(4); l.writeUInt32BE(data.length); e.writeUInt32BE(crc(t)); return Buffer.concat([l, t, e]); };
    const head = Buffer.alloc(13); head.writeUInt32BE(size, 0); head.writeUInt32BE(size, 4); head[8] = 8; head[9] = 2;
    fs.writeFileSync(path.join(out, name), Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk("IHDR", head), chunk("IDAT", zlib.deflateSync(raw, { level: 9 })), chunk("IEND", Buffer.alloc(0))]));
}

const pane = (v, n, bar) => { const t = v * n - Math.floor(v * n), d = Math.min(t, 1 - t) / n; return step(bar, bar + 0.006, d); };
png("Window.png", 512, (x, y) => { const u = (x - 0.14) / 0.72, v = (y - 0.06) / 0.88; return u < 0 || u > 1 || v < 0 || v > 1 ? 0 : pane(u, 3, 0.014) * pane(v, 4, 0.012); });
png("Blinds.png", 512, (x, y) => step(0.04, 0.07, Math.min(x, 1 - x)) * step(0.12, 0.2, Math.abs((y * 16) % 1 - 0.5) * 2) * step(0.03, 0.05, Math.min(y, 1 - y)));
const leaves = [...Array(420)].map(() => ({ x: rnd(), y: rnd(), a: rnd() * 6.283, l: 0.035 + 0.045 * rnd(), t: 0.35 + 0.6 * rnd() }));
png("Leaves.png", 512, (x, y) => {  // it repeats without a seam
    let light = 1;
    for (const l of leaves) {
        let dx = x - l.x, dy = y - l.y; dx -= Math.round(dx); dy -= Math.round(dy);
        if (Math.abs(dx) > l.l * 1.2 || Math.abs(dy) > l.l * 1.2) continue;
        const u = (dx * Math.cos(l.a) + dy * Math.sin(l.a)) / l.l, v = (-dx * Math.sin(l.a) + dy * Math.cos(l.a)) / l.l;
        light *= 1 - l.t * step(0.06, 0, Math.abs(v) - 0.36 * Math.max(0, 1 - u * u));
    }
    return [light * light, light, light * light * 0.9];
});
const waves = [[1, 2], [3, -1], [-2, 3], [4, 1], [-3, -4], [2, 5], [5, -3]].map(([a, b]) => ({ a, b, p: rnd() * 6.283 }));
png("Water.png", 512, (x, y) => {  // bright lines where waves gather the light; it repeats
    let u = x * 6.283, v = y * 6.283, s = 0;
    for (const w of waves) { const p = w.a * u + w.b * v + w.p; u += 0.16 * Math.sin(p) / Math.hypot(w.a, w.b); v += 0.16 * Math.cos(p) / Math.hypot(w.a, w.b); s += Math.sin(p); }
    return 0.12 + 0.95 * Math.pow(1 - clamp(Math.abs(s) / 2.6), 3);
});

function ies(name, what, around, f) {
    const away = [...Array(37)].map((_, i) => i * 5);
    const lines = ["IESNA:LM-63-2002", `[TEST] made by Tools/samples/make_lights.js, not measured`, `[LUMINAIRE] ${what}`, "TILT=NONE", `1 -1 1 ${away.length} ${around.length} 1 2 0 0 0`, "1 1 0", away.join(" "), around.join(" ")];
    for (const b of around) lines.push(away.map(a => Math.max(0, f(a, b)).toFixed(1)).join(" "));
    fs.writeFileSync(path.join(out, name), lines.map(l => l.replace(/(.{1,120})(\s|$)/g, "$1\r\n")).join(""));
}
const bell = (x, m, w) => Math.exp(-(((x - m) / w) ** 2)), rad = d => d * Math.PI / 180;
// Two wings along the road, more to its middle than to the houses, nothing upwards.
ies("StreetLamp.ies", "street lamp, 6 m, two wings", [...Array(25)].map((_, i) => i * 15), (a, b) => a > 88 ? 0 : 900 * Math.cos(rad(a)) ** 0.6 + 2600 * bell(a, 62, 14) * Math.abs(Math.cos(rad(b))) ** 3 * (1 + 0.35 * Math.sin(rad(b))));
ies("Downlight.ies", "ceiling spot with a ring", [0], a => 3000 * bell(a, 0, 11) + 700 * bell(a, 27, 5) + 160 * bell(a, 40, 10));
ies("WallLamp.ies", "wall lamp, up and down", [0], a => 1200 * bell(a, 0, 24) + 900 * bell(a, 180, 30) + 25);
ies("Shade.ies", "lamp with a cloth shade", [0], a => 420 * bell(a, 0, 42) + 380 * bell(a, 180, 36) + 70);

// ---- the scene: a night yard with a wall, one light for each thing --------------------------------------------------------
let n = 0; const id = () => "0000000026d8" + (0x1000 + n++).toString(16), e = [];
const add = (name, components) => e.push({ name, uuid: id(), components });
const turn = (yaw, pitch) => { const y = rad(yaw) / 2, p = rad(pitch) / 2, cy = Math.cos(y), sy = Math.sin(y), cp = Math.cos(p), sp = Math.sin(p); return [cy * sp, sy * cp, -sy * sp, cy * cp]; };  // pitch > 0 looks down
const box = (name, position, scale, material = "builtin://material/Rough Stone", mesh = "cube") => add(name, { Transform: { position, scale }, MeshRenderer: { mesh: "builtin://mesh/" + mesh, material }, ...(mesh === "cube" ? { Collider: { shape: 0, halfExtents: [0.5, 0.5, 0.5] } } : {}) });
add("Moon", { Transform: { rotation: turn(30, 50) }, Light: { type: 0, intensity: 0.02, color: [0.6, 0.75, 1], castShadows: true } });
add("Night", { Transform: {}, Environment: { timeOfDayEnabled: true, timeOfDay: 0.5, fogDensityV: 0.045, fogFalloff: 0.1, exposure: -2.3 } });
box("Ground", [0, -0.5, 0], [60, 1, 40]); box("Wall", [0, 3, 6], [60, 6, 0.4]);
for (let i = 0; i < 4; i++) box("Block", [-1.6 + i * 1.1, 0.35, 3.6 + (i % 2) * 0.7], [0.5, 0.7 + 0.3 * (i % 3), 0.5]);
box("Pole", [9, 3, 2.6], [0.12, 6, 0.12]); box("Arm", [9, 6, 2.1], [0.1, 0.1, 1.1]);
const light = (name, position, rotation, l) => add(name, { Transform: { position, rotation }, Light: { castShadows: true, ...l } });
light("Window", [-10.5, 5.2, -4], turn(20, 38), { type: 2, color: [0.75, 0.85, 1], intensity: 420, range: 24, innerCone: 5, outerCone: 19, pattern: "Content/Lights/Window.png", wholePicture: true, patternBlur: 0.02 });
light("Torch", [0, 1.9, 2.4], turn(0, 0), { type: 1, color: [1, 0.5, 0.16], intensity: 22, range: 12, life: 1, lifeAmount: 0.7, sway: 0.03 });
add("Flame", { Transform: { position: [0, 1.9, 2.4], scale: [0.14, 0.2, 0.14] }, MeshRenderer: { mesh: "builtin://mesh/sphere", material: "builtin://material/Emissive Orange", castShadows: false } });
light("Street Lamp", [9, 5.9, 1.6], turn(0, 90), { type: 1, color: [1, 0.78, 0.5], intensity: 130, range: 26, profile: "Content/Lights/StreetLamp.ies" });
light("Leaves", [-4.2, 5.6, -3], turn(0, 47), { type: 2, color: [0.8, 1, 0.75], intensity: 90, range: 18, innerCone: 14, outerCone: 22, pattern: "Content/Lights/Leaves.png", patternRight: 0.02, patternUp: 0.01 });
light("Water", [4.4, 0.4, 3], turn(0, -28), { type: 2, color: [0.3, 0.75, 1], intensity: 60, range: 12, innerCone: 20, outerCone: 36, pattern: "Content/Lights/Water.png", patternUp: 0.05, patternScale: 1.5 });
light("Wall Lamp", [13.5, 3, 5.55], turn(0, 90), { type: 1, color: [1, 0.85, 0.65], intensity: 14, range: 9, profile: "Content/Lights/WallLamp.ies" });
light("Tube", [-14, 3.2, 5.2], turn(0, 90), { type: 1, color: [0.8, 0.95, 1], intensity: 5, range: 8, life: 3, lifeAmount: 1 });
add("Eye", { Transform: { position: [0, 4.2, -11], rotation: turn(0, 8) }, Camera: { priority: 90, fov: 60 } });
fs.writeFileSync(path.join(root, "Content", "Scenes", "Lights.achscene"), JSON.stringify({ format: "AcheronScene", version: 1, entities: e }, null, 1) + "\n");
console.log("pictures, profiles and the scene are made");
