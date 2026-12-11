#pragma once
// Abstract syntax tree of the supported Verilog-2005 subset.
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
    Replicate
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
    Ashr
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
    // Ident / BitSelect / PartSelect: base signal name
    std::string name;
    UnaryOp uop = UnaryOp::Plus;
    BinaryOp bop = BinaryOp::Add;
    // children:  BitSelect {index}; PartSelect {msb, lsb}; Unary {a}; Binary {a, b};
    //            Ternary {cond, then, else}; Concat {items (msb first)}; Replicate {count, Concat}
    std::vector<ExprPtr> ops;
};

enum class StmtKind : uint8_t { Empty, Block, Blocking, NonBlocking, If, Case };

struct Stmt;
using StmtPtr = std::unique_ptr<Stmt>;

struct CaseItem {
    std::vector<ExprPtr> labels;  // empty + isDefault for `default`
    bool isDefault = false;
    StmtPtr body;
    SourceLoc loc;
};

struct Stmt {
    StmtKind kind = StmtKind::Empty;
    SourceLoc loc;
    std::vector<StmtPtr> body;  // Block
    ExprPtr lhs, rhs;           // assignments
    ExprPtr cond;               // If condition / Case subject
    StmtPtr thenStmt, elseStmt;
    std::vector<CaseItem> items;
    bool isCasez = false;
};

enum class Direction : uint8_t { None, Input, Output, Inout };
enum class NetKind : uint8_t { None, Wire, Reg };

struct Decl {
    std::string name;
    Direction dir = Direction::None;
    NetKind net = NetKind::None;
    ExprPtr msb, lsb;  // null for scalars
    bool isSigned = false;
    ExprPtr init;  // `wire x = expr;`
    SourceLoc loc;
};

struct ParamDecl {
    std::string name;
    ExprPtr value;
    bool isLocal = false;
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
    SourceLoc loc;
};

/// Items are stored in separate vectors; `order` preserves source order for dumps.
struct Module {
    std::string name;
    std::vector<std::string> portOrder;  // port names as listed in the header
    std::vector<ParamDecl> params;
    std::vector<Decl> decls;
    std::vector<ContAssign> assigns;
    std::vector<AlwaysBlock> always;
    std::vector<Instance> instances;
    SourceLoc loc;
};

struct Design {
    std::vector<Module> modules;
    [[nodiscard]] const Module* find(const std::string& name) const;
};

ExprPtr clone(const Expr& e);
std::string exprToString(const Expr& e);
Json toJson(const Expr& e);
Json toJson(const Module& m);
Json toJson(const Design& d);

}  // namespace coreflow::ast
