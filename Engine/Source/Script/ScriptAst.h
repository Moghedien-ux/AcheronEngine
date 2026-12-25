#pragma once
// Syntax tree of AcheronScript (T21.3). The parser makes it from text, the visual graph (T21.4) makes it from nodes; the
// compiler (ScriptCompiler.cpp) turns it into bytecode.
//
//   property openAngle : Float = 90 (min 0, max 180, tooltip "How far it opens")
//   var open = false
//
//   on start() { ... }                    built-in events: start, update(dt), stop
//   on interact(from) { toggle() }        every other name is a message
//   override on interact(from) { super(from) }    instead of the parent class's handler
//
//   fn toggle() {
//       open = !open
//       wait 0.5                          the rest runs later; everything else goes on
//       wait until Transform.position.y > 2
//       send handle.glow(1.5) after 2     a message to an entity; `send ping()` only reaches listeners
//       handle.Light.intensity = 4        fields of all components
//       after 3 { open = false }          every 0.5 { ... }
//       say "Who is there?"               goes on when the player has read it; say other: "Me." for 2
//       choice "Let you in?" {            the answers the player can give
//           "Yes" { open = true }
//           "Take this" if fact("coins") >= 5 { addFact("coins", -5)  open = true }
//       }
//   }
#include <Acheron/Core/Json.h>
#include <Acheron/Script/ScriptValue.h>
#include <memory>
#include <string>
#include <vector>

namespace acheron::script
{
    enum class Tok : u8
    {
        Eof, Ident, Number, String,
        Var, Fn, If, Else, While, For, Return, True, False, Nil, In, Break, Continue,
        LParen, RParen, LBrace, RBrace, LBracket, RBracket, Comma, Semicolon, Dot, Colon, Question,
        Plus, Minus, Star, Slash, Percent, Bang,
        Assign, PlusAssign, MinusAssign, StarAssign, SlashAssign, Eq, Neq, Lt, Le, Gt, Ge, And, Or
    };

    struct Expr
    {
        enum class Kind : u8
        {
            Literal, Name, List,
            Unary,        // op rhs
            Binary,       // lhs op rhs; And and Or evaluate rhs only when needed
            Choose,       // cond ? lhs : rhs
            Member,       // lhs.name
            Index,        // lhs[rhs]
            Call,         // name(args)
            CallMember,   // lhs.name(args); lhs null: super.name(args)
            CallSuper,    // super(args): the handler of the parent class for this event
            Assign        // lhs op= rhs; op Assign: plain
        } kind{ Kind::Literal };
        Tok op{ Tok::Eof };
        Value literal;
        std::string name;
        std::unique_ptr<Expr> cond, lhs, rhs;
        std::vector<std::unique_ptr<Expr>> args;
        u32 line{ 1 };      // of a graph: the node
        i32 watch{ -1 };    // of a graph: its value is shown on this wire, see Script::watches
    };
    using ExprPtr = std::unique_ptr<Expr>;

    struct Stmt
    {
        enum class Kind : u8
        {
            Expr, Var, Block, If, While, For, ForIn, Return, Break, Continue,
            Wait,         // expr seconds; none: until the next frame
            WaitUntil,    // expr
            After, Every, // expr seconds, body
            Send          // target (may be null), name, args, expr = delay
        } kind{ Kind::Expr };
        std::string name;
        ExprPtr expr, target, step;
        std::vector<ExprPtr> args;
        std::unique_ptr<Stmt> init, body, otherwise;
        std::vector<std::unique_ptr<Stmt>> block;
        u32 line{ 1 };
        bool node{ false };  // of a graph: here its node begins
    };
    using StmtPtr = std::unique_ptr<Stmt>;

    // T24.3: what `say` and `choice` stand for. They ask in every frame whether the line is over and which answer was given, so the
    // conversation goes wherever the script goes: into a saved game, or away with it. Speaker, voice, seconds, question may be null.
    struct Answer { ExprPtr text, open; StmtPtr body; };
    StmtPtr sayStatement(u32 line, ExprPtr speaker, ExprPtr text, ExprPtr voice, ExprPtr seconds);
    StmtPtr choiceStatement(u32 line, ExprPtr speaker, ExprPtr question, std::vector<Answer> answers);

    struct Function
    {
        std::string name;
        std::vector<std::string> params;
        StmtPtr body;
        bool isEvent{ false }, isOverride{ false };
        u32 line{ 1 };
    };

    struct Variable { std::string name; u32 line{ 1 }; };

    struct Script
    {
        JsonValue::Array properties;  // as in a class file
        std::vector<Variable> variables;
        std::vector<StmtPtr> setup;   // run once when the script is made: starting values (Stmt::Var) and statements outside of functions
        std::vector<Function> functions;
        struct Watch { u32 node{ 0 }; std::string pin; };
        std::vector<Watch> watches;
        bool graph{ false };          // made from nodes (T21.4)
        bool lenient{ true };         // component scripts of before T21.3: assigning to an unknown name makes a local variable
    };

    // False with "Line n: ..." in `error`.
    bool parseScript(const std::string& source, Script& out, std::string& error);
    bool parseExpression(const std::string& source, ExprPtr& out, std::string& error);  // error without the line
}
