// Semantics, part 5: lambdas.
//
// A lambda becomes a closure class, as in C++ (see `closure_class` in sema_template.cpp):
//
//     [x, &y](int a) { return x + y + a; }
//
//     struct __lambda_1 { int x; int& y; int operator()(int a) const { ... } };
//     __lambda_1{x, y}
//
// In C, the closure class of the first lambda in `main` with an `int` parameter is
// `_ZZ4mainEUliE_`, its `operator()` `_ZZ4mainENKUliE_clEi`, as g++ names them.
//
// Captures by value are fields of the same type, captures by reference are reference
// fields (pointers in C). `[=]` and `[&]` capture exactly the variables that the body
// uses. A captured `this` is the field `__this`; in the body, names of the enclosing
// class are found through it (`in_enclosing_method`). `auto` parameters make
// `operator()` a member template, so generic lambdas work like function templates.

#include <algorithm>
#include <set>

#include "sema.hpp"

namespace cpp2c::sema {

using ast::EK;
using ast::SK;

namespace {

/// Names a lambda body uses from outside, in the order of their first use.
struct FreeNames {
    std::vector<std::pair<std::string, Span>> names;
    std::set<std::string> seen;
    bool uses_this = false;
    Span this_span;
    std::vector<std::set<std::string>> scopes;  // names declared inside the lambda

    bool declared(const std::string& n) const {
        return std::ranges::any_of(scopes, [&](const auto& s) { return s.count(n) > 0; });
    }
    void use(const std::string& n, Span span) {
        if (declared(n) || seen.count(n)) return;
        seen.insert(n);
        names.emplace_back(n, span);
    }

    void expr(const ast::Expr& e) {
        switch (e.kind) {
            case EK::Name: use(e.s1, e.span); break;
            case EK::This:
                if (!uses_this) this_span = e.span;
                uses_this = true;
                break;
            case EK::SizeofPack: use(e.s1, e.span); break;
            case EK::Lambda: lambda(*e.lambda); return;
            default: break;
        }
        if (e.type_ && e.type_->len_expr) expr(*e.type_->len_expr);
        if (e.a) expr(*e.a);
        if (e.b) expr(*e.b);
        if (e.c) expr(*e.c);
        for (const auto& x : e.args) expr(*x);
    }

    void block(const ast::Block& b) {
        scopes.emplace_back();
        for (const auto& s : b.stmts) stmt(*s);
        scopes.pop_back();
    }

    void var(const ast::VarDecl& d) {
        if (d.init.expr) expr(*d.init.expr);
        for (const auto& x : d.init.list) expr(*x);
        scopes.back().insert(d.name);
    }

    void stmt(const ast::Stmt& s) {
        switch (s.kind) {
            case SK::Block: block(s.block); return;
            case SK::For:
            case SK::ForRange:
                scopes.emplace_back();
                if (s.kind == SK::ForRange) {
                    if (s.e) expr(*s.e);
                    for (const auto& d : s.decls) scopes.back().insert(d.name);
                }
                if (s.s1) stmt(*s.s1);
                if (s.kind == SK::For && s.e) expr(*s.e);
                if (s.step) expr(*s.step);
                if (s.s2) stmt(*s.s2);
                scopes.pop_back();
                return;
            default: break;
        }
        for (const auto& d : s.decls) var(d);
        if (s.e) expr(*s.e);
        if (s.step) expr(*s.step);
        if (s.s1) stmt(*s.s1);
        if (s.s2) stmt(*s.s2);
        if (!s.block.stmts.empty()) block(s.block);
        for (const auto& c : s.catches) {
            scopes.emplace_back();
            scopes.back().insert(c.param.name);
            block(c.body);
            scopes.pop_back();
        }
    }

    /// A (nested) lambda: what it captures by name is used here. `outer`: the lambda being
    /// translated itself, whose init-captures (`[p = std::move(q)]`) are evaluated outside it.
    void lambda(const ast::Lambda& l, bool outer = false) {
        for (const auto& c : l.captures) {
            if (c.is_this) {
                if (!uses_this) this_span = c.span;
                uses_this = true;
            } else if (c.init) {
                if (!outer) expr(*c.init);
            } else {
                use(c.name, c.span);
            }
        }
        scopes.emplace_back();
        for (const auto& c : l.captures)
            if (!c.is_this) scopes.back().insert(c.name);
        for (const auto& p : l.fn.params) {
            if (p.def) expr(*p.def);
            if (p.name) scopes.back().insert(*p.name);
        }
        if (l.fn.body) block(*l.fn.body);
        scopes.pop_back();
    }
};

}  // namespace

std::optional<ClassId> Sema::access_class() const {
    std::optional<ClassId> c = cx_.cls;
    while (c && classes_[*c].is_closure) c = classes_[*c].lambda_scope;
    return c;
}

TExprP Sema::captured_this() const {
    ClassId closure = *cx_.cls;
    ClassId owner;
    FieldInfo f;
    std::string path;
    find_field(closure, "__this", owner, f, path);
    Type ct = Type::class_(closure);
    auto obj = mk_lv(TKind::Deref, ct, cx_.this_const);
    obj->a = mk_text(TKind::Var, "this", Type::ptr(ct, cx_.this_const));
    auto x = mk(TKind::Field, f.ty);
    x->a = obj;
    x->s = path;
    return x;
}

TExprP Sema::expr_lambda(const ast::Expr& e) {
    const ast::Lambda& l = *e.lambda;
    FreeNames free;
    free.lambda(l, true);

    // Where does a captured name come from? A local variable, or a capture of the
    // lambda whose body is being checked (nested lambdas capture its copy).
    auto source = [&](const std::string& n, Span span) -> TExprP {
        if (lookup_local(n)) return name_expr(n, span);
        if (cx_.cls && classes_[*cx_.cls].is_closure && n != "__this") {
            for (const auto& f : classes_[*cx_.cls].fields)
                if (f.name == n) return name_expr(n, span);
        }
        return nullptr;
    };
    // `this` of the current context: in a method its own, in a lambda the captured one
    std::optional<ClassId> this_cls;
    bool this_const = false;
    TExprP this_value;
    if (in_closure_with_this()) {
        this_cls = classes_[*cx_.cls].lambda_this;
        this_const = classes_[*cx_.cls].lambda_this_const;
        this_value = captured_this();
    } else if (cx_.has_this && cx_.cls && !classes_[*cx_.cls].is_closure) {
        this_cls = cx_.cls;
        this_const = cx_.this_const;
        this_value = mk_text(TKind::Var, "this", Type::ptr(Type::class_(*cx_.cls), cx_.this_const));
    }

    std::vector<ClosureField> fields;
    std::vector<TExprP> values;
    bool capture_this = false;
    auto captured = [&](const std::string& n) {
        return std::ranges::any_of(fields, [&](const ClosureField& f) { return f.name == n; });
    };
    auto add = [&](const std::string& n, const TExprP& v, bool by_ref, Span span) {
        if (v->ty.is(TypeKind::Array)) fail("capturing the array `" + n + "` is not supported", span);
        ClosureField f;
        f.name = n;
        f.span = span;
        if (by_ref || v->ty.is(TypeKind::Ostream)) {
            f.ty = Type::ref(v->ty, v->konst);
        } else {
            f.ty = v->ty;
            f.konst = v->konst;
        }
        fields.push_back(std::move(f));
        values.push_back(v);
    };

    for (const auto& c : l.captures) {
        if (c.is_this) {
            if (!this_cls) fail("`this` can only be captured in a non-static method", c.span);
            if (capture_this) fail("`this` is captured twice", c.span);
            capture_this = true;
            continue;
        }
        // C++26: init-captures named `_` may appear more than once
        if (captured(c.name) && !(c.name == "_" && c.init))
            fail("`" + c.name + "` is captured twice", c.span);
        if (c.init) {
            TExprP v = expr(*c.init);
            if (v->ty.is_void()) fail("`" + c.name + "` cannot be initialized with `void`", c.span);
            ClosureField f;
            f.name = c.name;
            f.ty = v->ty;
            f.span = c.span;
            if (f.ty.is(TypeKind::Array)) fail("capturing an array is not supported", c.span);
            fields.push_back(std::move(f));
            values.push_back(v);
            continue;
        }
        if (l.def == ast::Lambda::Copy && !c.by_ref) {
            fail("`" + c.name + "` is already captured by `=`", c.span);
        }
        if (l.def == ast::Lambda::Ref && c.by_ref)
            fail("`" + c.name + "` is already captured by `&`", c.span);
        TExprP v = source(c.name, c.span);
        if (!v) fail("`" + c.name + "` is not a local variable and cannot be captured", c.span);
        add(c.name, v, c.by_ref, c.span);
    }

    bool needs_this = free.uses_this;
    Span this_span = free.this_span;
    std::map<std::string, Local> statics;
    for (const auto& [n, span] : free.names) {
        if (captured(n)) continue;
        if (const Local* l = lookup_local(n); l && l->is_static) {  // used directly, as in C++
            statics[n] = *l;
            continue;
        }
        if (TExprP v = source(n, span)) {
            if (l.def == ast::Lambda::None) {
                // a constant needs no capture in C++: copying it changes nothing
                if (!(v->konst && v->ty.is_arith())) {
                    fail("`" + n +
                             "` is not captured by the lambda (add it to `[...]`, or use `[=]` or `[&]`)",
                         span);
                }
                add(n, v, false, span);
            } else {
                add(n, v, l.def == ast::Lambda::Ref, span);
            }
            continue;
        }
        if (this_cls && !needs_this) {
            ClassId owner;
            FieldInfo fi;
            std::string path;
            bool member = find_field(*this_cls, n, owner, fi, path);
            if (!member) {
                if (auto ms = find_methods(*this_cls, n)) {
                    member = std::ranges::any_of(*ms, [&](FnId f) { return !funcs_[f].is_static; });
                }
            }
            if (!member) {
                member = std::ranges::any_of(
                    classes_[*this_cls].member_templates,
                    [&](const MemberTemplate& mt) { return !mt.is_ctor && mt.name == n; });
            }
            if (member) {
                needs_this = true;
                this_span = span;
            }
        }
    }
    if (needs_this && !capture_this) {
        if (!this_cls) fail("`this` is not available here", this_span);
        if (l.def == ast::Lambda::None) {
            fail("`this` is not captured by the lambda (add `this` to `[...]`, or use `[=]` or `[&]`)",
                 this_span);
        }
        capture_this = true;
    }

    ClassId c;
    if (auto it = closures_.find(&e); it != closures_.end()) {
        c = it->second;
    } else {
        lambda_statics_ = std::move(statics);
        c = closure_class(l, fields, capture_this ? this_cls : std::nullopt, this_const);
        closures_[&e] = c;
    }
    if (capture_this) values.push_back(this_value);
    auto x = mk(TKind::Construct, Type::class_(c));
    x->cls = c;
    x->init = aggregate_init(c, values, e.span);
    return x;
}

/// The type `R(Args...)` of a function (without its default arguments)
Type Sema::function_type_of(FnId f) const {
    std::vector<Type> ps;
    for (const auto& p : funcs_[f].params) ps.push_back(p.ty);
    return Type::func(funcs_[f].ret, std::move(ps));
}

/// A function used as a value: `apply(twice)`, `int (*f)(int) = twice;`, `std::function<…> g
/// = twice;`. It becomes a pointer to the function, as in C++; an overloaded name stays an
/// overload set until a conversion to a function pointer type chooses one.
TExprP Sema::function_value(const std::string& q, Span span) {
    const std::vector<FnId>& fs = free_fns_.at(q);
    if (fs.size() == 1) return function_pointer(fs[0], span);
    auto e = mk(TKind::Var, Type::func(Type::void_(), {}));
    e->s = q;
    return e;
}

/// `&f`: a pointer to the function `f` (`Var` with the C name of the function)
TExprP Sema::function_pointer(FnId f, Span span) {
    ensure_return_type(f, span);
    const Func& fn = funcs_[f];
    if (fn.is_deleted) fail(deleted_message(fn), span);
    if (!fn.is_defined()) fail("`" + fn.name + "` is declared but not defined", span);
    if (fn.ret.is_void() && fn.auto_ret) fail("the return type of `" + fn.name + "` is not known yet", span);
    funcs_[f].used = true;
    auto e = mk(TKind::Var, Type::ptr(function_type_of(f), false));
    e->s = fn.c_name;
    e->fid = f;
    return e;
}

/// The function of an overload set whose type is `fn` exactly (`int (*p)(double) = f;`)
std::optional<FnId> Sema::pick_overload(const TExprP& set, const Type& fn) const {
    auto it = free_fns_.find(set->s);
    if (it == free_fns_.end()) return std::nullopt;
    for (FnId f : it->second)
        if (function_type_of(f) == fn) return f;
    return std::nullopt;
}

/// Does the class (a lambda without captures) convert to a function pointer?
bool Sema::converts_to_pointer(const Type& closure) const {
    if (!closure.is_class()) return false;
    const Class& k = classes_[closure.cls];
    return k.is_closure && k.fields.empty() && !k.lambda_this;
}

/// `int (*f)(int) = [](int x) { … };`: the pointer to the closure's static member `_FUN`
/// (named as in g++), which calls `operator()` on a closure of its own. A generic lambda is
/// instantiated for the parameters of the pointer.
TExprP Sema::lambda_to_pointer(const TExprP& e, const Type& to, Span span) {
    if (!converts_to_pointer(e->ty))
        fail("only a lambda without captures converts to a function pointer (`" + type_name(to) + "`)", span);
    const ClassId c = e->ty.cls;
    const Type& fn = to.elem();
    std::optional<FnId> op;
    for (FnId m : classes_[c].methods) {
        if (funcs_[m].name != "operator()") continue;
        ensure_return_type(m, span);
        if (function_type_of(m) == fn) op = m;
    }
    if (!op) {  // `[](auto a, auto b) { … }`: the instance for these parameters
        std::vector<TExprP> args;
        for (const Type& p : *fn.params) {
            auto a = mk(TKind::Var, p.unref());
            a->lvalue = p.is(TypeKind::Ref) && !p.rvalue;
            a->konst = p.is(TypeKind::Ref) && p.konst;
            args.push_back(a);
        }
        if (auto ms = method_candidates(c, "operator()", args, false, {}, span)) {
            for (FnId m : *ms) {
                ensure_return_type(m, span);
                if (function_type_of(m) == fn) op = m;
            }
        }
    }
    if (!op) {
        fail("the lambda cannot be converted to `" + type_name(to) +
                 "`: its parameters or its result are different",
             span);
    }
    auto it = invokers_.find(*op);
    if (it == invokers_.end()) {
        auto resolved = [](const Type& t) {
            ast::AType a = ast::AType::simple(ast::AType::Resolved);
            a.resolved = make_ref_count_ptr<const Type>(t);
            return a;
        };
        auto node = [&](ast::EK kind, std::string s1 = {}) {
            auto x = make_arena_unique<ast::Expr>();
            x->kind = kind;
            x->span = span;
            x->s1 = std::move(s1);
            return x;
        };
        auto& d = *invoker_decls_.emplace_back(std::make_unique<ast::FuncDecl>());
        d.name.name = "_FUN";
        d.is_static = true;
        d.span = span;
        d.ret = resolved(*fn.inner);
        // { Closure __closure; return __closure(__a0, …); }
        ast::ExprP call = node(ast::EK::Call);
        call->a = node(ast::EK::Name, "__closure");
        for (size_t i = 0; i < fn.params->size(); ++i) {
            const Type& pt = (*fn.params)[i];
            ast::ParamDecl p;
            p.name = "__a" + std::to_string(i);
            p.ty = resolved(pt);
            p.span = span;
            d.params.push_back(std::move(p));
            ast::ExprP arg = node(ast::EK::Name, "__a" + std::to_string(i));
            if (pt.is_class() || (pt.is(TypeKind::Ref) && pt.rvalue)) {  // passed on as an rvalue
                ast::ExprP mv = node(ast::EK::Call);
                mv->a = node(ast::EK::Name, "move");
                mv->args.push_back(std::move(arg));
                arg = std::move(mv);
            }
            call->args.push_back(std::move(arg));
        }
        d.body = std::make_unique<ast::Block>();
        d.body->span = span;
        auto decl = make_arena_unique<ast::Stmt>();
        decl->kind = ast::SK::Decl;
        decl->span = span;
        ast::VarDecl v;
        v.name = "__closure";
        v.ty = resolved(Type::class_(c));
        v.span = span;
        decl->decls.push_back(std::move(v));
        d.body->stmts.push_back(std::move(decl));
        auto ret = make_arena_unique<ast::Stmt>();
        ret->span = span;
        ret->kind = fn.inner->is_void() ? ast::SK::Expr : ast::SK::Return;
        ret->e = std::move(call);
        d.body->stmts.push_back(std::move(ret));
        FnId inv = declare_method(c, d, Access::Public);
        name_function(inv);
        it = invokers_.emplace(*op, inv).first;
    }
    return function_pointer(it->second, span);
}

// ----- Pointers to members ------------------------------------------------------------
//
// A pointer to a data member is its offset in the object plus 1 (`intptr_t`), so that null is 0
// and zero initialization makes null pointers (g++ stores the offset and uses -1 for null).
// A pointer to a method is a C function pointer with the object first: the method itself, or
// for a virtual one (and an override, whose C `this` is a base class) a method `__mptr_f` that
// calls it through the vtable.

TExprP Sema::member_pointer(const ast::Expr& x, Span span) {
    ClassId cid = scoped_class(x);
    ClassId owner;
    FieldInfo f;
    std::string path;
    if (find_field(cid, x.s2, owner, f, path)) {
        check_access(owner, f.access, x.s2, span);
        if (f.is_ref)
            fail("`" + x.s1 + "::" + x.s2 + "` is a reference: there are no pointers to reference members",
                 span);
        if (f.union_group) fail("pointers to members of an anonymous union are not supported", span);
        require_complete(Type::class_(owner), span);
        return mk_text(TKind::Lit,
                       "((intptr_t)offsetof(struct " + classes_[owner].c_name + ", " + f.c_name + ") + 1)",
                       Type::member(owner, f.ty, f.konst));
    }
    auto ms = find_methods(cid, x.s2);
    if (!ms) return nullptr;
    std::vector<FnId> methods;
    for (FnId m : *ms)
        if (!funcs_[m].is_static && funcs_[m].kind == FnKind::Method) methods.push_back(m);
    if (methods.empty()) return nullptr;  // a static method: an ordinary function pointer
    if (methods.size() == 1) return method_pointer(methods.front(), span);
    auto e = mk(TKind::Var, Type::member(cid, Type::func(Type::void_(), {}), false));
    e->s = x.s2;
    e->flag = true;
    return e;
}

TExprP Sema::method_pointer(FnId m, Span span) {
    ensure_return_type(m, span);
    const Func& fn = funcs_[m];
    if (fn.is_deleted) fail(deleted_message(fn), span);
    check_access(*fn.cls, fn.access, fn.name, span);
    const ClassId c = *fn.cls;
    Type ty = Type::member(c, function_type_of(m), fn.is_const);
    FnId target = m;
    if (fn.is_virtual || fn.self_class.value_or(c) != c) {
        auto it = method_thunks_.find(m);
        if (it == method_thunks_.end()) {
            // `R __mptr_f(params) [const] { return f(params); }`: a virtual call on `this`
            auto resolved = [](const Type& t) {
                ast::AType a = ast::AType::simple(ast::AType::Resolved);
                a.resolved = make_ref_count_ptr<const Type>(t);
                return a;
            };
            auto node = [&](ast::EK kind, std::string s1 = {}) {
                auto x = make_arena_unique<ast::Expr>();
                x->kind = kind;
                x->span = span;
                x->s1 = std::move(s1);
                return x;
            };
            auto& d = *thunk_decls_.emplace_back(std::make_unique<ast::FuncDecl>());
            d.name.name = "__mptr_" + fn.name;
            d.is_const = fn.is_const;
            d.span = span;
            d.ret = resolved(fn.ret);
            ast::ExprP call = node(ast::EK::Call);
            call->a = node(ast::EK::Member, fn.name);
            call->a->a = node(ast::EK::This);
            call->a->flag = true;  // `this->f(…)`
            for (size_t i = 0; i < fn.params.size(); ++i) {
                const Type& pt = fn.params[i].ty;
                ast::ParamDecl p;
                p.name = "__a" + std::to_string(i);
                p.ty = resolved(pt);
                p.span = span;
                d.params.push_back(std::move(p));
                ast::ExprP arg = node(ast::EK::Name, "__a" + std::to_string(i));
                if (pt.is_class() || (pt.is(TypeKind::Ref) && pt.rvalue)) {  // passed on as an rvalue
                    ast::ExprP mv = node(ast::EK::Call);
                    mv->a = node(ast::EK::Name, "move");
                    mv->args.push_back(std::move(arg));
                    arg = std::move(mv);
                }
                call->args.push_back(std::move(arg));
            }
            d.body = std::make_unique<ast::Block>();
            d.body->span = span;
            auto ret = make_arena_unique<ast::Stmt>();
            ret->span = span;
            ret->kind = fn.ret.is_void() ? ast::SK::Expr : ast::SK::Return;
            ret->e = std::move(call);
            d.body->stmts.push_back(std::move(ret));
            FnId t = declare_method(c, d, Access::Public);
            name_function(t);
            it = method_thunks_.emplace(m, t).first;
        }
        target = it->second;
    } else if (!fn.is_defined()) {
        fail("`" + fn.name + "` is declared but not defined", span);
    }
    funcs_[target].used = true;
    auto e = mk(TKind::Var, ty);
    e->s = funcs_[target].c_name;
    e->fid = target;
    return e;
}

std::optional<FnId> Sema::pick_method(const TExprP& set, const Type& to) const {
    if (!to.is_method_ptr()) return std::nullopt;
    auto ms = find_methods(set->ty.cls, set->s);
    if (!ms) return std::nullopt;
    for (FnId m : *ms) {
        const Func& f = funcs_[m];
        if (f.is_static || f.kind != FnKind::Method || f.is_const != to.konst) continue;
        if (*f.cls == to.cls && function_type_of(m) == *to.inner) return m;
    }
    return std::nullopt;
}

/// `lit` (a null pointer) for `e` of type `std::nullptr_t`: a variable of that type is still
/// evaluated (`int* p = z;`)
TExprP Sema::null_value(const TExprP& e, TExprP lit) const {
    if (e->kind == TKind::Lit) return lit;
    auto c = mk(TKind::Comma, lit->ty);
    c->a = e;
    c->b = lit;
    return c;
}

TExprP Sema::null_member(const Type& t) const {
    return mk_text(TKind::Lit, t.is_method_ptr() ? "NULL" : "((intptr_t)0)", t);
}

std::optional<int> Sema::member_rank(const TExprP& e, const Type& to) const {
    const Type& et = e->ty;
    if (et.is(TypeKind::NullPtr)) return 2;
    if (is_method_set(e)) return pick_method(e, to) ? std::optional<int>(0) : std::nullopt;
    if (!et.is_member_ptr()) return std::nullopt;
    if (et == to) return 0;
    // `int Base::*` → `int Derived::*` (the base is at the start of the object)
    if (et.konst == to.konst && *et.inner == *to.inner && is_derived(to.cls, et.cls)) return 2;
    return std::nullopt;
}

TExprP Sema::member_convert(const TExprP& e, const Type& to, Span span) {
    if (e->ty.is(TypeKind::NullPtr)) return null_value(e, null_member(to));
    if (is_method_set(e)) {
        if (auto m = pick_method(e, to)) return method_pointer(*m, span);
        fail(
            "no method `" + classes_[e->ty.cls].name + "::" + e->s + "` has the type `" + type_name(to) + "`",
            span);
    }
    if (!member_rank(e, to))
        fail("`" + type_name(e->ty) + "` cannot be converted to `" + type_name(to) + "`", span);
    if (e->ty == to) return e;
    if (e->ty.cls != to.cls) {  // `int Base::*` → `int Derived::*`: the base may be at an offset
        std::string path = base_path_or_fail(to.cls, e->ty.cls, span);
        if (!at_start(path)) {
            if (to.is_method_ptr())
                fail("a pointer to a method of `" + classes_[e->ty.cls].name + "` cannot become one of `" +
                         classes_[to.cls].name + "` (the base class is not at the start of the object)",
                     span);
            // `pm ? pm + offsetof(struct Derived, _base1) : 0` (0 stays the null pointer)
            auto off = mk_text(TKind::Lit,
                               "(intptr_t)offsetof(struct " + classes_[to.cls].c_name + ", " + path + ")",
                               Type::of(Prim::Long));
            auto sum = mk_text(TKind::Binary, "+", to);
            sum->a = e;
            sum->b = off;
            auto c = mk(TKind::Cond, to);
            c->a = e;
            c->b = sum;
            c->c = mk_text(TKind::Lit, "0", to);
            return c;
        }
    }
    auto c = mk(TKind::Cast, to);
    c->a = e;
    return c;
}

std::pair<TExprP, TExprP> Sema::member_operands(ast::BinOp op, const ast::Expr& l, const ast::Expr& r,
                                                Span span) {
    const char* sym = ast::binop_symbol(op);
    TExprP obj = expr(l);
    TExprP pm = expr(r);
    if (op == ast::BinOp::PtrMemArrow) {
        if (!obj->ty.is(TypeKind::Ptr) || !obj->ty.elem().is_class())
            fail(std::string("`") + sym + "` needs a pointer to an object on its left, not `" +
                     type_name(obj->ty) + "`",
                 span);
        Type t = obj->ty.elem();
        bool k = obj->ty.konst;
        auto d = mk_lv(TKind::Deref, std::move(t), k);
        d->a = obj;
        obj = d;
    }
    if (!obj->ty.is_class())
        fail(std::string("`") + sym + "` needs an object on its left, not `" + type_name(obj->ty) + "`",
             span);
    if (is_method_set(pm))
        fail("the overloaded method `" + classes_[pm->ty.cls].name + "::" + pm->s +
                 "` needs a conversion to a member pointer type first",
             span);
    if (!pm->ty.is_member_ptr())
        fail(std::string("`") + sym + "` needs a pointer to a member on its right, not `" +
                 type_name(pm->ty) + "`",
             span);
    if (obj->ty.cls != pm->ty.cls && !is_derived(obj->ty.cls, pm->ty.cls))
        fail("`" + type_name(pm->ty) + "` points to a member of `" + classes_[pm->ty.cls].name +
                 "`, not of `" + type_name(obj->ty) + "`",
             span);
    // the member is one of the base class: of its part of the object (perhaps at an offset)
    if (obj->ty.cls != pm->ty.cls && !at_start(base_path_or_fail(obj->ty.cls, pm->ty.cls, span)))
        obj = class_value(obj, pm->ty.cls, span);
    return {obj, pm};
}

/// `obj.*pm` of a data member: `*(T *)((char *)&obj + (pm - 1))`
TExprP Sema::member_access(ast::BinOp op, const ast::Expr& l, const ast::Expr& r, Span span) {
    auto [obj, pm] = member_operands(op, l, r, span);
    if (pm->ty.is_method_ptr()) fail("a pointer to a method can only be called: `(obj.*pm)(args)`", span);
    const Type& mt = *pm->ty.inner;
    bool konst = obj->konst || pm->ty.konst;
    auto addr = mk(TKind::AddrOf, Type::ptr(obj->ty, obj->konst));
    addr->a = obj;
    auto bytes = mk(TKind::Cast, Type::ptr(Type::of(Prim::Char), obj->konst));
    bytes->a = addr;
    auto off = mk_text(TKind::Binary, "-", Type::of(Prim::Long));
    off->a = pm;
    off->b = mk_text(TKind::Lit, "1", Type::of(Prim::Long));
    auto at = mk_text(TKind::Binary, "+", bytes->ty);
    at->a = bytes;
    at->b = off;
    auto p = mk(TKind::Cast, Type::ptr(mt, konst));
    p->a = at;
    auto d = mk_lv(TKind::Deref, mt, konst);
    d->a = p;
    d->xvalue = !obj->lvalue;
    return d;
}

/// `(obj.*pm)(args)` of a method: the function pointer called with the object first
TExprP Sema::member_call(ast::BinOp op, const ast::Expr& l, const ast::Expr& r,
                         const std::vector<TExprP>& args, Span span) {
    auto [obj, pm] = member_operands(op, l, r, span);
    if (!pm->ty.is_method_ptr()) {  // a data member of a callable type: `(obj.*pf)(1)`
        TExprP v = member_access(op, l, r, span);
        return call_object(v, args, span);
    }
    if (obj->konst && !pm->ty.konst)
        fail("`" + type_name(pm->ty) +
                 "` points to a method that is not `const`: it cannot be called on a "
                 "`const` object",
             span);
    auto self = mk(TKind::AddrOf, Type::ptr(obj->ty, false));
    self->a = obj;
    TExprP s = self;
    if (obj->ty.cls != pm->ty.cls) {
        s = mk(TKind::Cast, Type::ptr(Type::class_(pm->ty.cls), false));
        s->a = self;
    }
    return call_pointer(pm, args, span, s);
}

}  // namespace cpp2c::sema
