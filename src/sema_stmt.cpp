// Semantics, part 3: statements, function bodies and implicitly generated
// member functions (constructor prologue, destructor epilogue, copy, assignment).

#include <algorithm>

#include "codegen.hpp"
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

std::string Sema::declare_local(const std::string& name, Type ty, bool konst, LocalMode mode, Span span,
                                bool is_ref, bool is_rref) {
    auto& scope = cx_.scopes.back();
    bool again = scope.count(name) != 0;
    // C++26: `_` may be declared more than once in a block (each its own object); then the
    // name refers to none of them
    if (again && name != "_") fail("`" + name + "` is already declared in this block", span);
    std::string c = again ? "_ph" + std::to_string(++tmp_counter_) : c_safe(name);
    scope[name] = Local{std::move(ty), konst, c, mode, is_ref, is_rref};
    scope[name].ambiguous = again;
    if (name == "_") unevaluated_names_.insert(c);  // a placeholder is meant to stay unused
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

void Sema::stmt(const ast::Stmt& s, std::vector<TStmt>& out) {
    check_stack(s.span);
    visit_stmt(s, out);
}

void Sema::stmt_decl(const ast::Stmt& s, std::vector<TStmt>& out) {
    for (const auto& d : s.decls) {
        var_decl(d, out);
        if (!cx_.switches.empty() && cx_.scopes.size() == cx_.switches.back().depth && !d.is_static &&
            d.init.kind != ast::Init::None)
            cx_.switches.back().crossed = d.name;
    }
}

void Sema::stmt_switch(const ast::Stmt& s, std::vector<TStmt>& out) {
    TExprP v = expr(*s.e);
    if (!v->ty.is_integer())
        fail("`switch` needs an integer value, not `" + type_name(v->ty) + "`", s.e->span);
    TStmt t = stmt_of(TSK::Switch);
    t.e = v;
    cx_.switches.push_back(Ctx::Switch{{}, false, cx_.scopes.size() + 1, ""});
    struct Pop {
        Ctx& c;
        ~Pop() { c.switches.pop_back(); }
    } pop{cx_};
    ++cx_.loops;  // for `break` (codegen sends `continue` to the enclosing loop)
    struct Dec {
        int& n;
        ~Dec() { --n; }
    } dec{cx_.loops};
    t.body = sub(*s.s1);
    out.push_back(std::move(t));
}

void Sema::stmt_case(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (cx_.switches.empty())
        fail(s.flag ? "`default` outside of a `switch`" : "`case` outside of a `switch`", s.span);
    auto& sw = cx_.switches.back();
    if (!sw.crossed.empty() && cx_.scopes.size() == sw.depth)
        fail("jump to a `case` label crosses the initialization of `" + sw.crossed + "`", s.span);
    TStmt t = stmt_of(TSK::Case);
    if (s.flag) {
        if (sw.has_default) fail("more than one `default` in a `switch`", s.span);
        sw.has_default = true;
    } else {
        int64_t v = const_value(*s.e);
        if (!sw.values.insert(v).second) fail("duplicate `case` value " + std::to_string(v), s.span);
        t.name = std::to_string(v) + (v > 2147483647LL || v < -2147483647LL ? "LL" : "");
    }
    out.push_back(std::move(t));
}

void Sema::stmt_goto(const ast::Stmt& s, std::vector<TStmt>& out) {
    cx_.gotos.emplace_back(s.label, s.span);
    TStmt t = stmt_of(TSK::Goto);
    t.name = "L_" + s.label;
    out.push_back(std::move(t));
}

void Sema::stmt_label(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (!cx_.labels.insert(s.label).second) fail("label `" + s.label + "` is defined more than once", s.span);
    TStmt t = stmt_of(TSK::Label);
    t.name = "L_" + s.label;
    out.push_back(std::move(t));
}

void Sema::stmt_static_assert(const ast::Stmt& s, std::vector<TStmt>&) {
    note_unevaluated(*s.e);  // `static_assert(sizeof(x) == 4)` alone does not use `x`
    check_static_assert(*s.e, s.label, s.span);
}

void Sema::check_static_assert(const ast::Expr& cond, const std::string& msg, Span sp) {
    if (!const_num(cond).truthy())
        fail(msg.empty() ? "static assertion failed" : "static assertion failed: " + msg, sp);
}

void Sema::stmt_expr(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (s.e->kind == ast::EK::Throw) return throw_stmt(*s.e, out);
    out.push_back(expr_stmt(expr(*s.e)));
}

// ----- Exceptions ----------------------------------------------------------------
//
// `throw x;` copies (or moves) `x` into a new object on the heap and hands it to the run time
// (`cpp_throw`, C prelude), together with a descriptor of its type. The run time destroys the
// objects registered since the innermost `try` and jumps there (setjmp/longjmp); the handlers
// compare the descriptor with theirs (base classes included).

namespace {
TExprP deref_ptr(const TExprP& p, Type ty) {
    auto e = mk_lv(TKind::Deref, std::move(ty), false);
    e->a = p;
    return e;
}
}  // namespace

TExprP Sema::expr_throw(const ast::Expr& e) {
    fail("`throw` is only supported as a statement of its own (`throw x;`)", e.span);
}

std::string Sema::gpp_name(const Type& t) const {
    switch (t.kind) {
        case TypeKind::Prim: return prim_name(t.prim);
        case TypeKind::Ptr: return gpp_name(t.elem()) + (t.konst ? " const*" : "*");
        case TypeKind::Class: {
            const Class& c = classes_[t.cls];
            auto file = static_cast<size_t>(c.span.file);
            bool library = file < library_files.size() && library_files[file];
            if (!library) return c.name;
            if (c.name == "string")
                return "std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char> >";
            return "std::" + c.name;
        }
        default: return type_name(t);
    }
}

std::string Sema::exc_type(const Type& t) {
    // `cpp_exc_3Dog`: `_ZTI3Dog` is the `std::type_info` of `typeid`
    std::string name = "cpp_exc_" + mangled_typeinfo(t).substr(4);
    if (exc_type_names_.count(name)) return name;
    ExcType x;
    x.c_name = name;
    x.display = gpp_name(t);
    exc_type_names_.insert(name);
    if (t.is_class()) {
        x.cls = t.cls;
        for (const auto& [seg, b] : direct_bases(t.cls)) x.bases.emplace_back(exc_type(Type::class_(b)), seg);
    }
    exc_types_.push_back(x);
    return name;
}

void Sema::throw_stmt(const ast::Expr& e, std::vector<TStmt>& out) {
    Span span = e.span;
    exceptions_ = true;
    TStmt t = stmt_of(TSK::Throw);
    if (!e.a) {  // `throw;`: the exception that is being handled, once more
        out.push_back(t);
        return;
    }
    TExprP v = expr(*e.a);
    Type ty = v->ty;
    if (ty.is(TypeKind::Array))
        ty = Type::ptr(ty.elem(), v->konst);  // `throw "text";` throws a `const char*`
    if (!ty.is_class() && !ty.is_scalar()) fail("a `" + type_name(ty) + "` cannot be thrown", span);
    if (ty.is(TypeKind::NullPtr)) fail("`nullptr` cannot be thrown", span);
    VarInitP init;
    if (ty.is_class()) {
        require_concrete(ty.cls, span);
        init = copy_or_move(v, ty.cls, span);
    } else {
        init = vi_expr(convert(v, ty, span));
    }
    // the copy on the heap: `T *_ltN = new T(x);`
    Type pty = Type::ptr(ty, false);
    auto n = mk(TKind::New, pty);
    n->init = init;
    std::string tmp = fresh_temp();
    out.push_back(decl_stmt(tmp, pty, vi_expr(n), std::nullopt));
    TExprP p = mk_lv(TKind::Var, pty, false);
    p->s = tmp;
    t.e = p;
    t.ty = ty;
    t.name = exc_type(ty);
    // `what()` of a `std::exception`, for the message of an exception that is not caught
    if (ty.is_class()) {
        bool is_exception = false;
        for (std::optional<ClassId> k = ty.cls; k; k = classes_[*k].base)
            is_exception = is_exception || classes_[*k].name == "exception";
        if (is_exception) {
            TExprP obj = deref_ptr(p, ty);
            if (auto ms = method_candidates(ty.cls, "what", {}, false, {}, span)) {
                FnId f = resolve(*ms, &obj, {}, "what", span);
                t.step = make_call(f, obj, {}, false, span);
            }
        }
    }
    out.push_back(t);
}

void Sema::stmt_try(const ast::Stmt& s, std::vector<TStmt>& out) {
    exceptions_ = true;
    ++cx_.tries;
    struct Leave {
        int& n;
        ~Leave() { --n; }
    } leave{cx_.tries};
    TStmt t = stmt_of(TSK::Try);
    t.body = block(s.block.stmts);
    for (const ast::Catch& c : s.catches) {
        TCatch k;
        ScopeGuard g(cx_);
        if (!c.all) {
            Span span = c.param.span;
            Type ct = object_type(resolve_type(c.param.ty, span), span);
            const Type& et = ct.unref();
            if (!et.is_class() && !et.is_scalar()) fail("a `" + type_name(et) + "` cannot be caught", span);
            k.type = exc_type(et);
            if (!c.param.name.empty()) {
                // the exception object: `*(T *)cpp_exc_current()`
                auto raw = mk_text(TKind::Lit, "cpp_exc_current()", Type::ptr(Type::void_(), false));
                auto cast = mk(TKind::Cast, Type::ptr(et, false));
                cast->a = raw;
                TExprP obj = deref_ptr(cast, et);
                if (ct.is(TypeKind::Ref)) {
                    bind_ref(c.param.name, et, ct.konst, obj, span, span, k.body);
                } else {
                    VarInitP init = et.is_class() ? copy_or_move(obj, et.cls, span) : vi_expr(obj);
                    std::string name =
                        declare_local(c.param.name, et, c.param.konst, LocalMode::Direct, span);
                    k.body.push_back(decl_stmt(name, et, init, destroy_of(et)));
                }
                // as in C++ no warning when the handler does not use it (`catch (const E& e)`)
                if (!k.body.empty()) k.body.back().maybe_unused = true;
            }
        }
        std::vector<TStmt> body = block(c.body.stmts);
        k.body.insert(k.body.end(), body.begin(), body.end());
        t.catches.push_back(std::move(k));
    }
    out.push_back(t);
}

void Sema::stmt_if(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (s.flag) {  // `if constexpr`: the discarded branch is not checked (it may be invalid for this
                   // instance)
        bool cond = const_value(*s.e) != 0;
        const ast::Stmt* taken = cond ? s.s1.get() : s.s2.get();
        if (const ast::Stmt* other = cond ? s.s2.get() : s.s1.get()) note_unevaluated(*other);
        if (!taken) return;
        TStmt b = stmt_of(TSK::Block);
        b.body = sub(*taken);
        out.push_back(std::move(b));
        return;
    }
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
/// `for (x : {a, b, c})`: as in C++, the loop runs over an `initializer_list<E>`, whose
/// elements are copies of `a`, `b` and `c` with the same type `E`, constant, alive until the
/// end of the loop. Here they are the hidden array `const E name[] = {a, b, c};`.
TExprP Sema::brace_range(const ast::Expr& list, const std::string& name, std::vector<TStmt>& out) {
    if (list.args.empty()) fail("the element type of an empty brace list cannot be deduced", list.span);
    std::optional<Type> elem;
    for (const auto& a : list.args) {
        if (a->kind == ast::EK::BraceList || a->kind == ast::EK::PackExpand)
            fail("the element type of this brace list cannot be deduced", a->span);
        TExprP v = expr(*a);
        Type ty = v->ty.is(TypeKind::Array) ? Type::ptr(v->ty.elem(), v->konst) : v->ty;
        if (ty.is_void() || ty.is(TypeKind::NullPtr) || ty.is(TypeKind::Ostream))
            fail("the element type of this brace list cannot be deduced", a->span);
        if (elem && !(*elem == ty)) {
            fail("the elements of the brace list have different types (`" + type_name(*elem) + "` and `" +
                     type_name(ty) + "`)",
                 a->span);
        }
        elem = ty;
    }
    ast::VarDecl d;
    d.name = name;
    d.ty = ast::AType::simple(ast::AType::Resolved);
    d.ty.resolved = make_ref_count_ptr<const Type>(Type::array(*elem, list.args.size()));
    d.konst = true;
    d.span = list.span;
    d.init.kind = ast::Init::Brace;
    // the nodes belong to the arena: `d` only refers to them
    for (const auto& a : list.args) d.init.list.push_back(ast::ExprP(const_cast<ast::Expr*>(a.get())));
    var_decl(d, out);
    for (auto& a : d.init.list) (void)a.release();
    return expr(*ast_name(name, list.span));
}

void Sema::stmt_for_range(const ast::Stmt& s, std::vector<TStmt>& out, TExprP range_value) {
    if (s.flag) return stmt_expansion(s, out);  // C++26 `template for` (sema_meta.cpp)
    Span span = s.span;
    Span espan = s.e ? s.e->span : span;
    ScopeGuard g(cx_);
    TStmt t = stmt_of(TSK::For);
    const std::string n = std::to_string(++tmp_counter_);
    const std::string range = "__range" + n, begin = "__begin" + n, end = "__end" + n;
    TExprP v = range_value                       ? range_value
               : s.e->kind == ast::EK::BraceList ? brace_range(*s.e, "__list" + n, t.init_stmts)
                                                 : expr(*s.e);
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
        t.init_stmts.push_back(decl_stmt(b, pty, vi_expr(convert(v, pty, espan)), std::nullopt));
        auto e = ast_node(ast::EK::Binary, span);
        e->bop = ast::BinOp::Add;
        e->a = ast_name(begin, span);
        e->b = ast_node(ast::EK::Int, span);
        e->b->ival = v->ty.len;
        auto_decl(end, std::move(e));
    } else if (v->ty.is_class()) {
        // `auto&& __range = e;`: a temporary is not `const` (`begin()` of a generator changes it)
        bind_ref(range, v->ty, v->konst, v, span, espan, t.init_stmts, true);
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
             espan);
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
    var.bindings = decl.bindings;
    var.maybe_unused = decl.maybe_unused;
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
    if (!cx_.expansion_loops.empty() && cx_.loops == cx_.expansion_loops.back()) {  // in `template for`
        TStmt t = stmt_of(TSK::Goto);
        t.name = cx_.expansion_break.back();
        expansion_used_.insert(t.name);
        out.push_back(std::move(t));
        return;
    }
    out.push_back(stmt_of(TSK::Break));
}

void Sema::stmt_continue(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (cx_.loops == 0) fail("`break`/`continue` outside of a loop", s.span);
    if (!cx_.expansion_loops.empty() && cx_.loops == cx_.expansion_loops.back()) {
        TStmt t = stmt_of(TSK::Goto);
        t.name = cx_.expansion_continue.back();
        expansion_used_.insert(t.name);
        out.push_back(std::move(t));
        return;
    }
    out.push_back(stmt_of(TSK::Continue));
}

void Sema::stmt_empty(const ast::Stmt&, std::vector<TStmt>&) {}

void Sema::stmt_co_yield(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (!cx_.co_value) fail("`co_yield` outside of a coroutine", s.span);
    if (cx_.tries > 0) fail("`co_yield` in a `try` block or handler is not supported", s.span);
    // `co_yield ranges::elements_of(g);`: `for (auto&& x : g) co_yield x;` (a temporary `g`
    // lives through the loop)
    const ast::Expr& y = *s.e;
    auto names_elements_of = [](const std::string& n) {
        return n == "elements_of" || n.ends_with("::elements_of");
    };
    if (y.kind == ast::EK::Call && y.a && y.a->kind == ast::EK::Name && names_elements_of(y.a->s1) &&
        y.args.size() == 1) {
        Span span = s.span;
        TExprP g = expr(*y.args[0]);
        const Type& gt = g->ty;
        // ranges whose elements are rvalues: generators and `views::iota`
        bool rvalues =
            gt.is_class() && classes_[gt.cls].tmpl &&
            (*classes_[gt.cls].tmpl == "generator" || *classes_[gt.cls].tmpl == "ranges::iota_view");
        if (!rvalues)
            fail("`co_yield std::ranges::elements_of(r)` needs a `std::generator` as `r`, not `" +
                     type_name(gt) + "` (a `std::generator<T>` yields rvalues; the elements of `" +
                     type_name(gt) + "` are lvalues)",
                 y.args[0]->span);
        ast::Stmt loop;
        loop.kind = ast::SK::ForRange;
        loop.span = span;
        ast::VarDecl d;
        d.name = "__elem" + std::to_string(++tmp_counter_);
        d.ty = ast::AType::simple(ast::AType::Ref);
        d.ty.inner = make_ref_count_ptr<const ast::AType>(ast::AType::simple(ast::AType::Auto));
        d.ty.rvalue = true;  // `auto&&`: also the values of `views::iota`
        d.span = span;
        auto yield = make_arena_unique<ast::Stmt>();
        yield->kind = ast::SK::CoYield;
        yield->span = span;
        yield->e = ast_name(d.name, span);
        loop.decls.push_back(std::move(d));
        loop.s2 = std::move(yield);
        stmt_for_range(loop, out, g);
        return;
    }
    TExprP v = expr(*s.e);
    TStmt t = stmt_of(TSK::Yield);
    t.ty = *cx_.co_value;
    t.init = t.ty.is_class() ? ctor_init(t.ty.cls, {v}, false, s.e->span, true)
                             : vi_expr(convert(v, t.ty, s.e->span));
    t.name = std::to_string(++cx_.co_yields);
    out.push_back(t);
}

void Sema::stmt_co_return(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (!cx_.co_value) fail("`co_return` outside of a coroutine", s.span);
    out.push_back(stmt_of(TSK::CoReturn));
}

void Sema::stmt_return(const ast::Stmt& s, std::vector<TStmt>& out) {
    stmt_return_value(s, out);
    // C++26: the postconditions are checked after the result is made and the locals are gone
    if (!cx_.posts.empty() && !out.empty() &&
        (out.back().kind == TSK::Return || out.back().kind == TSK::ReturnClass))
        out.back().body = cx_.posts;
}

void Sema::stmt_contract_assert(const ast::Stmt& s, std::vector<TStmt>& out) {
    out.push_back(contract_check(*s.e, s.label, "assert", s.span));
}

TStmt Sema::contract_check(const ast::Expr& cond, const std::string& text, const char* kind, Span span) {
    TExprP c = this->cond(cond);
    if (contract_semantic == 0) return stmt_of(TSK::Block);  // `ignore`: checked by the compiler only
    std::string file = span.file >= 0 && static_cast<size_t>(span.file) < file_paths.size()
                           ? file_paths[static_cast<size_t>(span.file)]
                           : "<input>";
    std::string fn = cx_.fid ? contract_fn_name(funcs_[*cx_.fid]) : "";
    TStmt s = stmt_of(TSK::If);
    s.e = c;
    s.has_else = true;
    s.els.push_back(
        expr_stmt(mk_text(TKind::Lit,
                          "cpp_contract_violation(" + c_string(fn) + ", " + c_string(file) + ", " +
                              std::to_string(span.line) + ", " + c_string(text) + ", \"" + kind + "\")",
                          Type::void_())));
    return s;
}

/// The function as g++ names it in the message of a contract violation (`void Account::withdraw(int)`).
std::string Sema::contract_fn_name(const Func& f) {
    auto name = [&](const Type& t) {  // a class of the library is in `std`
        std::string n = type_name(t);
        Type b = t.is(TypeKind::Ref) || t.is(TypeKind::Ptr) ? t.elem() : t;
        if (b.is_class() && in_library(classes_[b.cls].span)) {
            size_t at = n.starts_with("const ") ? 6 : 0;
            n.insert(at, "std::");
        }
        return n;
    };
    std::string s;
    if (f.kind != FnKind::Ctor && f.kind != FnKind::Dtor) s = name(f.ret) + " ";
    if (f.cls)
        s += classes_[*f.cls].name + "::";
    else if (!f.ns.empty() && !f.name.starts_with(f.ns + "::"))
        s += f.ns + "::";
    s += f.name + "(";
    for (size_t i = 0; i < f.params.size(); ++i) s += (i ? ", " : "") + name(f.params[i].ty);
    s += ")";
    if (f.is_const) s += " const";
    return s;
}

/// C++26: the checks of the preconditions of `fid` (at its start); its postconditions go to
/// `cx_.posts`. The result of `post(r: …)` is `_post_r` (`*_ret` for a class).
std::vector<TStmt> Sema::contract_setup(FnId fid) {
    std::vector<TStmt> pre;
    const Func& f = funcs_[fid];
    if (!f.contracts) return pre;
    for (const ast::Contract& k : *f.contracts) {
        if (!k.post) {
            pre.push_back(contract_check(*k.cond, k.text, "pre", k.span));
            continue;
        }
        for (const Param& p : f.params) {  // as in C++: the caller cannot see a later change
            if (!p.name || p.konst || p.ty.is(TypeKind::Ref)) continue;
            const std::string& t = k.text;
            for (size_t at = t.find(*p.name); at != std::string::npos; at = t.find(*p.name, at + 1)) {
                auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
                if ((at == 0 || !word(t[at - 1])) &&
                    (at + p.name->size() == t.size() || !word(t[at + p.name->size()])))
                    fail("a value parameter used in a postcondition must be `const`: `" + *p.name + "`",
                         k.span);
            }
        }
        cx_.scopes.emplace_back();
        if (k.result) {
            if (f.auto_ret)
                fail("`post(" + *k.result + ": …)` of a function with a deduced return type is not supported",
                     k.span);
            if (f.ret.is_void() || f.kind == FnKind::Ctor || f.kind == FnKind::Dtor)
                fail("`post(" + *k.result + ": …)` needs a function with a result", k.span);
            Local l;
            l.konst = true;
            if (f.ret.is_class()) {
                l.ty = f.ret;
                l.c_name = "_ret";
                l.mode = LocalMode::Deref;
            } else if (f.ret.is(TypeKind::Ref)) {
                l.ty = f.ret.elem();
                l.konst = f.ret.konst;
                l.c_name = "_post_r";
                l.mode = LocalMode::Deref;
                l.is_ref = true;
            } else {
                l.ty = f.ret;
                l.c_name = "_post_r";
            }
            cx_.scopes.back()[*k.result] = l;
        }
        cx_.posts.push_back(contract_check(*k.cond, k.text, "post", k.span));
        cx_.scopes.pop_back();
    }
    return pre;
}

void Sema::stmt_return_value(const ast::Stmt& s, std::vector<TStmt>& out) {
    if (cx_.co_value) fail("a coroutine ends with `co_return;`, not with `return`", s.span);
    if (cx_.auto_ret && !s.decls.empty()) fail("return type cannot be deduced from `{...}`", s.span);
    if (cx_.auto_ret && s.e) {
        // `auto`: the first `return` fixes the type (value without reference, array → pointer)
        TExprP probe = expr(*s.e);
        Type t = probe->ty;
        if (t.is(TypeKind::Array)) t = Type::ptr(t.elem(), probe->konst);
        if (t.is(TypeKind::Ostream)) fail("return type cannot be deduced", s.span);
        if (cx_.auto_ref == 3) {  // `decltype(auto)`: as `decltype(e)` (`T&` for `return v[0];`)
            t = decltype_of(*s.e, s.flag, s.span);
            if (t.is(TypeKind::Ref) && !t.rvalue) probe->konst = probe->konst || t.konst;
            if (t.is(TypeKind::Ref) && t.rvalue)
                fail("`decltype(auto)` returning `" + type_name(t) + "` is not supported", s.span);
        } else if (cx_.auto_ref) {  // `auto&`, `const auto&`: a reference to the object of the first `return`
            t = probe->ty;
            if (t.is(TypeKind::Ref)) {
                bool k = t.konst;
                t = t.elem();
                probe->konst = probe->konst || k;
            }
            if (cx_.auto_ref == 1 && !probe->lvalue)
                fail("`auto&` cannot bind to a temporary: the function would return a dangling reference",
                     s.span);
            t = Type::ref(t, cx_.auto_ref == 2 || probe->konst);
        }
        cx_.ret = t;
        cx_.auto_ret = false;
    } else if (cx_.auto_ret) {
        cx_.ret = Type::void_();
        cx_.auto_ret = false;
    }
    const Type ret = cx_.ret;
    TStmt r = stmt_of(TSK::Return);
    if (!s.decls.empty()) {  // `return {...};`: initializes the return value as `T x{...};` would
        const ast::Init& init = s.decls[0].init;
        Span span = s.decls[0].span;
        if (ret.is_class()) {
            TExprP value = mk(TKind::Construct, ret);
            value->cls = ret.cls;
            value->init = init_for(ret, init, span);
            TStmt rc = stmt_of(TSK::ReturnClass);
            rc.e = value;
            out.push_back(rc);
            return;
        }
        if (ret.is_void() || ret.is(TypeKind::Ref))
            fail("`return {...}` needs a value or object return type", span);
        if (init.list.size() > 1) fail("too many initializers", span);
        r.e = init.list.empty() ? convert(mk_text(TKind::Lit, "0", Type::of(Prim::Int)), ret, span)
                                : convert(expr(*init.list[0]), ret, init.list[0]->span);
        out.push_back(r);
        return;
    }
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
            // `return local;` moves the local object (as in C++, it is about to be destroyed)
            if (e.kind == ast::EK::Name && v->ty.cls == c) {
                if (const Local* l = lookup_local(e.s1); l && l->ty.is_class() && !l->is_ref)
                    v = as_xvalue(v);
            }
            VarInitP init = copy_or_move(v, c, e.span);
            if (init->kind == VIK::Expr) {
                value = init->e;
            } else {
                value = mk(TKind::Construct, ret);
                value->cls = c;
                value->init = init;
            }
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

/// `static T x = init;` in a function: the variable lives at file scope (`f__x`). A constant
/// number is initialized as in C; otherwise a flag `f__x_done` makes the first pass initialize it
/// (as in C++: when the declaration is reached the first time). Objects are destroyed at the
/// end of `main`, in reverse order of construction and before the global objects.
void Sema::static_local(const ast::VarDecl& d, std::vector<TStmt>& out) {
    Span span = d.span;
    if (d.ty.kind == ast::AType::Auto || d.ty.kind == ast::AType::Ref) {
        fail("static local variables need a type (not `auto`, no reference)", span);
    }
    Type ty = object_type(resolve_type(d.ty, span), span);
    if (ty.is_class()) {
        require_complete(ty, span);
        require_concrete(ty.cls, span);
    } else if (!(ty.is_scalar() || (ty.is(TypeKind::Array) && ty.elem().is_scalar()))) {
        fail("static local variables are only allowed for numbers, pointers, objects and arrays of numbers",
             span);
    }
    if (ty.is(TypeKind::Array) && ty.len == 0) {
        if (d.init.kind != ast::Init::Brace || d.init.list.empty())
            fail("array without a length needs an initializer list", span);
        ty = Type::array(ty.elem(), d.init.list.size());
    }
    if (d.konst && d.init.kind == ast::Init::None && !ty.is_class()) {
        fail("`const` variable `" + d.name + "` must be initialized", span);
    }
    // `_ZZ<function>E1x`, as g++ names it; a second `x` in the function: `_ZZ<function>E1x_0`
    std::string fn = cx_.fid ? funcs_[*cx_.fid].c_name : std::string("f");
    std::string base = "_ZZ" + (fn.starts_with("_Z") ? fn.substr(2) : std::to_string(fn.size()) + fn) + "E" +
                       std::to_string(d.name.size()) + d.name;
    std::string c = base;
    for (int k = 0; !static_names_.insert(c).second; ++k) c = base + "_" + std::to_string(k);
    // the name refers to the object from here on (also in its own initializer, as in C++)
    auto& scope = cx_.scopes.back();
    if (scope.count(d.name)) fail("`" + d.name + "` is already declared in this block", span);
    scope[d.name] = Local{ty, d.konst, c, LocalMode::Direct, false, false, true};  // static
    VarInitP init =
        d.init.kind == ast::Init::None && !ty.is_class() ? vi(VIK::None) : init_for(ty, d.init, span);
    auto var = mk_lv(TKind::Var, ty, false);
    var->s = c;
    bool literal = init->kind == VIK::None || (init->kind == VIK::Expr && init->e->kind == TKind::Lit);
    if (!ty.is_class() && literal) {
        static_globals_.push_back(TGlobal{c, ty, init->kind == VIK::None ? nullptr : init->e, d.ty.vol,
                                          explicit_align(d.aligns, size_align(ty).second, d.span),
                                          d.is_thread_local});
        return;
    }
    if (d.is_thread_local)  // each thread would need its own construction (and destruction)
        fail(
            "`thread_local` is only supported for numbers, pointers and arrays of numbers with a constant "
            "initializer",
            span);
    static_globals_.push_back(
        TGlobal{c, ty, nullptr, d.ty.vol, explicit_align(d.aligns, size_align(ty).second, d.span)});
    static_globals_.push_back(TGlobal{c + "_done", Type::of(Prim::Bool), nullptr});
    TStmt first = stmt_of(TSK::If);
    first.e = mk_text(TKind::Lit, "!" + c + "_done", Type::of(Prim::Bool));
    first.body.push_back(init_stmt(var, ty, init));
    first.body.push_back(expr_stmt(mk_text(TKind::Lit, c + "_done = true", Type::void_())));
    if (auto destroy = destroy_of(ty)) {
        static_objects_ = true;
        first.body.push_back(expr_stmt(
            mk_text(TKind::Lit, "cpp_static_push(&" + c + ", cpp_dtor_" + classes_[*destroy].c_name + ")",
                    Type::void_())));
    }
    out.push_back(first);
}

void Sema::var_decl(const ast::VarDecl& d, std::vector<TStmt>& out) {
    var_decl_one(d, out);
    if (!d.bindings.empty()) bind_members(d, out);
}

/// Structured binding `auto& [a, b] = x;`: after the hidden variable `d.name` for `x`, each
/// name becomes a reference to one member (`auto& a = __bind1.first;`).
void Sema::no_array_binding(const TExprP& v, Span span) {
    if (v->ty.is(TypeKind::Array)) fail("structured bindings of arrays are not supported", span);
}

/// `tuple_size<E>::value` if the class `E` is "tuple-like" (as `std::tuple`): a structured
/// binding then binds `get<i>(e)` instead of the members
std::optional<size_t> Sema::tuple_like_size(const Type& ty, Span span) {
    if (!ty.is_class() || !class_templates_.count("tuple_size")) return std::nullopt;
    auto e = ast_node(ast::EK::Scoped, span);
    ast::AType tid = ast::AType::simple(ast::AType::TemplateId);
    tid.name = "tuple_size";
    ast::TemplateArg a;
    a.type = ast::AType::simple(ast::AType::Resolved);
    a.type.resolved = make_ref_count_ptr<const Type>(Type::class_(ty.cls));
    tid.targs.push_back(std::move(a));
    e->s1 = "tuple_size";
    e->set_type(tid);
    e->s2 = "value";
    size_t errors = diag_.size();
    size_t hard = failed_instances_;
    try {
        int64_t n = const_value(*e);
        if (diag_.size() == errors && n >= 0) return static_cast<size_t>(n);
    } catch (const CompileError&) {
        rethrow_hard(hard);
    }
    return std::nullopt;
}

void Sema::bind_members(const ast::VarDecl& d, std::vector<TStmt>& out) {
    TExprP hidden = expr(*ast_name(d.name, d.span));
    const Type& ty = hidden->ty;
    std::vector<std::string> fields;
    size_t len = 0;
    size_t elems = 0;  // `std::array<T, N>`: binds its N elements
    bool tuple_like = false;  // `std::tuple<...>`: binds `get<i>(x)`
    if (ty.is_class() && classes_[ty.cls].name.starts_with("array<") && classes_[ty.cls].fields.size() == 1 &&
        classes_[ty.cls].fields[0].name == "elems_") {
        elems = classes_[ty.cls].fields[0].ty.len;
        len = elems;
    } else if (auto n = tuple_like_size(ty, d.span)) {
        tuple_like = true;
        len = *n;
    } else if (ty.is_class()) {
        const Class& k = classes_[ty.cls];
        if (k.base || k.is_union || k.is_closure)
            fail("structured bindings of `" + type_name(ty) +
                     "` are not supported (only of arrays and of classes without a base class)",
                 d.span);
        for (const FieldInfo& f : k.fields) {
            if (f.union_group > 0)
                fail("a structured binding cannot bind a member of an anonymous union", d.span);
            fields.push_back(f.name);
        }
        len = fields.size();
    } else {
        fail("a structured binding needs a class, not `" + type_name(ty) + "`", d.span);
    }
    if (d.bindings.size() != len) {
        auto count = [](size_t n, const char* what) {
            return std::to_string(n) + " " + what + (n == 1 ? "" : "s");
        };
        fail("the structured binding has " + count(d.bindings.size(), "name") + ", but `" + type_name(ty) +
                 "` has " + count(len, elems || tuple_like ? "element" : "member"),
             d.span);
    }
    for (size_t i = 0; i < len; ++i) {
        ast::VarDecl r;
        r.name = d.bindings[i].first;
        r.span = d.bindings[i].second;
        r.ty = ast::AType::wrap(ast::AType::Ref, ast::AType::simple(ast::AType::Auto), false);
        r.init.kind = ast::Init::Assign;
        if (tuple_like) {  // `get<i>(__bind1)`
            auto f = ast_name("get", r.span);
            f->has_targs = true;
            ast::TemplateArg a;
            a.is_type = false;
            auto idx = ast_node(ast::EK::Int, r.span);
            idx->ival = static_cast<int64_t>(i);
            a.value = ast::share(std::move(idx));
            f->targs.push_back(std::move(a));
            r.init.expr = ast_node(ast::EK::Call, r.span);
            r.init.expr->a = std::move(f);
            r.init.expr->args.push_back(ast_name(d.name, r.span));
            // a `get` that returns a value (not a reference): the name holds that value
            if (!expr(*r.init.expr)->lvalue) r.ty = ast::AType::simple(ast::AType::Auto);
        } else if (elems) {  // `__bind1.elems_[i]`
            auto m = ast_node(ast::EK::Member, r.span);
            m->a = ast_name(d.name, r.span);
            m->s1 = "elems_";
            auto idx = ast_node(ast::EK::Int, r.span);
            idx->ival = static_cast<int64_t>(i);
            r.init.expr = ast_node(ast::EK::Index, r.span);
            r.init.expr->a = std::move(m);
            r.init.expr->b = std::move(idx);
        } else {
            r.init.expr = ast_node(ast::EK::Member, r.span);
            r.init.expr->a = ast_name(d.name, r.span);
            r.init.expr->s1 = fields[i];
        }
        var_decl_one(r, out);
        out.back().maybe_unused = true;  // as in C++, an unused name is no warning
    }
}

void Sema::var_decl_one(const ast::VarDecl& d, std::vector<TStmt>& out) {
    if (d.is_static) return static_local(d, out);
    Span span = d.span;
    // C++26 `constexpr auto r = ^^T;`: a reflection exists only at compile time. The variable
    // is not translated; constant expressions evaluate its initializer (`const_init`).
    if (meta_info_cls_ && d.bindings.empty() && d.init.kind == ast::Init::Assign &&
        maybe_meta(*d.init.expr)) {
        Type ty;
        if (d.ty.kind == ast::AType::Auto) {
            ++const_eval_depth_;
            struct Dec {
                int& d;
                ~Dec() { --d; }
            } dec{const_eval_depth_};
            ty = expr(*d.init.expr)->ty.unref();
        } else {
            ty = resolve_type(d.ty, span);
        }
        if (is_meta_type(ty)) {
            declare_local(d.name, ty, true, LocalMode::Direct, span);
            cx_.scopes.back().at(d.name).const_init = &d.init;
            return;
        }
    }
    auto single = [&](const char* what) -> const ast::Expr& {
        if (d.init.kind == ast::Init::Assign) return *d.init.expr;
        if ((d.init.kind == ast::Init::Paren || d.init.kind == ast::Init::Brace) && d.init.list.size() == 1) {
            return *d.init.list[0];
        }
        fail(std::string(what) + " needs exactly one initializer", span);
    };
    bool auto_ptr = d.ty.kind == ast::AType::Ptr && d.ty.inner && d.ty.inner->kind == ast::AType::Auto;
    if (d.ty.kind == ast::AType::Auto && d.ty.paren) {  // `decltype(auto) r = v[0];`: as `decltype(v[0])`
        const ast::Expr& e = single("`decltype(auto)`");
        Type t = decltype_of(e, false, span);
        if (t.is(TypeKind::Ref)) {
            if (!d.aligns.empty()) fail("`alignas` cannot be applied to a reference", span);
            TExprP v = expr(e);
            bind_ref(d.name, v->ty, t.konst || v->konst, v, span, span, out, t.rvalue);
            return;
        }
    }
    if (d.ty.kind == ast::AType::Auto || auto_ptr) {  // `auto x = v;`, `auto* p = v;`
        TExprP v = expr(single("`auto`"));
        if (!d.bindings.empty()) no_array_binding(v, span);
        Type ty = v->ty;
        if (is_overload_set(v))
            fail("`" + v->s +
                     "` is overloaded: the type of the pointer is needed to choose one (as in `int (*p)(int) "
                     "= " +
                     v->s + ";`)",
                 span);
        if (is_method_set(v))
            fail("`" + classes_[v->ty.cls].name + "::" + v->s +
                     "` is overloaded: the type of the pointer is needed to choose one (as in `int (" +
                     classes_[v->ty.cls].name + "::*p)(int) = &" + classes_[v->ty.cls].name + "::" + v->s +
                     ";`)",
                 span);
        if (ty.is_void() || ty.is(TypeKind::Ostream)) {
            fail("type cannot be deduced here", span);
        }
        if (ty.is(TypeKind::Array)) ty = Type::ptr(ty.elem(), v->konst);
        if (auto_ptr && !ty.is(TypeKind::Ptr))
            fail("`auto*` needs a pointer, not `" + type_name(ty) + "`", span);
        if (auto_ptr && d.ty.konst) ty = Type::ptr(ty.elem(), true);  // `const auto* p`
        if (ty.is_class()) require_concrete(ty.cls, span);
        VarInitP init = ty.is_class() ? copy_or_move(v, ty.cls, span) : vi_expr(v);
        auto destroy = destroy_of(ty);
        std::string name = declare_local(d.name, ty, d.konst, LocalMode::Direct, span);
        // `constexpr auto n = sizeof(T);` can be used in constant expressions
        bool constant = d.konst && ty.is_arith();
        if (constant) cx_.scopes.back()[d.name].const_init = &d.init;
        out.push_back(decl_stmt(name, ty, init, destroy));
        out.back().maybe_unused = constant || d.maybe_unused;
        out.back().align = explicit_align(d.aligns, size_align(ty).second, span);
        return;
    }
    if (d.ty.kind == ast::AType::Ref && d.ty.inner && d.ty.inner->kind == ast::AType::Auto) {
        // `auto& r = x;` / `const auto& r = f();` / `auto&& r = 5;`: the type comes from the initializer
        if (!d.aligns.empty()) fail("`alignas` cannot be applied to a reference", span);
        TExprP v = expr(single("a reference"));
        if (!d.bindings.empty()) no_array_binding(v, span);
        if (!v->ty.is_scalar() && !v->ty.is_class()) fail("type cannot be deduced here", span);
        bind_ref(d.name, v->ty, d.ty.konst || v->konst, v, span, span, out, d.ty.rvalue);
        return;
    }
    if (d.ty.kind == ast::AType::TemplateId && d.ty.ctad) deduce_class_init(d.ty, d.init, span);
    Type ty = object_type(resolve_type(d.ty, span), span);
    if (ty.is(TypeKind::Ref)) {
        if (!d.aligns.empty()) fail("`alignas` cannot be applied to a reference", span);
        ref_decl(d, ty.elem(), ty.konst, out, ty.rvalue);
        return;
    }
    if (ty.is_void() || ty.is(TypeKind::Ostream)) {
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
    // `T x` with `T = const int` (in a template) is `const` as well
    const bool konst = d.konst || (d.ty.kind == ast::AType::Resolved && d.ty.konst);
    if (konst && d.init.kind == ast::Init::None && !ty.is_class()) {
        fail("`const` variable `" + d.name + "` must be initialized", span);
    }
    // An object is in scope in its own initializer, as in C++: a lambda can capture it
    // (`std::function<int(int)> fib = [&](int n) { ... fib(n - 1) ... };`).
    std::string name;
    if (ty.is_class()) name = declare_local(d.name, ty, konst, LocalMode::Direct, span);
    VarInitP init = init_for(ty, d.init, span);
    auto destroy = destroy_of(ty);
    if (!ty.is_class()) name = declare_local(d.name, ty, konst, LocalMode::Direct, span);
    bool constant = konst && ty.is_arith() && d.init.kind != ast::Init::None;
    if (constant) cx_.scopes.back()[d.name].const_init = &d.init;
    out.push_back(decl_stmt(name, ty, init, destroy));
    out.back().vol = d.ty.vol;
    out.back().maybe_unused = constant || d.maybe_unused;
    out.back().align = explicit_align(d.aligns, size_align(ty).second, span);
}

/// `T& r = x;` becomes `T* r = &x;` – for `const T&` to a temporary
/// value, the value's lifetime is extended in a hidden variable.
void Sema::ref_decl(const ast::VarDecl& d, const Type& t, bool c, std::vector<TStmt>& out, bool rvalue) {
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
    if (rvalue && v->lvalue && !v->xvalue) {
        fail("an rvalue reference `" + type_name(t) + "&&` cannot be bound to an lvalue (use `std::move`)",
             e->span);
    }
    // `T&& r = std::move(x);` refers to `x`; `T&& r = f();` extends the life of the temporary
    bind_ref(d.name, t, c, v, span, e->span, out, rvalue);
}

/// Binds the reference `name` of type `t&` (`const t&` if `c`) to the checked value `v`.
void Sema::bind_ref(const std::string& local, const Type& t, bool c, const TExprP& v, Span span, Span espan,
                    std::vector<TStmt>& out, bool rvalue) {
    // `T&` does not bind `std::move(x)`; `const T&` and `T&&` do
    bool bindable = v->lvalue && (c || !v->konst) && (c || rvalue || !v->xvalue);
    TExprP target;
    if (t.is_class() && v->ty.is_class() && is_derived(v->ty.cls, t.cls) && bindable) {
        target = class_value(v, t.cls, espan);
    } else if (t == v->ty && bindable) {
        target = v;
    } else if (c || (rvalue && !v->lvalue)) {
        // lifetime extension of a temporary value
        std::string tmp = fresh_temp();
        VarInitP init;
        if (t.is_class())
            init = copy_or_move(v, t.cls, espan);
        else if (t.is_scalar())
            init = vi_expr(convert(v, t, espan));
        else fail("invalid reference", span);
        out.push_back(decl_stmt(tmp, t, init, destroy_of(t)));
        target = mk_lv(TKind::Var, t, c);
        target->s = tmp;
    } else if (v->lvalue && v->konst && !c &&
               (t == v->ty || (t.is_class() && v->ty.is_class() && is_derived(v->ty.cls, t.cls)))) {
        fail("`const " + type_name(v->ty) + "` cannot be bound to `" + type_name(t) + "&` (only to `const " +
                 type_name(t) + "&`)",
             espan);
    } else {
        fail("`" + type_name(v->ty) + "` cannot be bound to `" + type_name(t) + "&`", espan);
    }
    Type pty = Type::ptr(t, false);
    // `T&& r = std::move(x);`, `auto&& r = f();`: an rvalue reference (`auto&& r = x;` is a `T&`)
    std::string name =
        declare_local(local, t, c, LocalMode::Deref, span, true, rvalue && (v->xvalue || !v->lvalue));
    out.push_back(decl_stmt(name, pty, vi_expr(addr_of(target, pty)), std::nullopt));
}

// ----- Functions -------------------------------------------------------------

namespace {

/// Declarations of variables that are only named in unevaluated operands (`decltype(x)`):
/// in C they would be unused.
void mark_maybe_unused(std::vector<TStmt>& stmts, const std::set<std::string>& names) {
    for (auto& s : stmts) {
        if (s.kind == TSK::Decl && names.count(s.name)) s.maybe_unused = true;
        mark_maybe_unused(s.body, names);
        mark_maybe_unused(s.els, names);
        mark_maybe_unused(s.init_stmts, names);
        for (auto& c : s.catches) mark_maybe_unused(c.body, names);
    }
}

}  // namespace

/// Does the body contain `co_yield` or `co_return` (then the function is a coroutine)?
static bool has_co(const std::vector<ast::StmtP>& stmts);
static bool has_co(const ast::Stmt& s) {
    if (s.kind == ast::SK::CoYield || s.kind == ast::SK::CoReturn) return true;
    if (s.s1 && has_co(*s.s1)) return true;
    if (s.s2 && has_co(*s.s2)) return true;
    if (has_co(s.block.stmts)) return true;
    for (const auto& c : s.catches)
        if (has_co(c.body.stmts)) return true;
    return false;
}
static bool has_co(const std::vector<ast::StmtP>& stmts) {
    for (const auto& s : stmts)
        if (s && has_co(*s)) return true;
    return false;
}

/// A coroutine: its value type, the constructor of `std::generator` from the frame and the
/// parameters that are copied into the frame.
void Sema::coroutine_setup(FnId fid, TFunction& tf) {
    const Func f = funcs_[fid];
    Span span = f.def_span.value_or(f.span);
    // functions and methods (also lambdas: `this` is a parameter, kept in the frame)
    if (f.kind != FnKind::Free && f.kind != FnKind::Method)
        fail("constructors and destructors cannot be coroutines", span);
    if (tf.downcast_this) fail("a virtual method of a derived class cannot be a coroutine", span);
    if (f.auto_ret) fail("a coroutine needs its return type (`std::generator<T>`), not `auto`", span);
    const Type& r = f.ret;
    if (!r.is_class() || !classes_[r.cls].tmpl || *classes_[r.cls].tmpl != "generator")
        fail("coroutines are supported with the return type `std::generator<T>` only", span);
    std::vector<TemplateValue> targs = flatten(classes_[r.cls].targs);
    if (targs.empty() || !targs[0].is_type) fail("`std::generator<T>` expected", span);
    Type value = targs[0].type;
    if (value.is(TypeKind::Ref) || value.is_void())
        fail("`std::generator<T>` with a reference or `void` as `T` is not supported", span);
    std::optional<FnId> make;
    for (FnId c : classes_[r.cls].ctors) {
        const auto& ps = funcs_[c].params;
        if (ps.size() == 1 && ps[0].ty.is(TypeKind::Ptr) && ps[0].ty.elem().is_void()) make = c;
    }
    if (!make) fail("`std::generator` has no constructor from its frame", span);
    tf.coroutine = true;
    tf.co_value = value;
    tf.co_make = ctor_call(*make, {mk_text(TKind::Lit, "(void *)_f", Type::ptr(Type::void_(), false))}, span);
    for (size_t i = 0; i < f.params.size(); ++i)
        if (f.params[i].ty.is_class()) {
            require_copyable(f.params[i].ty.cls, span);
            tf.co_owned.push_back(tf.params[i + (tf.sret ? 1 : 0) + (f.cls && !f.is_static ? 1 : 0)].first);
        }
    if (value.is_class()) require_copyable(value.cls, span);
    cx_.co_value = value;
    exceptions_ = true;  // the objects of a suspended coroutine are kept in its frame (cpp_cl)
    coroutines_ = true;
}

TFunction Sema::check_function(FnId fid) {
    struct Restore {
        std::set<std::string>& ref;
        std::set<std::string> saved;
        ~Restore() { ref = std::move(saved); }
    } restore{unevaluated_names_, std::exchange(unevaluated_names_, {})};
    TFunction tf = check_function_body(fid);
    if (!unevaluated_names_.empty()) {
        mark_maybe_unused(tf.body, unevaluated_names_);
        for (const auto& [name, ty] : tf.params)
            if (unevaluated_names_.count(name) &&
                std::ranges::find(tf.unused_params, name) == tf.unused_params.end())
                tf.unused_params.push_back(name);
    }
    return tf;
}

TFunction Sema::check_function_body(FnId fid) {
    const Func f = funcs_[fid];
    bool has_this = f.cls && !f.is_static;
    cx_ = Ctx{};
    cx_.fid = fid;
    cx_.auto_ret = f.auto_ret;
    cx_.auto_ref = f.auto_ref;
    cx_.cls = f.cls;
    cx_.has_this = has_this;
    cx_.this_const = f.is_const;
    cx_.ret = f.ret;
    cx_.fn_name = f.name;
    enter_ns(f.cls ? classes_[*f.cls].ns : f.ns, f.def_span.value_or(f.span));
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
        else if (p.name)
            cname = declare_local(*p.name, lty, konst, mode, p.span, p.ty.is(TypeKind::Ref));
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
            case Implicit::MoveCtor: tf.body = implicit_copy(c, true); break;
            case Implicit::MoveAssign: tf.body = implicit_assign(c, f.span, true); break;
            case Implicit::Dtor:
                tf.body = vptr_reset(c);
                tf.epilogue = dtor_epilogue(c);
                break;
        }
        return tf;
    }
    const Body& b = *f.body;
    fill_body(b.block);  // deferred body of a template instance
    std::vector<TStmt> pre = contract_setup(fid);
    if (f.kind == FnKind::Ctor) {
        static const std::vector<ast::MemInit> none;
        tf.body = ctor_prologue(*f.cls, b.inits ? *b.inits : none, f.span);
        for (auto& s : block(b.block->stmts)) tf.body.push_back(std::move(s));
    } else if (f.kind == FnKind::Dtor) {
        tf.body = vptr_reset(*f.cls);
        for (auto& s : block(b.block->stmts)) tf.body.push_back(std::move(s));
        tf.epilogue = dtor_epilogue(*f.cls);
    } else {
        if (has_co(b.block->stmts)) coroutine_setup(fid, tf);
        tf.body = block(b.block->stmts);
    }
    for (const auto& [l, sp] : cx_.gotos)
        if (!cx_.labels.count(l)) fail("label `" + l + "` is not defined", sp);
    if (!pre.empty()) tf.body.insert(tf.body.begin(), pre.begin(), pre.end());
    if (!cx_.posts.empty() && (f.kind == FnKind::Ctor || f.ret.is_void()) &&
        (tf.body.empty() || tf.body.back().kind != TSK::Return))
        tf.body.insert(tf.body.end(), cx_.posts.begin(), cx_.posts.end());  // the end of the body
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
    const auto bases = direct_bases(c);
    auto is_base_name = [&](const std::string& n) {
        return std::ranges::any_of(bases, [&](const auto& b) { return short_name(b.second) == n; });
    };
    for (size_t i = 0; i < inits.size(); ++i) {
        const ast::MemInit& mi = inits[i];
        // `Tuple<Rest...>(r...)` in `Tuple<T, Rest...>`: same template name, but the base
        if (mi.name == short_name(c) && !is_base_name(mi.name)) {
            fail("delegating constructors are not supported", mi.span);
        }
        bool is_field =
            std::ranges::any_of(cls.fields, [&](const FieldInfo& f) { return f.name == mi.name; });
        if (!is_base_name(mi.name) && !is_field) {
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
    for (const auto& [seg, b] : bases) {  // the bases in declaration order
        VarInitP init;
        if (const ast::MemInit* mi = find(short_name(b)))
            init = ctor_init(b, exprs(mi->args), false, mi->span);
        else init = default_init(b, span);
        out.push_back(init_stmt(this_part(seg, Type::class_(b)), Type::class_(b), init));
        out.back().name = "@part";  // with exceptions: destroyed if the constructor throws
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
        if (init->kind != VIK::None) {
            out.push_back(init_stmt(this_part(f.c_name, f.ty), f.ty, init));
            out.back().name = "@part";
        }
    }
    return out;
}

TExprP Sema::other_part(ClassId c, const std::string& path, const Type& ty, bool konst) const {
    Type ct = Type::class_(c);
    auto obj = mk_lv(TKind::Deref, ct, konst);
    obj->a = mk_text(TKind::Var, "other", Type::ptr(ct, konst));
    auto e = mk_lv(TKind::Field, ty, konst);
    e->a = obj;
    e->s = path;
    return e;
}

/// Implicit copy constructor (or move constructor, `move`): construct member-wise.
std::vector<TStmt> Sema::implicit_copy(ClassId c, bool move) {
    const Class cls = classes_[c];
    std::vector<TStmt> out;
    auto part = [&](const std::string& path, const Type& ty) {
        TExprP src = other_part(c, path, ty, !move);
        Type elem = ty;
        while (elem.is(TypeKind::Array)) elem = elem.elem();
        VarInitP init;
        if (ty.is_class()) {
            init = copy_or_move(move ? as_xvalue(src) : src, ty.cls, cls.span);
        } else {
            if (elem.is_class()) require_copyable(elem.cls, cls.span);  // arrays of objects are copied
            init = vi_expr(src);
        }
        out.push_back(init_stmt(this_part(path, ty), ty, init));
        out.back().name = "@part";
    };
    for (const auto& [seg, b] : direct_bases(c)) part(seg, Type::class_(b));
    if (cls.polymorphic) {
        TStmt s = stmt_of(TSK::SetVptr);
        s.e = this_obj();
        s.cls = c;
        out.push_back(s);
    }
    for (const auto& f : cls.fields) part(f.c_name, f.ty);
    return out;
}

/// Implicitly generated assignment operator: assign member-wise.
std::vector<TStmt> Sema::implicit_assign(ClassId c, Span span, bool move) {
    const Class cls = classes_[c];
    std::vector<std::pair<std::string, Type>> parts;
    for (const auto& [seg, b] : direct_bases(c)) parts.emplace_back(seg, Type::class_(b));
    for (const auto& f : cls.fields) parts.emplace_back(f.c_name, f.ty);
    std::vector<TStmt> out;
    for (const auto& [path, ty] : parts) {
        TExprP dst = this_part(path, ty);
        TExprP src = other_part(c, path, ty, !move);
        if (ty.is_class()) {
            out.push_back(expr_stmt(assign_class(dst, move ? as_xvalue(src) : src, span)));
        } else if (ty.is(TypeKind::Array)) {
            Type elem = ty;
            while (elem.is(TypeKind::Array)) elem = elem.elem();
            if (elem.is_class()) {  // the elements are assigned with their `operator=`
                if (classes_[elem.cls].assign) funcs_[*classes_[elem.cls].assign].used = true;
                for (FnId m : classes_[elem.cls].methods)
                    if (funcs_[m].name == "operator=" && !funcs_[m].implicit) funcs_[m].used = true;
            }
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
void Sema::global_object(const std::string& name, std::vector<TStmt>& init, std::vector<TStmt>& destroy) {
    const GlobalVar g = globals_.at(name);
    construct_object(g.c_name, g.ty, g.init, g.span, init, destroy);
}

/// A global object or static field (or an array of objects): its construction and destruction
void Sema::construct_object(const std::string& c_name, const Type& ty, const ast::Init* in, Span span,
                            std::vector<TStmt>& init, std::vector<TStmt>& destroy) {
    const Type& et = ty.is(TypeKind::Array) ? ty.elem() : ty;
    require_complete(et, span);
    require_concrete(et.cls, span);
    static const ast::Init none;
    VarInitP vi = init_for(ty, in ? *in : none, span);
    auto var = mk_lv(TKind::Var, ty, false);
    var->s = c_name;
    init.push_back(init_stmt(var, ty, vi));
    if (auto c = destroy_of(ty)) {
        TStmt s = stmt_of(TSK::Destroy);
        s.e = var;
        s.cls = *c;
        destroy.push_back(s);
    }
}

std::vector<TStmt> Sema::dtor_epilogue(ClassId c) const {
    const Class& cls = classes_[c];
    std::vector<TStmt> out;
    for (auto it = cls.fields.rbegin(); it != cls.fields.rend(); ++it) {
        if (it->union_group) continue;  // the class destroys the active member itself (`m.~T()`)
        if (auto fc = destroy_of(it->ty)) {
            TStmt s = stmt_of(TSK::Destroy);
            s.e = this_part(it->c_name, it->ty);
            s.cls = *fc;
            out.push_back(s);
        }
    }
    auto bases = direct_bases(c);
    for (auto it = bases.rbegin(); it != bases.rend(); ++it) {  // in reverse order of construction
        if (classes_[it->second].trivial_dtor) continue;
        TStmt s = stmt_of(TSK::Destroy);
        s.e = this_part(it->first, Type::class_(it->second));
        s.cls = it->second;
        out.push_back(s);
    }
    return out;
}

}  // namespace cpp2c::sema
