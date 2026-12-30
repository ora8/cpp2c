// Syntax tree as delivered by the parser (names not yet resolved).
//
// The nodes are deliberately kept "wide": one node type with a kind field and
// the fields of all variants. Which fields are used is documented at each
// enumerator.
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "arena.hpp"
#include "error.hpp"
#include "lexer.hpp"
#include "ref_count_ptr.hpp"
#include "types.hpp"

namespace cpp2c::ast {

struct TemplateArg;
struct Expr;

/// Type in source form.
// Fields ordered by size, small ones last: this avoids most padding bytes.
struct AType {
    enum Kind : uint8_t {
        Void,
        PrimT,
        Class,
        Auto,
        Ostream,
        Ptr,
        Ref,
        Array,
        TParam,      // template type parameter `T` (name); with len_expr: C++26 `T...[len_expr]`
        TemplateId,  // `Name<args>` (name, targs)
        Resolved,    // type substituted during instantiation (resolved)
        Nested,      // nested class of a class template: `inner::name`, e.g. `List<T>::Node`
        Func,        // function type `R(Args...)` as a template argument (inner = R, targs = parameters)
        Enum,        // enumeration (name, qualified)
        Decltype,    // `decltype(expr)`: the expression is in len_expr; paren = `decltype((expr))`
        TypeOp,      // built-in type operator `__remove_reference(T)` (name, targs)
        MemberPtr,   // pointer to a member `T C::*` (inner = T, targs[0] = C; konst: `const T` or a
                     // `const` method)
        Splice,      // C++26 `typename [: r :]`: the type the reflection `r` (len_expr) stands for
    };
    std::string name;                     // Class, TParam, TemplateId
    std::string len_param;                // array whose length is a template parameter `T a[N]`
    std::vector<TemplateArg> targs;       // TemplateId
    std::optional<uint64_t> len;          // Array (missing for `int a[] = {...}`)
    ref_count_ptr<const AType> inner;     // Ptr, Ref, Array
    ref_count_ptr<const Expr> len_expr;   // array with a constant expression as length `T a[N + 1]`;
                                          // Decltype: the expression
    ref_count_ptr<const Type> resolved;   // Resolved
    Kind kind = Void;
    Prim prim = Prim::Int;                // PrimT
    bool konst = false;                   // Ptr/Ref: target is `const`; other kinds in template
                                          // arguments: the type itself is `const` (`span<const int>`)
    bool rvalue = false;                  // Ref: `T&&`
    bool vol = false;  // the object of this type is `volatile` (pointee volatility is ignored)
    bool paren = false;  // Decltype: the expression is in parentheses (`decltype((x))`: a reference)
    bool ctad = false;   // TemplateId without arguments (`std::pair p(1, 2);`): deduced from the initializer
    // Auto with a type constraint (`Sortable auto x`): the concept in name, further arguments in targs

    // Definitions further below – `TemplateArg` must be complete for them.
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

/// Template argument: type or constant expression.
struct TemplateArg {
    bool is_type = true;
    bool pack_expand = false;  // `Ts...` or `pattern...`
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

/// Template parameter: `typename T`, `class T = int`, `int N = 3`.
struct TemplateParam {
    std::string name;
    bool is_type = true;
    bool is_pack = false;             // `typename... Ts`, `int... Ns`
    AType value_type;                 // for value parameters, e.g. `int`
    std::optional<TemplateArg> def;   // default value
    Span span;
};

enum class Access { Public, Protected, Private };

enum class UnOp : uint8_t { Neg, Plus, Not, BitNot, Deref, Addr, PreInc, PreDec, PostInc, PostDec };

enum class BinOp : uint8_t {
    Mul,
    Div,
    Rem,
    Add,
    Sub,
    Shl,
    Shr,
    Lt,
    Le,
    Gt,
    Ge,
    Eq,
    Ne,
    BitAnd,
    BitXor,
    BitOr,
    And,
    Or,
    PtrMem,       // `obj.*pm`
    PtrMemArrow,  // `p->*pm`
};

const char* binop_symbol(BinOp op);
bool is_comparison(BinOp op);

struct Expr;
using ExprP = arena_unique<Expr>;  // nodes are owned by the arena (arena.hpp)

enum class EK : uint8_t {
    Int,    // ival, suf
    Float,  // fval, flag = f suffix
    Char,   // ival
    Str,    // s1 = bytes
    Bool,   // flag
    Null,
    This,
    Name,           // s1, optionally with template arguments (has_targs, targs)
    Scoped,         // s1::s2; for class templates the template ID is in `type`
    Construct,      // type(args), flag = curly braces
    Call,           // a(args)
    Member,         // a.s1 or a->s1 (flag = arrow)
    Index,          // a[b]
    Unary,          // uop a
    Binary,         // a bop b
    Assign,         // a = b or a bop= b (has_bop)
    Cond,           // a ? b : c
    Cast,           // (type) a; ival: 0 = C-style or functional, 1 = static_cast, 2 = const_cast,
                    // 3 = reinterpret_cast, 4 = dynamic_cast
    New,            // new type, flag = with arguments (args)
    Delete,         // delete a
    PackExpand,     // pattern `a...` in a list (arguments, initializers)
    Fold,           // fold expression; ival: 0 = (a op ...), 1 = (... op a), 2 = (a op ... op b);
                    // bop, or flag = comma operator
    SizeofPack,     // sizeof...(s1)
    Comma,          // a, b
    Lambda,         // [captures](params) -> ret { body } (lambda)
    Throw,          // throw a; `throw;` (rethrow) without a
    BraceList,      // `{args}` as a function argument: initializes the parameter (`v.push_back({1, "a"})`)
    Sizeof,         // `sizeof(type)` (flag, type) or `sizeof a`; ival = 1: `alignof(type)`
    Typeid,         // `typeid(type)` (flag, type) or `typeid(a)`
    ConceptId,      // `Concept<targs>` (s1 = qualified name): true if satisfied
    Requires,       // `requires (params) { requirements }` (req): true if all are valid
    Trait,          // `__is_same(T, U)` (s1 = name, targs = types): built-in type trait
    VarTemplateId,  // `name<targs>` of a constant variable template (s1 = qualified name)
    PackIndex,      // C++26 `pack...[b]` (a = the pack's name)
    Reflect,        // C++26 `^^x`: the operand as a type or name (type)
    Splice,         // C++26 `[: a :]`: the entity that the reflection `a` stands for
    MetaConst,      // a compile-time value made by sema (ival: index into its pool)
};

/// One requirement of a requires expression.
struct Requirement {
    enum Kind : uint8_t {
        Simple,    // `expr;`: valid expression
        Type,      // `typename T::x;`: valid type (type)
        Compound,  // `{ expr } -> Concept<args>;`: valid, and its type satisfies the concept
        Nested,    // `requires constraint;`
    } kind = Simple;
    ref_count_ptr<const Expr> expr;
    AType type;                             // Type
    std::string concept_name;               // Compound with `->` (qualified); empty: none
    std::vector<TemplateArg> concept_args;  // further arguments after the expression's type
    Span span;
};

struct Lambda;
struct RequiresExpr;

/// Fields ordered by size, small ones last: this avoids most padding bytes.
struct Expr {
    /// Type in source form (Construct, Cast, New, template ID for Scoped). Stored separately,
    /// because an AType is 136 bytes and most expressions don't have one.
    std::unique_ptr<AType> type_;
    std::string s1, s2;
    std::vector<ExprP> args;
    std::vector<TemplateArg> targs;
    ExprP a, b, c;
    ref_count_ptr<const Lambda> lambda;  // Lambda
    ref_count_ptr<const RequiresExpr> req;  // Requires
    uint64_t ival = 0;
    double fval = 0;
    Span span;
    EK kind = EK::Null;
    UnOp uop = UnOp::Neg;
    BinOp bop = BinOp::Add;
    IntSuffix suf;
    bool flag = false;
    bool has_bop = false;
    bool has_targs = false;
    bool brace = false;  // New: `new T{...}` (not `new T(...)`)

    /// The type, or an empty AType (`Void`) if none is set.
    const AType& type() const {
        static const AType none;
        return type_ ? *type_ : none;
    }
    AType& set_type(AType t) {
        type_ = std::make_unique<AType>(std::move(t));
        return *type_;
    }
};

/// Turns an owned expression into a shared one (for template arguments
/// and array lengths that travel along when types are copied). The node is
/// moved, its children keep their addresses.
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
    bool is_static = false;  // static local variable
    bool is_extern = false;  // `extern T x;`: declaration only
    bool is_thread_local = false;  // `thread_local`: one variable per thread (C11 `_Thread_local`)
    bool is_mutable = false;  // `mutable` field: can be modified through a `const` object
    bool maybe_unused = false;                      // `[[maybe_unused]]`
    std::vector<ref_count_ptr<const Expr>> aligns;  // `alignas(16)`, `alignas(T)` (as `alignof(T)`)
    Init init;
    // structured binding `auto& [a, b] = x;`: the names, each bound to one member of the
    // hidden variable `name`
    std::vector<std::pair<std::string, Span>> bindings;
    Span span;
};

struct Stmt;
using StmtP = arena_unique<Stmt>;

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
    ForRange,  // for (decls[0] : e) s2
    Block,     // block
    Break,
    Continue,
    Return,  // e (may be missing); `return {...}`: decls[0].init
    Empty,
    Try,             // try block catches
    Switch,          // switch (e) s1
    Case,            // label `case e:`; flag: `default:`
    Goto,            // goto label
    Label,           // `label:`
    StaticAssert,    // `static_assert(e, "label");` (label: the message, may be empty)
    ContractAssert,  // C++26 `contract_assert(e);` (label: the condition as written)
    CoYield,         // `co_yield e;` (a coroutine of `std::generator`)
    CoReturn,        // `co_return;`
};

/// `catch (T name) { ... }`; `catch (...)` has `all`.
struct Catch {
    bool all = false;
    VarDecl param;  // type, constness and name (may be empty) of the exception
    Block body;
    Span span;
};

struct Stmt {
    SK kind = SK::Empty;
    Span span;
    std::vector<VarDecl> decls;
    ExprP e, step;
    StmtP s1, s2;
    Block block;
    std::vector<Catch> catches;  // Try
    std::string label;           // Goto, Label
    bool flag = false;           // If: `if constexpr`; Case: `default`; ForRange: C++26 `template for`
};

struct FnName {
    bool is_operator = false;
    std::string name;  // identifier or operator symbol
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

/// C++26 contract of a function: `pre(cond)`, `post(cond)` or `post(r: cond)`.
struct Contract {
    bool post = false;
    std::optional<std::string> result;  // `post(r: …)`: the name of the result
    ExprP cond;
    std::string text;  // the condition as written (for the message of a violation)
    Span span;
};

struct FuncDecl {
    FnName name;
    bool has_spec_args = false;            // `name<args>(...)` for an explicit specialization
    std::vector<TemplateArg> spec_args;
    std::vector<ParamDecl> params;
    AType ret;
    std::unique_ptr<Block> body;
    bool is_const = false, is_virtual = false, is_override = false, is_pure = false,
         is_static = false;
    bool is_deleted = false;  // `= delete`
    std::string delete_reason;  // C++26 `= delete("reason")`
    bool is_final = false;    // `final`: cannot be overridden
    bool is_explicit = false;  // `explicit operator bool()`: only in conditions
    ExprP constraint;         // template: its constraints (`requires`, `template <C T>`, `C auto x`)
    std::string ns;           // free function: the namespace it is declared in (`a::b`; empty: global)
    bool extern_c = false;    // declared in `extern "C"`: its C name is not mangled
    std::vector<Contract> contracts;  // C++26 `pre`/`post`
    Span span;
};

struct MemInit {
    std::string name;
    std::vector<ExprP> args;
    bool brace = false;  // `name{args}`
    Span span;
};

struct CtorDecl {
    std::vector<ParamDecl> params;
    std::vector<MemInit> inits;
    std::unique_ptr<Block> body;
    bool is_default = false;
    bool is_explicit = false;  // `explicit`: no implicit conversion through this constructor
    int8_t noexcept_spec = -1;  // -1 none, 1 `noexcept` (`noexcept(true)`), 0 `noexcept(false)`, 2 other
    bool is_deleted = false;   // `= delete`
    std::string delete_reason;  // C++26 `= delete("reason")`
    ExprP constraint;          // constructor template: its constraints
    std::vector<Contract> contracts;  // C++26 `pre`/`post`
    Span span;
};

struct DtorDecl {
    std::unique_ptr<Block> body;
    bool is_virtual = false;
    bool is_default = false;
    Span span;
};

/// One entry of a lambda's capture list: `x`, `&x`, `this` or `n = expr`.
struct Capture {
    std::string name;  // empty for `this`
    bool by_ref = false;
    bool is_this = false;
    ExprP init;  // init capture `name = expr`
    Span span;
};

/// A lambda expression; sema turns it into a closure class with an `operator()`.
struct RequiresExpr {
    std::vector<ParamDecl> params;
    std::vector<Requirement> reqs;
};

struct Lambda {
    enum Default : uint8_t { None, Copy, Ref } def = None;  // `[=]`, `[&]`
    std::vector<Capture> captures;
    std::vector<TemplateParam> tparams;  // `[]<typename T>(T x)`
    FuncDecl fn;  // `operator()`: `is_const` unless `mutable`; return type `auto` if none
    bool is_mutable = false;
    Span span;
};

enum class MK { Field, Method, Ctor, Dtor, FriendFunction, FriendClass, Nested, Enum, StaticAssert, Using };

struct ClassDecl;

/// `enum Name : type { A, B = 3 };` or `enum class Name { ... };`
struct EnumDecl {
    std::string name;     // qualified (`ns::Color`, `Shape::Kind`); empty for an anonymous enum
    std::string scope;    // where unscoped enumerators are declared (namespace or class), qualified
    bool scoped = false;  // `enum class`
    std::optional<AType> underlying;
    std::vector<std::pair<std::string, ref_count_ptr<const Expr>>> items;  // value may be missing
    Span span;
    bool opaque = false;  // only declared: `enum class E : int;` (its values may follow later)
};

struct Member {
    MK kind = MK::Field;
    std::vector<TemplateParam> tparams;  // member template (method or constructor)
    Access access = Access::Public;
    VarDecl decl;       // Field
    bool is_static = false;
    FuncDecl func;      // Method, FriendFunction
    CtorDecl ctor;      // Ctor
    DtorDecl dtor;      // Dtor
    std::string name;   // FriendClass
    ref_count_ptr<ClassDecl> nested;  // Nested: nested class
    ref_count_ptr<const EnumDecl> enm;  // Enum
    ref_count_ptr<const Expr> cond;     // StaticAssert (message: name)
    AType using_base;          // Using: `using Base::name;` (name: the member; `Base::Base`: constructors)
    bool pack_expand = false;  // Using: `using Ts::operator()...;`
    int union_group = 0;  // Field: > 0 for the members of an anonymous union (same number = same union)
    Span span;
};

struct BaseSpec {
    std::string name;  // class or template name
    AType type;        // Class, TemplateId or TParam (`struct overloaded : Ts...`)
    Access access;
    bool pack_expand = false;  // `Ts...`: one base per element of the pack
    Span span;
};

struct ClassDecl {
    std::string name;
    bool has_spec_args = false;            // `class Name<args>`: (partial) specialization
    std::vector<TemplateArg> spec_args;
    bool is_struct = false;
    bool is_union = false;  // `union U { ... }`: all fields share their storage
    bool is_final = false;  // `class K final`: cannot be a base class
    bool forward = false;
    std::vector<BaseSpec> bases;  // in declaration order (the first one is at the start of the object)
    std::vector<Member> members;
    ExprP constraint;  // class template: its constraints
    std::vector<ref_count_ptr<const Expr>> aligns;  // `struct alignas(16) S`
    // `using type = T;` in the class body: each (partial) specialization has its own
    std::map<std::string, AType> member_aliases;
    Span span;
    bool is_local = false;  // declared in a function (`main()::P`); `local_fn`: where that function is
    Span local_fn;
};

enum class IK {
    Class,           // cls
    Function,        // func
    OutOfLine,       // class_name::(func | ctor | dtor), depending on oo
    Globals,         // globals
    StaticFieldDef,  // ty class_name::name init
    Enum,            // enm
    Concept,         // `template <...> concept name = constraint;` (name, tparams, constraint)
    VarTemplate,     // `template <...> constexpr bool name = init;` (name, tparams, ty, init)
    StaticAssert,    // `static_assert(constraint, "name");` in the namespace class_name
    Guide,           // deduction guide `template <...> name(func.params) -> ty;`
};

enum class OOK { Method, Ctor, Dtor };

struct Item {
    IK kind = IK::Class;
    bool is_template = false;
    std::vector<TemplateParam> tparams;   // `template <...>`
    std::vector<TemplateArg> class_targs; // OutOfLine/StaticFieldDef of a class template: `K<T>::`
    std::vector<TemplateParam>
        member_tparams;  // second header: `template <typename T> template <typename U> ...`
    ClassDecl cls;
    FuncDecl func;
    std::string class_name;
    OOK oo = OOK::Method;
    CtorDecl ctor;
    DtorDecl dtor;
    std::vector<VarDecl> globals;
    ref_count_ptr<const EnumDecl> enm;  // Enum
    ref_count_ptr<const Expr> constraint;  // Concept
    std::string name;
    AType ty;
    Init init;
    Span span;
};

struct Program {
    std::shared_ptr<Arena> arena;  // owns the Expr and Stmt nodes; must come first (is destroyed last)
    std::vector<Item> items;
    // Namespaces: names declared in a namespace are qualified (`test::Case`, `a::b::f`).
    std::set<std::string> namespaces;                            // all of them, qualified
    std::map<std::string, std::vector<std::string>> using_dirs;  // namespace → `using namespace X;` in it
    std::map<std::string, std::map<std::string, std::string>>
        using_decls;  // namespace → `using X::n;`: n → X::n
    /// Several source files: file id → number of the source file (1, 2, ...; 0: a header).
    /// Their internal names (`static`, anonymous namespace) are in the namespace `_tuN`
    /// inside the enclosing one, visible only from that source file (see `hidden_ns`).
    std::vector<int> file_tu;
    /// Type aliases declared in classes and class templates (`Class::name` → type), for
    /// `typename T::name` in templates. Those of class templates mention their parameters.
    std::map<std::string, AType> member_types;
};

/// The namespace of the internal names of source file `tu` inside the namespace `ns`.
inline std::string hidden_ns(const std::string& ns, int tu) {
    std::string h = "_tu" + std::to_string(tu);
    return ns.empty() ? h : ns + "::" + h;
}

}  // namespace cpp2c::ast
