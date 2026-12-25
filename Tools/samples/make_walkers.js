// T26.11: Content/Scenes/MotionMatching.achscene and the graphs Content/Valley/People/Walker*.achanimgraph. node Tools/samples/make_walkers.js
// Three people walk and run the same way: one moved by its clips, one moved by its controller with clips that follow, one played with W A S D.
const fs = require("fs"), path = require("path"), root = path.join(__dirname, "..", "..");
const write = (file, o) => fs.writeFileSync(path.join(root, file), typeof o === "string" ? o : JSON.stringify(o, null, 1) + "\n");
const WALKER = "Content/Valley/People/Walker.gltf", g = JSON.parse(fs.readFileSync(path.join(root, WALKER)));
const clips = g.animations.map((a, i) => `${WALKER}#anim${i}`);
const graph = moves => ({ format: "AcheronAnimGraph", version: 1, name: moves ? "Walker" : "WalkerFollows", nextId: 2, parameters: [], layers: [{ name: "Body", weight: 1, entryState: "Move", transitions: [],
  states: [{ id: 1, name: "Move", kind: "Match", pos: [100, 120], clips, match: { moves, path: 3, body: 1, reach: moves ? 0.3 : 0.2, hold: true, every: 0.1, blend: 0.25, steer: 160 } }] }] });
write("Content/Valley/People/Walker.achanimgraph", graph(true));
write("Content/Valley/People/WalkerFollows.achanimgraph", graph(false));

let n = 0; const id = () => "0000000026db" + (0x1000 + n++).toString(16), e = [];
const add = (name, components, more = {}) => { const o = { name, uuid: id(), components, ...more }; e.push(o); return o; };
const turn = (yaw, pitch) => { const y = yaw * Math.PI / 360, p = pitch * Math.PI / 360; return [Math.cos(y) * Math.sin(p), Math.sin(y) * Math.cos(p), -Math.sin(y) * Math.sin(p), Math.cos(y) * Math.cos(p)]; };
const person = (name, position, moves, controller, more = {}) => add(name, { Transform: { position }, CharacterController: { radius: 0.3, height: 1.8, moveSpeed: 2.9, walkSpeed: 1.4, sprintMultiplier: 1, turnSpeedDegrees: moves ? 0 : 360, acceleration: 8, ...controller }, ...more },
  { children: g.meshes[0].primitives.map((p, i) => ({ name: g.materials[p.material].name, uuid: id(), components: { Transform: { rotation: [0, 1, 0, 0] }, MeshRenderer: { mesh: `${WALKER}#mesh0/${i}`, material: `${WALKER}#material${p.material}` },
    SkinnedMesh: { skeleton: `${WALKER}#skin0`, animGraph: `Content/Valley/People/Walker${moves ? "" : "Follows"}.achanimgraph`, useAnimGraph: true, playing: true } } })) });
const tour = `// The same way for both: a start, corners, a turn on the spot, a run, stops.
var base = vec3(0)

fn go(x, z, speed) {
    var goal = base + vec3(x, 0, z)
    var left = vec3(goal.x - worldPos().x, 0, goal.z - worldPos().z)
    while (length(left) > 0.4) {
        move(normalize(left) * speed)
        wait 0.02 s
        left = vec3(goal.x - worldPos().x, 0, goal.z - worldPos().z)
    }
}
fn stand(seconds) {
    move(vec3(0))
    wait seconds s
}
on start() {
    base = worldPos()
    while (true) {
        stand(1.5)
        go(0, 5, 1.4)
        go(2, 7, 1.4)
        stand(1.5)
        go(2, 1, 1.4)
        go(-1.5, 1, 2.6)
        go(-1.5, 9, 2.8)
        go(0, 0, 2.8)
        log("Walker round:", worldPos() - base)
    }
}
`;
add("Environment", { Transform: {}, Environment: { cloudCoverage: 0.35, exposure: 0.4 } });
add("Sun", { Transform: { position: [0, 60, 0], rotation: turn(150, 40) }, Light: { type: 0, color: [1, 0.93, 0.82], intensity: 7, castShadows: true } });
add("Floor", { Transform: { position: [0, -0.5, 0] }, Block: { shape: 0, size: [60, 0.5, 60], tile: 2 }, MeshRenderer: { material: "builtin://material/Prototype Grid" }, Collider: { shape: 4 } });
person("Led By Clips", [-3, 0, 0], true, { enablePlayerInput: false }, { Script: { inlineSource: tour } });
person("Followed By Clips", [3, 0, 0], false, { enablePlayerInput: false }, { Script: { inlineSource: tour } });
person("Player", [0, 0, -6], true, { enablePlayerInput: true });
add("Camera", { Transform: { position: [0, 2.6, -11], rotation: turn(0, 8) }, Camera: { primary: true, fov: 60 } });
write("Content/Scenes/MotionMatching.achscene", { format: "AcheronScene", version: 1, entities: e });
console.log(clips.length + " clips, " + e.length + " entities");
