// Syntaxbaum, wie ihn der Parser liefert (Namen noch nicht aufgelöst).
//
// Die Knoten sind bewusst "breit" gehalten: ein Knotentyp mit Art-Feld und
// den Feldern aller Varianten. Welche Felder belegt sind, steht jeweils am
// Aufzählungswert.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "error.hpp"
#include "lexer.hpp"
#include "ref_count_ptr.hpp"
#include "types.hpp"

namespace cpp2c::ast {

struct TemplateArg;
struct Expr;

/// Typ in Quelltextform.
struct AType {
    enum Kind {
        Void, PrimT, Class, Auto, Ostream, Ptr, Ref, Array,
        TParam,      // Template-Typparameter `T` (name)
        TemplateId,  // `Name<args>` (name, targs)
        Resolved,    // bei der Instanziierung eingesetzter Typ (resolved)
        Nested,      // verschachtelte Klasse eines Klassentemplates: `inner::name`, z. B. `Liste<T>::Knoten`
    } kind = Void;
    Prim prim = Prim::Int;                // PrimT
    std::string name;                     // Class, TParam, TemplateId
    ref_count_ptr<const AType> inner;   // Ptr, Ref, Array
    bool konst = false;                   // Ptr/Ref: Ziel ist `const`
    std::optional<uint64_t> len;          // Array (fehlt bei `int a[] = {...}`)
    std::string len_param;                // Array mit Länge aus Template-Parameter `T a[N]`
    ref_count_ptr<const Expr> len_expr; // Array mit konstantem Ausdruck als Länge `T a[N + 1]`
    std::vector<TemplateArg> targs;       // TemplateId
    ref_count_ptr<const Type> resolved; // Resolved

    // Definitionen weiter unten – `TemplateArg` muss dafür vollständig sein.
    AType();
    AType(const AType&);
    AType(AType&&) noexcept;
    AType& operator=(const AType&);
    AType& operator=(AType&&) noexcept;
    ~AType();
    static AType simple(Kind k);
    static AType wrap(Kind k, AType inner, bool konst);
};

struct Expr;

/// Template-Argument: Typ oder konstanter Ausdruck.
struct TemplateArg {
    bool is_type = true;
    bool pack_expand = false;  // `Ts...` bzw. `Muster...`
    AType type;
    ref_count_ptr<const Expr> value;
};

inline AType::AType() = default;
inline AType::AType(const AType&) = default;
inline AType::AType(AType&&) noexcept = default;
inline AType& AType::operator=(const AType&) = default;
inline AType& AType::operator=(AType&&) noexcept = default;
inline AType::~AType() = default;

inline AType AType::simple(Kind k) {
    AType t;
    t.kind = k;
    return t;
}

inline AType AType::wrap(Kind k, AType inner, bool konst) {
    AType t;
    t.kind = k;
    t.inner = make_ref_count_ptr<const AType>(std::move(inner));
    t.konst = konst;
    return t;
}

/// Template-Parameter: `typename T`, `class T = int`, `int N = 3`.
struct TemplateParam {
    std::string name;
    bool is_type = true;
    bool is_pack = false;             // `typename... Ts`, `int... Ns`
    AType value_type;                 // bei Wertparametern, z. B. `int`
    std::optional<TemplateArg> def;   // Standardwert
    Span span;
};

enum class Access { Public, Protected, Private };

enum class UnOp { Neg, Plus, Not, BitNot, Deref, Addr, PreInc, PreDec, PostInc, PostDec };

enum class BinOp {
    Mul, Div, Rem, Add, Sub, Shl, Shr, Lt, Le, Gt, Ge, Eq, Ne, BitAnd, BitXor, BitOr, And, Or,
};

const char* binop_symbol(BinOp op);
bool is_comparison(BinOp op);

struct Expr;
using ExprP = std::unique_ptr<Expr>;

enum class EK {
    Int,        // ival, suf
    Float,      // fval, flag = f-Suffix
    Char,       // ival
    Str,        // s1 = Bytes
    Bool,       // flag
    Null,
    This,
    Name,       // s1, optional mit Template-Argumenten (has_targs, targs)
    Scoped,     // s1::s2; bei Klassentemplates steht die Template-ID in `type`
    Construct,  // type(args), flag = geschweifte Klammern
    Call,       // a(args)
    Member,     // a.s1 bzw. a->s1 (flag = Pfeil)
    Index,      // a[b]
    Unary,      // uop a
    Binary,     // a bop b
    Assign,     // a = b bzw. a bop= b (has_bop)
    Cond,       // a ? b : c
    Cast,       // (type) a
    New,        // new type, flag = mit Argumenten (args)
    Delete,     // delete a
    PackExpand, // Muster `a...` in einer Liste (Argumente, Initialisierer)
    Fold,       // Fold-Ausdruck; ival: 0 = (a op ...), 1 = (... op a), 2 = (a op ... op b);
                // bop bzw. flag = Komma-Operator
    SizeofPack, // sizeof...(s1)
    Comma,      // a, b (nur aus Fold-Ausdrücken)
};

struct Expr {
    EK kind = EK::Null;
    Span span;
    uint64_t ival = 0;
    IntSuffix suf;
    double fval = 0;
    bool flag = false;
    std::string s1, s2;
    AType type;
    UnOp uop = UnOp::Neg;
    BinOp bop = BinOp::Add;
    bool has_bop = false;
    ExprP a, b, c;
    std::vector<ExprP> args;
    bool has_targs = false;
    std::vector<TemplateArg> targs;
};

/// Macht aus einem eigenen Ausdruck einen geteilten (für Template-Argumente
/// und Array-Längen, die beim Kopieren von Typen mitwandern). Der Knoten wird
/// verschoben, seine Kinder behalten ihre Adressen.
inline ref_count_ptr<const Expr> share(ExprP e) { return make_ref_count_ptr<const Expr>(std::move(*e)); }

struct Init {
    enum Kind { None, Assign, Paren, Brace } kind = None;
    ExprP expr;                  // Assign
    std::vector<ExprP> list;     // Paren, Brace
};

struct VarDecl {
    std::string name;
    AType ty;
    bool konst = false;
    Init init;
    Span span;
};

struct Stmt;
using StmtP = std::unique_ptr<Stmt>;

struct Block {
    std::vector<StmtP> stmts;
    Span span;
};

enum class SK {
    Decl,      // decls
    Expr,      // e
    If,        // if (e) s1 else s2
    While,     // while (e) s1
    DoWhile,   // do s1 while (e)
    For,       // for (s1; e; step) s2
    Block,     // block
    Break,
    Continue,
    Return,    // e (kann fehlen)
    Empty,
};

struct Stmt {
    SK kind = SK::Empty;
    Span span;
    std::vector<VarDecl> decls;
    ExprP e, step;
    StmtP s1, s2;
    Block block;
};

struct FnName {
    bool is_operator = false;
    std::string name;  // Bezeichner bzw. Operatorsymbol
    std::string display() const { return is_operator ? "operator" + name : name; }
};

struct ParamDecl {
    std::optional<std::string> name;
    bool is_pack = false;  // `Ts... args`
    AType ty;
    bool konst = false;
    ExprP def;
    Span span;
};

struct FuncDecl {
    FnName name;
    bool has_spec_args = false;            // `name<args>(...)` bei expliziter Spezialisierung
    std::vector<TemplateArg> spec_args;
    std::vector<ParamDecl> params;
    AType ret;
    std::unique_ptr<Block> body;
    bool is_const = false, is_virtual = false, is_override = false, is_pure = false,
         is_static = false;
    Span span;
};

struct MemInit {
    std::string name;
    std::vector<ExprP> args;
    Span span;
};

struct CtorDecl {
    std::vector<ParamDecl> params;
    std::vector<MemInit> inits;
    std::unique_ptr<Block> body;
    bool is_default = false;
    Span span;
};

struct DtorDecl {
    std::unique_ptr<Block> body;
    bool is_virtual = false;
    bool is_default = false;
    Span span;
};

enum class MK { Field, Method, Ctor, Dtor, FriendFunction, FriendClass, Nested };

struct ClassDecl;

struct Member {
    MK kind = MK::Field;
    std::vector<TemplateParam> tparams;  // Member-Template (Methode oder Konstruktor)
    Access access = Access::Public;
    VarDecl decl;       // Field
    bool is_static = false;
    FuncDecl func;      // Method, FriendFunction
    CtorDecl ctor;      // Ctor
    DtorDecl dtor;      // Dtor
    std::string name;   // FriendClass
    ref_count_ptr<ClassDecl> nested;  // Nested: verschachtelte Klasse
    Span span;
};

struct BaseSpec {
    std::string name;  // Klassen- bzw. Templatename
    AType type;        // Class oder TemplateId
    Access access;
    Span span;
};

struct ClassDecl {
    std::string name;
    bool has_spec_args = false;            // `class Name<args>`: (partielle) Spezialisierung
    std::vector<TemplateArg> spec_args;
    bool is_struct = false;
    bool forward = false;
    std::optional<BaseSpec> base;
    std::vector<Member> members;
    Span span;
};

enum class IK {
    Class,           // cls
    Function,        // func
    OutOfLine,       // class_name::(func | ctor | dtor), je nach oo
    Globals,         // globals
    StaticFieldDef,  // ty class_name::name init
};

enum class OOK { Method, Ctor, Dtor };

struct Item {
    IK kind = IK::Class;
    bool is_template = false;
    std::vector<TemplateParam> tparams;   // `template <...>`
    std::vector<TemplateArg> class_targs; // OutOfLine/StaticFieldDef eines Klassentemplates: `K<T>::`
    std::vector<TemplateParam> member_tparams;  // zweiter Kopf: `template <class T> template <class U> ...`
    ClassDecl cls;
    FuncDecl func;
    std::string class_name;
    OOK oo = OOK::Method;
    CtorDecl ctor;
    DtorDecl dtor;
    std::vector<VarDecl> globals;
    std::string name;
    AType ty;
    Init init;
    Span span;
};

struct Program {
    std::vector<Item> items;
};

}  // namespace cpp2c::ast
