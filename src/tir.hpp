// Typed intermediate representation (TIR).
//
// Semantic analysis resolves all C++ concepts: names, overloads,
// implicit `this`, references (become pointers), virtual calls,
// constructor and destructor calls. What remains is close to C;
// code generation only has to manage the lifetime of objects.
//
// All types in the TIR are "lowered": there are no reference types anymore.
// Nodes are immutable and are shared via `shared_ptr`.
#pragma once

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "arena.hpp"
#include "ref_count_ptr.hpp"
#include "types.hpp"

namespace cpp2c {

struct TExpr;
// TIR nodes live in the arena of TProgram (arena.hpp). Several places
// may point to the same node; no reference count is needed.
using TExprP = arena_ptr<TExpr>;
struct VarInit;
using VarInitP = arena_ptr<VarInit>;

/// How an argument is passed.
enum class ArgK {
    Val,       // scalar or pointer by value
    ClassVal,  // class by value: the caller creates a copy and passes its address
    Ref,       // reference: address of the object (temporary class objects are created)
    RefTemp,   // `const T&` to a scalar that must be converted first
};

struct TArg {
    ArgK kind = ArgK::Val;
    TExprP e;
    ClassId cls = 0;  // ClassVal
    Type ty;          // RefTemp
};

enum class TKind {
    Lit,          // s = C text
    Var,          // s = name
    Deref,        // *a
    AddrOf,       // &a (temporary class objects are created)
    Field,        // a.s (s = C path, e.g. `_base.x`)
    Index,        // a[b]
    Unary,        // s a
    Postfix,      // a s
    Binary,       // a s b
    Logical,      // a && b (flag) or a || b
    Assign,       // a s= b (s empty for `=`)
    Cond,         // a ? b : c
    Cast,         // (ty) a; flag: `dynamic_cast` to `cls *` (null if the object is no `cls`)
    Call,         // s(this = a, args); flag = class return via `_ret`
    VCall,        // virtual: object pointer a, slot s, cls = static class, cls2 = this class
    Construct,    // temporary object of class cls, init
    New,          // new (type = ty.elem()), init; c = address for placement `new (c) T(...)`
    Delete,       // delete a; del = kind, s = destructor/slot, cls/cls2 as for VCall
    Print,        // stream a << ...; print = kind, s = format/text, b = value
    ClassAssign,  // a = b (implicitly generated operator of class cls)
    Comma,        // a, b
    InitList,     // std::initializer_list (class cls) over a hidden array of args (element type args[i].ty)
    Destroy,      // explicit destructor call `a.~T()` (class cls)
    BraceArgs,    // `{args}` as an argument: only during overload resolution, replaced by convert_arg
    SizeOf,       // sizeof the type of `a` (`a` itself is not evaluated)
    TypeId,       // `typeid` of the object `a` points to (polymorphic class cls): its dynamic type
};

enum class PrintK {
    Fmt,
    Str,
    Endl,
    Flush,      // `std::flush`
    Bool,       // b: a `bool` (`1`/`0`, or `true`/`false` after `std::boolalpha`)
    BoolAlpha,  // `std::boolalpha` (flag) or `std::noboolalpha`
};
enum class DeleteK { Plain, Dtor, Virtual };

struct TExpr {
    TKind kind = TKind::Lit;
    Type ty;
    bool lvalue = false;
    bool konst = false;  // only for semantic analysis: object is `const`
    bool xvalue = false;  // only for semantic analysis: `std::move(x)`, may be moved from
    std::string s;
    TExprP a, b, c;
    bool flag = false;
    std::vector<TArg> args;
    ClassId cls = 0, cls2 = 0;
    VarInitP init;
    PrintK print = PrintK::Fmt;
    DeleteK del = DeleteK::Plain;
    std::optional<size_t> fid;  // Call: the function (only for semantic analysis)
};

/// How an object is initialized.
enum class VIK {
    None,       // uninitialized or trivial default constructor
    Expr,       // scalar: assignment; class: construct from the expression
    Ctor,       // func(&target, args...)
    Aggregate,  // member-wise
    Zero,       // fill with zeros (value initialization)
    Array,      // scalar array from an initializer list
    Seq,        // several steps in sequence
    Each,       // object array: initialize every element with seq[0]
    Elements,   // object array: initialize element k with seq[k]
    AssignFrom, // assignment (no construction) from e – for arrays in `operator=`
};

struct AggField {
    std::string path;
    Type ty;
    VarInitP init;
};

struct VarInit {
    VIK kind = VIK::None;
    TExprP e;
    std::string func;
    std::vector<TArg> args;
    std::vector<AggField> fields;
    std::vector<TExprP> items;
    std::vector<VarInitP> seq;
};

enum class TSK {
    Expr,     // e
    Decl,     // name, ty, init, destroy
    Init,     // e = target, ty, init (base/field in the constructor)
    SetVptr,  // e = object, cls
    Destroy,  // e = object, cls
    If,       // e, body, els (has_else)
    While,    // e, body
    DoWhile,  // body, e
    For,      // init_stmts, e (may be missing), step, body
    Block,    // body
    Break,
    Continue,
    Return,       // e (may be missing)
    ReturnClass,  // e is constructed into `*_ret`
    Throw,        // e = pointer to the new exception object of type ty (missing: rethrow),
                  // name = its type descriptor, step = `what()` (or missing)
    Try,          // body, catches
    Switch,       // switch (e) { body }
    Case,         // label: `case name:` (the value as C text), `default:` if name is empty
    Goto,         // goto name
    Label,        // name:
    Yield,        // `co_yield`: the value (init, of type ty) is stored in the frame, the
                  // coroutine suspends; name = number of the resume point
    CoReturn,     // `co_return;` (also the end of the body): the coroutine is finished
};

struct TCatch;

struct TStmt {
    TSK kind = TSK::Expr;
    TExprP e, step;
    std::string name;
    Type ty;
    VarInitP init;
    std::optional<ClassId> destroy;
    ClassId cls = 0;
    std::vector<TStmt> body, els, init_stmts;
    std::vector<TCatch> catches;  // Try
    bool has_else = false;
    bool vol = false;           // Decl: `volatile` variable
    uint64_t align = 0;         // Decl: `alignas` (`_Alignas` in C; 0: none)
    bool maybe_unused = false;  // Decl: a constant that may only be used in constant expressions
};

/// A handler of a `try`: `type` is the descriptor of the caught type (empty: `catch (...)`);
/// `body` starts with the declaration of the exception variable.
struct TCatch {
    std::string type;
    std::vector<TStmt> body;
};

/// Run-time type descriptor of a type that is thrown or caught (`struct cpp_type`).
struct ExcType {
    std::string c_name;   // `cpp_exc_3Dog`
    std::string display;  // as g++ names it in "terminate called after throwing an instance of '...'"
    // the descriptors of the direct base classes, with the C field of each base (`_base1`)
    std::vector<std::pair<std::string, std::string>> bases;
    std::optional<ClassId> cls;  // a class: its layout (for the offsets of the bases)
};

struct VSlot {
    std::string field;          // field name in the vtable struct
    Type ret;
    std::vector<Type> params;   // after `this` (incl. `_ret` for class return)
    ClassId self_class = 0;     // class of the `this` pointer
    std::optional<std::string> imp;  // missing for pure virtual methods
};

struct ClassLayout {
    std::string name;
    std::optional<ClassId> base;
    std::vector<ClassId> more_bases;  // further bases: `_base1`, `_base2`, … after the vptr
    struct VGroup {                   // vtable of a polymorphic base not at the start (`path`)
        std::string path;
        ClassId cls = 0;
        struct Entry {
            std::optional<std::string> imp;
            std::string at;    // `this` is adjusted from `path` to `at` (equal: no thunk)
            ClassId self = 0;  // `imp` takes a `struct self *`
        };
        std::vector<Entry> entries;  // per slot of `cls`'s vtable
    };
    std::vector<VGroup> vgroups;
    bool owns_vptr = false;
    std::vector<std::pair<std::string, Type>> fields;
    std::vector<int> union_groups;  // per field: > 0 = member of an anonymous union
    std::vector<uint64_t> field_aligns;  // per field: `alignas` (0: none)
    uint64_t align = 0;                  // `struct alignas(16) S` (0: none)
    std::optional<std::vector<VSlot>> vtable;
    std::string type_info;              // with `rtti`: C name of the class's `type_info` (`_ZTI…`)
    std::optional<std::string> copy;    // missing = trivial (struct assignment)
    std::optional<std::string> assign;  // implicit assignment; missing = trivial
    std::optional<std::string> assign_any;  // any assignment `T& operator=(const T&)`; missing = trivial
    std::optional<std::pair<std::string, ClassId>> dtor;  // missing = trivial
};

struct TGlobal {
    std::string c_name;
    Type ty;
    TExprP init;  // may be missing
    bool vol = false;  // `volatile`
    uint64_t align = 0;  // `alignas` (0: none)
    bool tls = false;    // `thread_local`
};

struct TFunction {
    std::string c_name;
    Type ret;
    std::vector<std::pair<std::string, Type>> params;
    std::vector<std::string> unused_params;  // unnamed in C++: `(void)` casts silence -Wunused-parameter
    std::optional<ClassId> downcast_this;
    std::vector<TStmt> body;
    std::vector<TStmt> epilogue;  // runs after the body, also on `return`
    bool sret = false;
    bool is_main = false;
    // a coroutine (`co_yield`): the function allocates its frame and returns the generator,
    // the body runs in `<c_name>_resume`, see Gen::coroutine
    bool coroutine = false;
    Type co_value;                      // the type of the values (`T` of `generator<T>`)
    VarInitP co_make;                   // constructs the generator from the frame `_f`
    std::vector<std::string> co_owned;  // parameters of class type: copied into the frame
};

struct TProgram {
    std::shared_ptr<Arena> arena;       // owns all TExpr and VarInit nodes; first, so that it is destroyed last
    std::vector<ClassLayout> classes;   // indexed by ClassId
    std::vector<ClassId> class_order;   // definition order
    std::vector<TGlobal> globals;
    std::vector<TFunction> functions;
    bool statics = false;            // static local objects: destroyed at the end of `main`
    bool exceptions = false;         // `throw` or `try` is used: the run time of exceptions is needed
    bool coroutines = false;         // a coroutine (`std::generator`): their run time is needed
    std::vector<ExcType> exc_types;  // bases before derived classes
    std::set<ClassId> dyncasts;      // targets of `dynamic_cast`: a check function `cpp_dyncast_K` each
    // `typeid`: the `std::type_info` objects (C name `_ZTI…`, `name()`), all before they are used
    std::vector<std::pair<std::string, std::string>> type_infos;
    std::optional<ClassId> type_info_class;  // `std::type_info`, if `typeid` is used
    bool multi =
        false;  // a vtable of a base not at the start: every vtable has `_top` (offset to the object)
    bool rtti = false;          // the dynamic type is asked: every vtable points to its `type_info` (`_ti`)
    int contract_semantic = 2;  // C++26 contracts: 0 ignore, 1 observe, 2 enforce, 3 quick_enforce
    bool io_format = false;     // a stream's format is changed (`std::hex`, …): `<<` prints with `cpp_io_*`
    std::set<ClassId> typeids;  // static classes of a dynamic `typeid`: a function `cpp_typeid_K` each
    std::string bad_typeid;     // C name of the function that throws `std::bad_typeid`
    std::string thread_entry;  // <thread>: the C name of `__thread_run` (the threads' run time is needed)
};

// ----- Building blocks --------------------------------------------------------

inline TExprP mk(TKind k, Type ty) {
    auto e = make_arena_ptr<TExpr>();
    e->kind = k;
    e->ty = std::move(ty);
    return e;
}

inline TExprP mk_lv(TKind k, Type ty, bool konst) {
    auto e = mk(k, std::move(ty));
    e->lvalue = true;
    e->konst = konst;
    return e;
}

inline TExprP mk_text(TKind k, std::string s, Type ty) {
    auto e = mk(k, std::move(ty));
    e->s = std::move(s);
    return e;
}

inline VarInitP vi(VIK k) {
    auto v = make_arena_ptr<VarInit>();
    v->kind = k;
    return v;
}

inline VarInitP vi_expr(TExprP e) {
    auto v = vi(VIK::Expr);
    v->e = std::move(e);
    return v;
}

}  // namespace cpp2c
