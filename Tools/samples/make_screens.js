// T26.9: the scene Content/Scenes/Screens.achscene and the interface Content/Interface/Examples/Items.achui. node Tools/samples/make_screens.js
// A guard's room: monitors show the vault next door, a film runs on the wall and once more through a projector, and a menu turns three things.
// The film is the engine's own: AcheronStudio.exe --phase3-demo --cinematic default --capture-film ../Content/Films/Flight.mp4 --capture-res 960x540 --frames 420
const fs = require("fs"), path = require("path"), root = path.join(__dirname, "..", "..");
let n = 0; const id = () => "0000000026d9" + (0x1000 + n++).toString(16), e = [], rad = d => d * Math.PI / 180;
const add = (name, components, uuid = id()) => { e.push({ name, uuid, components }); return uuid; };
const turn = (yaw, pitch) => { const y = rad(yaw) / 2, p = rad(pitch) / 2, cy = Math.cos(y), sy = Math.sin(y), cp = Math.cos(p), sp = Math.sin(p); return [cy * sp, sy * cp, -sy * sp, cy * cp]; };  // pitch > 0 looks down
const box = (name, position, scale, material = "Rough Stone", more = {}) => add(name, { Transform: { position, scale }, MeshRenderer: { mesh: "builtin://mesh/cube", material: "builtin://material/" + material }, Collider: { shape: 0, halfExtents: [0.5, 0.5, 0.5] }, ...more });
const room = (x, w, d) => {
    box("Floor", [x, -0.1, 0], [w, 0.2, d], "Wood"); box("Ceiling", [x, 3.6, 0], [w, 0.2, d]);
    box("Wall", [x, 1.75, d / 2], [w, 3.5, 0.2]); box("Wall", [x, 1.75, -d / 2], [w, 3.5, 0.2]);
    box("Wall", [x - w / 2, 1.75, 0], [0.2, 3.5, d]); box("Wall", [x + w / 2, 1.75, 0], [0.2, 3.5, d]);
};
const lamp = (name, position, intensity, color, range = 12) => add(name, { Transform: { position }, Light: { type: 1, castShadows: true, intensity, color, range } });
add("Night", { Transform: {}, Environment: { timeOfDayEnabled: true, timeOfDay: 0.5, volumetricClouds: false, fogDensityV: 0.02, exposure: -1.2, autoExposure: false } });

room(0, 9, 7); room(30, 8, 8);
lamp("Room Lamp", [-2.6, 3.1, -1], 7, [1, 0.78, 0.55]);
lamp("Vault Lamp", [28.5, 3.1, -1.5], 26, [0.8, 0.92, 1]); lamp("Vault Lamp 2", [32, 2.6, 2.4], 14, [1, 0.6, 0.3]);

// next door
box("Plinth", [30, 0.5, 1], [0.8, 1, 0.8]);
add("Treasure", { Transform: { position: [30, 1.45, 1], scale: [0.6, 0.6, 0.6] }, MeshRenderer: { mesh: "builtin://mesh/torus", material: "builtin://material/Gold" }, Script: { inlineSource: "on update(dt) { rotate(vec3(1, 0, 0), 60 * dt) }" } });
for (let i = 0; i < 5; i++) add("Vase", { Transform: { position: [27.4 + i * 1.3, 0.45, 3], scale: [0.45, 0.9, 0.45] }, MeshRenderer: { mesh: "builtin://mesh/" + ["cylinder", "cone"][i % 2], material: "builtin://material/" + ["Copper", "Blue Plastic", "Chrome", "Red Plastic", "Gold"][i] }, Collider: { shape: 0, halfExtents: [0.5, 0.5, 0.5] } });
const camera = (name, position, yaw, pitch, fov) => add(name, { Transform: { position, rotation: turn(yaw, pitch) }, Camera: { primary: false, fov } });
const high = camera("Vault Camera High", [26.6, 3.1, -3.4], 38, 24, 70), near = camera("Vault Camera Near", [31.4, 1.7, -0.6], -40, 6, 45);

// the guard's room
const screen = (name, position, scale, s, yaw = 0) => add(name, { Transform: { position, scale, rotation: turn(yaw, 0) }, MeshRenderer: { mesh: "builtin://mesh/cube", material: "builtin://material/Chrome" }, Screen: s });
box("Desk", [0, 0.72, 2.7], [4.6, 0.06, 1], "Wood"); box("Desk Side", [-2.2, 0.35, 2.7], [0.06, 0.7, 1], "Wood"); box("Desk Side", [2.2, 0.35, 2.7], [0.06, 0.7, 1], "Wood");
screen("Monitor High", [-1.25, 1.2, 2.9], [1.12, 0.63, 0.04], { shows: 0, camera: high, name: "Vault", perSecond: 30, brightness: 1.3 }, -14);
screen("Monitor Near", [0, 1.2, 3], [1.12, 0.63, 0.04], { shows: 0, camera: near, width: 512, height: 288, perSecond: 15, plain: true, brightness: 1.3 });
screen("Monitor Copy", [1.25, 1.2, 2.9], [1.12, 0.63, 0.04], { shows: 2, other: "Vault", brightness: 1.3 }, 14);
screen("Wall Screen", [0, 2.45, 3.36], [2.7, 1.52, 0.05], { shows: 1, film: "Content/Films/Flight.mp4", name: "Film", brightness: 1.2, volume: 0.6 });
add("Projector", { Transform: { position: [2.2, 2.2, 0.4], rotation: turn(-90, 4) }, Light: { type: 2, castShadows: true, intensity: 240, color: [1, 1, 1], range: 10, innerCone: 14, outerCone: 19, pattern: "live://Film", wholePicture: true } });
box("Pillar", [3.6, 0.6, 0.2], [0.3, 1.2, 0.3]);
e.push({ name: "Menu", uuid: id(), class: "Content/Classes/Examples/ItemMenu.achclass", components: { Transform: {} } });
add("Eye", { Transform: { position: [-0.2, 1.65, -2.6], rotation: turn(4, 2) }, Camera: { priority: 90, fov: 74 } });
fs.writeFileSync(path.join(root, "Content", "Scenes", "Screens.achscene"), JSON.stringify({ format: "AcheronScene", version: 1, entities: e }, null, 1) + "\n");

let w = 10;
const item = (thing, name, more = {}) => ({ type: "column", id: w++, name: name + " Card", style: "Goal", spacing: 4, align: "center", children: [
    { type: "thing", id: w++, name, thing, size: [170, 170], turnSpeed: 40, tilt: 14, ...more }, { type: "text", id: w++, name: name + " Text", text: name, fontSize: 18 }] });
const ui = { format: "AcheronInterface", version: 1, name: "Items", reference: [1920, 1080], safeArea: [40, 40], styleSheet: "Content/Interface/Default.achstyle", root: { type: "overlay", id: 1, name: "Root", anchors: [0, 0, 1, 1], children: [
    { type: "row", id: 2, name: "Items", anchors: [0.5, 1, 0.5, 1], pivot: [0.5, 1], spacing: 14, children: [
        item("builtin://mesh/torus", "Ring", { material: "builtin://material/Gold" }),
        item("Content/Classes/Library/Pickup.achclass", "Coin"),
        item("builtin://mesh/cone", "Spike", { material: "builtin://material/Copper", turn: 30 })] },
    { type: "image", id: 3, name: "Vault", texture: "live://Vault", size: [320, 180], anchors: [1, 0, 1, 0], pivot: [1, 0] }] } };
fs.writeFileSync(path.join(root, "Content", "Interface", "Examples", "Items.achui"), JSON.stringify(ui, null, 1) + "\n");
console.log("the scene and the interface are made");
