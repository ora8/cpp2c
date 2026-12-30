// Semantic analysis: name resolution, class layout, vtables, overloading,
// type checking and lowering into the TIR.
//
// Steps:
//  1. register all class names,
//  2. process declarations in source order (classes with fields,
//     methods and vtable; free functions; attach out-of-class
//     definitions to their declaration),
//  3. assign C names (name mangling for overloads),
//  4. check all function bodies and translate them into TIR.
//
// The implementation is split into sema.cpp (declarations), sema_expr.cpp
// (expressions, overloading) and sema_stmt.cpp (statements, bodies).
#pragma once

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ast.hpp"
#include "safety.hpp"
#include "tir.hpp"
#include "visitor.hpp"

namespace cpp2c {

/// Runs the complete semantic analysis. Throws `CompileError`.
/// `library[file]`: the file is one of cpp2c's library headers (`<string>` …).
/// `paths`: the file of each file id (for the messages of contract violations);
/// `contract_semantic`: C++26 contracts 0 ignore, 1 observe, 2 enforce, 3 quick_enforce.
TProgram analyze(const ast::Program& program, std::vector<bool> library = {},
                 std::vector<std::string> paths = {}, int contract_semantic = 2);

namespace sema {

using ast::Access;
using FnId = std::size_t;

/// Makes a C++ identifier safe to use as a C identifier.
std::string c_safe(const std::string& name);
/// `a::b::K` → `a_b_K` (names of namespaces in C).
std::string c_flat(const std::string& name);
std::string op_word(const std::string& sym, bool unary);

struct FieldInfo {
    std::string name, c_name;
    Type ty;              // for a reference field `T& r`: the pointer type `T*` that is stored
    bool is_ref = false;  // reference field: accesses dereference the pointer
    int union_group = 0;  // > 0: member of an anonymous union
    bool konst = false;
    bool is_mutable = false;  // `mutable`: modifiable through a `const` object
    bool vol = false;         // `volatile`
    uint64_t align = 0;       // `alignas`: stricter than the natural alignment (0: none)
    Access access = Access::Public;
    const ast::Init* init = nullptr;  // default member initializer in the class body
    Span span;
};

struct StaticInfo {
    std::string name, c_name;
    Type ty;
    bool konst = false;
    Access access = Access::Public;
    const ast::Init* init = nullptr;
    bool defined = false;
    uint64_t align = 0;  // `alignas` (0: none)
    Span span;
    size_t order = 0;  // an object: position of its definition (order of construction)
};

/// Multiple inheritance: the vtable of a polymorphic base that is not at the start of the
/// object (`path`, class `cls`), with the final overriders of the class for its slots
struct VGroup {
    std::string path;
    ClassId cls = 0;
    struct Entry {
        std::optional<FnId> imp;
        std::string at;  // path of the class whose method `imp` is (`this` is adjusted from `path` to it)
    };
    std::vector<Entry> entries;  // per slot of `cls`'s vtable
};

struct Slot {
    std::string name;
    std::vector<Type> params;
    bool is_const = false;
    Type ret;
    ClassId introducer = 0;
    std::optional<FnId> imp;
    std::string field;
    bool is_dtor = false;
    bool is_final = false;  // the implementation is `final`
};

/// Value of a template argument.
struct TemplateValue {
    bool is_type = true;
    Type type;
    int64_t value = 0;
    bool is_pack = false;               // parameter pack: `elems` holds the values
    std::vector<TemplateValue> elems;
    bool konst = false;  // a `const` type (`span<const int>`): `T*` and `T&` point to `const`
};

/// Is the template argument type `t` itself `const` (`const int`, not `const int*`)?
inline bool atype_const(const ast::AType& t) {
    return t.konst && t.kind != ast::AType::Ptr && t.kind != ast::AType::Ref;
}

/// Expand packs at the end of an argument list: `<int, Pack{double, char}>` → `<int, double, char>`.
inline std::vector<TemplateValue> flatten(const std::vector<TemplateValue>& vals) {
    std::vector<TemplateValue> out;
    for (const auto& v : vals) {
        if (v.is_pack) out.insert(out.end(), v.elems.begin(), v.elems.end());
        else out.push_back(v);
    }
    return out;
}

struct PartialSpec {
    const ast::ClassDecl* decl = nullptr;                     // with `spec_args` as pattern
    const std::vector<ast::TemplateParam>* params = nullptr;  // own parameters
};

struct ClassTemplate {
    const ast::ClassDecl* decl = nullptr;  // primary template
    const std::vector<ast::TemplateParam>* params = nullptr;
    std::vector<const ast::Item*> members;     // out-of-class definitions
    std::map<std::string, ClassId> instances;  // key: encoded arguments
    std::vector<PartialSpec> partials;         // `template <typename T> class K<T*>`
    std::map<std::string, const ast::ClassDecl*> explicit_specs;  // `template <> class K<int>`
    std::vector<std::pair<std::string, const ast::Item*>> member_specs;  // `template <> void K<int>::f()`
};

struct FuncTemplate {
    const ast::FuncDecl* decl = nullptr;
    const std::vector<ast::TemplateParam>* params = nullptr;
    std::map<std::string, FnId> instances;
    std::map<std::string, const ast::FuncDecl*> explicit_specs;  // `template <> f<int>(...)`
};

/// Member template of a class (method or constructor).
struct MemberTemplate {
    std::string name;  // method name, or class name for constructors
    bool is_ctor = false;
    Access access = Access::Public;
    const ast::FuncDecl* func = nullptr;   // declaration (method)
    const ast::CtorDecl* ctor = nullptr;   // declaration (constructor)
    const std::vector<ast::TemplateParam>* params = nullptr;
    // out-of-class definition (own parameter names)
    const ast::FuncDecl* def_func = nullptr;
    const ast::CtorDecl* def_ctor = nullptr;
    const std::vector<ast::TemplateParam>* def_params = nullptr;
    std::map<std::string, FnId> instances;
};

/// How a local variable is stored in the C code.
enum class LocalMode {
    Direct,  // directly
    Deref,   // as a pointer (references, class parameters by value)
};

struct Local {
    Type ty;
    bool konst = false;
    std::string c_name;
    LocalMode mode = LocalMode::Direct;
    bool is_ref = false;     // a reference (not an object of its own: `return r;` does not move)
    bool is_rref = false;    // an rvalue reference `T&&` (`decltype(r)` is `T&&`)
    bool is_static = false;  // static local variable: lambdas use it without capturing it
    const ast::Init* const_init = nullptr;  // `const`/`constexpr` integer: its value in constant expressions
    bool ambiguous = false;                 // C++26: the placeholder `_` declared more than once in its block
};

struct Class {
    std::string name;    // for messages, for instances e.g. `Stack<int>`
    std::string c_name;  // name in C, mangled: `_Z5StackIiE` (sema_mangle.cpp)
    std::string key;     // key in `class_ids_`, e.g. `Outer::Inner` or `_Z4ListIiE::Node`
    std::optional<ClassId> outer;       // nested in this class
    Access member_access = Access::Public;
    std::optional<std::string> tmpl;   // instance of this class template
    std::vector<TemplateValue> targs;
    uint64_t align = 0;                // `struct alignas(16) S` (0: none)
    bool from_primary = true;          // from the primary template (not from a specialization)
    bool explicit_spec = false;        // from an explicit specialization
    const ast::ClassDecl* spec_decl = nullptr;           // the specialization used (not the primary)
    std::map<std::string, TemplateValue> spec_bindings;  // ... and its parameters
    bool defined = false;
    // size and alignment, computed once the class is defined (deep hierarchies: not quadratic)
    mutable std::optional<std::pair<uint64_t, uint64_t>> layout;
    Span span;
    std::optional<ClassId> base;      // the first base class: at the start of the object (`_base`)
    std::vector<ClassId> more_bases;  // further base classes (`_base1`, `_base2`, …)
    std::vector<ClassId> decl_bases;  // all direct bases in declaration order (construction order)
    std::vector<VGroup> vgroups;      // vtables of the polymorphic bases not at the start
    // `using Base::name;` in the class: the methods `name` of these bases are its own as well
    std::map<std::string, std::vector<ClassId>> using_members;
    std::vector<FieldInfo> fields;
    std::vector<StaticInfo> statics;
    std::vector<FnId> methods, ctors;
    std::optional<FnId> default_ctor, copy_ctor, dtor, assign;
    std::optional<FnId> move_ctor, move_assign;  // `T(T&&)`, `T& operator=(T&&)` (declared or implicit)
    bool has_user_ctor = false;
    bool owns_vptr = false, polymorphic = false, is_abstract = false;
    bool is_final = false, is_union = false;
    std::vector<Slot> vtable;
    std::vector<MemberTemplate> member_templates;
    std::vector<std::string> friends, friend_classes;
    bool trivial_dtor = false, trivial_copy = false, trivial_default = false,
         trivial_assign = false, aggregate = false;
    // Closure class of a lambda
    bool is_closure = false;
    std::string ns;  // namespace of the class (`a::b`; empty: global): scope of its methods
    std::map<std::string, Local> static_locals;  // closure: static locals of the enclosing function it uses
    std::optional<ClassId> lambda_scope;  // class whose method contains the lambda (for access rights)
    std::optional<ClassId> lambda_this;   // captured `this` (field `__this`): its class
    std::optional<FnId> lambda_fn;        // the function whose body contains the lambda (mangled name)
    bool local = false;                   // a class declared in the function `lambda_fn` (`main()::P`)
    bool local_named = false;
    int lambda_index = 0;                 // ... and its number there among those with the same parameters
    bool lambda_this_const = false;
};

/// A capture of a lambda, as a field of the closure class.
struct ClosureField {
    std::string name;
    Type ty;  // `T&` for a capture by reference
    bool konst = false;
    Span span;
};

enum class FnKind { Free, Method, Ctor, Dtor };
enum class Implicit { DefaultCtor, CopyCtor, Assign, Dtor, MoveCtor, MoveAssign };

struct Body {
    const std::vector<ast::MemInit>* inits = nullptr;  // constructors only
    const ast::Block* block = nullptr;
};

struct Param {
    std::optional<std::string> name;
    Type ty;
    bool konst = false;
    const ast::Expr* def = nullptr;
    Span span;
};

struct Func {
    std::string name;  // name in the source: `area`, `operator+`, `Point`, `~Point`
    std::string c_name;
    FnKind kind = FnKind::Free;
    std::optional<ClassId> cls;
    std::optional<ClassId> self_class;  // class of the C `this` (for virtual ones: the introducing class)
    std::vector<Param> params;
    Type ret;
    bool is_explicit = false;  // constructor: not used for implicit conversions
    int8_t noexcept_spec = -1;  // constructor: as `ast::CtorDecl`
    bool is_deleted = false;   // `= delete`, also implicit members whose base/field member is deleted
    std::string delete_reason;               // C++26 `= delete("reason")`
    std::set<std::string> constraint_atoms;  // template instance: its constraints (see `atoms_of`)
    bool is_static = false, is_const = false, is_virtual = false, is_pure = false, is_override = false,
         is_final = false;
    Access access = Access::Public;
    std::optional<size_t> slot;
    std::optional<Body> body;
    const std::vector<ast::Contract>* contracts = nullptr;  // C++26 `pre`/`post`
    std::optional<Implicit> implicit;
    bool builtin = false, variadic = false;
    bool from_template = false;  // instance of a function template
    bool from_variadic = false;  // ... of a variadic function template
    bool forwards_lvalue = false;    // ... whose `T&&` parameter has `T = X&` (less specialized than
                                     // one with `T&` or `const T&`)
    bool const_through_ref = false;  // ... whose `T&` parameter has `T = const X` (less specialized
                                     // than a template with `const T&`)
    bool auto_ret = false;       // return type `auto`: deduced from the first `return`
    uint8_t auto_ref = 0;        // with `auto_ret`: 1 for `auto&`, 2 for `const auto&`, 3 `decltype(auto)`
    bool ret_deducing = false;
    bool lazy = false;           // translate only if used (template instances)
    int inst_depth = 0;          // template instance: how many instances led to it (safety.hpp)
    bool used = false;
    std::string context;         // suffix for error messages, e.g. "in the instantiation of ..."
    std::string ns;              // free function: the namespace it is declared in
    bool extern_c = false;       // declared in `extern "C"`: not mangled
    // An instance of a function or member template, for its mangled name: the parameters and the
    // return type as declared (with `T`), the template's parameters and their values.
    const std::vector<ast::ParamDecl>* tmpl_params = nullptr;
    const ast::AType* tmpl_ret = nullptr;
    const std::vector<ast::TemplateParam>* tparams = nullptr;
    std::vector<TemplateValue> targs;
    std::optional<Span> def_span;  // defined outside the class: there (its source file's names are visible)
    Span span;

    std::vector<Type> param_types() const {
        std::vector<Type> v;
        for (const auto& p : params) v.push_back(p.ty);
        return v;
    }
    bool is_defined() const { return body || implicit || builtin || is_deleted; }
};

struct GlobalVar {
    std::string c_name;
    Type ty;
    bool konst = false;
    const ast::Init* init = nullptr;
    Span span;
    size_t order = 0;       // position in the program (initialization order)
    bool vol = false;       // `volatile`
    uint64_t align = 0;     // `alignas` (0: none)
    bool used = false;      // objects: only used ones are created
    bool prepared = false;  // objects: initialization already translated
    bool tls = false;       // `thread_local`
    /// an object or an array of objects: constructed at the start of `main`
    bool is_object() const { return ty.is_class() || (ty.is(TypeKind::Array) && ty.elem().is_class()); }
};

/// A value computed at compile time: an integer or a floating point number.
struct ConstNum {
    bool is_float = false;
    bool single = false;  // floating point: `float` (computed with its precision), else `double`
    bool uns = false;     // integer: a 64-bit unsigned value (`i` holds its bits)
    int64_t i = 0;
    double d = 0;
    // C++26 reflection (sema_meta.cpp): a `std::meta::info` (`i`: index into `Sema::refls_`), a
    // list of values (`vector<info>`, a `member_offset`), or a string (`identifier_of(r)`)
    enum class Meta : uint8_t { None, Info, List, Str } meta = Meta::None;
    std::shared_ptr<const std::vector<ConstNum>> list;
    std::shared_ptr<const std::string> str;
    ConstNum() = default;
    ConstNum(int64_t v) : i(v) {}  // NOLINT: integers are the common case
    static ConstNum real(double v, bool single = false) {
        ConstNum n;
        n.is_float = true;
        n.single = single;
        n.d = v;
        return n;
    }
    double as_double() const {
        return is_float ? d : uns ? static_cast<double>(static_cast<uint64_t>(i)) : static_cast<double>(i);
    }
    int64_t as_int() const { return is_float ? static_cast<int64_t>(d) : i; }  // truncates, as a cast
    bool truthy() const { return is_float ? d != 0 : i != 0; }
};

/// Context of the function currently being checked.
/// a deduced return type: 0 none, 1 `auto`, 2 `auto&`, 3 `const auto&`, 4 `decltype(auto)`
inline int auto_return(const ast::AType& t) {
    if (t.kind == ast::AType::Auto) return t.paren ? 4 : 1;
    if (t.kind == ast::AType::Ref && !t.rvalue && t.inner && t.inner->kind == ast::AType::Auto)
        return t.konst ? 3 : 2;
    return 0;
}

struct Ctx {
    std::optional<size_t> fid;  // function being checked
    bool auto_ret = false;      // return type is fixed at the first `return`
    uint8_t auto_ref = 0;       // as `Func::auto_ref`
    std::optional<ClassId> cls;
    bool has_this = false;
    bool this_const = false;
    Type ret;
    std::vector<std::map<std::string, Local>> scopes{1};
    int loops = 0;
    // C++26 `template for` around the code: `loops` inside it and its labels for `break` and
    // `continue` (gotos: the body is repeated, not a loop in C)
    std::vector<int> expansion_loops;
    std::vector<std::string> expansion_break, expansion_continue;
    std::string fn_name;
    std::string ns;   // namespace whose names are visible without qualification
    int tu = 0;       // several source files: the one of the code (its internal names are visible)
    TExprP this_ptr;  // set: `this` is this pointer (members of the enclosing class in a lambda)
    struct Switch {
        std::set<int64_t> values;
        bool has_default = false;
        size_t depth = 0;     // scope depth of the switch body
        std::string crossed;  // a variable initialized at the top level of the body so far
    };
    std::vector<Switch> switches;
    std::set<std::string> labels;                     // labels of the function
    std::vector<std::pair<std::string, Span>> gotos;  // their uses (checked at the end)
    std::optional<Type> co_value;  // a coroutine: the type of its values (`T` of `generator<T>`)
    int co_yields = 0;             // its resume points so far
    int tries = 0;                 // depth of `try` blocks (no `co_yield` in them)
    std::vector<TStmt> posts;      // C++26: checks of the postconditions (run at each `return`)
};

/// Result of overload ranking: function and rank per argument.
struct Scored {
    FnId f;
    std::vector<int> ranks;
};

/// Semantic analysis. Lowering of expressions and statements is a visitor over the
/// AST (visitor.hpp): `expr()` and `stmt()` dispatch to one handler per node kind.
class Sema : private ast::ExprVisitor<TExprP>, private ast::StmtVisitor<void, std::vector<TStmt>&> {
    friend class ast::ExprVisitor<TExprP>;
    friend class ast::StmtVisitor<void, std::vector<TStmt>&>;

public:
    TProgram run(const ast::Program& program);
    /// Files of cpp2c's library: their global objects are only constructed when used.
    std::vector<bool> library_files;
    std::vector<std::string> file_paths;  // by file id
    int contract_semantic = 2;            // as `analyze`

private:
    std::vector<Class> classes_;
    std::map<std::string, ClassId> class_ids_;
    std::vector<ClassId> class_order_;
    std::vector<Func> funcs_;
    std::map<std::string, std::vector<FnId>> free_fns_;
    std::map<std::string, GlobalVar> globals_;
    std::vector<std::string> global_order_;
    Ctx cx_;
    int tmp_counter_ = 0;
    std::map<std::string, ClassTemplate> class_templates_;
    std::map<std::string, std::vector<const ast::Item*>> guides_;  // deduction guides by class template
    std::map<const ast::AType*, Type> ctad_types_;                 // deduced `X` of `X x(args);`
    std::deque<ast::AType> ctad_calls_;                            // `X(args)` parsed as a call
    std::deque<std::vector<ast::TemplateParam>> merged_tparams_;   // definition + forward declaration
    std::map<std::string, std::vector<FuncTemplate>> fn_templates_;
    std::deque<std::unique_ptr<ast::Item>> owned_;  // instantiated syntax trees
    /// Method bodies of class instances that have not been copied yet: placeholder block
    /// → copy job. check_function fills a body only when it is needed.
    std::unordered_map<const ast::Block*, std::function<void()>> pending_bodies_;
    void fill_body(const ast::Block* b);
    bool declarations_done_ = false;

    // ----- Error recovery -----
    Diagnostics diag_;
    /// Names whose declaration failed: messages that mention them would be follow-up errors.
    std::set<std::string> poisoned_;
    /// Class instances whose instantiation failed after they were registered (`X<int&>` with a
    /// field `Cache<int&>`): they stay half-built. That is a hard error, even where a failed
    /// substitution only drops a candidate (SFINAE): `failed_instances_` counts them, the
    /// catchers of substitution failures rethrow when it changed (rethrow_hard).
    size_t failed_instances_ = 0;
    /// Their names: other messages that mention them are follow-up errors ...
    std::set<std::string> failed_classes_;
    /// ... unless they begin with the message of the failure.
    std::vector<std::string> instance_failures_;
    /// Called in the `catch` of a substitution failure: rethrows the error if a class
    /// instantiation failed since `before` (`failed_instances_` at the `try`).
    void rethrow_hard(size_t before) const {
        if (failed_instances_ != before) throw;
    }
    /// Suffix for messages from the function currently being checked, e.g. "in the instantiation of …".
    std::string err_context_;
    /// Record errors instead of aborting (follow-up errors are discarded).
    void report(const CompileError& e);
    /// Runs `f`; an error is reported and `false` is returned.
    template <typename F>
    bool guarded(F&& f) {
        try {
            f();
            return true;
        } catch (const CompileError& e) {
            report(e);
            return false;
        }
    }
    void poison_item(const ast::Item& item);

    // ----- static_assert -----
    /// A `static_assert` in a namespace or a class: checked once all declarations are known.
    struct PendingAssert {
        const ast::Expr* cond;
        const std::string* msg;
        std::string ns;
        std::optional<ClassId> cls;
        Span span;
    };
    std::vector<PendingAssert> static_asserts_;
    size_t static_asserts_done_ = 0;
    /// Fails unless `cond` is a constant that is not 0.
    void check_static_assert(const ast::Expr& cond, const std::string& msg, Span sp);
    /// The alignment that `alignas(...)` asks for if it is stricter than `natural`, else 0
    /// (a weaker one is ignored, as g++ does).
    uint64_t explicit_align(const std::vector<ref_count_ptr<const ast::Expr>>& aligns, uint64_t natural,
                            Span span);

    // ----- sema_template.cpp: templates --------------------------------------
    int const_depth_ = 0;
    int class_inst_depth_ = 0;  // nesting of instantiate_class (safety.hpp)
    /// Depth of a new function template instance: one more than that of the function whose body
    /// asks for it. Too deep (`f<T>` calling `f<T*>`): an error.
    int instance_depth(Span span) const;
    /// Already computed static constants `K::value`, key (owner, field name).
    /// Without the cache `Fib<N - 1>::value + Fib<N - 2>::value` is evaluated exponentially often.
    std::map<std::pair<ClassId, std::string>, ConstNum> static_values_;
    class ConstEval;  // visitor that evaluates constant expressions (sema_template.cpp)

    // ----- C++26 reflection (sema_meta.cpp) -----------------------------------------------
public:
    /// What a `std::meta::info` reflects.
    struct Refl {
        enum Kind : uint8_t {
            TypeK,
            NamespaceK,
            VariableK,     // a global or local variable (`qual`: its name)
            FunctionK,     // a free function (`qual`)
            FieldK,        // a non-static data member (`cls`, `index` into its `fields`)
            StaticFieldK,  // a static data member (`cls`)
            MethodK,       // a member function (`cls`, `fid`)
            EnumeratorK,   // `qual`: the key in `enum_consts_`, `value`
            BaseK,         // the `index`-th direct base class of `cls` (`ty`)
        } kind = TypeK;
        Type ty;  // TypeK, BaseK: the type; else the type of the entity
        ClassId cls = 0;
        std::string name;  // identifier
        std::string qual;  // how to name it in an expression
        int64_t value = 0;
        size_t index = 0;
        FnId fid = 0;
        Access access = Access::Public;
        bool local = false;
    };

private:
    std::vector<Refl> refls_;
    std::map<std::string, size_t> refl_ids_;  // one index per entity (so `==` compares indices)
    std::vector<ConstNum> meta_pool_;         // values of `EK::MetaConst` nodes
    std::deque<ast::ExprP> meta_nodes_;       // expressions made by the reflection code
    std::deque<ast::Init> meta_inits_;        // initializers of `template for` variables
    int const_eval_depth_ = 0;                // > 0: in `ConstEval` (no run-time translation)
    std::optional<ClassId> meta_info_cls_;    // `meta::info` once <meta> is included
    size_t add_refl(const Refl& r, const std::string& key);
    size_t reflect(const ast::AType& t, Span span);
    std::optional<size_t> reflect_member(ClassId cls, const std::string& name);
    size_t reflect_type(const Type& t);
    ConstNum meta_info(size_t refl) const;
    const Refl& refl_of(const ConstNum& v, Span span) const;
    ConstNum meta_call(const Func& f, const std::vector<ConstNum>& args, Span span);
    bool is_meta_type(const Type& t) const;
    bool is_string_view(const Type& t) const { return t.is_class() && classes_[t.cls].key == "string_view"; }
    bool maybe_meta(const ast::Expr& e) const;
    bool is_meta_fn(const Func& f) const;
    bool meta_included();
    TExprP meta_rewrite(const ast::Expr& e);
    bool needs_meta_eval(const TExprP& r) const;
    TExprP meta_value_expr(const ConstNum& v, const Type& ty, Span span);
    ast::ExprP splice_expr(const ConstNum& v, Span span);
    ast::Expr* keep(ast::ExprP e);
    uint64_t field_offset(ClassId cls, size_t index);
    std::string refl_display(const Refl& r) const;
    void stmt_expansion(const ast::Stmt& s, std::vector<TStmt>& out);
    std::set<std::string> expansion_used_;     // labels that a `break`/`continue` jumps to
    std::deque<ast::VarDecl> meta_decls_;      // declarations made by `template for`
    ast::ExprP copy_expr(const ast::Expr& e);  // a deep copy (sema_template.cpp)

public:
    TExprP expr_reflect(const ast::Expr& e);
    TExprP expr_splice(const ast::Expr& e);
    TExprP expr_meta_const(const ast::Expr& e);

private:
    // Function calls in constant expressions: the body is run at compile time.
    std::unordered_map<std::string, ConstNum>* const_frame_ = nullptr;  // values of the running call's locals
    std::unordered_map<const ast::Expr*, FnId> const_callees_;         // calls in bodies run so far
    size_t const_steps_ = 0;    // statements run at compile time (limit against endless loops)
    int const_call_depth_ = 0;  // nesting of the running calls
    size_t const_locals_ = 0;   // gives each local of a call its own key in `const_frame_`
    int64_t const_value(const ast::Expr& e);                   // an integer
    ConstNum const_num(const ast::Expr& e);                    // an integer or a floating point number
    ConstNum const_convert(const ConstNum& v, const Type& t);  // as a value of type `t` (`(T)v`)
    /// `v` as a C literal of type `t` (fails for infinite and NaN values).
    std::string const_text(const ConstNum& v, const Type& t, Span span) const;
    /// Type of a value template parameter if it is an enum or unsigned (its values keep that
    /// type: `size_t E = dynamic_extent` is not `-1`), else void.
    /// … where the type is an earlier parameter (`template <typename T, T V>`): its argument in `b`
    Type value_type(const ast::TemplateParam& p, const std::map<std::string, TemplateValue>& b) {
        if (p.value_type.kind == ast::AType::TParam) {
            auto it = b.find(p.value_type.name);
            if (it != b.end() && it->second.is_type && !it->second.is_pack &&
                (it->second.type.is_enum() || it->second.type.is_integer()))
                return it->second.type;
        }
        return value_type(p);
    }
    Type value_type(const ast::TemplateParam& p) {
        if (p.value_type.kind == ast::AType::Enum) return resolve_type(p.value_type, p.span);
        if (p.value_type.kind == ast::AType::TParam || p.value_type.kind == ast::AType::Auto) return Type{};
        try {
            Type t = resolve_type(p.value_type, p.span);
            if (t.is_integer() && is_unsigned(t.prim)) return t;
        } catch (const CompileError&) {  // a type that depends on other parameters
        }
        return Type{};
    }
    void declare_template_item(const ast::Item& item);
    void declare_function_spec(const ast::Item& item);
    void apply_member_spec(const ast::Item& item, ClassId inst);
    bool match_spec(const ast::AType& pat, const Type& t, const std::set<std::string>& names,
                    std::map<std::string, TemplateValue>& b, Span span);
    bool match_spec_arg(const ast::TemplateArg& pat, const TemplateValue& v, const std::set<std::string>& names,
                        std::map<std::string, TemplateValue>& b, Span span);
    bool match_spec_list(const std::vector<ast::TemplateArg>& pats, const std::vector<TemplateValue>& vals,
                         const std::set<std::string>& names, std::map<std::string, TemplateValue>& b, Span span);
    bool more_specialized(const PartialSpec& a, const PartialSpec& b);
    std::vector<TemplateValue> template_values(const std::vector<ast::TemplateParam>& params,
                                               const std::vector<ast::TemplateArg>& args, Span span,
                                               const std::string& what, bool allow_refs = false);
    std::string template_key(const std::vector<TemplateValue>& vals) const;
    std::string template_display(const std::string& name, const std::vector<TemplateValue>& vals,
                                 const std::vector<ast::TemplateParam>* params = nullptr) const;
    ClassId instantiate_class(const std::string& name, const std::vector<ast::TemplateArg>& args, Span span);
    Type deduce_class(const ast::AType& t, const std::vector<TExprP>& args, bool brace, Span span);
    void deduce_class_init(const ast::AType& t, const ast::Init& init, Span span);
    TExprP construct_deduced(const ast::AType& t, const std::vector<TExprP>& args, bool brace, Span span);
    void apply_template_member(const ast::Item& item, ClassId inst);
    FnId instantiate_function(const std::string& name, size_t index, const std::vector<TemplateValue>& vals,
                              Span span);
    std::optional<std::vector<TemplateValue>> deduce_args(const std::vector<ast::ParamDecl>& fparams,
                                                          const std::vector<ast::TemplateParam>& params,
                                                          bool has_targs,
                                                          const std::vector<ast::TemplateArg>& targs,
                                                          const std::vector<TExprP>& args, Span span,
                                                          bool forwarding = true);
    std::optional<FnId> try_member_template(ClassId c, size_t k, const std::vector<TemplateValue>& vals,
                                            Span span);
    FnId instantiate_member_template(ClassId c, size_t k, const std::vector<TemplateValue>& vals, Span span);
    void attach_member_template_def(ClassId c, const ast::Item& item, const std::vector<ast::TemplateParam>& params);
    /// Methods and method instances with this name (name hiding as in `find_methods`).
    std::optional<std::vector<FnId>> method_candidates(ClassId cls, const std::string& name,
                                                       const std::vector<TExprP>& args, bool has_targs,
                                                       const std::vector<ast::TemplateArg>& targs, Span span);
    std::vector<FnId> ctor_template_candidates(ClassId c, const std::vector<TExprP>& args, Span span);
    std::vector<FnId> template_candidates(const std::string& name, bool has_targs,
                                          const std::vector<ast::TemplateArg>& targs,
                                          const std::vector<TExprP>& args, Span span);
    bool deduce(const ast::AType& pattern, const Type& arg, const std::set<std::string>& fixed,
                std::map<std::string, TemplateValue>& b, bool top) const;
    std::string short_name(ClassId c) const { return classes_[c].tmpl ? *classes_[c].tmpl : classes_[c].name; }
    void name_class(ClassId id);
    void name_late_free(FnId f);

    // ----- sema_mangle.cpp: C names as in the Itanium C++ ABI, as g++ names its symbols ------
    struct Mangler;
    /// A declaration in one of cpp2c's library headers: in `std` (`St`).
    bool in_library(Span sp) const {
        auto file = static_cast<size_t>(sp.file);
        return file < library_files.size() && library_files[file];
    }
    /// Gives a function its C name, if it has none yet: mangled (`_ZN5CacheIiE3getEv`), apart
    /// from `main` and `extern "C"` functions.
    void name_function(FnId f);
    /// The struct tag of a class: `_Z` and the mangled type, `_Z5CacheIiE` (c++filt: `Cache<int>`).
    std::string mangled_class(ClassId c);
    /// A variable in a namespace or a static field: `_ZN2ns1xE`, `_ZN1K1nE`; `x` in the global
    /// namespace stays `x`. A variable template's instance: `_Z2piIdE`.
    std::string mangled_data(const std::string& name, std::optional<ClassId> cls, Span span,
                             const std::vector<TemplateValue>* targs = nullptr);
    /// The type descriptor of `typeid`: `_ZTIi`.
    std::string mangled_typeinfo(const Type& t);
    std::set<std::string> fn_c_names_;  // the C names of functions given so far (they must differ)
    /// lambdas numbered per enclosing function and parameter types (`UliE_`, `UliE0_`, as g++ does)
    std::map<std::pair<std::string, std::string>, int> lambda_numbers_;
    /// Mangles a lambda's closure class, once its `operator()` is declared.
    void name_closure(ClassId c);
    void check_class_complete(ClassId id) const;
    ClassId scoped_class(const ast::Expr& e);
    int closure_counter_ = 0;
    ClassId closure_class(const ast::Lambda& l, const std::vector<ClosureField>& captures,
                          std::optional<ClassId> this_cls, bool this_const);
    std::map<const ast::Expr*, ClassId> closures_;  // lambda expression → its closure class

    // ----- sema_lambda.cpp: lambdas --------------------------------------------
    /// Class for access checks: inside a lambda that of the enclosing method.
    std::optional<ClassId> access_class() const;
    /// The captured `this` of the closure whose `operator()` is being checked, as a pointer.
    TExprP captured_this() const;
    /// Runs `f` as if inside the method that encloses the current lambda (with its `this`).
    template <typename F>
    auto in_enclosing_method(F&& f) {
        ClassId closure = *cx_.cls;
        std::optional<ClassId> saved_cls = cx_.cls;
        bool saved_has = cx_.has_this, saved_const = cx_.this_const;
        TExprP saved_ptr = cx_.this_ptr;
        TExprP p = captured_this();
        cx_.cls = classes_[closure].lambda_this;
        cx_.has_this = true;
        cx_.this_const = classes_[closure].lambda_this_const;
        cx_.this_ptr = p;
        struct Restore {
            Ctx& c;
            std::optional<ClassId> cls;
            bool has, konst;
            TExprP ptr;
            ~Restore() {
                c.cls = cls;
                c.has_this = has;
                c.this_const = konst;
                c.this_ptr = ptr;
            }
        } restore{cx_, saved_cls, saved_has, saved_const, saved_ptr};
        return f();
    }
    bool in_closure_with_this() const { return cx_.cls && classes_[*cx_.cls].lambda_this.has_value(); }

    // ----- sema.cpp: declarations --------------------------------------------
    void add_builtins();
    Type resolve_type(const ast::AType& t, Span span);
    Type object_type(Type t, Span span) const;
    void require_complete(const Type& t, Span span) const;
    /// The C path from an object of class `d` to its base `b` (`_base._base1`; empty: `d` itself);
    /// nullopt if `b` is no base of `d` or occurs more than once (then `ambiguous` is set)
    std::optional<std::string> base_path(ClassId d, ClassId b, bool* ambiguous = nullptr) const;
    void all_base_paths(ClassId d, ClassId b, const std::string& prefix, std::vector<std::string>& out) const;
    bool is_derived(ClassId d, ClassId b) const {
        bool amb = false;
        return base_path(d, b, &amb).has_value() || amb;
    }
    /// `c` and all its (direct and indirect) bases, `c` first
    std::vector<ClassId> self_and_bases(ClassId c) const {
        std::vector<ClassId> out{c};
        for (size_t i = 0; i < out.size(); ++i)
            for (const auto& [seg, b] : direct_bases(out[i])) out.push_back(b);
        return out;
    }
    /// The polymorphic bases of `c` that are not at the start of the object (each has a vtable
    /// pointer of its own), with their paths
    void vtable_groups(ClassId c, const std::string& prefix,
                       std::vector<std::pair<std::string, ClassId>>& out) const;
    /// The class of the base at `path` in an object of class `c`
    ClassId class_at(ClassId c, const std::string& path) const;
    /// The direct bases of `c` with the names of their fields in C (`_base`, `_base1`, …), in
    /// declaration order
    std::vector<std::pair<std::string, ClassId>> direct_bases(ClassId c) const;
    /// Is the path only through first bases (`_base._base`), so that the base is at offset 0?
    static bool at_start(const std::string& path) {
        for (size_t i = 0; i < path.size();) {
            size_t e = path.find('.', i);
            if (path.substr(i, e == std::string::npos ? std::string::npos : e - i) != "_base") return false;
            if (e == std::string::npos) break;
            i = e + 1;
        }
        return true;
    }
    /// The unique path to the base `b` (an error if it is ambiguous)
    std::string base_path_or_fail(ClassId d, ClassId b, Span span) const;
    std::vector<Param> resolve_params(const std::vector<ast::ParamDecl>& params);
    FnId add_func(Func f);
    void declare_item(const ast::Item& item);

    // ----- Namespaces -----
    std::set<std::string> namespaces_;
    std::map<std::string, std::vector<std::string>> using_dirs_;
    std::vector<int> file_tu_;  // see `ast::Program::file_tu`
    int tu_of(Span sp) const {
        return static_cast<size_t>(sp.file) < file_tu_.size() ? file_tu_[static_cast<size_t>(sp.file)] : 0;
    }
    /// Sets the namespace (and source file) whose names the code at `sp` sees.
    void enter_ns(std::string ns, Span sp) {
        cx_.ns = std::move(ns);
        cx_.tu = tu_of(sp);
    }
    std::map<std::string, std::map<std::string, std::string>> using_decls_;
    /// `a::b::f` → `a::b` (the namespace part of a qualified name; classes are skipped).
    std::string ns_of(const std::string& q) const;
    /// A function, function template or global variable named `n` as seen from the current
    /// namespace: `a::b::n`, `a::n`, `n`, or through `using`. Unchanged if there is none.
    std::string find_ns(const std::string& n) const;
    /// Like `find_ns` for any kind of name (`has` says whether a qualified name exists).
    std::string find_in_ns(const std::string& n, const std::function<bool(const std::string&)>& has) const;

    // ----- Enumerations -----
    struct EnumInfo {
        std::string name;  // for messages
        Prim underlying = Prim::Int;
        bool scoped = false;
        bool fixed = false;  // `enum E : T` or `enum class`: `E e{1};` is allowed (C++17)
        Span span;           // of the declaration (in a library header: in `std`)
        /// the enumerators in declaration order: identifier and key in `enum_consts_`
        std::vector<std::pair<std::string, std::string>> items;
    };
    struct EnumConst {
        Type ty;
        int64_t value = 0;
    };
    std::vector<EnumInfo> enums_;                   // `Type::enm` - 1
    std::map<std::string, uint32_t> enum_ids_;      // qualified name → `Type::enm`
    std::map<std::string, EnumConst> enum_consts_;  // qualified enumerator → value
    std::string enum_scope_;                        // while declaring an enum: the scope of its enumerators
    void declare_enum(const ast::EnumDecl& d);
    /// The enumerator `n` (also `Color::Red`) as seen from the current class and namespace.
    const EnumConst* find_enum_const(const std::string& n) const;
    bool is_scoped_enum(const Type& t) const { return t.is_enum() && enums_[t.enm - 1].scoped; }
    FnId declare_free(const ast::FuncDecl& f);
    void declare_class(const ast::ClassDecl& decl);
    ClassId register_nested(ClassId outer, const ast::ClassDecl& decl, Access access);
    bool is_nested_in(std::optional<ClassId> inner, ClassId outer) const;
    void declare_field(ClassId id, const ast::VarDecl& v, bool is_static, Access access);
    void union_field(ClassId id, int group, Span span);
    FnId declare_method(ClassId id, const ast::FuncDecl& f, Access access);
    void declare_ctor(ClassId id, const ast::CtorDecl& c, Access access);
    void add_implicit_members(ClassId id);
    void build_vtable(ClassId id);
    void compute_traits(ClassId id);
    void attach_out_of_line(const ast::Item& item, bool replace = false);
    std::string type_code(const Type& t) const;
    void finish_declarations();
    TProgram check_all();
    TExprP constant_init(const Type& ty, const ast::Init* init, bool konst, Span span);
    Type lower_param(const Type& t) const;
    Type lower_ret(const Type& t) const;
    ClassLayout layout(ClassId id) const;

public:
    std::string type_name(const Type& t) const;
    int64_t const_value_public(const ast::Expr& e) { return const_value(e); }

private:
    // ----- sema_expr.cpp: expressions --------------------------------------
    const Local* lookup_local(const std::string& name) const;
    static TExprP local_expr(const Local& l);
    TExprP this_obj() const;
    // Lookup of a member in a class and its bases: along each path the first class that has
    // it; found in more than one base, the name is ambiguous (an error, as in C++)
    bool find_field(ClassId cls, const std::string& name, ClassId& owner, FieldInfo& f, std::string& path,
                    Span span = {}) const;
    bool find_static(ClassId cls, const std::string& name, ClassId& owner, StaticInfo& s,
                     Span span = {}) const;
    std::optional<std::vector<FnId>> find_methods(ClassId cls, const std::string& name, Span span = {}) const;
    /// The topmost classes (with their paths) in `c` and its bases for which `has` holds
    template <typename Has>
    void find_in_bases(ClassId c, const std::string& prefix, const Has& has,
                       std::vector<std::pair<ClassId, std::string>>& out) const {
        if (has(c)) {
            out.emplace_back(c, prefix);
            return;
        }
        for (const auto& [seg, b] : direct_bases(c))
            find_in_bases(b, prefix.empty() ? seg : prefix + "." + seg, has, out);
    }
    [[noreturn]] void ambiguous_member(ClassId cls, const std::string& name,
                                       const std::vector<std::pair<ClassId, std::string>>& found,
                                       Span span) const;
    bool is_friend(ClassId owner) const;
    void check_access(ClassId owner, Access access, const std::string& what, Span span) const;
    void require_defined(ClassId owner, const StaticInfo& st, Span span) const;
    std::optional<int> rank(const TExprP& e, const Type& to) const;
    /// `{args}` as an argument for a parameter of type `to`
    std::optional<int> brace_rank(const TExprP& e, const Type& to) const;
    TExprP convert(const TExprP& e, const Type& to, Span span);
    TExprP class_value(const TExprP& e, ClassId to, Span span) const;
    /// `d.Base::x`: the object as its base `Base` (else `obj` itself)
    TExprP qualified_object(const ast::Expr& m, TExprP obj);
    /// Pointer `p` to an object of class `from` → a pointer to its base `to` (`up`), or the
    /// pointer `p` to the base `from` → a pointer to the derived class `to` (`!up`); the
    /// address changes for a base that is not at the start of the object
    TExprP base_cast(const TExprP& p, ClassId from, ClassId to, const Type& ty, bool up, Span span) const;
    TExprP as_xvalue(const TExprP& e);
    TArg convert_arg(const TExprP& e, const Type& to, Span span);
    std::optional<std::vector<int>> score(FnId f, const TExprP* obj, const std::vector<TExprP>& args) const;
    FnId pick(const std::vector<Scored>& cands, const std::string& what, const std::vector<TExprP>& args, Span span) const;
    FnId resolve(const std::vector<FnId>& cands, const TExprP* obj, const std::vector<TExprP>& args,
                 const std::string& what, Span span) const;
    std::vector<TArg> build_args(FnId f, const std::vector<TExprP>& args, Span span);
    TExprP make_call(FnId f, TExprP obj, const std::vector<TExprP>& args, bool qualified, Span span);
    std::optional<FnId> find_operator(const std::string& sym, const TExprP& l, const TExprP* r, Span span);
    TExprP operator_call(FnId f, const TExprP& l, const TExprP* r, Span span);
    TExprP overloaded(const std::string& sym, const TExprP& l, const TExprP* r, Span span);
    TExprP assign_class(const TExprP& dst, const TExprP& src, Span span);
    void require_concrete(ClassId c, Span span) const;
    VarInitP ctor_call(FnId f, const std::vector<TExprP>& args, Span span);
    VarInitP default_init(ClassId c, Span span);
    VarInitP ctor_init(ClassId c, std::vector<TExprP> args, bool brace, Span span, bool copy_init = false);
    VarInitP aggregate_init(ClassId c, const std::vector<TExprP>& args, Span span);
    VarInitP aggregate_from(ClassId c, const std::vector<TExprP>& args, size_t& k, Span span);
    bool elided_aggregate(const Type& ty, const TExprP& a) const;
    std::vector<TExprP> exprs(const std::vector<ast::ExprP>& list);
    VarInitP class_init(ClassId c, const ast::Init& init, Span span);
    VarInitP init_for(const Type& ty, const ast::Init& init, Span span);
    TExprP expr(const ast::Expr& e);
    // Handlers of the expression visitor, one per node kind (ast::EK)
    TExprP expr_int(const ast::Expr& e);
    TExprP expr_float(const ast::Expr& e);
    TExprP expr_char(const ast::Expr& e);
    TExprP expr_str(const ast::Expr& e);
    TExprP expr_bool(const ast::Expr& e);
    TExprP expr_null(const ast::Expr& e);
    TExprP expr_this(const ast::Expr& e);
    TExprP expr_name(const ast::Expr& e);
    TExprP expr_scoped(const ast::Expr& e);
    TExprP expr_construct(const ast::Expr& e);
    TExprP expr_call(const ast::Expr& e);
    TExprP expr_member(const ast::Expr& e);
    TExprP expr_index(const ast::Expr& e);
    TExprP expr_unary(const ast::Expr& e);
    TExprP expr_binary(const ast::Expr& e);
    TExprP expr_assign(const ast::Expr& e);
    TExprP expr_cond(const ast::Expr& e);
    TExprP expr_cast(const ast::Expr& e);
    TExprP dynamic_cast_expr(const Type& ty, const TExprP& v, Span span);
    std::set<ClassId> dyncasts_;
    // `typeid`: the `type_info` objects (C name, `name()`), the classes asked for their dynamic type
    std::vector<std::pair<std::string, std::string>> type_infos_;
    std::set<std::string> type_info_names_;
    std::optional<ClassId> type_info_class_;
    std::set<ClassId> typeids_;
    TExprP expr_new(const ast::Expr& e);
    TExprP expr_delete(const ast::Expr& e);
    TExprP expr_pack_expand(const ast::Expr& e);
    TExprP expr_fold(const ast::Expr& e);
    TExprP expr_sizeof_pack(const ast::Expr& e);
    TExprP expr_pack_index(const ast::Expr& e);
    TExprP expr_comma(const ast::Expr& e);
    TExprP expr_lambda(const ast::Expr& e);
    TExprP expr_brace_list(const ast::Expr& e);
    TExprP expr_sizeof(const ast::Expr& e);
    TExprP expr_typeid(const ast::Expr& e);
    std::string type_info_object(const Type& t);
    TExprP expr_concept_id(const ast::Expr& e);
    TExprP expr_requires(const ast::Expr& e);
    TExprP expr_trait(const ast::Expr& e);
    TExprP expr_var_template_id(const ast::Expr& e);
    struct VarTemplateInfo {
        const ast::Item* item = nullptr;
        std::string ns;
    };
    std::map<std::string, VarTemplateInfo> var_templates_;
    std::map<std::string, std::pair<Type, ConstNum>> var_template_cache_;
    /// `views::adjacent<3>`: a variable template of a class type is a global object per
    /// instantiation (key → its name in `globals_`); its initializer is substituted
    std::map<std::string, std::string> var_template_objects_;
    std::deque<ast::Init> var_template_inits_;
    /// the object `name<targs>` of a variable template of a class type (none: not of a class type)
    TExprP var_template_object(const std::string& name, const std::vector<ast::TemplateArg>& targs,
                               Span span);
    /// The value (and type) of `name<targs>`, a constant variable template.
    std::pair<Type, ConstNum> var_template_value(const std::string& name,
                                                 const std::vector<ast::TemplateArg>& targs, Span span);

    // ----- Concepts and constraints (sema_template.cpp) -----
    struct ConceptInfo {
        const std::vector<ast::TemplateParam>* params = nullptr;
        const ast::Expr* body = nullptr;
        std::string ns;
        Span span;
    };
    std::map<std::string, ConceptInfo> concepts_;
    std::map<std::string, bool> concept_cache_;
    std::set<std::string>
        converting_;  // conversions in progress in `convert_to_class`  // `Name<args>` → satisfied
    int constraint_depth_ = 0;
    /// The last template rejected by its constraints (for the message if no overload remains).
    mutable std::string constraint_failure_;
    /// Are the constraints `c` (of a template with `params`) satisfied for `vals`? `what`: for messages.
    bool constraint_ok(const ast::Expr* c, const std::vector<ast::TemplateParam>& params,
                       const std::vector<TemplateValue>& vals, const std::string& what, Span span,
                       const std::vector<ast::ParamDecl>* fparams = nullptr,
                       std::optional<ClassId> cls = std::nullopt);
    bool eval_constraint(const ast::Expr& e);
    bool concept_satisfied(const std::string& name, const std::vector<ast::TemplateArg>& targs, Span span);
    bool concept_satisfied(const std::string& name, const std::vector<TemplateValue>& vals, Span span);
    bool requires_satisfied(const ast::RequiresExpr& r);
    bool trait_value(const ast::Expr& e);
    /// `std::is_nothrow_move_constructible<T>` as in g++: a constructor from `T&&` (the copy
    /// constructor without a move constructor) that is `noexcept` or implicit with only such
    /// members. The library's own constructors count as `noexcept` when their members are
    /// (libstdc++'s are, `deque`'s excepted: `noexcept(false)`).
    bool nothrow_move(const Type& t, Span sp);
    void atoms_of(const ast::Expr& e, const void* subst, const std::string& key, std::set<std::string>& out);
    std::set<std::string> constraint_atoms(const ast::Expr* c, const std::vector<ast::TemplateParam>& params,
                                           const std::vector<TemplateValue>& vals);
    /// Of equally good template instances: the one whose constraints subsume those of all others.
    std::optional<FnId> most_constrained(const std::vector<FnId>& fs) const;
    /// `decltype(expr)`.
    Type decltype_type(const ast::AType& t, Span span);
    Type decltype_of(const ast::Expr& e, bool paren, Span span);
    /// `__remove_reference(T)` and the other type operators of `<type_traits>`.
    Type type_op(const ast::AType& t, Span span);
    /// SFINAE: do the parameter and return types of a function template resolve for `vals`?
    bool signature_ok(const ast::FuncDecl& fd, const std::vector<ast::TemplateParam>& params,
                      const std::vector<TemplateValue>& vals, const std::string& what);
    const std::map<std::string, ast::AType>* member_types_ = nullptr;  // see `ast::Program::member_types`
    /// `typename T::name` for a class `T` without a nested class `name`: its member type alias.
    Type member_type(ClassId c, const std::string& name, Span span);
    std::set<std::string>
        unevaluated_names_;  // C names of locals named in `decltype` (function being checked)
    TFunction check_function_body(FnId fid);
    /// Names used in a discarded `if constexpr` branch or in `decltype`: see `unevaluated_names_`.
    void note_unevaluated(const ast::Expr& e);
    void note_unevaluated(const ast::Stmt& s);
    /// The return type of a function; a `decltype` in it may use the parameters.
    Type ret_type(const ast::FuncDecl& f, const std::vector<Param>& params);
    /// The type measured by `sizeof` (not evaluated).
    Type sizeof_type(const ast::Expr& e);
    /// Size and alignment of `t` in the generated C code (x86-64), for constant expressions.
    std::pair<uint64_t, uint64_t> size_align(const Type& t) const;
    TExprP expr_throw(const ast::Expr& e);
    TExprP cond(const ast::Expr& e);
    TExprP name_expr(const std::string& name, Span span);
    TExprP object_of(const ast::Expr& o, bool arrow, Span span, bool stream_ok = false);
    /// `os.precision(3)`, `os.width(5)`, `os.fill('*')`, `os.flush()`, `os.put(c)` (`os` a stream)
    TExprP stream_call(const TExprP& os, const std::string& name, const std::vector<TExprP>& args, Span span);
    /// a call of a built-in C function of the run time (`cpp_io_setw`)
    TExprP builtin_call(const std::string& name, const std::vector<TExprP>& args, Span span);
    bool io_format_ = false;  // a stream's format is changed somewhere (`tir::Program::io_format`)
    TExprP field_access(const TExprP& obj, const std::string& name, Span span);
    TExprP field_node(const TExprP& obj, const FieldInfo& f, const std::string& path, bool obj_const) const;
    VarInitP ref_field_init(const FieldInfo& f, const TExprP& v, Span span);
    TExprP call_object(const TExprP& obj, const std::vector<TExprP>& args, Span span);
    TExprP call_expr(const ast::Expr& callee, const std::vector<ast::ExprP>& args, Span span);
    TExprP unary(ast::UnOp op, const ast::Expr& x, Span span);
    TExprP binary(ast::BinOp op, const ast::Expr& l, const ast::Expr& r, Span span);
    std::optional<FnId> stream_method(ClassId cls) const;
    bool copy_deleted(ClassId c, bool assign) const;
    void require_copyable(ClassId c, Span span);
    static std::string reason_suffix(const Func& f);
    void check_unambiguous(const Local& l, const std::string& name, Span span) const;
    static std::string deleted_message(const Func& f);
    TExprP as_stream(const TExprP& e, Span span);
    TExprP truth(const TExprP& v, Span span);
    bool implicit_bool(const Type& t) const;
    std::optional<FnId> implicit_conv(const Type& t) const;
    TExprP atomic_builtin(const std::string& n, const std::vector<TExprP>& args, Span span);
    std::map<std::string, FnId> atomic_fns_;  // `__atomic_load` for `int`, …: one builtin per type
    TExprP conv_call(const TExprP& v, FnId f, Span span);
    std::optional<FnId> converting_ctor(const TExprP& e, ClassId cls) const;
    bool template_converts(const TExprP& e, ClassId cls) const;
    bool constrained_template_converts(const TExprP& e, ClassId cls);
    TExprP convert_to_class(const TExprP& e, ClassId cls, Span span);
    TExprP builtin_binary(ast::BinOp op, const TExprP& l, const TExprP& r, Span span);
    TExprP assign(const ast::Expr& e);

    // ----- sema_stmt.cpp: statements and bodies ----------------------------
    std::string declare_local(const std::string& name, Type ty, bool konst, LocalMode mode, Span span,
                              bool is_ref = false, bool is_rref = false);
    std::string fresh_temp();
    std::vector<TStmt> block(const std::vector<ast::StmtP>& stmts);
    std::vector<TStmt> sub(const ast::Stmt& s);
    std::vector<TStmt> loop_body(const ast::Stmt& s);
    void stmt(const ast::Stmt& s, std::vector<TStmt>& out);
    // Handlers of the statement visitor, one per node kind (ast::SK)
    void stmt_decl(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_expr(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_if(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_while(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_do_while(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_for(const ast::Stmt& s, std::vector<TStmt>& out);
    /// `range`: the range, already lowered (`co_yield ranges::elements_of(g)`; then `s.e` is empty)
    void stmt_for_range(const ast::Stmt& s, std::vector<TStmt>& out, TExprP range = nullptr);
    void stmt_block(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_break(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_continue(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_return(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_empty(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_try(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_switch(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_case(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_goto(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_label(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_contract_assert(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_return_value(const ast::Stmt& s, std::vector<TStmt>& out);
    TStmt contract_check(const ast::Expr& cond, const std::string& text, const char* kind, Span span);
    std::string contract_fn_name(const Func& f);
    std::vector<TStmt> contract_setup(FnId fid);
    void stmt_static_assert(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_co_yield(const ast::Stmt& s, std::vector<TStmt>& out);
    void stmt_co_return(const ast::Stmt& s, std::vector<TStmt>& out);
    void coroutine_setup(FnId fid, TFunction& tf);
    void throw_stmt(const ast::Expr& e, std::vector<TStmt>& out);
    /// Run-time descriptor of a thrown or caught type (registered once, with its base classes).
    std::string exc_type(const Type& t);
    std::string gpp_name(const Type& t) const;
    bool exceptions_ = false;
    bool coroutines_ = false;  // a coroutine exists (`co_yield`)
    std::vector<ExcType> exc_types_;
    std::set<std::string> exc_type_names_;
    std::optional<ClassId> destroy_of(const Type& ty) const;
    void var_decl(const ast::VarDecl& d, std::vector<TStmt>& out);
    void var_decl_one(const ast::VarDecl& d, std::vector<TStmt>& out);
    VarInitP element_init(const Type& ty, const std::vector<TExprP>& args, size_t& k, Span span);
    VarInitP brace_member(const Type& ty, const TExprP& brace, Span span);
    bool free_call_instead(const std::vector<FnId>& methods, const std::string& name,
                           const std::vector<TExprP>& args);
    TExprP brace_range(const ast::Expr& list, const std::string& name, std::vector<TStmt>& out);
    void bind_members(const ast::VarDecl& d, std::vector<TStmt>& out);
    std::optional<size_t> tuple_like_size(const Type& ty, Span span);
    void no_array_binding(const TExprP& v, Span span);
    void static_local(const ast::VarDecl& d, std::vector<TStmt>& out);
    std::vector<TGlobal> static_globals_;  // storage of static local variables (and their guards)
    std::set<std::string> static_names_;
    std::map<std::string, Local> lambda_statics_;  // for the next closure class
    /// A function name used as a value: a lambda without captures that calls it.
    TExprP function_value(const std::string& q, Span span);
    TExprP function_pointer(FnId f, Span span);
    Type function_type_of(FnId f) const;
    /// An overloaded function used as a value (an expression of function type whose `s` is
    /// the qualified name): becomes a pointer only through a conversion to a pointer type.
    static bool is_overload_set(const TExprP& e) { return e->kind == TKind::Var && e->ty.is(TypeKind::Func); }
    std::optional<FnId> pick_overload(const TExprP& set, const Type& fn) const;
    TExprP call_pointer(const TExprP& fp, const std::vector<TExprP>& args, Span span, TExprP self = nullptr);
    // ----- pointers to members (sema_lambda.cpp) -----
    /// `&S::x`, `&S::f`: a pointer to a member; nullptr if `S::x` is no non-static member
    TExprP member_pointer(const ast::Expr& x, Span span);
    TExprP method_pointer(FnId m, Span span);
    /// Several methods of that name (`&S::get`): chosen by a conversion to a member pointer type
    static bool is_method_set(const TExprP& e) {
        return e->kind == TKind::Var && e->ty.is_member_ptr() && e->flag;
    }
    std::optional<FnId> pick_method(const TExprP& set, const Type& to) const;
    /// The object of `obj.*pm` or `p->*pm` and the member pointer, checked
    std::pair<TExprP, TExprP> member_operands(ast::BinOp op, const ast::Expr& l, const ast::Expr& r,
                                              Span span);
    TExprP member_access(ast::BinOp op, const ast::Expr& l, const ast::Expr& r, Span span);
    TExprP member_call(ast::BinOp op, const ast::Expr& l, const ast::Expr& r, const std::vector<TExprP>& args,
                       Span span);
    TExprP null_member(const Type& t) const;
    TExprP null_value(const TExprP& e, TExprP lit) const;
    std::optional<int> member_rank(const TExprP& e, const Type& to) const;
    TExprP member_convert(const TExprP& e, const Type& to, Span span);
    std::deque<ast::CtorDecl> inherited_ctors_;  // `using Base::Base;`: the constructors' AST
    void using_member(ClassId id, const ast::Member& m);
    void inherit_ctors(ClassId id, ClassId base, Access access, Span span);
    std::deque<std::unique_ptr<ast::FuncDecl>> thunk_decls_;  // `__mptr_f` of virtual methods (their AST)
    std::map<FnId, FnId> method_thunks_;                      // a method → its `__mptr_…`
    /// A lambda without captures as a function pointer (through its static member `_FUN`)
    TExprP lambda_to_pointer(const TExprP& e, const Type& to, Span span);
    bool converts_to_pointer(const Type& closure) const;
    std::deque<std::unique_ptr<ast::FuncDecl>> invoker_decls_;  // the `_FUN`s (their AST)
    std::map<FnId, FnId> invokers_;                             // `operator()` → its `_FUN`
    bool static_objects_ = false;  // static local objects with a destructor exist
    void ref_decl(const ast::VarDecl& d, const Type& t, bool c, std::vector<TStmt>& out, bool rvalue = false);
    void bind_ref(const std::string& name, const Type& t, bool c, const TExprP& v, Span span, Span espan,
                  std::vector<TStmt>& out, bool rvalue = false);
    TFunction check_function(FnId fid);
    /// Global object `name`: construction (at the start of `main`) and destruction (at its end).
    void global_object(const std::string& name, std::vector<TStmt>& init, std::vector<TStmt>& destroy);
    /// translated global objects: (order, init, destroy)
    std::vector<std::tuple<size_t, std::vector<TStmt>, std::vector<TStmt>>> global_objects_;
    size_t definitions_ = 0;  // global variables and static fields defined so far (their order)
    void construct_object(const std::string& c_name, const Type& ty, const ast::Init* init, Span span,
                          std::vector<TStmt>& out, std::vector<TStmt>& destroy);
    std::map<FnId, TFunction> prechecked_;  // functions checked in advance for `auto` return
    void ensure_return_type(FnId f, Span span);
    TExprP this_part(const std::string& path, const Type& ty) const;
    std::vector<TStmt> ctor_prologue(ClassId c, const std::vector<ast::MemInit>& inits, Span span);
    TExprP other_part(ClassId c, const std::string& path, const Type& ty, bool konst = true) const;
    std::vector<TStmt> implicit_copy(ClassId c, bool move = false);
    std::vector<TStmt> implicit_assign(ClassId c, Span span, bool move = false);
    VarInitP copy_or_move(const TExprP& v, ClassId c, Span span);
    std::vector<TStmt> vptr_reset(ClassId c) const;
    std::vector<TStmt> dtor_epilogue(ClassId c) const;
};

}  // namespace sema
}  // namespace cpp2c
