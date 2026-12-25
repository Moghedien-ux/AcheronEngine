#pragma once
// =====================================================================================
// Entity classes (T21.1). A class (.achclass, JSON) describes a kind of thing once: components with their values, child
// entities, properties of its own, its logic and how often it updates. A class inherits from another one and holds only what
// it changes. The scene holds instances; an instance saves only what differs from its class.
//
//   class file:  { "format": "AcheronClass", "version": 1, "name": "Door", "parent": "Classes/Interactable.achclass",
//                  "properties": [ { "name": "openAngle", "type": "Float", "default": 90, "min": 0, "max": 180 } ],
//                  <difference from the parent> }
//   instance:    { "uuid", "name", "class": "Classes/Door.achclass", <difference from the class> }
//   difference:  "settings", "values" (own properties), "components": { type: { field: value } }, "removed": [ type ],
//                "children": [ { "id", "name", "class"?, <difference> } ], "removedChildren": [ id ], "extra": [ entities ]
//
// References between the entities of one class are stored as nodeUuid(kTemplateRoot, path) and turned into the real uuids when
// an instance is made; those are nodeUuid(uuid of the instance, path), so they never have to be saved.
// =====================================================================================

#include <Acheron/Reflect/Reflect.h>
#include <Acheron/World/Scene.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::content { class AssetDatabase; }

namespace acheron::entity
{
    using ecs::EntityId;
    class EntityClass;

    // T25.8: who decides what the entities of a class do.
    enum class NetworkMode : i32
    {
        Shared = 0,      // the server runs its logic, everybody sees the same
        SharedLogic = 1, // the same, and its logic runs on every computer: isServer() tells which one it is
        Own = 2          // every computer has its own: effects, zones that change light or camera
    };

    // What every class can set, inherited value by value.
    struct ClassSettings
    {
        std::string logic;            // name in the LogicRegistry (EntityRuntime.h) or path of a script; runs on top of the parent's
        f32 updateNear{ 25.0f };      // metres from the nearest viewer: updated every frame up to here, less often beyond
        f32 updateSleep{ 150.0f };    // from here on not at all, until a message arrives; 0 = never sleeps, updates every frame
        f32 updateInterval{ 0.0f };   // seconds between updates at least
        // T25.8, in a game on several computers (Net/NetGame.h):
        NetworkMode network{ NetworkMode::Shared };
        f32 networkRange{ 150.0f };   // metres from a player: farther ones are not sent to that player; 0 = always
        f32 networkRate{ 30.0f };     // at most so many times per second
        std::string networkMessages;  // "buy, vote": messages that other computers may send to it
    };

    [[nodiscard]] const reflect::TypeInfo& classSettingsType();

    struct ComponentTemplate
    {
        const reflect::TypeInfo* type{ nullptr };
        std::shared_ptr<const void> object;  // shared by the classes that do not change it
    };

    struct ClassNode
    {
        std::string id;    // unique among its siblings; "" for the root
        std::string name;
        std::shared_ptr<const EntityClass> cls;  // the node is itself an instance of a class
        reflect::DynamicObject values;           // properties of the class (root and nested instances)
        std::vector<ComponentTemplate> components;
        std::vector<ClassNode> children;
        [[nodiscard]] const ComponentTemplate* component(const reflect::TypeInfo* type) const noexcept;
        [[nodiscard]] const ClassNode* child(std::string_view childId) const noexcept;
    };

    // A class with everything it inherits. Never changes; a changed class file makes a new one.
    class EntityClass
    {
    public:
        u64 id{ 0 };
        std::string name, path;
        bool isAbstract{ false };
        std::shared_ptr<const EntityClass> parent;
        ClassSettings settings;
        ClassNode root;                                       // root.values holds the defaults of the properties
        std::shared_ptr<const reflect::TypeInfo> properties;  // those of the parents first, at the same offsets
        std::vector<u64> madeOf;                              // this class, its parents and the classes of its nodes
        std::vector<std::string> logic;                       // T21.3: of the parents first, then its own
        mutable std::shared_ptr<const void> compiled;         // the scripts among them (ScriptLogic.cpp)
        mutable std::vector<std::string> draftParts;          // paths of the parts a class being edited has only in its scene
        [[nodiscard]] bool isA(u64 classId) const noexcept;
    };

    // On every entity of an instance. Not reflected: the ClassLibrary saves and loads it.
    struct ClassInstanceComponent
    {
        reflect::AssetRef cls{};                     // root and nested instances only
        std::shared_ptr<const EntityClass> resolved;  // the state of the class this instance was made or updated with
        std::string node;                            // ClassNode::id when the class above has this entity as a part; else ""
        reflect::DynamicObject values;
        JsonValue missing;                           // the class file was not found: the saved text, written back as it was
    };

    inline constexpr u64 kTemplateRoot = 0x5C1A55C1A55ull;
    // path = ids joined by '/'; nodeUuid(root, "a/b") == nodeUuid(nodeUuid(root, "a"), "b")
    [[nodiscard]] u64 nodeUuid(u64 root, std::string_view path) noexcept;

    // Where the value of a field comes from.
    enum class Origin : u8
    {
        None,       // not part of a class
        Inherited,  // as in the class
        Changed,    // the class has another value
        Own         // the class does not have this component
    };

    class ClassLibrary : NonCopyable
    {
    public:
        explicit ClassLibrary(content::AssetDatabase& assets) : m_assets(assets) {}

        // Null when the class or one of its parents is missing or inherits from itself.
        [[nodiscard]] std::shared_ptr<const EntityClass> find(u64 classId);

        EntityId spawn(world::Scene& scene, u64 classId, const DVec3& position, const Quat& rotation = Quat::identity(),
                       EntityId parent = ecs::kNullEntity, u64 uuid = 0);

        // Replaces the text of a class. Instances keep the old state until refresh().
        bool setClassJson(u64 classId, std::string json);
        void forget(u64 classId);  // the class and all that are made of it are resolved again when needed
        void forgetLogic(std::string_view logic);  // T21.3: the same for all classes that use this script or C++ logic
        // Brings the instances of changed classes up to date in place: what an instance had changed stays, ids and running state too.
        u32 refresh(world::Scene& scene);

        // The text of a class that describes this entity with its children: the difference from its class when it is an instance.
        [[nodiscard]] std::string describe(const world::Scene& scene, EntityId e, const std::string& name);

        // A part of an instance (or of an entity without a class) by its path, like "Panel/Handle"; those the class does not know
        // go by name. Null if there is none.
        [[nodiscard]] static EntityId part(const world::Scene& scene, EntityId root, std::string_view path);
        void setDraftParts(u64 classId, std::vector<std::string> paths);

        [[nodiscard]] static EntityId instanceRoot(const world::Scene& scene, EntityId e);  // the nearest one; null if none
        // What the class says about this entity: a part of the instance above it, or the root of its own class. Null for others.
        // `top`: the outermost instance it belongs to.
        [[nodiscard]] static const ClassNode* templateOf(const world::Scene& scene, EntityId e, EntityId* top = nullptr);
        [[nodiscard]] static Origin origin(const world::Scene& scene, EntityId e, const reflect::TypeInfo& type, const reflect::FieldInfo& field);
        static void resetField(world::Scene& scene, EntityId e, const reflect::TypeInfo& type, const reflect::FieldInfo& field);  // back to the class
        static void unlink(world::Scene& scene, EntityId instanceRoot);  // plain entities from now on; nested instances stay instances

        // An instance of `classId` with `json` (a difference, as in a class file) applied, new parts included. For ClassDraft.
        EntityId spawnWith(world::Scene& scene, u64 classId, const JsonValue& json);

        // Used by Scene.
        [[nodiscard]] JsonValue save(const world::Scene& scene, EntityId root) const;
        using UuidMap = std::unordered_map<u64, u64>;
        EntityId load(world::Scene& scene, const JsonValue& json, EntityId parent, bool freshUuids, UuidMap* renamed);
        static void remapRefs(world::Scene& scene, EntityId root, const UuidMap& map);  // the whole tree below root

    private:
        std::shared_ptr<const EntityClass> resolve(u64 classId, std::vector<u64>& stack);
        void applyDifference(ClassNode& node, const JsonValue& json, const std::string& path, bool instance, std::vector<u64>& stack, std::vector<u64>* madeOf);
        EntityId spawnNode(world::Scene& scene, const ClassNode& node, const std::shared_ptr<const EntityClass>& cls, EntityId parent, u64 rootUuid,
                           const std::string& path, const UuidMap& refs);
        void loadExtra(world::Scene& scene, const JsonValue& json, EntityId e, bool freshUuids);
        void difference(JsonValue::Object& out, const world::Scene& scene, EntityId e, const ClassNode& node, const UuidMap& refs) const;
        void updateNode(world::Scene& scene, EntityId e, const ClassNode& before, const ClassNode& after, const std::string& path, u64 rootUuid, const UuidMap& refs);

        content::AssetDatabase& m_assets;
        std::unordered_map<u64, std::vector<std::string>> m_draftParts;
        std::unordered_map<u64, std::shared_ptr<const EntityClass>> m_classes;  // null = looked for and unusable
    };

    // Reads a .achclass file into the asset database; 0 if it is none. `path` is also looked for below the content root.
    u64 loadClassFile(content::AssetDatabase& assets, const std::string& path);

    // A class being edited: an instance in some scene of a hidden class that only has the head of the real one (parent, settings,
    // properties). Whatever is changed on the instance with the usual tools is the difference from the parent.
    class ClassDraft
    {
    public:
        // Null entity when the class cannot be used. classId may be a class without content (new).
        static EntityId open(content::AssetDatabase& assets, world::Scene& scene, u64 classId, ClassDraft& out);
        void close(content::AssetDatabase& assets);

        [[nodiscard]] JsonValue::Object head(content::AssetDatabase& assets) const;
        void setHead(content::AssetDatabase& assets, world::Scene& scene, JsonValue::Object head);  // keeps the instance's values
        // Current values of the properties of this class become their defaults in the head. Do this before changing properties.
        void bake(content::AssetDatabase& assets, world::Scene& scene);
        [[nodiscard]] std::string text(content::AssetDatabase& assets, const world::Scene& scene) const;  // the class file
        void syncParts(content::AssetDatabase& assets, const world::Scene& scene) const;  // T21.3: scripts of the class know the parts it has now
        [[nodiscard]] EntityId root(const world::Scene& scene) const { return scene.findByUuid(rootUuid); }

        u64 classId{ 0 }, draftId{ 0 }, rootUuid{ 0 };
        std::string name;
    };

    inline constexpr std::string_view kDraftPrefix = "edit://";  // not listed, not packed
}
