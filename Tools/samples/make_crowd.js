// T26.12: Content/Scenes/Crowd.achscene and the classes Passer*: people who cross a square, each on a way of their own. node Tools/samples/make_crowd.js [people]
const fs = require("fs"), path = require("path"), root = path.join(__dirname, "..", "..");
const write = (file, o) => fs.writeFileSync(path.join(root, file), typeof o === "string" ? o : JSON.stringify(o, null, 1) + "\n");
const count = +(process.argv[2] ?? 500), HALF = 44, people = "Content/Valley/People/";
let seed = 7; const rnd = () => (seed = (seed * 1103515245 + 12345) % 2147483648) / 2147483648;

write("Content/Classes/Examples/Passer.achscript", `// T26.12: walks to a place somewhere on the square, stands a little, walks on.
property half : Float = 40 (min 1, max 1000, label "Half Side of the Square (m)")
property rest : Float = 3 (min 0, max 600, label "Rest (s)")

on start() {
    NavAgent.speed = random(1.1, 1.7)
    wait random(0, 1) s
    walk()
}
on arrived() {
    wait random(0, rest) s
    walk()
}
on pathFailed() {
    wait 1 s
    walk()
}
fn walk() { moveTo(vec3(random(-half, half), 0, random(-half, half))) }
`);
write("Content/Classes/Examples/Passer.achclass", { format: "AcheronClass", version: 1, name: "Passer", abstract: true, parent: "Content/Classes/Library/Character.achclass", settings: { logic: "Content/Classes/Examples/Passer.achscript" },
  components: { CharacterController: { radius: 0.3, height: 1.8, moveSpeed: 2, walkSpeed: 1.4, sprintMultiplier: 1, turnSpeedDegrees: 360, enablePlayerInput: false }, NavAgent: { speed: 1.4, radius: 0.35, acceleration: 4 } } });
const LOOKS = ["Walker", "WalkerElder", "WalkerSmith"], kind = look => "Passer" + (look.slice(6) || "Young");
for (const look of LOOKS) {
  const file = people + look + ".gltf", g = JSON.parse(fs.readFileSync(path.join(root, file)));
  write(`Content/Classes/Examples/${kind(look)}.achclass`, { format: "AcheronClass", version: 1, name: kind(look), parent: "Content/Classes/Examples/Passer.achclass",
    children: g.meshes[0].primitives.map((p, i) => ({ id: "Part" + i, name: g.materials[p.material].name, components: { Transform: { rotation: [0, 1, 0, 0] }, MeshRenderer: { mesh: `${file}#mesh0/${i}`, material: `${file}#material${p.material}` },
      SkinnedMesh: { skeleton: `${file}#skin0`, animGraph: people + "WalkerFollows.achanimgraph", useAnimGraph: true, playing: true } } })) });
}
let n = 0; const id = () => "0000000026dc" + (0x1000 + n++).toString(16), e = [];
const add = (name, components, more = {}) => e.push({ name, uuid: id(), components, ...more });
const turn = (yaw, pitch) => { const y = yaw * Math.PI / 360, p = pitch * Math.PI / 360; return [Math.cos(y) * Math.sin(p), Math.sin(y) * Math.cos(p), -Math.sin(y) * Math.sin(p), Math.cos(y) * Math.cos(p)]; };
add("Environment", { Transform: {}, Environment: { cloudCoverage: 0.4, exposure: 0.4 } });
add("Sun", { Transform: { position: [0, 60, 0], rotation: turn(140, 38) }, Light: { type: 0, color: [1, 0.93, 0.82], intensity: 7, castShadows: true } });
const block = (name, at, size, material) => add(name, { Transform: { position: at }, Block: { shape: 0, size: size.map(v => v * 2), tile: 2 }, MeshRenderer: { material: "builtin://material/" + material }, Collider: { shape: 4 } });
block("Square", [0, -0.5, 0], [HALF + 6, 0.25, HALF + 6], "Rough Stone");
for (const [x, z, w, d, h] of [[0, 0, 2.5, 2.5, 1.2], [-20, 14, 1, 7, 2.2], [18, -16, 7, 1, 2.2], [22, 22, 1.2, 1.2, 3.5], [-24, -20, 1.2, 1.2, 3.5]]) block("Wall", [x, 0, z], [w, h, d], "Rough Stone");
for (let i = 0; i < count; ++i) add("Passer " + (i + 1), { Transform: { position: [(rnd() * 2 - 1) * (HALF - 4), 0, (rnd() * 2 - 1) * (HALF - 4)], rotation: turn(rnd() * 360, 0) } }, { class: `Content/Classes/Examples/${kind(LOOKS[i % 3])}.achclass` });
add("Camera", { Transform: { position: [0, 3.2, -46], rotation: turn(0, 8) }, Camera: { primary: true, fov: 60 } });
write("Content/Scenes/Crowd.achscene", { format: "AcheronScene", version: 1, entities: e });
console.log(count + " people, " + e.length + " entities");
