#pragma once
// Abstract syntax tree of the supported Verilog-2005 / SystemVerilog (IEEE 1800-2017) synthesizable subset.
//
// The parser produces the "surface" AST, which contains every convenience construct (generate blocks, loops,
// functions/tasks, typedefs, packed structs, memories, chained selects, casts, `inside` ...). The specializer
// (frontend/specialize.hpp) expands a module for concrete parameter values into the "core" AST, in which only
// the original Verilog-2005 constructs remain (plus signed/cast/wildcard extensions); the elaborator and the
// RTL reference interpreter work on the core AST only.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "coreflow/utils/diagnostics.hpp"
#include "coreflow/utils/json.hpp"

namespace coreflow::ast {

enum class ExprKind : uint8_t {
    Number,
    Ident,
    BitSelect,
    PartSelect,
    Unary,
    Binary,
    Ternary,
    Concat,
    Replicate,
    Cast,  // core: resize and/or re-sign `ops[0]` (castWidth > 0: result width; castSign: 0 keep, 1 signed, 2
           // unsigned)
    // ---- surface-only forms (removed by the specializer)
    Index,     // ops {base, index}
    RangeSel,  // ops {base, msb, lsb}
    PlusSel,   // ops {base, start, width}; `down` selects the `-:` form
    Member,    // ops {base}; name = field
    Call,      // name(args...) - function or system function
    TypeCast,  // name = type name or "signed"/"unsigned"; ops {inner}, or {size, inner} when name is empty
    Inside,    // ops {subject, items...}; InsideRange items hold {lo, hi}
    InsideRange,
    Pattern  // '{...}: ops = items, keys[i] = member / "default" / "" (positional)
};

enum class UnaryOp : uint8_t {
    Plus,
    Minus,
    BitNot,
    LogicNot,
    RedAnd,
    RedNand,
    RedOr,
    RedNor,
    RedXor,
    RedXnor
};
enum class BinaryOp : uint8_t {
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Pow,
    BitAnd,
    BitOr,
    BitXor,
    BitXnor,
    LogicAnd,
    LogicOr,
    Eq,
    Neq,
    CaseEq,
    CaseNeq,
    Lt,
    Le,
    Gt,
    Ge,
    Shl,
    Shr,
    Ashl,
    Ashr,
    WildEq,  // ==?  (right operand may carry wildcard bits)
    WildNeq  // !=?
};

const char* toString(UnaryOp op);
const char* toString(BinaryOp op);

struct Expr;
using ExprPtr = std::unique_ptr<Expr>;

struct Expr {
    ExprKind kind = ExprKind::Number;
    SourceLoc loc;
    // Number
    uint64_t value = 0;
    int width = 0;  // 0 = unsized
    bool isSigned = false;
    bool fill = false;    // '0 / '1: every bit of the context takes `value` (0 or 1)
    uint64_t xzMask = 0;  // wildcard (x/z/?) bits of a literal; legal only in case labels and ==? / inside
    int castWidth = 0;    // Cast
    int castSign = 0;     // Cast: 0 keep, 1 signed, 2 unsigned
    bool down = false;    // PlusSel: `-:`
    std::vector<std::string> keys;  // Pattern
    // Ident / BitSelect / PartSelect: base signal name
    std::string name;
    UnaryOp uop = UnaryOp::Plus;
    BinaryOp bop = BinaryOp::Add;
    // children:  BitSelect {index}; PartSelect {msb, lsb}; Unary {a}; Binary {a, b};
    //            Ternary {cond, then, else}; Concat {items (msb first)}; Replicate {count, Concat}
    std::vector<ExprPtr> ops;
};

enum class StmtKind : uint8_t {
    Empty,
    Block,
    Blocking,
    NonBlocking,
    If,
    Case,
    // ---- surface-only forms (removed by the specializer)
    For,
    While,
    Repeat,
    Foreach,
    Call,
    Return,
    Break,
    Continue,
    DeclStmt
};

struct Stmt;
using StmtPtr = std::unique_ptr<Stmt>;

struct CaseItem {
    std::vector<ExprPtr> labels;  // empty + isDefault for `default`
    bool isDefault = false;
    StmtPtr body;
    SourceLoc loc;
};

enum class Direction : uint8_t { None, Input, Output, Inout };
enum class NetKind : uint8_t {
    None,
    Wire,
    Reg,
    Logic
};  // Logic: SystemVerilog variable (assign or procedural)

/// A packed/unpacked range `[msb:lsb]`.
struct Range {
    ExprPtr msb, lsb;
};

/// A data type as written: base keyword or typedef name, signedness and packed dimensions.
struct DataType {
    std::string typeName;  // typedef / enum / struct name (possibly "pkg::name"); empty for built-in types
    NetKind net = NetKind::None;
    bool isSigned = false;
    bool hasType = false;     // a type was written (logic, int, a typedef, ...)
    std::vector<Range> dims;  // packed dimensions, outermost first
};

struct Decl {
    std::string name;
    Direction dir = Direction::None;
    NetKind net = NetKind::None;
    ExprPtr msb, lsb;  // first packed dimension; null for scalars
    bool isSigned = false;
    ExprPtr init;  // `wire x = expr;`
    SourceLoc loc;
    std::string typeName;          // typedef / enum / struct type name (resolved by the specializer)
    std::vector<Range> extraDims;  // further packed dimensions (`logic [3:0][7:0] x`)
    std::vector<Range> udims;      // unpacked dimensions (memories); `[N]` is stored as [0:N-1]
    bool isTemp = false;           // compiler temporary (function arguments/locals): never a register
};

struct Stmt {
    StmtKind kind = StmtKind::Empty;
    SourceLoc loc;
    std::vector<StmtPtr> body;  // Block
    ExprPtr lhs, rhs;           // assignments
    ExprPtr cond;               // If condition / Case subject / loop condition / Repeat count
    StmtPtr thenStmt, elseStmt;
    std::vector<CaseItem> items;
    bool isCasez = false;
    bool isCasex = false;
    bool isInside = false;          // `case (x) inside`
    StmtPtr init, step;             // For
    std::string label;              // block label
    std::string name;               // Call: task / system task name; Foreach: array name
    std::vector<ExprPtr> args;      // Call
    std::vector<Decl> decls;        // DeclStmt, and `for (int i = ...)`
    std::vector<std::string> vars;  // Foreach loop variables
};

struct ParamDecl {
    std::string name;
    ExprPtr value;
    bool isLocal = false;
    bool isType = false;  // `parameter type T = ...` (unsupported, reported)
    DataType type;        // declared type (width / signedness applied to the value), if any
    SourceLoc loc;
};

struct ContAssign {
    ExprPtr lhs, rhs;
    SourceLoc loc;
};

/// `posedge x` / `negedge x` item of a sensitivity list; `signal` is an identifier or a constant bit-select.
struct EdgeEvent {
    bool positive = true;
    ExprPtr signal;
    SourceLoc loc;
};

enum class AlwaysKind : uint8_t {
    Plain,
    Comb,
    FF,
    Latch
};  // always / always_comb / always_ff / always_latch

struct AlwaysBlock {
    StmtPtr body;
    AlwaysKind kind = AlwaysKind::Plain;
    bool star = false;               // @(*) or @* (or always_comb / always_latch)
    std::vector<std::string> level;  // names in a level-sensitive list
    bool hasEdge = false;            // posedge/negedge in the sensitivity list
    std::vector<EdgeEvent> edges;    // the edge events, in source order
    SourceLoc loc;
};

struct PortConn {
    std::string name;  // empty for positional connections
    ExprPtr expr;      // may be null for an unconnected `.p()`
    SourceLoc loc;
};

struct Instance {
    std::string moduleName, instName;
    std::vector<PortConn> params;  // `#(...)` overrides
    std::vector<PortConn> conns;
    bool wildcard = false;  // `.*`
    SourceLoc loc;
};

// ---------------------------------------------------------------------------- SystemVerilog items
struct EnumItem {
    std::string name;
    ExprPtr value;  // null: previous + 1
};

struct StructField {
    std::string name;
    DataType type;
    std::vector<Range> udims;  // unpacked fields are rejected
};

/// `typedef <base> name;`, `typedef enum ... name;`, `typedef struct packed {...} name;`
struct TypeDef {
    enum class Kind : uint8_t { Alias, Enum, Struct };
    Kind kind = Kind::Alias;
    std::string name;
    DataType base;  // Alias / Enum base type
    std::vector<EnumItem> enumItems;
    std::vector<StructField> fields;  // Struct, first field = most significant
    bool isUnion = false;
    SourceLoc loc;
};

struct FuncArg {
    std::string name;
    Direction dir = Direction::Input;
    DataType type;
    ExprPtr def;  // default value
    SourceLoc loc;
};

/// function / task (inlined at every call site; no recursion unless the arguments are constant)
struct Function {
    std::string name;
    bool isTask = false;
    bool hasRet = false;
    DataType ret;
    std::vector<FuncArg> args;
    StmtPtr body;  // Block (local declarations are DeclStmt statements)
    SourceLoc loc;
};

struct Items;

/// generate-for / generate-if / generate-case / plain generate block
struct GenConstruct {
    enum class Kind : uint8_t { For, If, Case, Block };
    struct CaseArm {
        std::vector<ExprPtr> labels;
        bool isDefault = false;
        std::shared_ptr<Items> body;
    };
    Kind kind = Kind::Block;
    SourceLoc loc;
    std::string label;
    std::string var;              // For: genvar name
    ExprPtr init, cond, stepRhs;  // For: var = init; cond; var = stepRhs.   If: cond.   Case: cond = subject
    std::shared_ptr<Items> body;  // For / If (then) / Block
    std::shared_ptr<Items> elseBody;  // If
    std::vector<CaseArm> arms;        // Case
};

/// The contents of a module, package, generate block or compilation unit.
/// `$error("...")` / `$fatal` / `$warning` / `$info` at module or generate level: checked while elaborating.
struct ElabTask {
    SourceLoc loc;
    std::string name;
    std::string message;
};

struct Items {
    std::vector<ElabTask> elabTasks;
    std::vector<ParamDecl> params;
    std::vector<Decl> decls;
    std::vector<ContAssign> assigns;
    std::vector<AlwaysBlock> always;
    std::vector<Instance> instances;
    std::vector<TypeDef> typedefs;
    std::vector<Function> functions;
    std::vector<GenConstruct> gens;
    std::vector<std::string> imports;  // `import pkg::*;` / `import pkg::name;` (pkg only)
    std::vector<std::string> genvars;
};

struct Module : Items {
    std::string name;
    std::vector<std::string> portOrder;  // port names as listed in the header
    SourceLoc loc;
};

struct Package : Items {
    std::string name;
    SourceLoc loc;
};

struct Design {
    std::vector<Module> modules;
    std::vector<Package> packages;
    Items unit;                  // declarations outside any module/package ($unit)
    bool ignoreInitial = false;  // `reg x = v;` variable initialisers are dropped (with a warning)
    bool xAsZero = false;        // x/z bits outside wildcard contexts are resolved to 0 (don't care)
    [[nodiscard]] const Module* find(const std::string& name) const;
    [[nodiscard]] const Package* findPackage(const std::string& name) const;
};

ExprPtr clone(const Expr& e);
StmtPtr cloneStmt(const Stmt& s);
DataType cloneType(const DataType& t);
Decl cloneDecl(const Decl& d);
std::string exprToString(const Expr& e);
Json toJson(const Expr& e);
Json toJson(const Module& m);
Json toJson(const Design& d);

}  // namespace coreflow::ast
