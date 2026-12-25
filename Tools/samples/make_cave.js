// T26.10: the scene Content/Scenes/Cave.achscene, its height map and the class CaveWalker. node Tools/samples/make_cave.js
// A room below a meadow with stairs down at one end and up at the other, and a shaft in its ceiling: three holes in the land. Somebody walks through.
// The holes themselves are Cave_<land>.achterrain, cut by:
//   AcheronStudio.exe --frames 20 --scene ../Content/Scenes/Cave.achscene --cut-land 0,-3.95,2.05+0,-2.5,2.05+0,-1,2.05+0,0.3,2.05+3,14,1.6+0,27.7,2.05+0,29,2.05+0,30.5,2.05+0,31.95,2.05
const fs = require("fs"), path = require("path"), zlib = require("zlib"), root = path.join(__dirname, "..", "..");
let n = 0; const id = () => "0000000026da" + (0x1000 + n++).toString(16), e = [], rad = d => d * Math.PI / 180;
const add = (name, components, more = {}) => { const o = { name, uuid: id(), components, ...more }; e.push(o); return o; };
const turn = (yaw, pitch) => { const y = rad(yaw) / 2, p = rad(pitch) / 2, cy = Math.cos(y), sy = Math.sin(y), cp = Math.cos(p), sp = Math.sin(p); return [cy * sp, sy * cp, -sy * sp, cy * cp]; };

// the land: 2 km, one sample each 8 m, flat over the room, hills around it
const SIDE = 257, TOP = 120, G = 30, bytes = Buffer.alloc(SIDE * SIDE * 2);
const land = (x, z) => { const d = Math.hypot(x, z - 14), k = Math.min(1, Math.max(0, (d - 45) / 160)), s = k * k * (3 - 2 * k); return G + s * (16 + 9 * Math.sin(x / 71) * Math.cos(z / 93) + 13 * Math.sin(x / 163 + z / 211)); };
for (let j = 0; j < SIDE; ++j) for (let i = 0; i < SIDE; ++i) bytes.writeUInt16BE(Math.round(land(-1024 + i * 8, -1024 + j * 8) / TOP * 65535), (j * SIDE + i) * 2);
{
    const crcs = Array.from({ length: 256 }, (_, v) => { for (let k = 0; k < 8; ++k) v = v & 1 ? 0xEDB88320 ^ (v >>> 1) : v >>> 1; return v >>> 0; });
    const chunk = (type, data) => { const b = Buffer.concat([Buffer.from(type), data]), o = Buffer.alloc(b.length + 8); let c = 0xFFFFFFFF; for (const v of b) c = crcs[(c ^ v) & 255] ^ (c >>> 8); o.writeUInt32BE(data.length, 0); b.copy(o, 4); o.writeUInt32BE((c ^ 0xFFFFFFFF) >>> 0, b.length + 4); return o; };
    const head = Buffer.alloc(13); head.writeUInt32BE(SIDE, 0); head.writeUInt32BE(SIDE, 4); head[8] = 16;
    const raw = Buffer.alloc((SIDE * 2 + 1) * SIDE); for (let j = 0; j < SIDE; ++j) bytes.copy(raw, j * (SIDE * 2 + 1) + 1, j * SIDE * 2, (j + 1) * SIDE * 2);
    fs.mkdirSync(path.join(root, "Content", "Cave"), { recursive: true });
    fs.writeFileSync(path.join(root, "Content", "Cave", "Height.png"), Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk("IHDR", head), chunk("IDAT", zlib.deflateSync(raw, { level: 9 })), chunk("IEND", Buffer.alloc(0))]));
}

add("Environment", { Transform: {}, Environment: { cloudCoverage: 0.4, exposure: 0.4, shadowDistance: 200 } });
add("Sun", { Transform: { position: [0, 60, 0], rotation: turn(215, 38) }, Light: { type: 0, color: [1, 0.91, 0.78], intensity: 7, castShadows: true } });
add("Land", { Transform: {}, LargeTerrain: { size: 0, seed: 26, maxHeight: TOP, erosion: 0, detail: 0, snowLine: 1000, heightmap: "Content/Cave/Height.png" } });
add("Grass", { Transform: {}, Grass: { height: 0.32 } });

const block = (name, position, size, material = "Rough Stone", more = {}, yaw = 0) => add(name, { Transform: { position, rotation: turn(yaw, 0) }, MeshRenderer: { material: "builtin://material/" + material }, Collider: { shape: 4 }, Block: { size, ...more } });
const F = G - 6;  // the floor
block("Floor", [0, F - 0.5, 14], [13.4, 0.5, 40.6]);
for (const [name, z, yaw] of [["Stairs Down", -1, 180], ["Stairs Up", 29, 0]])
{
    block(name, [0, F, z], [3, 6, 10], "Rough Stone", { shape: 1 }, yaw);
    for (const s of [-1, 1]) block("Side", [s * 1.95, F - 0.4, z], [0.9, 6.55, 10.6]);
}
for (const z of [3.1, 24.9]) block("Lintel", [0, F + 3.4, z], [4.8, 2.72, 1.8]);  // carries the edge of the land
for (const s of [-1, 1])
{
    block("Wall", [s * 6.35, F, 14], [0.7, 4, 20.7]);
    for (const z of [4, 24]) block("End Wall", [s * 4.2, F, z], [5, 4, 0.7]);
}
// the ceiling around the shaft at (3, 14), and its sides
block("Ceiling", [0, F + 4, 8.225], [13.4, 0.6, 9.15]); block("Ceiling", [0, F + 4, 19.775], [13.4, 0.6, 9.15]);
block("Ceiling", [-2.45, F + 4, 14], [8.5, 0.6, 2.4]); block("Ceiling", [5.45, F + 4, 14], [2.5, 0.6, 2.4]);
for (const s of [-1, 1]) { block("Shaft", [3 + s * 1.5, F + 4, 14], [0.6, 2.25, 3.6]); block("Shaft", [3, F + 4, 14 + s * 1.5], [2.4, 2.25, 0.6]); }
for (const [x, z] of [[-3, 9], [3, 9], [-3, 19], [3, 19]]) block("Column", [x, F, z], [0.7, 4, 0.7], "Rough Stone", { shape: 4 });
for (const [x, z] of [[-4.6, 7.2], [-4.6, 20.8]]) add("Lamp", { Transform: { position: [x, F + 2.9, z] }, Light: { type: 1, castShadows: true, intensity: 34, color: [1, 0.68, 0.36], range: 14 } });
for (const [x, z, s] of [[4.7, 6, 1.1], [4.6, 7.4, 0.8], [-5, 13, 0.9]]) add("Crate", { Transform: { position: [x, F + s / 2, z], scale: [s, s, s], rotation: turn(17 * x, 0) }, MeshRenderer: { mesh: "builtin://mesh/cube", material: "builtin://material/Wood" }, Collider: {}, RigidBody: { bodyType: 1 } });

// One ball falls down the shaft, the other lies on the land above the room.
const ball = (name, position, material) => add(name, { Transform: { position, scale: [0.7, 0.7, 0.7] }, MeshRenderer: { mesh: "builtin://mesh/sphere", material: "builtin://material/" + material }, Collider: { shape: 1 }, RigidBody: { bodyType: 1 }, Script: { inlineSource: `on start() { every 2 s { log("${name}", worldPos()) } }` } });
ball("Ball Down", [3, G + 5, 14], "Red Plastic"); ball("Ball Up", [-3, G + 2, 14], "Gold");
add("Walker", { Transform: { position: [0, G, -12] } }, { class: "Content/Classes/Examples/CaveWalker.achclass" });
add("Camera", { Transform: { position: [-7.5, G + 3.4, -13.5], rotation: turn(33, 14) }, Camera: { primary: true, fov: 62 } });
fs.writeFileSync(path.join(root, "Content", "Scenes", "Cave.achscene"), JSON.stringify({ format: "AcheronScene", version: 1, entities: e }, null, 1) + "\n");
console.log(e.length + " entities");
