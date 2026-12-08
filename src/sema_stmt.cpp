// Semantics, part 3: statements, function bodies and implicitly generated
// member functions (constructor prologue, destructor epilogue, copy, assignment).

#include <algorithm>

#include "sema.hpp"

namespace cpp2c::sema {

using ast::SK;

namespace {

TStmt stmt_of(TSK k) {
    TStmt s;
    s.kind = k;
    return s;
}

TStmt expr_stmt(TExprP e) {
    TStmt s = stmt_of(TSK::Expr);
    s.e = std::move(e);
    return s;
}

TStmt decl_stmt(std::string name, Type ty, VarInitP init, std::optional<ClassId> destroy) {
    TStmt s = stmt_of(TSK::Decl);
    s.name = std::move(name);
    s.ty = std::move(ty);
    s.init = std::move(init);
    s.destroy = destroy;
    return s;
}

TStmt init_stmt(TExprP dest, Type ty, VarInitP init) {
    TStmt s = stmt_of(TSK::Init);
    s.e = std::move(dest);
    s.ty = std::move(ty);
    s.init = std::move(init);
    return s;
}

TExprP addr_of(TExprP x, Type ptr_ty) {
    auto e = mk(TKind::AddrOf, std::move(ptr_ty));
    e->a = std::move(x);
    return e;
}

/// Helper class: scope for the duration of a block.
struct ScopeGuard {
    Ctx& cx;
    explicit ScopeGuard(Ctx& c) : cx(c) { cx.scopes.emplace_back(); }
    ~ScopeGuard() { cx.scopes.pop_back(); }
};

}  // namespace

std::string Sema::declare_local(const std::string& name, Type ty, bool konst, LocalMode mode, Span span) {
    auto& scope = cx_.scopes.back();
    if (scope.count(name)) fail("`" + name + "` is already declared in this block", span);
    std::string c = c_safe(name);
    scope[name] = Local{std::move(ty), konst, c, mode};
    return c;
}

std::string Sema::fresh_temp() { return "_lt" + std::to_string(++tmp_counter_); }

std::vector<TStmt> Sema::block(const std::vector<ast::StmtP>& stmts) {
    ScopeGuard g(cx_);
    std::vector<TStmt> out;
    std::vector<std::string> poisoned_here;
    for (const auto& s : stmts) {
        // Report errors per statement and continue with the next one. If
        // a declaration fails, later messages about its names would only be follow-up errors –
        // until the end of this block, where the name is no longer valid anyway.
        if (!guarded([&] { stmt(*s, out); }) && s->kind == SK::Decl) {
            for (const auto& d : s->decls)
                if (poisoned_.insert(d.name).second) poisoned_here.push_back(d.name);
        }
    }
    for (const auto& n : poisoned_here) poisoned_.erase(n);
    return out;
}

std::vector<TStmt> Sema::sub(const ast::Stmt& s) {
    if (s.kind == SK::Block) return block(s.block.stmts);
    ScopeGuard g(cx_);
    std::vector<TStmt> out;
    stmt(s, out);
    return out;
}

std::vector<TStmt> Sema::loop_body(const ast::Stmt& s) {
    ++cx_.loops;
    struct Dec {
        int& n;
        ~Dec() { --n; }
    } dec{cx_.loops};
    return sub(s);
}

void Sema::stmt(const ast::Stmt& s, std::vector<TStmt>& out) { visit_stmt(s, out); }

void Sema::stmt_decl(const ast::Stmt& s, std::vector<TStmt>& out) {
    for (const auto& d : s.decls) var_decl(d, out);
}

void Sema::stmt_expr(const ast::Stmt& s, std::vector<TStmt>& out) { out.push_back(expr_stmt(expr(*s.e))); }

void Sema::stmt_if(const ast::Stmt& s, std::vector<TStmt>& out) {
    TStmt t = stmt_of(TSK::If);
    t.e = cond(*s.e);
    t.body = sub(*s.s1);
    if (s.s2) {
        t.has_else = true;
        t.els = sub(*s.s2);
    }
    out.push_back(std::move(t));
}

void Sema::stmt_while(const ast::Stmt& s, std::vector<TStmt>& out) {
    TStmt t = stmt_of(TSK::While);
    t.e = cond(*s.e);
    t.body = loop_body(*s.s1);
    out.push_back(std::move(t));
}

void Sema::stmt_do_while(const ast::Stmt& s, std::vector<TStmt>& out) {
    TStmt t = stmt_of(TSK::DoWhile);
    t.body = loop_body(*s.s1);
    t.e = cond(*s.e);
    out.push_back(std::move(t));
}

void Sema::stmt_for(const ast::Stmt& s, std::vector<TStmt>& out) {
    ScopeGuard g(cx_);
    TStmt t = stmt_of(TSK::For);
    if (s.s1) stmt(*s.s1, t.init_stmts);
    if (s.e) t.e = cond(*s.e);
    if (s.step) t.step = expr(*s.step);
    t.body = loop_body(*s.s2);
    out.push_back(std::move(t));
}

namespace {

ast::ExprP ast_node(ast::EK kind, Span span) {
    auto e = make_arena_unique<ast::Expr>();
    e->kind = kind;
    e->span = span;
    return e;
}

ast::ExprP ast_name(const std::string& name, Span span) {
    auto e = ast_node(ast::EK::Name, span);
    e->s1 = name;
    return e;
}

}  // namespace

/// `for (T x : range) body` is lowered as in the standard:
///
///     auto&& __range = range;              // array: no reference, see below
///     for (auto __begin = __range.begin(), __end = __range.end(); __begin != __end; ++__begin) {
///         T x = *__begin;
///         body
///     }
///
/// An lvalue range is referenced, a temporary one lives as long as the loop. For an array,
/// `__begin`/`__end` are pointers to the first element and past the last one.
void Sema::stmt_for_range(const ast::Stmt& s, std::vector<TStmt>& out) {
    Span span = s.span;
    ScopeGuard g(cx_);
    TStmt t = stmt_of(TSK::For);
    const std::string n = std::to_string(++tmp_counter_);
    const std::string range = "__range" + n, begin = "__begin" + n, end = "__end" + n;
    TExprP v = expr(*s.e);
    auto auto_decl = [&](const std::string& name, ast::ExprP init) {
        ast::VarDecl d;
        d.name = name;
        d.ty = ast::AType::simple(ast::AType::Auto);
        d.init.kind = ast::Init::Assign;
        d.init.expr = std::move(init);
        d.span = span;
        var_decl(d, t.init_stmts);
    };
    if (v->ty.is(TypeKind::Array)) {
        Type pty = Type::ptr(v->ty.elem(), v->konst);
        std::string b = declare_local(begin, pty, false, LocalMode::Direct, span);
        t.init_stmts.push_back(decl_stmt(b, pty, vi_expr(convert(v, pty, s.e->span)), std::nullopt));
        auto e = ast_node(ast::EK::Binary, span);
        e->bop = ast::BinOp::Add;
        e->a = ast_name(begin, span);
        e->b = ast_node(ast::EK::Int, span);
        e->b->ival = v->ty.len;
        auto_decl(end, std::move(e));
    } else if (v->ty.is_class()) {
        bind_ref(range, v->ty, !v->lvalue || v->konst, v, span, s.e->span, t.init_stmts);
        for (const auto& [name, method] : {std::pair{begin, "begin"}, std::pair{end, "end"}}) {
            auto m = ast_node(ast::EK::Member, span);
            m->a = ast_name(range, span);
            m->s1 = method;
            auto call = ast_node(ast::EK::Call, span);
            call->a = std::move(m);
            auto_decl(name, std::move(call));
        }
    } else {
        fail("range-based `for` needs an array or a class with `begin()` and `end()`, not `" +
                 type_name(v->ty) + "`",
             s.e->span);
    }
    auto ne = ast_node(ast::EK::Binary, span);
    ne->bop = ast::BinOp::Ne;
    ne->a = ast_name(begin, span);
    ne->b = ast_name(end, span);
    t.e = cond(*ne);
    auto inc = ast_node(ast::EK::Unary, span);
    inc->uop = ast::UnOp::PreInc;
    inc->a = ast_name(begin, span);
    t.step = expr(*inc);

    // body: first the loop variable `T x = *__begin;`, then the statements
    ++cx_.loops;
    struct Dec {
        int& n;
        ~Dec() { --n; }
    } dec{cx_.loops};
    ScopeGuard body_scope(cx_);
    const ast::VarDecl& decl = s.decls[0];
    ast::VarDecl var;
    var.name = decl.name;
    var.ty = decl.ty;
    var.konst = decl.konst;
    var.span = decl.span;
    var.init.kind = ast::Init::Assign;
    var.init.expr = ast_node(ast::EK::Unary, var.span);
    var.init.expr->uop = ast::UnOp::Deref;
    var.init.expr->a = ast_name(begin, var.span);
    var_decl(var, t.body);
    if (s.s2->kind == SK::Block) {
        TStmt b = stmt_of(TSK::Block);
        b.body = block(s.s2->block.stmts);
        t.body.push_back(std::move(b));
    } else {
        stmt(*s.s2, t.body);
    }
    out.push_back(std::move(t));
}

void Sema::stmt_block(const ast::Stmt& s, std::vector<TStmt>& out) {
    TStmt t = stmt_of(TSK::Block);
    t.body = block(s.block.stmts);
    out.push_back(std::move(t));
}

void Sema::stmt_break(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (cx_.loops == 0) fail("`break`/`continue` outside of a loop", s.span);
    out.push_back(stmt_of(TSK::Break));
}

void Sema::stmt_continue(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (cx_.loops == 0) fail("`break`/`continue` outside of a loop", s.span);
    out.push_back(stmt_of(TSK::Continue));
}

void Sema::stmt_empty(const ast::Stmt&, std::vector<TStmt>&) {}

void Sema::stmt_return(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (cx_.auto_ret && s.e) {
        // `auto`: the first `return` fixes the type (value without reference, array → pointer)
        TExprP probe = expr(*s.e);
        Type t = probe->ty;
        if (t.is(TypeKind::Array)) t = Type::ptr(t.elem(), probe->konst);
        if (t.is(TypeKind::NullPtr) || t.is(TypeKind::Ostream)) fail("return type cannot be deduced", s.span);
        cx_.ret = t;
        cx_.auto_ret = false;
    } else if (cx_.auto_ret) {
        cx_.ret = Type::void_();
        cx_.auto_ret = false;
    }
    const Type ret = cx_.ret;
    TStmt r = stmt_of(TSK::Return);
    if (!s.e) {
        if (!ret.is_void()) fail("`return` without a value in a function with a return value", s.span);
        out.push_back(r);
        return;
    }
    const ast::Expr& e = *s.e;
    TExprP v = expr(e);
    if (ret.is_void()) {
        if (!v->ty.is_void()) fail("`void` function cannot return a value", e.span);
        out.push_back(expr_stmt(v));
        out.push_back(r);
        return;
    }
    if (ret.is(TypeKind::Ref)) {
        const Type& t = ret.elem();
        if (t.is(TypeKind::Ostream)) {
            v = as_stream(v, e.span);
            if (!v) fail("a stream is returned here", e.span);
            r.e = v;
            out.push_back(r);
            return;
        }
        if (!v->lvalue || (v->konst && !ret.konst)) fail("reference return needs a (modifiable) object", e.span);
        TExprP target;
        if (t.is_class() && v->ty.is_class()) target = class_value(v, t.cls, e.span);
        else if (t == v->ty) target = v;
        else fail("`" + type_name(v->ty) + "` does not match the return type `" + type_name(ret) + "`", e.span);
        r.e = addr_of(target, Type::ptr(target->ty, false));
        out.push_back(r);
        return;
    }
    if (ret.is_class()) {
        ClassId c = ret.cls;
        TExprP value;
        if (v->ty.is_class() && is_derived(v->ty.cls, c)) {
            if (v->lvalue) require_copyable(c, e.span);
            value = class_value(v, c, e.span);
        } else {
            value = mk(TKind::Construct, ret);
            value->cls = c;
            value->init = ctor_init(c, {v}, false, e.span);
        }
        TStmt rc = stmt_of(TSK::ReturnClass);
        rc.e = value;
        out.push_back(rc);
        return;
    }
    r.e = convert(v, ret, e.span);
    out.push_back(r);
}

std::optional<ClassId> Sema::destroy_of(const Type& ty) const {
    if (ty.is_class() && !classes_[ty.cls].trivial_dtor) return ty.cls;
    if (ty.is(TypeKind::Array) && ty.elem().is_class() && !classes_[ty.elem().cls].trivial_dtor) return ty.elem().cls;
    return std::nullopt;
}

void Sema::var_decl(const ast::VarDecl& d, std::vector<TStmt>& out) {
    Span span = d.span;
    auto single = [&](const char* what) -> const ast::Expr& {
        if (d.init.kind == ast::Init::Assign) return *d.init.expr;
        if ((d.init.kind == ast::Init::Paren || d.init.kind == ast::Init::Brace) && d.init.list.size() == 1) {
            return *d.init.list[0];
        }
        fail(std::string(what) + " needs exactly one initializer", span);
    };
    if (d.ty.kind == ast::AType::Auto) {
        TExprP v = expr(single("`auto`"));
        Type ty = v->ty;
        if (ty.is_void() || ty.is(TypeKind::NullPtr) || ty.is(TypeKind::Ostream)) {
            fail("type cannot be deduced here", span);
        }
        if (ty.is(TypeKind::Array)) ty = Type::ptr(ty.elem(), v->konst);
        if (ty.is_class()) require_concrete(ty.cls, span);
        if (ty.is_class() && v->lvalue) require_copyable(ty.cls, span);
        VarInitP init = ty.is_class() ? vi_expr(class_value(v, ty.cls, span)) : vi_expr(v);
        auto destroy = destroy_of(ty);
        std::string name = declare_local(d.name, ty, d.konst, LocalMode::Direct, span);
        out.push_back(decl_stmt(name, ty, init, destroy));
        return;
    }
    if (d.ty.kind == ast::AType::Ref && d.ty.inner && d.ty.inner->kind == ast::AType::Auto) {
        // `auto& r = x;` / `const auto& r = f();`: the type comes from the initializer
        TExprP v = expr(single("a reference"));
        if (!v->ty.is_scalar() && !v->ty.is_class()) fail("type cannot be deduced here", span);
        bind_ref(d.name, v->ty, d.ty.konst || v->konst, v, span, span, out);
        return;
    }
    Type ty = object_type(resolve_type(d.ty, span), span);
    if (ty.is(TypeKind::Ref)) {
        ref_decl(d, ty.elem(), ty.konst, out);
        return;
    }
    if (ty.is_void() || ty.is(TypeKind::Ostream) || ty.is(TypeKind::NullPtr)) {
        fail("variable of type `" + type_name(ty) + "` is not allowed", span);
    }
    if (ty.is_class()) {
        require_complete(ty, span);
        require_concrete(ty.cls, span);
    }
    if (ty.is(TypeKind::Array) && ty.len == 0) {
        if (d.init.kind != ast::Init::Brace || d.init.list.empty()) {
            fail("array without a length needs an initializer list", span);
        }
        ty = Type::array(ty.elem(), d.init.list.size());
    }
    if (d.konst && d.init.kind == ast::Init::None && !ty.is_class()) {
        fail("`const` variable `" + d.name + "` must be initialized", span);
    }
    // An object is in scope in its own initializer, as in C++: a lambda can capture it
    // (`std::function<int(int)> fib = [&](int n) { ... fib(n - 1) ... };`).
    std::string name;
    if (ty.is_class()) name = declare_local(d.name, ty, d.konst, LocalMode::Direct, span);
    VarInitP init = init_for(ty, d.init, span);
    auto destroy = destroy_of(ty);
    if (!ty.is_class()) name = declare_local(d.name, ty, d.konst, LocalMode::Direct, span);
    out.push_back(decl_stmt(name, ty, init, destroy));
}

/// `T& r = x;` becomes `T* r = &x;` – for `const T&` to a temporary
/// value, the value's lifetime is extended in a hidden variable.
void Sema::ref_decl(const ast::VarDecl& d, const Type& t, bool c, std::vector<TStmt>& out) {
    Span span = d.span;
    const ast::Expr* e = nullptr;
    if (d.init.kind == ast::Init::Assign) e = d.init.expr.get();
    else if ((d.init.kind == ast::Init::Paren || d.init.kind == ast::Init::Brace) && d.init.list.size() == 1)
        e = d.init.list[0].get();
    else fail("a reference needs exactly one initializer", span);
    TExprP v = expr(*e);
    if (t.is(TypeKind::Ostream)) {
        v = as_stream(v, e->span);
        if (!v) fail("a stream is expected here", e->span);
        std::string name = declare_local(d.name, Type::ostream(), false, LocalMode::Direct, span);
        out.push_back(decl_stmt(name, Type::ostream(), vi_expr(v), std::nullopt));
        return;
    }
    bind_ref(d.name, t, c, v, span, e->span, out);
}

/// Binds the reference `name` of type `t&` (`const t&` if `c`) to the checked value `v`.
void Sema::bind_ref(const std::string& local, const Type& t, bool c, const TExprP& v, Span span, Span espan,
                    std::vector<TStmt>& out) {
    bool bindable = v->lvalue && (c || !v->konst);
    TExprP target;
    if (t.is_class() && v->ty.is_class() && is_derived(v->ty.cls, t.cls) && bindable) {
        target = class_value(v, t.cls, espan);
    } else if (t == v->ty && bindable) {
        target = v;
    } else if (c) {
        // lifetime extension of a temporary value
        std::string tmp = fresh_temp();
        VarInitP init;
        if (t.is_class())
            init = vi_expr(class_value(v, t.cls, espan));
        else if (t.is_scalar())
            init = vi_expr(convert(v, t, espan));
        else fail("invalid reference", span);
        out.push_back(decl_stmt(tmp, t, init, destroy_of(t)));
        target = mk_lv(TKind::Var, t, true);
        target->s = tmp;
    } else {
        fail("`" + type_name(v->ty) + "` cannot be bound to `" + type_name(t) + "&`", espan);
    }
    Type pty = Type::ptr(t, false);
    std::string name = declare_local(local, t, c, LocalMode::Deref, span);
    out.push_back(decl_stmt(name, pty, vi_expr(addr_of(target, pty)), std::nullopt));
}

// ----- Functions -------------------------------------------------------------

TFunction Sema::check_function(FnId fid) {
    const Func f = funcs_[fid];
    bool has_this = f.cls && !f.is_static;
    cx_ = Ctx{};
    cx_.fid = fid;
    cx_.auto_ret = f.auto_ret;
    cx_.cls = f.cls;
    cx_.has_this = has_this;
    cx_.this_const = f.is_const;
    cx_.ret = f.ret;
    cx_.fn_name = f.name;
    TFunction tf;
    tf.c_name = f.c_name;
    if (has_this) {
        ClassId cls = *f.cls;
        ClassId sc = f.self_class.value_or(cls);
        if (sc != cls) {
            tf.params.emplace_back("_self", Type::ptr(Type::class_(sc), false));
            tf.downcast_this = cls;
        } else {
            tf.params.emplace_back("this", Type::ptr(Type::class_(cls), false));
        }
    }
    tf.sret = f.ret.is_class();
    if (tf.sret) tf.params.emplace_back("_ret", Type::ptr(f.ret, false));
    for (size_t i = 0; i < f.params.size(); ++i) {
        const Param& p = f.params[i];
        Type cty = lower_param(p.ty);
        Type lty;
        LocalMode mode = LocalMode::Direct;
        bool konst = p.konst;
        if (p.ty.is(TypeKind::Ref) && p.ty.elem().is(TypeKind::Ostream)) {
            lty = Type::ostream();
            konst = false;
        } else if (p.ty.is(TypeKind::Ref)) {
            lty = p.ty.elem();
            mode = LocalMode::Deref;
            konst = p.ty.konst;
        } else if (p.ty.is_class()) {
            lty = p.ty;
            mode = LocalMode::Deref;
        } else {
            lty = p.ty;
        }
        std::string cname;
        if (f.implicit) cname = "other";  // implicit copy functions refer to it this way
        else if (p.name) cname = declare_local(*p.name, lty, konst, mode, p.span);
        else {
            cname = "_p" + std::to_string(i);
            tf.unused_params.push_back(cname);
        }
        tf.params.emplace_back(cname, cty);
    }
    tf.ret = (f.kind == FnKind::Ctor || f.kind == FnKind::Dtor) ? Type::void_() : lower_ret(f.ret);
    tf.is_main = f.kind == FnKind::Free && f.name == "main";
    if (f.implicit) {
        ClassId c = *f.cls;
        switch (*f.implicit) {
            case Implicit::DefaultCtor: tf.body = ctor_prologue(c, {}, f.span); break;
            case Implicit::CopyCtor: tf.body = implicit_copy(c); break;
            case Implicit::Assign: tf.body = implicit_assign(c, f.span); break;
            case Implicit::Dtor:
                tf.body = vptr_reset(c);
                tf.epilogue = dtor_epilogue(c);
                break;
        }
        return tf;
    }
    const Body& b = *f.body;
    fill_body(b.block);  // deferred body of a template instance
    if (f.kind == FnKind::Ctor) {
        static const std::vector<ast::MemInit> none;
        tf.body = ctor_prologue(*f.cls, b.inits ? *b.inits : none, f.span);
        for (auto& s : block(b.block->stmts)) tf.body.push_back(std::move(s));
    } else if (f.kind == FnKind::Dtor) {
        tf.body = vptr_reset(*f.cls);
        for (auto& s : block(b.block->stmts)) tf.body.push_back(std::move(s));
        tf.epilogue = dtor_epilogue(*f.cls);
    } else {
        tf.body = block(b.block->stmts);
    }
    if (f.auto_ret) {
        // the return type is now fixed (without `return`: void)
        Type ret = cx_.ret;
        Func& g = funcs_[fid];
        g.ret = ret;
        g.auto_ret = false;
        tf.ret = lower_ret(ret);
        tf.sret = ret.is_class();
        if (tf.sret) {
            size_t pos = (f.cls && !f.is_static) ? 1 : 0;
            tf.params.insert(tf.params.begin() + static_cast<long>(pos), {"_ret", Type::ptr(ret, false)});
        }
    }
    return tf;
}

void Sema::ensure_return_type(FnId f, Span span) {
    if (!funcs_[f].auto_ret) return;
    if (funcs_[f].ret_deducing) {
        fail("return type of `" + funcs_[f].name + "` is not known yet (call before the first `return`)", span);
    }
    funcs_[f].ret_deducing = true;
    Ctx saved = cx_;
    std::string saved_context = err_context_;
    err_context_ = funcs_[f].context;
    size_t errors = diag_.size();
    bool ok = guarded([&] { prechecked_[f] = check_function(f); });
    cx_ = saved;
    err_context_ = saved_context;
    funcs_[f].ret_deducing = false;
    // return type uncertain: do not complain further about calls to the function
    if (!ok || diag_.size() != errors) {
        poisoned_.insert(funcs_[f].name);
        fail("return type of `" + funcs_[f].name + "` unknown", span);
    }
}

TExprP Sema::this_part(const std::string& path, const Type& ty) const {
    auto e = mk_lv(TKind::Field, ty, false);
    e->a = this_obj();
    e->s = path;
    return e;
}

/// Initialize base, vtable pointer and fields – in
/// declaration order, as C++ requires.
std::vector<TStmt> Sema::ctor_prologue(ClassId c, const std::vector<ast::MemInit>& inits, Span span) {
    const Class cls = classes_[c];
    std::optional<std::string> base_name;
    if (cls.base) base_name = short_name(*cls.base);
    for (size_t i = 0; i < inits.size(); ++i) {
        const ast::MemInit& mi = inits[i];
        // `Tuple<Rest...>(r...)` in `Tuple<T, Rest...>`: same template name, but the base
        if (mi.name == short_name(c) && mi.name != base_name) {
            fail("delegating constructors are not supported", mi.span);
        }
        bool is_field =
            std::ranges::any_of(cls.fields, [&](const FieldInfo& f) { return f.name == mi.name; });
        if (mi.name != base_name && !is_field) {
            fail("`" + mi.name + "` is neither a base class nor a field of `" + cls.name + "`", mi.span);
        }
        for (size_t j = 0; j < i; ++j)
            if (inits[j].name == mi.name) fail("`" + mi.name + "` is initialized twice", mi.span);
    }
    auto find = [&](const std::string& name) -> const ast::MemInit* {
        for (const auto& m : inits)
            if (m.name == name) return &m;
        return nullptr;
    };
    std::vector<TStmt> out;
    if (cls.base) {
        ClassId b = *cls.base;
        VarInitP init;
        if (const ast::MemInit* mi = find(*base_name)) init = ctor_init(b, exprs(mi->args), false, mi->span);
        else init = default_init(b, span);
        out.push_back(init_stmt(this_part("_base", Type::class_(b)), Type::class_(b), init));
    }
    if (cls.polymorphic) {
        TStmt s = stmt_of(TSK::SetVptr);
        s.e = this_obj();
        s.cls = c;
        out.push_back(s);
    }
    for (const auto& f : cls.fields) {
        VarInitP init;
        if (f.union_group && find(f.name)) {
            for (const auto& g : cls.fields)
                if (&g != &f && g.union_group == f.union_group && find(g.name)) {
                    fail("only one member of a union can be initialized", find(f.name)->span);
                }
        }
        if (f.union_group && !find(f.name)) {
            init = vi(VIK::None);
        } else if (const ast::MemInit* mi = find(f.name)) {
            if (f.is_ref) {
                if (mi->args.size() != 1) fail("a reference field needs exactly one initializer", mi->span);
                init = ref_field_init(f, expr(*mi->args[0]), mi->args[0]->span);
            } else if (f.ty.is_class()) {
                init = ctor_init(f.ty.cls, exprs(mi->args), mi->brace, mi->span);
            } else if (f.ty.is(TypeKind::Array)) {
                fail("array fields cannot appear in the initializer list", mi->span);
            } else if (mi->args.empty()) {
                init = vi(VIK::Zero);
            } else if (mi->args.size() == 1) {
                init = vi_expr(convert(expr(*mi->args[0]), f.ty, mi->args[0]->span));
            } else {
                fail("too many initializers", mi->span);
            }
        } else if (f.is_ref) {
            fail("reference field `" + f.name + "` is not initialized", span);
        } else if (f.init) {
            init = init_for(f.ty, *f.init, f.span);
        } else if (f.ty.is_class()) {
            init = default_init(f.ty.cls, span);
        } else if (f.ty.is(TypeKind::Array) && f.ty.elem().is_class()) {
            ast::Init none;
            init = init_for(f.ty, none, span);
        } else {
            init = vi(VIK::None);
        }
        if (init->kind != VIK::None) out.push_back(init_stmt(this_part(f.c_name, f.ty), f.ty, init));
    }
    return out;
}

TExprP Sema::other_part(ClassId c, const std::string& path, const Type& ty) const {
    Type ct = Type::class_(c);
    auto obj = mk_lv(TKind::Deref, ct, true);
    obj->a = mk_text(TKind::Var, "other", Type::ptr(ct, true));
    auto e = mk_lv(TKind::Field, ty, true);
    e->a = obj;
    e->s = path;
    return e;
}

/// Implicitly generated copy constructor: copy member-wise.
std::vector<TStmt> Sema::implicit_copy(ClassId c) const {
    const Class& cls = classes_[c];
    std::vector<TStmt> out;
    if (cls.base) {
        Type bt = Type::class_(*cls.base);
        out.push_back(init_stmt(this_part("_base", bt), bt, vi_expr(other_part(c, "_base", bt))));
    }
    if (cls.polymorphic) {
        TStmt s = stmt_of(TSK::SetVptr);
        s.e = this_obj();
        s.cls = c;
        out.push_back(s);
    }
    for (const auto& f : cls.fields) {
        out.push_back(init_stmt(this_part(f.c_name, f.ty), f.ty, vi_expr(other_part(c, f.c_name, f.ty))));
    }
    return out;
}

/// Implicitly generated assignment operator: assign member-wise.
std::vector<TStmt> Sema::implicit_assign(ClassId c, Span span) {
    const Class cls = classes_[c];
    std::vector<std::pair<std::string, Type>> parts;
    if (cls.base) parts.emplace_back("_base", Type::class_(*cls.base));
    for (const auto& f : cls.fields) parts.emplace_back(f.c_name, f.ty);
    std::vector<TStmt> out;
    for (const auto& [path, ty] : parts) {
        TExprP dst = this_part(path, ty);
        TExprP src = other_part(c, path, ty);
        if (ty.is_class()) {
            out.push_back(expr_stmt(assign_class(dst, src, span)));
        } else if (ty.is(TypeKind::Array)) {
            auto v = vi(VIK::AssignFrom);
            v->e = src;
            out.push_back(init_stmt(dst, ty, v));
        } else {
            auto a = mk(TKind::Assign, ty);
            a->a = dst;
            a->b = src;
            out.push_back(expr_stmt(a));
        }
    }
    TStmt r = stmt_of(TSK::Return);
    r.e = mk_text(TKind::Var, "this", Type::ptr(Type::class_(c), false));
    out.push_back(r);
    return out;
}

std::vector<TStmt> Sema::vptr_reset(ClassId c) const {
    std::vector<TStmt> out;
    if (classes_[c].polymorphic) {
        TStmt s = stmt_of(TSK::SetVptr);
        s.e = this_obj();
        s.cls = c;
        out.push_back(s);
    }
    return out;
}

/// After the destructor body: destroy the fields backwards, then the base.
std::vector<TStmt> Sema::dtor_epilogue(ClassId c) const {
    const Class& cls = classes_[c];
    std::vector<TStmt> out;
    for (auto it = cls.fields.rbegin(); it != cls.fields.rend(); ++it) {
        if (auto fc = destroy_of(it->ty)) {
            TStmt s = stmt_of(TSK::Destroy);
            s.e = this_part(it->c_name, it->ty);
            s.cls = *fc;
            out.push_back(s);
        }
    }
    if (cls.base && !classes_[*cls.base].trivial_dtor) {
        TStmt s = stmt_of(TSK::Destroy);
        s.e = this_part("_base", Type::class_(*cls.base));
        s.cls = *cls.base;
        out.push_back(s);
    }
    return out;
}

}  // namespace cpp2c::sema
