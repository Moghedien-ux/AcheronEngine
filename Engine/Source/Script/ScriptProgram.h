#pragma once
// Bytecode of AcheronScript (T21.3): a register machine, 8 bytes per instruction.
//
// A program belongs to one entity class (or to one script of a ScriptComponent). The scripts of the class and of its parent
// classes are its layers, compiled together: one set of variables, functions of a later layer replace those of an earlier one,
// and the names of properties, parts and component fields are looked up while compiling, not while running.
#include "ScriptAst.h"
#include <Acheron/Reflect/Reflect.h>
#include <Acheron/Script/ScriptValue.h>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::entity { class EntityClass; }

namespace acheron::script
{
    // a, b, c: registers unless noted; as an operand with kConstant set it is a constant.
    enum class Op : u8
    {
        Move,        // a = b
        Self, Sender,// a = the entity / who sent the message
        GetVar, SetVar,        // a = variable b; variable a = b
        ReadProp, WriteProp,      // a = property (field ref) b; property a = b
        GetField, SetField,    // a = field c of entity b; field c of entity a = b.   entity kSelf: the own one; flag 1..3: only x, y, z
        AddField,              // field c of entity a += b (flag 1: -=): keeps the precision of positions far away
        GetMember, SetMember,  // a = b.name[c]; a.name[c] = b   vec3: x y z len; entity: its properties and variables; list: count
        GetIndex, SetIndex,    // a = b[c]; a[b] = c
        Part,        // a = part b (an entity of the class)
        List,        // a = [ b, b + 1, ... ] (c of them)
        Add, Sub, Mul, Div, Mod, Eq, Neq, Lt, Le,  // a = b op c
        Neg, Not, Truth,                           // a = op b
        Jump,        // to b
        JumpIf, JumpIfNot,     // a ? to b
        Iterate,     // a: list or number, a + 1: index, a + 2 = the element; to b at the end
        Call,        // a: first argument, then the result; function b, c arguments
        Native,      // the same with native function b
        Method,      // a: object, then arguments; a = result; name b, c arguments
        Super,       // a: first argument; the handler of the parent class for event name b
        Return,      // a
        Spawn,       // function b goes on with a copy of the first a registers; this one goes on too
        Wait,        // a seconds; flag 1: since it was last due (every); flag 2: until the next frame
        Send,        // a: receiver (nil: only listeners), arguments, delay; message name b, c arguments
        Error,       // text = constant a
        Node,        // only for the Studio, see ScriptDebugger: here node a (of Program::nodes) begins
        Watch        // the same: b is the value of watch a
    };
    inline constexpr u16 kConstant = 0x8000, kSelf = 0xFFFF;

    struct Instr { Op op{ Op::Move }; u8 flag{ 0 }; u16 a{ 0 }, b{ 0 }, c{ 0 }; };
    static_assert(sizeof(Instr) == 8);

    struct Code
    {
        std::string name;
        std::vector<Instr> code;
        std::vector<u32> lines;
        u16 registers{ 0 }, params{ 0 }, layer{ 0 };
    };

    struct FieldRef
    {
        const reflect::TypeInfo* type{ nullptr };  // component; null: a property of the class
        reflect::FieldInfo field;
        std::vector<Value> enumValues;
    };

    struct Layer
    {
        std::string path;
        struct Handler { u32 code{ 0 }; bool replaces{ false }; };
        std::unordered_map<std::string, Handler> handlers;
        i32 setup{ -1 };
        bool graph{ false };  // its lines are nodes
    };

    struct Program
    {
        std::vector<Code> codes;
        std::vector<Value> constants;
        std::vector<FieldRef> fields;
        std::vector<std::string> names, variables, parts;  // parts: paths below the root of the instance
        std::unordered_map<std::string, u32> functions;    // of the last layer that has them
        std::unordered_map<std::string, u32> variableIndex;
        std::vector<Layer> layers;
        struct NodeRef { u32 layer{ 0 }, node{ 0 }; std::string pin; };
        std::vector<NodeRef> nodes, watches;
        std::shared_ptr<const reflect::TypeInfo> properties;  // the field refs without a component count from here
        mutable u64 hash{ 0 };       // see programHash()
        mutable std::set<u64> told;  // errors are logged once per line
    };

    // T21.7: the same for programs in which a saved handler can go on.
    [[nodiscard]] u64 programHash(const Program& p);

    struct ScriptSource { std::string path; const std::string* text{ nullptr }; };

    // Root class first. `cls` may be null (ScriptComponent). Null with "path: Line n: ..." in `error`.
    // watched: with Op::Node and Op::Watch for the graphs among them.
    std::shared_ptr<const Program> compileProgram(const std::vector<ScriptSource>& sources, const entity::EntityClass* cls, std::string& error, bool watched = false);

    [[nodiscard]] FieldRef makeFieldRef(const reflect::TypeInfo* type, const reflect::FieldInfo& field);
}
