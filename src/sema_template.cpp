// Semantics, part 4: templates.
//
// Templates are translated by instantiation, as in a real C++ compiler:
// for every new combination of arguments the syntax tree of the
// template is copied, with the template parameters replaced by the arguments
// (`Subst`). The result is an ordinary class or function,
// which is checked and translated like any other.
//
//  * Instances get the names g++ gives them (sema_mangle.cpp): `Stack<int>` is
//    `struct _Z5StackIiE` in C, `largest<double>(double, double)` is `_Z7largestIdET_S0_S0_`.
//  * Methods of class templates are – as in C++ – only translated
//    when they are used (`Func::lazy`).
//  * For function templates, missing arguments are deduced from the call
//    arguments (deduction, without conversions).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <memory>
#include <utility>

#include "sema.hpp"

namespace cpp2c::sema {

using namespace ast;

namespace {

/// The template parameter names a type pattern uses (`T`, `Us` in `tuple<T, Us...>*`).
void tparam_names(const AType& t, std::set<std::string>& out) {
    if (t.kind == AType::TParam) out.insert(t.name);
    if (!t.len_param.empty()) out.insert(t.len_param);
    if (t.inner) tparam_names(*t.inner, out);
    for (const auto& a : t.targs) {
        if (a.is_type)
            tparam_names(a.type, out);
        else if (a.value && a.value->kind == EK::Name)
            out.insert(a.value->s1);
    }
}

/// `T&&` with `T` a template parameter: a forwarding reference (if `T` is the function template's)
bool is_forwarding_ref(const AType& t) {
    return t.kind == AType::Ref && t.rvalue && !t.konst && t.inner && t.inner->kind == AType::TParam &&
           !t.inner->konst;
}

/// Does a forwarding reference `T&&` of the template get an lvalue reference for `T` (`T = int&`)?
/// Then a template with `T&` or `const T&` is more specialized (C++ [temp.deduct.partial]).
bool forwards_lvalue(const std::vector<ParamDecl>& ps, const std::vector<TemplateParam>& tps,
                     const std::vector<TemplateValue>& vals) {
    auto lref = [](const TemplateValue& v) {
        return v.is_type && v.type.is(TypeKind::Ref) && !v.type.rvalue;
    };
    for (const ParamDecl& p : ps) {
        if (!is_forwarding_ref(p.ty)) continue;
        for (size_t i = 0; i < tps.size() && i < vals.size(); ++i) {
            if (tps[i].name != p.ty.inner->name) continue;
            if (lref(vals[i]) || std::ranges::any_of(vals[i].elems, lref)) return true;
        }
    }
    return false;
}

/// Does a parameter `T&` (not `const T&`) of the template get a `const` type for `T`?
bool const_through_ref(const std::vector<ParamDecl>& ps, const std::vector<TemplateParam>& tps,
                       const std::vector<TemplateValue>& vals) {
    for (const ParamDecl& p : ps) {
        const AType& t = p.ty;
        if (t.kind != AType::Ref || t.rvalue || t.konst || !t.inner || t.inner->kind != AType::TParam)
            continue;
        for (size_t i = 0; i < tps.size() && i < vals.size(); ++i) {
            if (tps[i].name != t.inner->name) continue;
            if (vals[i].konst) return true;
            for (const TemplateValue& e : vals[i].elems)
                if (e.konst) return true;
        }
    }
    return false;
}

/// Copies syntax trees, replacing template parameters on the way.
struct Subst {
    std::map<std::string, TemplateValue> b;
    std::string inj_from, inj_to;  // injected class name → C name of the instance
    /// Function parameter packs (`Ts... args`) → names of the individual parameters (`args__0`, ...)
    mutable std::map<std::string, std::vector<std::string>> fn_packs;
    /// Parameter packs of a member template that a class instance copies: they are
    /// only expanded when the member template itself is instantiated.
    mutable std::set<std::string> open_packs;
    /// in one expansion step: `args` → `args__1`
    std::map<std::string, std::string> renames;
    /// Set for class instances: do not copy method bodies right away, but
    /// record them (placeholder, template). Unused methods then cost nothing.
    std::function<void(Block* dst, const Block* src)> defer;

    /// Replace the injected class name, also as a prefix: `List::Node` → `List_i::Node`.
    std::string rename(const std::string& n) const {
        if (inj_from.empty()) return n;
        if (n == inj_from) return inj_to;
        if (n.rfind(inj_from + "::", 0) == 0) return inj_to + n.substr(inj_from.size());
        return n;
    }

    // ----- Parameter packs ---------------------------------------------------

    bool is_pack_name(const std::string& n) const {
        auto it = b.find(n);
        return (it != b.end() && it->second.is_pack) || fn_packs.count(n);
    }

    size_t pack_size(const std::string& n) const {
        auto it = b.find(n);
        if (it != b.end() && it->second.is_pack) return it->second.elems.size();
        return fn_packs.at(n).size();
    }

    static void names_in(const AType& t, std::set<std::string>& out) {
        if (t.kind == AType::TParam && !t.len_expr) out.insert(t.name);  // `Ts...[i]` expands nothing
        if (!t.len_param.empty()) out.insert(t.len_param);
        if (t.inner) names_in(*t.inner, out);
        if (t.len_expr) names_in(*t.len_expr, out);
        for (const auto& a : t.targs) names_in(a, out);
    }

    static void names_in(const TemplateArg& a, std::set<std::string>& out) {
        if (a.is_type) names_in(a.type, out);
        else names_in(*a.value, out);
    }

    static void names_in(const Expr& e, std::set<std::string>& out) {
        if (e.kind == EK::SizeofPack) return;  // `sizeof...(Ts)` does not expand anything
        if (e.kind == EK::PackIndex) {         // nor does `ts...[i]`, only its index may
            names_in(*e.b, out);
            return;
        }
        if (e.kind == EK::Name) out.insert(e.s1);
        names_in(e.type(), out);
        for (const auto& a : e.targs) names_in(a, out);
        if (e.a) names_in(*e.a, out);
        if (e.b) names_in(*e.b, out);
        if (e.c) names_in(*e.c, out);
        for (const auto& x : e.args) names_in(*x, out);
    }

    template <typename T>
    std::set<std::string> packs_in(const T& x) const {
        std::set<std::string> names, packs;
        names_in(x, names);
        for (const auto& n : names)
            if (is_pack_name(n)) packs.insert(n);
        return packs;
    }

    size_t expansion_size(const std::set<std::string>& packs, Span span) const {
        size_t n = pack_size(*packs.begin());
        for (const auto& p : packs)
            if (pack_size(p) != n) fail("parameter packs of different length in the same expansion", span);
        return n;
    }

    /// Replacement for the `i`-th element of an expansion over `packs`.
    Subst element(const std::set<std::string>& packs, size_t i) const {
        Subst s = *this;
        for (const auto& p : packs) {
            auto it = b.find(p);
            if (it != b.end() && it->second.is_pack) s.b[p] = it->second.elems[i];
            auto f = fn_packs.find(p);
            if (f != fn_packs.end()) {
                s.renames[p] = f->second[i];
                s.fn_packs.erase(p);
            }
        }
        return s;
    }

    /// The value of the index of `pack...[index]` (a constant), checked against the pack's size.
    size_t pack_index(const Expr& index, size_t size, const std::string& pack) const {
        ExprP x = expr(index);
        std::function<std::optional<int64_t>(const Expr&)> eval =
            [&](const Expr& e) -> std::optional<int64_t> {
            switch (e.kind) {
                case EK::Int:
                case EK::Char: return static_cast<int64_t>(e.ival);
                case EK::Bool: return e.flag ? 1 : 0;
                case EK::Cast: return e.a ? eval(*e.a) : std::nullopt;
                case EK::Unary:
                    if (auto v = eval(*e.a); v && e.uop == UnOp::Neg) return -*v;
                    if (auto v = eval(*e.a); v && e.uop == UnOp::Plus) return *v;
                    return std::nullopt;
                case EK::Binary: {
                    auto l = eval(*e.a), r = eval(*e.b);
                    if (!l || !r) return std::nullopt;
                    switch (e.bop) {
                        case BinOp::Add: return *l + *r;
                        case BinOp::Sub: return *l - *r;
                        case BinOp::Mul: return *l * *r;
                        case BinOp::Div: return *r ? std::optional<int64_t>(*l / *r) : std::nullopt;
                        case BinOp::Rem: return *r ? std::optional<int64_t>(*l % *r) : std::nullopt;
                        default: return std::nullopt;
                    }
                }
                default: return std::nullopt;
            }
        };
        std::optional<int64_t> v = eval(*x);
        if (!v)
            fail("the index of `" + pack + "...[…]` must be a constant that cpp2c can compute here",
                 index.span);
        if (*v < 0 || static_cast<uint64_t>(*v) >= size) {
            fail("index " + std::to_string(*v) + " is out of bounds for the pack `" + pack + "` of " +
                     std::to_string(size) + " element" + (size == 1 ? "" : "s"),
                 index.span);
        }
        return static_cast<size_t>(*v);
    }

    static void unexpanded(const std::string& n, Span span) {
        fail("parameter pack `" + n + "` must be expanded with `...`", span);
    }

    // ----- Substitution ------------------------------------------------------

    AType type(const AType& t) const {
        check_stack(Span{});
        AType r = t;
        switch (t.kind) {
            case AType::TParam: {
                auto it = b.find(t.name);
                if (it == b.end()) return r;
                if (t.len_expr) {  // C++26 `Ts...[i]`
                    if (!it->second.is_pack)
                        fail("`" + t.name + "` is not a parameter pack", t.len_expr->span);
                    size_t i = pack_index(*t.len_expr, it->second.elems.size(), t.name);
                    const TemplateValue& el = it->second.elems[i];
                    AType x = AType::simple(AType::Resolved);
                    x.resolved = make_ref_count_ptr<const Type>(el.type);
                    x.vol = t.vol;
                    x.konst = el.konst || t.konst;
                    return x;
                }
                if (it->second.is_pack) unexpanded(t.name, Span{});
                AType x = AType::simple(AType::Resolved);
                x.resolved = make_ref_count_ptr<const Type>(it->second.type);
                x.vol = t.vol;
                x.konst = it->second.konst || t.konst;  // `const T` with `T = const int`
                return x;
            }
            case AType::Class: r.name = rename(t.name); return r;
            case AType::Nested: r.inner = make_ref_count_ptr<const AType>(type(*t.inner)); return r;
            case AType::TemplateId: r.targs = targs(t.targs); return r;
            case AType::Func:
            case AType::MemberPtr:
                r.inner = make_ref_count_ptr<const AType>(type(*t.inner));
                r.targs = targs(t.targs);  // expands `Args...`
                return r;
            case AType::Ptr:
            case AType::Ref: {
                AType in = type(*t.inner);
                // `T*` with `T = const int`: a pointer to `const`
                if (in.kind == AType::Resolved && in.konst) r.konst = true;
                if (in.kind == AType::Array && in.inner && in.inner->kind == AType::Resolved &&
                    in.inner->konst)
                    r.konst = true;  // `T (&a)[N]`
                r.inner = make_ref_count_ptr<const AType>(std::move(in));
                return r;
            }
            case AType::Decltype:
            case AType::Splice: r.len_expr = share(expr(*t.len_expr)); return r;
            case AType::TypeOp: r.targs = targs(t.targs); return r;
            case AType::Auto: r.targs = targs(t.targs); return r;
            case AType::Array: {
                r.inner = make_ref_count_ptr<const AType>(type(*t.inner));
                if (t.len_expr) r.len_expr = share(expr(*t.len_expr));
                auto it = b.find(t.len_param);
                if (!t.len_param.empty() && it != b.end() && !it->second.is_type) {
                    if (it->second.value <= 0) fail("array length must be positive", Span{});
                    r.len = static_cast<uint64_t>(it->second.value);
                    r.len_param.clear();
                }
                return r;
            }
            default: return r;
        }
    }

    TemplateArg targ(const TemplateArg& a) const {
        TemplateArg n;
        n.is_type = a.is_type;
        n.pack_expand = a.pack_expand;
        if (a.is_type) n.type = type(a.type);
        else n.value = share(expr(*a.value));
        return n;
    }

    std::vector<TemplateArg> targs(const std::vector<TemplateArg>& v) const {
        std::vector<TemplateArg> out;
        for (const auto& a : v) {
            std::set<std::string> packs = a.pack_expand ? packs_in(a) : std::set<std::string>{};
            if (a.pack_expand && packs.empty()) {
                // `tuple<Us...>` in a class template whose member template has the pack `Us`:
                // expanded later, by the member template's instantiation
                std::set<std::string> names;
                if (a.is_type)
                    tparam_names(a.type, names);
                else if (a.value && a.value->kind == EK::Name)
                    names.insert(a.value->s1);
                if (std::ranges::any_of(names, [&](const std::string& n) { return !b.count(n); })) {
                    out.push_back(targ(a));
                    continue;
                }
                fail("`...` follows a template argument without a parameter pack", Span{});
            }
            if (packs.empty()) {
                out.push_back(targ(a));
                continue;
            }
            TemplateArg single = a;
            single.pack_expand = false;
            size_t n = expansion_size(packs, Span{});
            for (size_t i = 0; i < n; ++i) out.push_back(element(packs, i).targ(single));
        }
        return out;
    }

    /// List with pack expansions `pattern...` (arguments, initializers).
    std::vector<ExprP> exprs(const std::vector<ExprP>& v) const {
        std::vector<ExprP> out;
        for (const auto& x : v) {
            if (x->kind != EK::PackExpand) {
                out.push_back(expr(*x));
                continue;
            }
            std::set<std::string> packs = packs_in(*x->a);
            if (packs.empty()) {
                std::set<std::string> names;
                names_in(*x->a, names);
                bool open =
                    std::ranges::any_of(names, [&](const std::string& n) { return open_packs.count(n) > 0; });
                if (!open) fail("`...` follows an expression without a parameter pack", x->span);
                out.push_back(expr(*x));  // expanded later, by the member template's instantiation
                continue;
            }
            size_t n = expansion_size(packs, x->span);
            for (size_t i = 0; i < n; ++i) out.push_back(element(packs, i).expr(*x->a));
        }
        return out;
    }

    /// Resolve a fold expression into a chain of binary expressions.
    ExprP fold(const Expr& e) const {
        std::set<std::string> pa = packs_in(*e.a);
        std::set<std::string> pb = e.b ? packs_in(*e.b) : std::set<std::string>{};
        if (pa.empty() && pb.empty()) return nullptr;
        const Expr& pattern = pa.empty() ? *e.b : *e.a;
        const std::set<std::string>& packs = pa.empty() ? pb : pa;
        bool right = e.ival == 0 || (e.ival == 2 && !pa.empty());
        const Expr* init = e.ival == 2 ? (pa.empty() ? e.a.get() : e.b.get()) : nullptr;
        size_t n = expansion_size(packs, e.span);
        std::vector<ExprP> items;
        for (size_t i = 0; i < n; ++i) items.push_back(element(packs, i).expr(pattern));
        if (init) {
            if (right) items.push_back(expr(*init));
            else items.insert(items.begin(), expr(*init));
        }
        auto node = [&](EK k) {
            auto x = make_arena_unique<Expr>();
            x->kind = k;
            x->span = e.span;
            return x;
        };
        if (items.empty()) {
            // empty unary fold: only defined for &&, || and ,
            if (!e.flag && (e.bop == BinOp::And || e.bop == BinOp::Or)) {
                auto x = node(EK::Bool);
                x->flag = e.bop == BinOp::And;
                return x;
            }
            if (e.flag) {
                auto x = node(EK::Cast);
                x->set_type(AType::simple(AType::Void));
                x->a = literal(0, e.span);
                return x;
            }
            fail(std::string("empty fold expression with `") + binop_symbol(e.bop) + "` (only &&, || and , allowed)", e.span);
        }
        auto bin = [&](ExprP l, ExprP r) {
            auto x = node(e.flag ? EK::Comma : EK::Binary);
            x->bop = e.bop;
            x->a = std::move(l);
            x->b = std::move(r);
            return x;
        };
        ExprP acc;
        if (right) {
            acc = std::move(items.back());
            for (size_t k = items.size() - 1; k-- > 0;) acc = bin(std::move(items[k]), std::move(acc));
        } else {
            acc = std::move(items[0]);
            for (size_t k = 1; k < items.size(); ++k) acc = bin(std::move(acc), std::move(items[k]));
        }
        return acc;
    }

    static ExprP literal(int64_t v, Span span) {
        auto lit = make_arena_unique<Expr>();
        lit->kind = EK::Int;
        lit->span = span;
        lit->ival = v < 0 ? uint64_t{0} - static_cast<uint64_t>(v) : static_cast<uint64_t>(v);
        if (v >= 0) return lit;
        auto neg = make_arena_unique<Expr>();
        neg->kind = EK::Unary;
        neg->uop = UnOp::Neg;
        neg->span = span;
        neg->a = std::move(lit);
        return neg;
    }

    /// Copies one expression. A visitor whose default is a plain structural copy; only
    /// the kinds that can mention template parameters or packs have handlers.
    struct ExprCopy : ExprVisitor<ExprP> {
        const Subst& s;
        explicit ExprCopy(const Subst& subst) : s(subst) {}

        ExprP expr_name(const Expr& e) {
            if (e.has_targs) return expr_default(e);
            if (auto r = s.renames.find(e.s1); r != s.renames.end()) {
                auto x = make_arena_unique<Expr>();
                x->kind = EK::Name;
                x->span = e.span;
                x->s1 = r->second;
                return x;
            }
            auto it = s.b.find(e.s1);
            if (it != s.b.end() && !it->second.is_type) {
                if (it->second.is_pack) unexpanded(e.s1, e.span);
                // a value of an enum parameter keeps its type, an unsigned one as well
                // (`size_t... E` with `dynamic_extent`: not `-1`, which is an `int`)
                if (it->second.type.is_enum() ||
                    (it->second.type.is_integer() && is_unsigned(it->second.type.prim))) {
                    auto c = make_arena_unique<Expr>();
                    c->kind = EK::Cast;
                    c->span = e.span;
                    c->set_type(AType::simple(AType::Resolved)).resolved =
                        make_ref_count_ptr<const Type>(it->second.type);
                    c->a = literal(it->second.value, e.span);
                    return c;
                }
                return literal(it->second.value, e.span);
            }
            if (s.fn_packs.count(e.s1)) unexpanded(e.s1, e.span);
            return expr_default(e);
        }

        ExprP expr_sizeof_pack(const Expr& e) {
            if (s.is_pack_name(e.s1)) return literal(static_cast<int64_t>(s.pack_size(e.s1)), e.span);
            return expr_default(e);
        }

        /// C++26 `ts...[i]`: the `i`-th element of the pack
        ExprP expr_pack_index(const Expr& e) {
            const std::string& n = e.a->s1;
            if (!s.is_pack_name(n)) {
                if (s.open_packs.count(n)) return expr_default(e);  // expanded by a member template later
                fail("`" + n + "` is not a parameter pack", e.span);
            }
            size_t i = s.pack_index(*e.b, s.pack_size(n), n);
            return s.element({n}, i).expr(*e.a);
        }

        ExprP expr_fold(const Expr& e) {
            if (ExprP f = s.fold(e)) return f;
            return expr_default(e);
        }

        ExprP expr_pack_expand(const Expr& e) {
            if (!s.packs_in(*e.a).empty()) fail("`...` is not allowed at this point", e.span);
            return expr_default(e);
        }

        /// A lambda in a template: captures and `operator()` are substituted like any code.
        ExprP expr_lambda(const Expr& e) {
            const Lambda& l = *e.lambda;
            Lambda n;
            n.def = l.def;
            n.is_mutable = l.is_mutable;
            n.span = l.span;
            n.tparams = l.tparams;
            for (const auto& c : l.captures) {
                Capture x;
                x.name = c.name;
                x.by_ref = c.by_ref;
                x.is_this = c.is_this;
                x.span = c.span;
                if (c.init) x.init = s.expr(*c.init);
                n.captures.push_back(std::move(x));
            }
            n.fn = s.func(l.fn);
            auto r = make_arena_unique<Expr>();
            r->kind = EK::Lambda;
            r->span = e.span;
            r->lambda = make_ref_count_ptr<const Lambda>(std::move(n));
            return r;
        }

        /// `requires (T a) { ... }`: parameters and requirements are substituted.
        ExprP expr_requires(const Expr& e) {
            RequiresExpr n;
            auto saved = s.fn_packs;
            n.params = s.params(e.req->params);
            for (const auto& q : e.req->reqs) {
                Requirement x;
                x.kind = q.kind;
                x.span = q.span;
                if (q.expr) x.expr = share(s.expr(*q.expr));
                if (q.kind == Requirement::Type) x.type = s.type(q.type);
                x.concept_name = q.concept_name;
                x.concept_args = s.targs(q.concept_args);
                n.reqs.push_back(std::move(x));
            }
            s.fn_packs = saved;
            ExprP r = expr_default(e);
            r->req = make_ref_count_ptr<const RequiresExpr>(std::move(n));
            return r;
        }

        ExprP expr_scoped(const Expr& e) {
            ExprP r = expr_default(e);
            if (e.type().kind != AType::TemplateId) r->s1 = s.rename(e.s1);
            return r;
        }

        /// Structural copy: all fields, children copied (and substituted) recursively.
        ExprP expr_default(const Expr& e) {
            auto r = make_arena_unique<Expr>();
            r->kind = e.kind;
            r->span = e.span;
            r->ival = e.ival;
            r->suf = e.suf;
            r->fval = e.fval;
            r->flag = e.flag;
            r->s1 = e.s1;
            r->s2 = e.s2;
            if (e.type_) r->set_type(s.type(*e.type_));
            r->uop = e.uop;
            r->bop = e.bop;
            r->has_bop = e.has_bop;
            r->has_targs = e.has_targs;
            r->brace = e.brace;
            r->targs = s.targs(e.targs);
            if (e.a) r->a = visit_expr(*e.a);
            if (e.b) r->b = visit_expr(*e.b);
            if (e.c) r->c = visit_expr(*e.c);
            r->args = s.exprs(e.args);
            return r;
        }
    };

    ExprP expr(const Expr& e) const {
        check_stack(e.span);
        return ExprCopy(*this).visit_expr(e);
    }

    Init init(const Init& i) const {
        Init r;
        r.kind = i.kind;
        if (i.expr) r.expr = expr(*i.expr);
        r.list = exprs(i.list);
        return r;
    }

    VarDecl var(const VarDecl& d) const {
        VarDecl r;
        r.name = d.name;
        r.ty = type(d.ty);
        r.konst = d.konst;
        r.is_static = d.is_static;
        r.is_extern = d.is_extern;
        r.is_mutable = d.is_mutable;
        r.maybe_unused = d.maybe_unused;
        for (const auto& a : d.aligns) r.aligns.push_back(share(expr(*a)));
        r.init = init(d.init);
        r.bindings = d.bindings;
        r.span = d.span;
        return r;
    }

    Block block(const Block& bl) const {
        Block r;
        r.span = bl.span;
        for (const auto& st : bl.stmts) r.stmts.push_back(stmt(*st));
        return r;
    }

    std::unique_ptr<Block> block(const std::unique_ptr<Block>& p) const {
        return p ? std::make_unique<Block>(block(*p)) : nullptr;
    }

    StmtP stmt(const Stmt& s) const {
        check_stack(s.span);
        auto r = make_arena_unique<Stmt>();
        r->kind = s.kind;
        r->span = s.span;
        r->flag = s.flag;
        for (const auto& d : s.decls) r->decls.push_back(var(d));
        if (s.e) r->e = expr(*s.e);
        if (s.step) r->step = expr(*s.step);
        if (s.s1) r->s1 = stmt(*s.s1);
        r->label = s.label;
        if (s.s2) r->s2 = stmt(*s.s2);
        r->block = block(s.block);
        for (const auto& c : s.catches) {
            Catch k;
            k.all = c.all;
            k.param = var(c.param);
            k.body = block(c.body);
            k.span = c.span;
            r->catches.push_back(std::move(k));
        }
        return r;
    }

    std::vector<ParamDecl> params(const std::vector<ParamDecl>& ps) const {
        std::vector<ParamDecl> out;
        for (const auto& p : ps) {
            std::set<std::string> packs = p.is_pack ? packs_in(p.ty) : std::set<std::string>{};
            if (!packs.empty()) {
                // `Ts... args` → `T1 args__0, T2 args__1, ...`
                size_t n = expansion_size(packs, p.span);
                std::vector<std::string> names;
                for (size_t i = 0; i < n; ++i) {
                    ParamDecl r;
                    if (p.name) {
                        r.name = *p.name + "__" + std::to_string(i);
                        names.push_back(*r.name);
                    }
                    r.ty = element(packs, i).type(p.ty);
                    r.konst = p.konst;
                    r.span = p.span;
                    out.push_back(std::move(r));
                }
                if (p.name) fn_packs[*p.name] = names;
                continue;
            }
            ParamDecl r;
            if (p.is_pack && p.name) open_packs.insert(*p.name);
            r.name = p.name;
            r.is_pack = p.is_pack;
            r.ty = type(p.ty);
            r.konst = p.konst;
            if (p.def) r.def = expr(*p.def);
            r.span = p.span;
            out.push_back(std::move(r));
        }
        return out;
    }

    /// `may_defer`: the body may be deferred (not for member templates, whose
    /// instantiation later copies the body from the class instance).
    FuncDecl func(const FuncDecl& f, bool may_defer = false) const {
        FuncDecl r;
        r.name = f.name;
        auto saved = fn_packs;
        auto saved_open = open_packs;
        r.params = params(f.params);
        r.ret = type(f.ret);
        // Defer only if the substitution does not depend on parameter packs of this function.
        if (may_defer && defer && f.body && fn_packs == saved && renames.empty()) {
            r.body = std::make_unique<Block>();
            r.body->span = f.body->span;
            defer(r.body.get(), f.body.get());
        } else {
            r.body = block(f.body);
        }
        fn_packs = saved;
        open_packs = saved_open;
        r.is_const = f.is_const;
        r.is_virtual = f.is_virtual;
        r.is_override = f.is_override;
        r.is_pure = f.is_pure;
        r.is_deleted = f.is_deleted;
        r.delete_reason = f.delete_reason;
        r.is_static = f.is_static;
        r.is_final = f.is_final;
        if (f.constraint) r.constraint = expr(*f.constraint);
        for (const auto& k : f.contracts) {  // C++26 `pre`/`post`
            Contract n;
            n.post = k.post;
            n.result = k.result;
            n.cond = expr(*k.cond);
            n.text = k.text;
            n.span = k.span;
            r.contracts.push_back(std::move(n));
        }
        r.ns = f.ns;
        r.span = f.span;
        return r;
    }

    CtorDecl ctor(const CtorDecl& c) const {
        CtorDecl r;
        auto saved = fn_packs;
        r.params = params(c.params);
        for (const auto& mi : c.inits) {
            MemInit m;
            m.name = mi.name;
            m.span = mi.span;
            m.brace = mi.brace;
            m.args = exprs(mi.args);
            r.inits.push_back(std::move(m));
        }
        r.body = block(c.body);
        fn_packs = saved;
        r.is_default = c.is_default;
        r.is_explicit = c.is_explicit;
        r.noexcept_spec = c.noexcept_spec;
        r.delete_reason = c.delete_reason;
        r.is_deleted = c.is_deleted;
        if (c.constraint) r.constraint = expr(*c.constraint);
        for (const auto& k : c.contracts) {  // C++26 `pre`/`post`
            Contract n;
            n.post = k.post;
            n.result = k.result;
            n.cond = expr(*k.cond);
            n.text = k.text;
            n.span = k.span;
            r.contracts.push_back(std::move(n));
        }
        r.span = c.span;
        return r;
    }

    DtorDecl dtor(const DtorDecl& d) const {
        DtorDecl r;
        r.body = block(d.body);
        r.is_virtual = d.is_virtual;
        r.is_default = d.is_default;
        r.span = d.span;
        return r;
    }

    ClassDecl cls(const ClassDecl& c) const {
        ClassDecl r;
        r.name = rename(c.name);
        r.is_struct = c.is_struct;
        r.is_union = c.is_union;
        r.is_final = c.is_final;
        r.forward = c.forward;
        for (const auto& a : c.aligns) r.aligns.push_back(share(expr(*a)));
        for (const BaseSpec& b : c.bases) {
            if (!b.pack_expand) {
                BaseSpec bs = b;
                bs.type = type(b.type);
                r.bases.push_back(std::move(bs));
                continue;
            }
            TemplateArg a;  // `Ts...`: one base per element
            a.is_type = true;
            a.type = b.type;
            a.pack_expand = true;
            for (TemplateArg& x : targs({a})) {
                BaseSpec bs = b;
                bs.type = x.type;
                bs.pack_expand = false;
                r.bases.push_back(std::move(bs));
            }
        }
        for (const auto& m : c.members) {
            if (m.kind == ast::MK::Using) {  // `using Ts::operator()...;`: one per element of the pack
                std::vector<AType> bases;
                if (m.pack_expand) {
                    TemplateArg a;
                    a.is_type = true;
                    a.type = m.using_base;
                    a.pack_expand = true;
                    for (TemplateArg& x : targs({a})) bases.push_back(x.type);
                } else {
                    bases.push_back(type(m.using_base));
                }
                for (AType& b : bases) {
                    Member n;
                    n.kind = m.kind;
                    n.access = m.access;
                    n.using_base = std::move(b);
                    // `using Base<T>::Base;`: the name is the one of the base
                    n.name = m.name;
                    n.span = m.span;
                    r.members.push_back(std::move(n));
                }
                continue;
            }
            Member n;
            n.kind = m.kind;
            n.tparams = m.tparams;
            n.access = m.access;
            n.decl = var(m.decl);
            n.is_static = m.is_static;
            n.func = func(m.func, m.tparams.empty());
            n.ctor = ctor(m.ctor);
            n.dtor = dtor(m.dtor);
            n.name = m.name;
            n.union_group = m.union_group;
            if (m.nested) n.nested = make_ref_count_ptr<ClassDecl>(cls(*m.nested));
            if (m.cond) n.cond = share(expr(*m.cond));
            n.span = m.span;
            r.members.push_back(std::move(n));
        }
        r.span = c.span;
        return r;
    }

    Item item(const Item& it) const {
        Item r;
        r.kind = it.kind;
        r.member_tparams = it.member_tparams;
        r.class_name = it.class_name;
        r.oo = it.oo;
        r.func = func(it.func);
        r.ctor = ctor(it.ctor);
        r.dtor = dtor(it.dtor);
        r.name = it.name;
        r.ty = type(it.ty);
        r.init = init(it.init);
        r.span = it.span;
        return r;
    }
};

bool mentions_tparam(const AType& t) {
    switch (t.kind) {
        case AType::TParam: return true;
        case AType::Ptr:
        case AType::Ref:
        case AType::Nested:
        case AType::Array: return mentions_tparam(*t.inner);
        case AType::TemplateId:
            return std::ranges::any_of(
                t.targs, [](const TemplateArg& a) { return a.is_type ? mentions_tparam(a.type) : true; });
        case AType::Func:
        case AType::MemberPtr:
            return mentions_tparam(*t.inner) ||
                   std::ranges::any_of(t.targs, [](const TemplateArg& a) { return mentions_tparam(a.type); });
        default: return false;
    }
}

CompileError with_context(const CompileError& e, const std::string& ctx) {
    if (ctx.empty() || e.msg().find(ctx) != std::string::npos) return e;
    return CompileError(e.msg() + " (" + ctx + ")", e.span());
}

}  // namespace

// ----- Template arguments ----------------------------------------------------------

/// Evaluates integer constant expressions (template arguments, array lengths,
/// `static const` initializers). A visitor over the AST: every kind without a
/// handler is not a constant expression.
class Sema::ConstEval : public ast::ExprVisitor<ConstNum> {
public:
    explicit ConstEval(Sema& s) : s_(s) { ++s_.const_eval_depth_; }
    ~ConstEval() { --s_.const_eval_depth_; }
    ConstEval(const ConstEval&) = delete;
    ConstEval& operator=(const ConstEval&) = delete;

    // ----- C++26 reflection (sema_meta.cpp)
    ConstNum expr_reflect(const Expr& e) { return s_.meta_info(s_.reflect(e.type(), e.span)); }
    ConstNum expr_meta_const(const Expr& e) { return s_.meta_pool_.at(e.ival); }
    ConstNum expr_splice(const Expr& e) {
        return visit_expr(*s_.keep(s_.splice_expr(visit_expr(*e.a), e.span)));
    }
    ConstNum expr_str(const Expr& e) {
        ConstNum v;
        v.meta = ConstNum::Meta::Str;
        v.str = std::make_shared<const std::string>(e.s1);
        return v;
    }
    // `list[i]` of a `vector<std::meta::info>`
    ConstNum expr_index(const Expr& e) {
        ConstNum l = visit_expr(*e.a);
        if (l.meta != ConstNum::Meta::List) return expr_default(e);
        int64_t i = integer(visit_expr(*e.b), *e.b);
        if (i < 0 || static_cast<size_t>(i) >= l.list->size())
            fail("index out of range at compile time", e.span);
        return (*l.list)[static_cast<size_t>(i)];
    }
    // `offset_of(m).bytes`
    ConstNum expr_member(const Expr& e) {
        if (e.b || !e.a) return expr_default(e);
        ConstNum o = visit_expr(*e.a);
        if (o.meta == ConstNum::Meta::List && o.list->size() == 2 && (e.s1 == "bytes" || e.s1 == "bits"))
            return (*o.list)[e.s1 == "bytes" ? 0 : 1];
        return expr_default(e);
    }

    ConstNum expr_concept_id(const Expr& e) { return s_.concept_satisfied(e.s1, e.targs, e.span) ? 1 : 0; }
    ConstNum expr_requires(const Expr& e) { return s_.requires_satisfied(*e.req) ? 1 : 0; }
    ConstNum expr_trait(const Expr& e) { return s_.trait_value(e) ? 1 : 0; }
    ConstNum expr_var_template_id(const Expr& e) {
        return s_.var_template_value(e.s1, e.targs, e.span).second;
    }

    // `K<N - 1>::value` – static constant, also of a template instance
    ConstNum expr_scoped(const Expr& e) {
        if (e.type().kind != AType::TemplateId)
            if (auto c = s_.class_ids_.find(e.s1); c != s_.class_ids_.end())
                for (ClassId k : s_.self_and_bases(c->second))
                    if (auto it = s_.enum_consts_.find(s_.classes_[k].key + "::" + e.s2);
                        it != s_.enum_consts_.end())
                        return it->second.value;
        if (s_.const_depth_ > 400) fail("template instantiation is nested too deeply (endless recursion?)", e.span);
        ++s_.const_depth_;
        struct Dec {
            int& d;
            ~Dec() { --d; }
        } dec{s_.const_depth_};
        ClassId cid = s_.scoped_class(e);
        ClassId owner;
        StaticInfo st;
        if (!s_.find_static(cid, e.s2, owner, st)) {
            fail("`" + s_.classes_[cid].name + "::" + e.s2 + "` is not a static field", e.span);
        }
        return static_value(cid, owner, st, e.s2, e.span);
    }

    /// The value of the static constant `name` of `cid` (declared in `owner`).
    ConstNum static_value(ClassId cid, ClassId owner, const StaticInfo& st, const std::string& name,
                          Span span) {
        auto key = std::make_pair(owner, name);
        if (auto c = s_.static_values_.find(key); c != s_.static_values_.end()) return c->second;
        const ast::Init* in = st.init;
        if (!st.konst || !st.ty.is_arith() || !in || in->kind == ast::Init::None) {
            fail("`" + s_.classes_[cid].name + "::" + name + "` is not a compile-time constant", span);
        }
        const Expr& x = in->kind == ast::Init::Assign ? *in->expr : *in->list.at(0);
        // the initializer sees the names of its class (`static constexpr int n = cap(250);`)
        struct Restore {
            Ctx& cx;
            std::optional<ClassId> cls;
            std::string ns;
            ~Restore() {
                cx.cls = cls;
                cx.ns = std::move(ns);
            }
        } restore{s_.cx_, s_.cx_.cls, s_.cx_.ns};
        s_.cx_.cls = owner;
        s_.cx_.ns = s_.classes_[owner].ns;
        ConstNum v = convert(visit_expr(x), st.ty);
        s_.static_values_.emplace(std::move(key), v);  // only after success: errors are not cached
        return v;
    }

    // local or global `const int` / `constexpr double`
    ConstNum expr_name(const Expr& e) {
        if (const Local* l = s_.lookup_local(e.s1)) {
            if (s_.const_frame_)
                if (auto it = s_.const_frame_->find(l->c_name); it != s_.const_frame_->end())
                    return it->second;
            if (!l->const_init) return expr_default(e);
            const ast::Init& in = *l->const_init;
            return convert(visit_expr(in.kind == ast::Init::Assign ? *in.expr : *in.list.at(0)), l->ty);
        }
        if (const EnumConst* c = s_.find_enum_const(e.s1)) return c->value;
        if (s_.cx_.cls) {  // a static constant of the enclosing class
            ClassId owner;
            StaticInfo st;
            if (s_.find_static(*s_.cx_.cls, e.s1, owner, st))
                return static_value(*s_.cx_.cls, owner, st, e.s1, e.span);
        }
        auto g = s_.globals_.find(s_.find_ns(e.s1));
        if (g != s_.globals_.end() && g->second.konst && g->second.ty.is_arith() && g->second.init &&
            g->second.init->kind != ast::Init::None) {
            const ast::Init& in = *g->second.init;
            return convert(visit_expr(in.kind == ast::Init::Assign ? *in.expr : *in.list.at(0)),
                           g->second.ty);
        }
        return expr_default(e);
    }

    // `(int)x`, `int(x)`, `double{}`
    ConstNum expr_cast(const Expr& e) {
        if (auto t = arith_type(e)) return convert(visit_expr(*e.a), *t);
        return expr_default(e);
    }

    ConstNum expr_construct(const Expr& e) {
        if (auto t = arith_type(e)) {
            if (e.args.size() == 1) return convert(visit_expr(*e.args[0]), *t);
            if (e.args.empty()) return convert(0, *t);
        }
        return expr_default(e);
    }

    ConstNum expr_sizeof(const Expr& e) {
        auto [size, align] = s_.size_align(s_.sizeof_type(e));
        return static_cast<int64_t>(e.ival == 1 ? align : size);
    }

    ConstNum expr_int(const Expr& e) {
        ConstNum n(static_cast<int64_t>(e.ival));
        // the literal's type is `unsigned long` or `unsigned long long` (see `int_literal`)
        n.uns = e.ival > INT64_MAX || (e.suf.is_unsigned && (e.suf.longs > 0 || e.ival > UINT32_MAX));
        return n;
    }
    ConstNum expr_char(const Expr& e) { return static_cast<int64_t>(e.ival); }
    ConstNum expr_bool(const Expr& e) { return e.flag ? 1 : 0; }
    // `2.5` (double) or `2.5f` (float: computed with float precision)
    ConstNum expr_float(const Expr& e) {
        return e.flag ? ConstNum::real(static_cast<float>(e.fval), true) : ConstNum::real(e.fval);
    }

    ConstNum expr_unary(const Expr& e) {
        if (e.uop == UnOp::PreInc || e.uop == UnOp::PreDec || e.uop == UnOp::PostInc ||
            e.uop == UnOp::PostDec)
            return inc(e);
        ConstNum v = visit_expr(*e.a);
        switch (e.uop) {
            case UnOp::Neg: {
                if (v.is_float) return ConstNum::real(-v.d, v.single);
                ConstNum n(wrap_neg(v.i));
                n.uns = v.uns;
                return n;
            }
            case UnOp::Plus: return v;
            case UnOp::Not: return !v.truthy();
            case UnOp::BitNot: {
                ConstNum n(~integer(v, e));
                n.uns = v.uns;
                return n;
            }
            default: return expr_default(e);
        }
    }

    ConstNum expr_binary(const Expr& e) {
        check_stack(e.span);
        ConstNum l = visit_expr(*e.a);
        if (e.bop == BinOp::And && !l.truthy()) return 0;  // short-circuit, as at run time
        if (e.bop == BinOp::Or && l.truthy()) return 1;
        return binop(e.bop, l, visit_expr(*e.b), e);
    }

    ConstNum binop(BinOp op, const ConstNum& l, const ConstNum& r, const Expr& e) {
        if (l.meta != ConstNum::Meta::None || r.meta != ConstNum::Meta::None) {  // reflections, names
            if ((op != BinOp::Eq && op != BinOp::Ne) || l.meta != r.meta)
                fail("only `==` and `!=` compare reflections and strings at compile time", e.span);
            bool eq = l.meta == ConstNum::Meta::Str ? *l.str == *r.str : l.i == r.i;
            return op == BinOp::Eq ? eq : !eq;
        }
        if (op == BinOp::And) return l.truthy() && r.truthy();
        if (op == BinOp::Or) return l.truthy() || r.truthy();
        if (l.is_float || r.is_float) {
            // `float` with `float` stays `float`; otherwise as `double` (the usual conversions)
            bool single = (!l.is_float || l.single) && (!r.is_float || r.single);
            double a = l.as_double(), b = r.as_double();
            auto num = [&](double v) {
                ConstNum n = single ? ConstNum::real(static_cast<float>(v), true) : ConstNum::real(v);
                // as g++: an overflow is an error (infinity itself comes from `__builtin_huge_val()`)
                if (!std::isfinite(n.d) && std::isfinite(a) && std::isfinite(b))
                    fail("the constant is not a finite number", e.span);
                return n;
            };
            switch (op) {
                case BinOp::Add: return num(a + b);
                case BinOp::Sub: return num(a - b);
                case BinOp::Mul: return num(a * b);
                case BinOp::Div:
                    if (b == 0) fail("division by zero in a constant expression", e.span);
                    return num(a / b);
                case BinOp::Lt: return a < b;
                case BinOp::Le: return a <= b;
                case BinOp::Gt: return a > b;
                case BinOp::Ge: return a >= b;
                case BinOp::Eq: return a == b;
                case BinOp::Ne: return a != b;
                default:
                    fail(std::string("`") + binop_symbol(op) +
                             "` needs integer operands, not floating point numbers",
                         e.span);
            }
        }
        // with wrap-around: `INT64_MAX + 1` or `INT64_MIN / -1` must not be undefined behavior
        // of the compiler (safety.hpp)
        int64_t a = l.i, b = r.i;
        if (l.uns || r.uns) {  // 64-bit unsigned (the usual arithmetic conversions)
            uint64_t ua = static_cast<uint64_t>(a), ub = static_cast<uint64_t>(b);
            auto u = [](uint64_t v) {
                ConstNum n(static_cast<int64_t>(v));
                n.uns = true;
                return n;
            };
            switch (op) {
                case BinOp::Add: return u(ua + ub);
                case BinOp::Sub: return u(ua - ub);
                case BinOp::Mul: return u(ua * ub);
                case BinOp::Div:
                case BinOp::Rem:
                    if (ub == 0) fail("division by zero in a constant expression", e.span);
                    return u(op == BinOp::Div ? ua / ub : ua % ub);
                case BinOp::Shl: return u(ua << (ub & 63));
                case BinOp::Shr: return u(ua >> (ub & 63));
                case BinOp::Lt: return ua < ub;
                case BinOp::Le: return ua <= ub;
                case BinOp::Gt: return ua > ub;
                case BinOp::Ge: return ua >= ub;
                case BinOp::Eq: return ua == ub;
                case BinOp::Ne: return ua != ub;
                case BinOp::BitAnd: return u(ua & ub);
                case BinOp::BitOr: return u(ua | ub);
                case BinOp::BitXor: return u(ua ^ ub);
                default: break;
            }
        }
        switch (op) {
            case BinOp::Add: return wrap_add(a, b);
            case BinOp::Sub: return wrap_sub(a, b);
            case BinOp::Mul: return wrap_mul(a, b);
            case BinOp::Div:
            case BinOp::Rem:
                if (b == 0) fail("division by zero in a constant expression", e.span);
                return op == BinOp::Div ? wrap_div(a, b) : wrap_rem(a, b);
            case BinOp::Shl: return wrap_shl(a, b);
            case BinOp::Shr: return a >> (b & 63);
            case BinOp::Lt: return a < b;
            case BinOp::Le: return a <= b;
            case BinOp::Gt: return a > b;
            case BinOp::Ge: return a >= b;
            case BinOp::Eq: return a == b;
            case BinOp::Ne: return a != b;
            case BinOp::BitAnd: return a & b;
            case BinOp::BitOr: return a | b;
            case BinOp::BitXor: return a ^ b;
            default: break;
        }
        return expr_default(e);
    }

    ConstNum expr_cond(const Expr& e) {
        return visit_expr(*e.a).truthy() ? visit_expr(*e.b) : visit_expr(*e.c);
    }
    ConstNum expr_comma(const Expr& e) {
        visit_expr(*e.a);
        return visit_expr(*e.b);
    }

    // ----- Function calls: the body runs at compile time --------------------------

    /// `f(args)`: free functions and static methods on numbers.
    ConstNum expr_call(const Expr& e) {
        if (s_.meta_info_cls_ && e.a && e.a->kind == EK::Member && !e.a->b && e.args.empty() &&
            (e.a->s1 == "size" || e.a->s1 == "empty" || e.a->s1 == "total_bits") &&
            s_.is_meta_type(s_.expr(*e.a->a)->ty)) {  // `members_of(r).size()`
            ConstNum l = visit_expr(*e.a->a);
            if (l.meta == ConstNum::Meta::List) {
                ConstNum n(static_cast<int64_t>(e.a->s1 == "empty" ? l.list->empty() : l.list->size()));
                n.uns = e.a->s1 == "size";
                return n;
            }
        }
        if (s_.meta_info_cls_ && e.a && e.a->kind == EK::Member && !e.a->b && e.args.empty() &&
            e.a->s1 == "total_bits") {  // `offset_of(m).total_bits()`
            ConstNum o = visit_expr(*e.a->a);
            if (o.meta == ConstNum::Meta::List && o.list->size() == 2)
                return (*o.list)[0].i * 8 + (*o.list)[1].i;
        }
        FnId fid = callee(e);
        const Func f = s_.funcs_[fid];
        if (s_.is_meta_fn(f)) {
            std::vector<ConstNum> vals;
            if (f.kind == FnKind::Method && !f.is_static && e.a && e.a->kind == EK::Member)
                vals.push_back(visit_expr(*e.a->a));
            for (const auto& a : e.args) vals.push_back(visit_expr(*a));
            return s_.meta_call(f, vals, e.span);
        }
        if (f.builtin && f.name.starts_with("__builtin_")) {  // infinity and NaN
            bool single = f.name.back() == 'f';
            double v = f.name.starts_with("__builtin_nan") ? std::numeric_limits<double>::quiet_NaN()
                                                           : std::numeric_limits<double>::infinity();
            return single ? ConstNum::real(static_cast<float>(v), true) : ConstNum::real(v);
        }
        const Type ret_ty = f.ret.is(TypeKind::Ref) ? f.ret.elem() : f.ret;
        if (!ret_ty.is_arith() && !s_.is_meta_type(ret_ty) && !s_.is_string_view(ret_ty))
            fail(
                "`" + f.name +
                    "` cannot be evaluated at compile time: only functions that return numbers are supported",
                e.span);
        std::vector<ConstNum> vals;
        for (const auto& a : e.args) vals.push_back(visit_expr(*a));
        for (size_t i = vals.size(); i < f.params.size() && f.params[i].def; ++i)
            vals.push_back(visit_expr(*f.params[i].def));
        try {
            return run(fid, vals, e.span);
        } catch (const CompileError& err) {
            throw with_context(err, "in the evaluation of `" + f.name + "` at compile time");
        }
    }

    // `x = v`, `x += v`
    ConstNum expr_assign(const Expr& e) {
        ConstNum r = visit_expr(*e.b);
        Type ty;
        ConstNum& v = frame_var(*e.a, ty);
        if (e.has_bop) r = binop(e.bop, v, r, e);
        return v = convert(r, ty);
    }

    // `++x`, `x--`
    ConstNum inc(const Expr& e) {
        Type ty;
        ConstNum& v = frame_var(*e.a, ty);
        ConstNum old = v;
        v = convert(binop(e.uop == UnOp::PreInc || e.uop == UnOp::PostInc ? BinOp::Add : BinOp::Sub, v, 1, e),
                    ty);
        return e.uop == UnOp::PostInc || e.uop == UnOp::PostDec ? old : v;
    }

    /// `v` as a value of type `t`: cut to the width of an integer type, rounded to `float`, ...
    ConstNum convert(const ConstNum& v, const Type& t) const {
        if (!t.is_arith()) return v;
        if (is_floating(t.prim)) {
            if (t.prim == Prim::Float) return ConstNum::real(static_cast<float>(v.as_double()), true);
            return ConstNum::real(v.as_double());
        }
        if (t.is_prim(Prim::Bool)) return v.truthy();
        int64_t i = v.as_int();
        if (v.is_float && is_unsigned(t.prim) && v.d >= 9223372036854775808.0)  // above INT64_MAX
            i = static_cast<int64_t>(static_cast<uint64_t>(v.d));
        uint64_t bits = s_.size_align(t).first * 8;
        if (bits == 0 || bits >= 64) {
            ConstNum n(i);
            n.uns = is_unsigned(t.prim);
            return n;
        }
        uint64_t mask = (uint64_t{1} << bits) - 1, u = static_cast<uint64_t>(i) & mask;
        if (!is_unsigned(t.prim) && ((u >> (bits - 1)) & 1)) u |= ~mask;
        return static_cast<int64_t>(u);
    }

private:
    enum class Flow { Next, Break, Continue, Return };

    /// An integer operand (`~x`, `switch (x)`).
    int64_t integer(const ConstNum& v, const Expr& e) {
        if (v.is_float) fail("an integer is required here, not a floating point number", e.span);
        return v.i;
    }

    /// The function a call goes to: found like at run time (overloads, templates).
    FnId callee(const Expr& e) {
        if (s_.const_frame_)
            if (auto it = s_.const_callees_.find(&e); it != s_.const_callees_.end()) return it->second;
        TExprP t = s_.expr(e);
        while (t && (t->kind == TKind::Cast || t->kind == TKind::Deref)) t = t->a;
        std::optional<FnId> fid;
        if (t && t->kind == TKind::Call) fid = t->fid;
        // also methods whose body does not use the object (`std::array::size()` returns `N`)
        if (!fid) fail("only function calls can be evaluated at compile time", e.span);
        if (s_.const_frame_) s_.const_callees_[&e] = *fid;
        return *fid;
    }

    /// Runs the body of `fid` with the parameter values `vals`.
    ConstNum run(FnId fid, const std::vector<ConstNum>& vals, Span span) {
        const Func f = s_.funcs_[fid];
        const std::string what = "`" + f.name + "` cannot be evaluated at compile time";
        if (!f.body || !f.body->block || f.implicit || f.builtin) fail(what + " (it has no body)", span);
        if (vals.size() != f.params.size()) fail(what, span);
        const Type ret_ty = f.ret.is(TypeKind::Ref) ? f.ret.elem() : f.ret;
        if (s_.const_call_depth_ == 0) s_.const_steps_ = 0;  // each evaluation has the full budget
        if (s_.const_call_depth_ > 512)
            fail("calls at compile time are nested too deeply (endless recursion?)", span);
        s_.fill_body(f.body->block);
        // The caller's context is swapped out and back: its containers stay the same objects
        // (`stmt_case` holds a reference into `cx_.switches` while evaluating the label).
        struct Restore {
            Sema& s;
            Ctx cx;
            std::unordered_map<std::string, ConstNum>* frame;
            ~Restore() {
                std::swap(s.cx_, cx);
                s.const_frame_ = frame;
                --s.const_call_depth_;
            }
        } restore{s_, Ctx{}, s_.const_frame_};
        std::swap(s_.cx_, restore.cx);
        ++s_.const_call_depth_;
        std::unordered_map<std::string, ConstNum> frame;
        s_.const_frame_ = &frame;
        s_.cx_.fid = fid;
        s_.cx_.cls = f.cls;
        s_.cx_.ret = f.ret;
        s_.cx_.fn_name = f.name;
        s_.enter_ns(f.cls ? s_.classes_[*f.cls].ns : f.ns, f.def_span.value_or(f.span));
        for (size_t i = 0; i < f.params.size(); ++i) {
            const Param& p = f.params[i];
            Type t = p.ty.is(TypeKind::Ref) ? p.ty.elem() : p.ty;
            if (!t.is_arith() && !s_.is_meta_type(t) && !s_.is_string_view(t))
                fail(what + ": only parameters that are numbers, reflections or `string_view` are supported",
                     span);
            if (p.name) declare(*p.name, t, p.konst, convert(vals[i], t), p.span);
        }
        std::optional<ConstNum> ret;
        exec_block(f.body->block->stmts, ret);
        if (!ret) fail("`" + f.name + "` ends without `return`", span);
        return convert(*ret, ret_ty);
    }

    void declare(const std::string& name, const Type& t, bool konst, const ConstNum& v, Span span) {
        s_.declare_local(name, t, konst, LocalMode::Direct, span);
        std::string key = "#" + std::to_string(++s_.const_locals_);  // shadowed names get keys of their own
        s_.cx_.scopes.back().at(name).c_name = key;
        (*s_.const_frame_)[key] = v;
    }

    /// The local `x` of the running call, for `x = ...` and `++x`.
    ConstNum& frame_var(const Expr& target, Type& ty) {
        if (target.kind == EK::Name && s_.const_frame_)
            if (const Local* l = s_.lookup_local(target.s1))
                if (auto it = s_.const_frame_->find(l->c_name); it != s_.const_frame_->end()) {
                    if (l->konst) fail("`" + target.s1 + "` is constant", target.span);
                    ty = l->ty;
                    return it->second;
                }
        fail("only local variables can be changed in a constant expression", target.span);
    }

    Flow exec_block(const std::vector<ast::StmtP>& stmts, std::optional<ConstNum>& ret) {
        s_.cx_.scopes.emplace_back();
        struct Pop {
            Ctx& cx;
            ~Pop() { cx.scopes.pop_back(); }
        } pop{s_.cx_};
        for (const auto& st : stmts)
            if (Flow fl = exec(*st, ret); fl != Flow::Next) return fl;
        return Flow::Next;
    }

    /// A statement in its own scope (body of `if`, `while`, ...).
    Flow exec_sub(const Stmt& s, std::optional<ConstNum>& ret) {
        if (s.kind == SK::Block) return exec_block(s.block.stmts, ret);
        s_.cx_.scopes.emplace_back();
        struct Pop {
            Ctx& cx;
            ~Pop() { cx.scopes.pop_back(); }
        } pop{s_.cx_};
        return exec(s, ret);
    }

    /// Counts a step (a statement or a loop iteration): endless loops end with an error.
    void tick(Span span) {
        if (++s_.const_steps_ > 20'000'000)
            fail("the evaluation at compile time takes too long (endless loop?)", span);
    }

    bool test(const Expr& e) { return visit_expr(e).truthy(); }

    Flow exec(const Stmt& s, std::optional<ConstNum>& ret) {
        tick(s.span);
        switch (s.kind) {
            case SK::Empty: return Flow::Next;
            case SK::StaticAssert: s_.check_static_assert(*s.e, s.label, s.span); return Flow::Next;
            case SK::ContractAssert:  // C++26: a violation at compile time is an error
                if (visit_expr(*s.e).i == 0) fail("contract violation: `" + s.label + "`", s.span);
                return Flow::Next;
            case SK::Expr: visit_expr(*s.e); return Flow::Next;
            case SK::Decl:
                for (const auto& d : s.decls) {
                    if (d.is_static) fail("static variables cannot be used at compile time", d.span);
                    const ast::Expr* init = d.init.kind == ast::Init::Assign ? d.init.expr.get()
                                            : d.init.list.empty()            ? nullptr
                                                                             : d.init.list[0].get();
                    Type t = d.ty.kind == AType::Auto && init ? s_.expr(*init)->ty.unref()
                                                              : s_.resolve_type(d.ty, d.span);
                    if (!t.is_arith() && !s_.is_meta_type(t) && !s_.is_string_view(t))
                        fail(
                            "only variables that are numbers are supported in a function evaluated at "
                            "compile time",
                            d.span);
                    if (!init && d.init.kind == ast::Init::None)
                        fail("`" + d.name + "` needs an initial value at compile time", d.span);
                    declare(d.name, t, d.konst, convert(init ? visit_expr(*init) : ConstNum(0), t), d.span);
                }
                return Flow::Next;
            case SK::Block: return exec_block(s.block.stmts, ret);
            case SK::If:
                if (test(*s.e)) return exec_sub(*s.s1, ret);
                return s.s2 ? exec_sub(*s.s2, ret) : Flow::Next;
            case SK::While:
                while (test(*s.e)) {
                    tick(s.span);
                    Flow fl = exec_sub(*s.s1, ret);
                    if (fl == Flow::Break) break;
                    if (fl == Flow::Return) return fl;
                }
                return Flow::Next;
            case SK::DoWhile:
                do {
                    tick(s.span);
                    Flow fl = exec_sub(*s.s1, ret);
                    if (fl == Flow::Break) break;
                    if (fl == Flow::Return) return fl;
                } while (test(*s.e));
                return Flow::Next;
            case SK::For: {
                s_.cx_.scopes.emplace_back();
                struct Pop {
                    Ctx& cx;
                    ~Pop() { cx.scopes.pop_back(); }
                } pop{s_.cx_};
                if (s.s1) exec(*s.s1, ret);
                for (; !s.e || test(*s.e); s.step ? visit_expr(*s.step) : ConstNum()) {
                    tick(s.span);
                    Flow fl = exec_sub(*s.s2, ret);
                    if (fl == Flow::Break) break;
                    if (fl == Flow::Return) return fl;
                }
                return Flow::Next;
            }
            case SK::Switch: {
                int64_t v = integer(visit_expr(*s.e), *s.e);
                if (s.s1->kind != SK::Block) return Flow::Next;
                const auto& body = s.s1->block.stmts;
                std::optional<size_t> start;
                for (size_t i = 0; i < body.size() && !start; ++i)
                    if (body[i]->kind == SK::Case && !body[i]->flag &&
                        integer(visit_expr(*body[i]->e), *body[i]->e) == v)
                        start = i;
                for (size_t i = 0; i < body.size() && !start; ++i)
                    if (body[i]->kind == SK::Case && body[i]->flag) start = i;
                if (!start) return Flow::Next;
                s_.cx_.scopes.emplace_back();
                struct Pop {
                    Ctx& cx;
                    ~Pop() { cx.scopes.pop_back(); }
                } pop{s_.cx_};
                for (size_t i = *start; i < body.size(); ++i) {
                    if (body[i]->kind == SK::Case) continue;
                    Flow fl = exec(*body[i], ret);
                    if (fl == Flow::Break) break;
                    if (fl != Flow::Next) return fl;
                }
                return Flow::Next;
            }
            case SK::ForRange: {  // over a list of reflections (`members_of(r)`)
                ConstNum l = visit_expr(*s.e);
                if (l.meta != ConstNum::Meta::List || !s_.meta_info_cls_)
                    fail("a range-based `for` at compile time is only supported over a list of reflections",
                         s.span);
                for (const ConstNum& x : *l.list) {
                    tick(s.span);
                    s_.cx_.scopes.emplace_back();
                    struct Pop {
                        Ctx& cx;
                        ~Pop() { cx.scopes.pop_back(); }
                    } pop{s_.cx_};
                    declare(s.decls.at(0).name, Type::class_(*s_.meta_info_cls_), true, x, s.span);
                    Flow fl = exec_sub(*s.s2, ret);
                    if (fl == Flow::Break) break;
                    if (fl == Flow::Return) return fl;
                }
                return Flow::Next;
            }
            case SK::Break: return Flow::Break;
            case SK::Continue: return Flow::Continue;
            case SK::Return:
                if (s.e)
                    ret = visit_expr(*s.e);
                else if (!s.decls.empty() && !s.decls[0].init.list.empty())
                    ret = visit_expr(*s.decls[0].init.list[0]);
                else
                    ret = ConstNum(0);
                return Flow::Return;
            default: fail("this statement cannot be run at compile time", s.span);
        }
    }

public:
    [[noreturn]] ConstNum expr_default(const Expr& e) {
        fail("a constant expression is required here", e.span);
    }

private:
    /// The type of `(T)x` / `T(x)` if it is a number type (integer, enum, floating point).
    std::optional<Type> arith_type(const Expr& e) {
        const AType& t = e.type();
        if (t.kind != AType::PrimT && t.kind != AType::Enum && t.kind != AType::Resolved) return std::nullopt;
        Type r = s_.resolve_type(t, e.span);
        if (!r.is_arith()) return std::nullopt;
        return r;
    }

    Sema& s_;
};

int64_t Sema::const_value(const Expr& e) {
    ConstNum v = ConstEval(*this).visit_expr(e);
    if (v.is_float)
        fail("a constant integer expression is required here, not a floating point number", e.span);
    return v.i;
}

ConstNum Sema::const_num(const Expr& e) {
    return ConstEval(*this).visit_expr(e);
}

ast::ExprP Sema::copy_expr(const Expr& e) {
    Subst s;
    return s.expr(e);
}

ConstNum Sema::const_convert(const ConstNum& v, const Type& t) {
    return ConstEval(*this).convert(v, t);
}

std::vector<TemplateValue> Sema::template_values(const std::vector<TemplateParam>& params,
                                                 const std::vector<TemplateArg>& args, Span span,
                                                 const std::string& what, bool allow_refs) {
    bool variadic = !params.empty() && params.back().is_pack;
    if (args.size() > params.size() && !variadic) fail("too many template arguments for `" + what + "`", span);
    Subst s;
    std::vector<TemplateValue> vals;
    for (size_t i = 0; i < params.size(); ++i) {
        const TemplateParam& p = params[i];
        if (p.is_pack) {  // all remaining arguments belong to the pack
            TemplateValue pack;
            pack.is_type = p.is_type;
            pack.is_pack = true;
            for (size_t j = i; j < args.size(); ++j) {
                if (args[j].is_type != p.is_type) {
                    fail("template argument " + std::to_string(j + 1) + " of `" + what + "` does not match the pack `" +
                             p.name + "`",
                         span);
                }
                TemplateValue v;
                v.is_type = p.is_type;
                if (p.is_type) {
                    v.type = resolve_type(args[j].type, span);
                    v.konst = atype_const(args[j].type);
                } else {
                    v.value = const_value(*args[j].value);
                    v.type = value_type(p, s.b);
                }
                pack.elems.push_back(v);
            }
            s.b[p.name] = pack;
            vals.push_back(pack);
            break;
        }
        TemplateArg a;
        if (i < args.size()) {
            a = args[i];
        } else if (p.def) {
            a = s.targs({*p.def})[0];  // a default value may use earlier parameters
        } else {
            fail("too few template arguments for `" + what + "`", span);
        }
        TemplateValue v;
        if (p.is_type) {
            if (!a.is_type) fail("template argument " + std::to_string(i + 1) + " of `" + what + "` must be a type", span);
            v.type = resolve_type(a.type, span);
            v.konst = atype_const(a.type);
            // `void` is fine (`std::plus<>`, `std::function<void()>`); objects of type `void` are rejected
            // later
            if ((v.type.is(TypeKind::Ref) && !allow_refs) || v.type.is(TypeKind::Ostream)) {
                fail("`" + type_name(v.type) + "` is not allowed as a template argument", span);
            }
        } else {
            if (a.is_type) {
                fail("template argument " + std::to_string(i + 1) + " of `" + what + "` must be a constant value",
                     span);
            }
            v.is_type = false;
            v.value = const_value(*a.value);
            v.type = value_type(p, s.b);
        }
        s.b[p.name] = v;
        vals.push_back(v);
    }
    return vals;
}

std::string Sema::template_key(const std::vector<TemplateValue>& vals) const {
    std::string k;
    for (size_t i = 0; i < vals.size(); ++i) {
        if (i) k += "_";
        if (vals[i].is_pack) {
            k += "P" + std::to_string(vals[i].elems.size());
            if (!vals[i].elems.empty()) k += "_" + template_key(vals[i].elems);
        } else if (vals[i].is_type) {
            k += (vals[i].konst ? "K" : "") + type_code(vals[i].type);
        } else {
            k += vals[i].value < 0 ? "m" + std::to_string(-vals[i].value) : std::to_string(vals[i].value);
        }
    }
    return k;
}

std::string Sema::template_display(const std::string& name, const std::vector<TemplateValue>& v,
                                   const std::vector<TemplateParam>* params) const {
    std::vector<TemplateValue> vals = flatten(v);
    // `size_t N`: unsigned (`span<int, 18446744073709551615>` for `dynamic_extent`, as g++ shows it)
    auto is_unsigned_param = [&](size_t i) {
        if (!params || vals.size() != v.size() || i >= params->size()) return false;
        const TemplateParam& p = (*params)[i];
        return !p.is_type && !p.is_pack && p.value_type.kind == ast::AType::PrimT &&
               is_unsigned(p.value_type.prim);
    };
    std::string d = name + "<";
    for (size_t i = 0; i < vals.size(); ++i) {
        if (i) d += ", ";
        if (vals[i].is_type)
            d += (vals[i].konst ? "const " : "") + type_name(vals[i].type);
        else if (is_unsigned_param(i) || (vals[i].type.is_integer() && is_unsigned(vals[i].type.prim)))
            d += std::to_string(static_cast<uint64_t>(vals[i].value));
        else
            d += std::to_string(vals[i].value);
    }
    return d + ">";
}

// ----- Class templates ---------------------------------------------------------

ClassId Sema::instantiate_class(const std::string& name, const std::vector<TemplateArg>& args, Span span) {
    auto it = class_templates_.find(name);
    if (it == class_templates_.end()) fail("`" + name + "` is not a class template", span);
    ClassTemplate& ct = it->second;
    // references only for classes without fields (`remove_reference<int&>`, `is_reference<T&>`)
    bool no_fields = std::ranges::none_of(
        ct.decl->members, [](const Member& m) { return m.kind == MK::Field && !m.is_static; });
    std::vector<TemplateValue> vals = template_values(*ct.params, args, span, name, no_fields);
    std::string key = template_key(vals);
    if (auto f = ct.instances.find(key); f != ct.instances.end()) return f->second;
    if (!constraint_ok(ct.decl->constraint.get(), *ct.params, vals, template_display(name, vals), span)) {
        fail(
            "`" + template_display(name, vals) + "`: the constraints of the class template are not satisfied",
            span);
    }

    // `W<T>` with a member `W<W<T>>*`: each instance asks for a new one
    if (class_inst_depth_ >= kMaxInstantiationDepth) {
        fail("template instantiation is nested too deeply (more than " +
                 std::to_string(kMaxInstantiationDepth) + " levels; endless recursion?)",
             span);
    }
    ++class_inst_depth_;
    struct Leave {
        int& d;
        ~Leave() { --d; }
    } leave{class_inst_depth_};
    ClassId id = classes_.size();
    Class c;
    c.name = template_display(name, vals, ct.params);
    c.ns = ns_of(name);
    c.tmpl = name;
    c.targs = vals;
    c.span = ct.decl->span;
    classes_.push_back(std::move(c));
    std::string c_name = mangled_class(id);
    while (class_ids_.count(c_name)) c_name += "_";
    classes_[id].c_name = c_name;
    classes_[id].key = c_name;
    class_ids_[c_name] = id;
    ct.instances[key] = id;

    // Which definition applies? An explicit specialization, otherwise the most specialized
    // matching partial specialization, otherwise the primary template.
    Subst s;
    const ClassDecl* chosen = ct.decl;
    if (auto e = ct.explicit_specs.find(key); e != ct.explicit_specs.end()) {
        chosen = e->second;
        classes_[id].explicit_spec = true;
        classes_[id].from_primary = false;
        classes_[id].spec_decl = chosen;
    } else {
        std::vector<std::pair<size_t, std::map<std::string, TemplateValue>>> matches;
        for (size_t k = 0; k < ct.partials.size(); ++k) {
            const PartialSpec ps = ct.partials[k];
            std::set<std::string> names;
            for (const auto& p : *ps.params) names.insert(p.name);
            std::map<std::string, TemplateValue> b;
            bool ok = match_spec_list(ps.decl->spec_args, flatten(vals), names, b, span);
            for (const auto& p : *ps.params) ok = ok && b.count(p.name);
            if (ok) matches.emplace_back(k, std::move(b));
        }
        if (!matches.empty()) {
            std::vector<size_t> best;
            for (const auto& m : matches) {
                bool beats_all = true;
                for (const auto& o : matches) {
                    if (o.first == m.first) continue;
                    const PartialSpec pa = ct.partials[m.first], pb = ct.partials[o.first];
                    if (!more_specialized(pa, pb) || more_specialized(pb, pa)) beats_all = false;
                }
                if (beats_all) best.push_back(m.first);
            }
            if (best.size() != 1) {
                fail("several partial specializations match `" + classes_[id].name + "` equally well", span);
            }
            for (const auto& m : matches)
                if (m.first == best[0]) s.b = m.second;
            chosen = ct.partials[best[0]].decl;
            classes_[id].from_primary = false;
            classes_[id].spec_decl = chosen;
            classes_[id].spec_bindings = s.b;
        } else {
            for (size_t i = 0; i < vals.size(); ++i) s.b[(*ct.params)[i].name] = vals[i];
        }
    }
    if (chosen->forward) {
        fail("`" + classes_[id].name + "` is only declared but not defined", span);
    }
    classes_[id].span = chosen->span;
    s.inj_from = name;
    s.inj_to = c_name;
    auto item = std::make_unique<Item>();
    item->kind = IK::Class;
    // Copy method bodies only when check_function needs them (see fill_body).
    auto snapshot = std::make_shared<const Subst>(s);
    s.defer = [this, snapshot](Block* dst, const Block* src) {
        pending_bodies_[dst] = [snapshot, dst, src] { *dst = snapshot->block(*src); };
    };
    // The instance is registered: if its definition fails, it stays half-built (see failed_instances_).
    auto instance_failed = [&](const CompileError& e) {
        ++failed_instances_;
        failed_classes_.insert(classes_[id].name);
        instance_failures_.push_back(e.msg());
        return with_context(e, "in the instantiation of `" + classes_[id].name + "`");
    };
    try {
        item->cls = s.cls(*chosen);
    } catch (const CompileError& e) {
        throw instance_failed(e);
    }
    item->cls.name = c_name;
    const ClassDecl& decl = item->cls;
    owned_.push_back(std::move(item));

    std::string ctx = "in the instantiation of `" + classes_[id].name + "`";
    try {
        declare_class(decl);
        if (classes_[id].from_primary) {
            for (const Item* m : std::vector<const Item*>(ct.members)) apply_template_member(*m, id);
            auto specs = ct.member_specs;
            for (const auto& [k, m] : specs)
                if (k == key) apply_member_spec(*m, id);
        }
    } catch (const CompileError& e) {
        throw instance_failed(e);
    }
    // The instance and its nested classes (which were registered after it).
    std::vector<ClassId> family;
    for (ClassId k = id; k < classes_.size(); ++k)
        if (is_nested_in(k, id) && classes_[k].defined) family.push_back(k);
    // Translate methods only if they are used; the generated code always needs the
    // destructor, copy, assignment and virtual methods.
    for (ClassId k : family) {
        const Class& cls = classes_[k];
        std::vector<FnId> all = cls.methods;
        all.insert(all.end(), cls.ctors.begin(), cls.ctors.end());
        if (cls.dtor) all.push_back(*cls.dtor);
        for (FnId f : all) {
            Func& fn = funcs_[f];
            fn.context = ctx;
            // copy and assignment are only translated when they are used: `vector<unique_ptr<T>>`
            // exists, but cannot be copied
            bool always = fn.is_virtual || (fn.implicit && !fn.lazy) || fn.kind == FnKind::Dtor;
            fn.lazy = !always;
        }
    }
    if (declarations_done_) {
        for (ClassId k : family) {
            name_class(k);
            check_class_complete(k);
        }
    }
    return id;
}

namespace {
/// The `auto` in a parameter type (`auto`, `const auto&`, `Concept auto*`), or null.
const AType* find_auto(const AType& t) {
    if (t.kind == AType::Auto) return &t;
    if ((t.kind == AType::Ref || t.kind == AType::Ptr) && t.inner) return find_auto(*t.inner);
    return nullptr;
}

/// `Concept<T, args...>` for `Concept<args...> auto` (`T` = `tparam`); `(Concept<T> && ...)` for a pack.
ExprP auto_constraint(const AType& a, const std::string& tparam, bool pack, Span span) {
    auto e = make_arena_unique<Expr>();
    e->kind = EK::ConceptId;
    e->span = span;
    e->s1 = a.name;
    TemplateArg first;
    first.type = AType::simple(AType::TParam);
    first.type.name = tparam;
    e->targs.push_back(std::move(first));
    for (const auto& x : a.targs) e->targs.push_back(x);
    e->has_targs = true;
    if (!pack) return e;
    auto f = make_arena_unique<Expr>();
    f->kind = EK::Fold;
    f->span = span;
    f->bop = BinOp::And;
    f->a = std::move(e);
    return f;
}

ExprP conj(ExprP a, ExprP b) {
    if (!a) return b;
    if (!b) return a;
    auto e = make_arena_unique<Expr>();
    e->kind = EK::Binary;
    e->span = a->span;
    e->bop = BinOp::And;
    e->a = std::move(a);
    e->b = std::move(b);
    return e;
}

/// `auto` in a parameter type (`auto`, `const auto&`, `auto*`) → the template parameter `name`.
bool replace_auto(AType& t, const std::string& name) {
    if (t.kind == AType::Auto) {
        t = AType::simple(AType::TParam);
        t.name = name;
        return true;
    }
    if ((t.kind == AType::Ref || t.kind == AType::Ptr) && t.inner) {
        AType inner = *t.inner;
        if (!replace_auto(inner, name)) return false;
        t.inner = make_ref_count_ptr<const AType>(std::move(inner));
        return true;
    }
    return false;
}
}  // namespace

/// The closure class of a lambda: one public field per capture (`captures`, already
/// resolved), `__this` for a captured `this`, and the body as `operator()`. A generic
/// lambda (`auto` parameters) gets a member template `operator()`.
ClassId Sema::closure_class(const ast::Lambda& l, const std::vector<ClosureField>& captures,
                            std::optional<ClassId> this_cls, bool this_const) {
    int n = ++closure_counter_;
    std::string key = "__lambda_" + std::to_string(n);
    ClassId id = classes_.size();
    Class c;
    c.name = "lambda";
    c.c_name = key;  // mangled once its `operator()` is declared
    c.key = key;
    c.span = l.span;
    c.is_closure = true;
    c.ns = cx_.ns;
    c.static_locals = std::move(lambda_statics_);
    lambda_statics_.clear();
    c.lambda_scope = access_class();
    c.lambda_this = this_cls;
    c.lambda_this_const = this_const;
    classes_.push_back(std::move(c));
    class_ids_[key] = id;

    auto item = std::make_unique<Item>();
    item->kind = IK::Class;
    ClassDecl& decl = item->cls;
    decl.name = key;
    decl.is_struct = true;
    decl.span = l.span;
    auto field = [&](const std::string& name, const Type& ty, bool konst, Span span) {
        Member m;
        m.kind = MK::Field;
        m.access = Access::Public;
        m.span = span;
        m.decl.name = name;
        m.decl.ty = AType::simple(AType::Resolved);
        m.decl.ty.resolved = make_ref_count_ptr<const Type>(ty);
        m.decl.konst = konst;
        m.decl.span = span;
        decl.members.push_back(std::move(m));
    };
    for (const auto& f : captures) field(f.name, f.ty, f.konst, f.span);
    if (this_cls) field("__this", Type::ptr(Type::class_(*this_cls), this_const), false, l.span);

    Member call;
    call.kind = MK::Method;
    call.access = Access::Public;
    call.span = l.span;
    call.tparams = l.tparams;
    Subst copy;
    call.func = copy.func(l.fn);
    for (size_t i = 0; i < call.func.params.size(); ++i) {
        ast::ParamDecl& p = call.func.params[i];
        std::string tp = "__auto" + std::to_string(i);
        if (const AType* a = find_auto(p.ty); a && !a->name.empty())  // `Concept auto x`
            call.func.constraint =
                conj(std::move(call.func.constraint), auto_constraint(*a, tp, p.is_pack, p.span));
        if (!replace_auto(p.ty, tp)) {
            if (p.is_pack) fail("only `auto...` parameter packs are supported in lambdas", p.span);
            continue;
        }
        ast::TemplateParam t;
        t.name = tp;
        t.is_type = true;
        t.is_pack = p.is_pack;
        t.span = p.span;
        call.tparams.push_back(std::move(t));
    }
    if (!call.tparams.empty()) {
        std::ranges::stable_partition(call.tparams, [](const ast::TemplateParam& t) { return !t.is_pack; });
    }
    decl.members.push_back(std::move(call));
    const ClassDecl& d = item->cls;
    owned_.push_back(std::move(item));
    declare_class(d);
    name_closure(id);
    if (declarations_done_) {
        name_class(id);
        check_class_complete(id);
    }
    return id;
}

void Sema::fill_body(const ast::Block* b) {
    auto it = pending_bodies_.find(b);
    if (it == pending_bodies_.end()) return;
    auto fill = std::move(it->second);
    pending_bodies_.erase(it);  // before copying: an error in it should not be repeated
    fill();
}

void Sema::apply_template_member(const Item& item, ClassId inst) {
    const Class& c = classes_[inst];
    const ClassTemplate& ct = class_templates_.at(*c.tmpl);
    if (item.tparams.size() != ct.params->size()) {
        fail("template parameter list does not match `" + *c.tmpl + "`", item.span);
    }
    Subst s;
    for (size_t i = 0; i < item.tparams.size(); ++i) s.b[item.tparams[i].name] = c.targs[i];
    s.inj_from = *c.tmpl;
    s.inj_to = c.c_name;
    auto clone = std::make_unique<Item>(s.item(item));
    clone->class_name = c.c_name;
    const Item& ref = *clone;
    owned_.push_back(std::move(clone));
    declare_item(ref);
}

// ----- Function templates ------------------------------------------------------

FnId Sema::instantiate_function(const std::string& name, size_t index, const std::vector<TemplateValue>& vals,
                                Span span) {
    FuncTemplate& ft = fn_templates_.at(name)[index];
    std::string key = template_key(vals);
    if (auto f = ft.instances.find(key); f != ft.instances.end()) return f->second;
    const std::vector<TemplateParam>& tparams = *ft.params;
    const FuncDecl& tdecl = *ft.decl;

    const FuncDecl* fdp;
    std::string ctx;
    if (auto e = ft.explicit_specs.find(key); e != ft.explicit_specs.end()) {
        fdp = e->second;  // explicit specialization: own body, nothing to substitute
        ctx = "in the specialization `" + template_display(name, vals) + "`";
    } else {
        Subst s;
        for (size_t i = 0; i < vals.size(); ++i) s.b[tparams[i].name] = vals[i];
        ctx = "in the instantiation of `" + template_display(name, vals) + "`";
        auto item = std::make_unique<Item>();
        item->kind = IK::Function;
        try {
            item->func = s.func(tdecl);
        } catch (const CompileError& e) {
            throw with_context(e, ctx);
        }
        fdp = &item->func;
        owned_.push_back(std::move(item));
    }
    const FuncDecl& fd = *fdp;
    Func f;
    f.name = name;
    f.kind = FnKind::Free;
    f.span = fd.span;
    f.const_through_ref = const_through_ref(tdecl.params, tparams, vals);
    f.forwards_lvalue = forwards_lvalue(tdecl.params, tparams, vals);
    try {
        f.params = resolve_params(fd.params);
        int ar = auto_return(fd.ret);
        f.auto_ret = ar != 0;
        f.auto_ref = static_cast<uint8_t>(ar > 1 ? ar - 1 : 0);
        f.ret = f.auto_ret ? Type::void_() : ret_type(fd, f.params);
    } catch (const CompileError& e) {
        throw with_context(e, ctx);
    }
    f.is_deleted = fd.is_deleted;
    f.delete_reason = fd.delete_reason;
    if (!fd.body && !fd.is_deleted) fail("function templates must be defined at their declaration", fd.span);
    if (fd.body) f.body = Body{nullptr, fd.body.get()};
    if (!fd.contracts.empty()) f.contracts = &fd.contracts;
    f.from_template = true;
    f.from_variadic = !tparams.empty() && tparams.back().is_pack;
    f.lazy = true;
    f.inst_depth = instance_depth(span);
    f.context = ctx;
    f.ns = fd.ns;
    f.tmpl_params = &tdecl.params;
    f.tmpl_ret = &tdecl.ret;
    f.tparams = &tparams;
    f.targs = vals;
    FnId id = add_func(std::move(f));
    name_function(id);
    fn_templates_.at(name)[index].instances[key] = id;
    return id;
}

int Sema::instance_depth(Span span) const {
    int d = cx_.fid ? funcs_[*cx_.fid].inst_depth + 1 : 1;
    if (d > kMaxInstantiationDepth) {
        fail("template instantiation is nested too deeply (more than " +
                 std::to_string(kMaxInstantiationDepth) + " levels; endless recursion?)",
             span);
    }
    return d;
}

bool Sema::deduce(const AType& pattern, const Type& arg, const std::set<std::string>& fixed,
                  std::map<std::string, TemplateValue>& b, bool top) const {
    switch (pattern.kind) {
        case AType::TParam: {
            Type a = arg;
            if (top && a.is(TypeKind::Array)) a = Type::ptr(a.elem(), false);
            // `void` only inside (`Box<void>`, `void*`: `T = void`)
            // `nullptr`: `T = std::nullptr_t`
            if ((top && a.is_void()) || a.is(TypeKind::Ostream)) return false;
            if (top && a.is(TypeKind::Func)) return false;  // an overloaded function: which one?
            if (fixed.count(pattern.name)) return true;  // given explicitly: no deduction
            auto it = b.find(pattern.name);
            if (it != b.end()) return it->second.is_type && it->second.type == a;
            b[pattern.name] = TemplateValue{true, a, 0, false, {}};
            return true;
        }
        case AType::Ref: return deduce(*pattern.inner, arg, fixed, b, false);
        case AType::Ptr: {
            Type a = arg.is(TypeKind::Array) ? Type::ptr(arg.elem(), false) : arg;
            if (!a.is(TypeKind::Ptr)) return !mentions_tparam(pattern);
            if (!deduce(*pattern.inner, a.elem(), fixed, b, false)) return false;
            // `T*` from `const int*`: `T` is `const int`
            if (a.konst && pattern.inner->kind == AType::TParam && !pattern.inner->konst &&
                !fixed.count(pattern.inner->name))
                if (auto it = b.find(pattern.inner->name); it != b.end() && it->second.is_type)
                    it->second.konst = true;
            return true;
        }
        case AType::Func: {  // `R (*f)(A)`: the result and the parameters of a function type
            if (!arg.is(TypeKind::Func)) return !mentions_tparam(pattern);
            if (!deduce(*pattern.inner, *arg.inner, fixed, b, false)) return false;
            const std::vector<Type>& ps = *arg.params;
            size_t i = 0;
            for (const TemplateArg& ta : pattern.targs) {
                if (!ta.is_type) return false;
                if (ta.pack_expand && ta.type.kind == AType::TParam) {  // `R (*)(Args...)`: the rest
                    if (fixed.count(ta.type.name)) return true;
                    TemplateValue pack;
                    pack.is_pack = true;
                    for (; i < ps.size(); ++i) pack.elems.push_back(TemplateValue{true, ps[i], 0, false, {}});
                    b[ta.type.name] = pack;
                    return true;
                }
                if (i >= ps.size()) return false;
                // a reference parameter matches a reference (`const T&` from `const string&`)
                bool refs = ta.type.kind == AType::Ref && ps[i].is(TypeKind::Ref);
                if (!deduce(refs ? *ta.type.inner : ta.type, refs ? ps[i].elem() : ps[i], fixed, b, false))
                    return false;
                ++i;
            }
            return i == ps.size();
        }
        case AType::MemberPtr: {  // `T C::*`, `R (C::*)(Args...) const`: the class and the member's type
            if (!arg.is_member_ptr()) return !mentions_tparam(pattern);
            if (arg.is_method_ptr() && pattern.konst != arg.konst) return false;
            return deduce(pattern.targs.at(0).type, Type::class_(arg.cls), fixed, b, false) &&
                   deduce(*pattern.inner, *arg.inner, fixed, b, false);
        }
        case AType::Array: {  // `T (&a)[N]`: element type and length of the array
            if (!arg.is(TypeKind::Array)) return !mentions_tparam(pattern);
            if (!pattern.len_param.empty() && !fixed.count(pattern.len_param)) {
                int64_t n = static_cast<int64_t>(arg.len);
                auto it = b.find(pattern.len_param);
                if (it != b.end() && (it->second.is_type || it->second.value != n)) return false;
                b[pattern.len_param] = TemplateValue{false, Type{}, n, false, {}};
            }
            return deduce(*pattern.inner, arg.elem(), fixed, b, false);
        }
        case AType::TemplateId: {
            if (!arg.is_class()) return !mentions_tparam(pattern);
            const Class& c = classes_[arg.cls];
            if (!c.tmpl || *c.tmpl != pattern.name) return !mentions_tparam(pattern);
            std::vector<TemplateValue> cargs = flatten(c.targs);
            for (size_t i = 0; i < pattern.targs.size() && i < cargs.size(); ++i) {
                const TemplateArg& ta = pattern.targs[i];
                if (ta.pack_expand && ta.is_type && ta.type.kind == AType::TParam) {
                    if (fixed.count(ta.type.name)) return true;
                    TemplateValue pack;  // `Tuple<Ts...>`: all remaining arguments
                    pack.is_pack = true;
                    pack.elems.assign(cargs.begin() + static_cast<long>(i), cargs.end());
                    b[ta.type.name] = pack;
                    return true;
                }
                if (ta.pack_expand && !ta.is_type && ta.value && ta.value->kind == EK::Name) {
                    if (fixed.count(ta.value->s1)) return true;
                    TemplateValue pack;  // `extents<I, E...>`: the remaining values
                    pack.is_pack = true;
                    pack.is_type = false;
                    pack.elems.assign(cargs.begin() + static_cast<long>(i), cargs.end());
                    b[ta.value->s1] = pack;
                    return true;
                }
                if (ta.is_type) {
                    if (!cargs[i].is_type || !deduce(ta.type, cargs[i].type, fixed, b, false)) return false;
                    // `span<T>` from `span<const int>`: `T` is `const int`
                    if (cargs[i].konst && ta.type.kind == AType::TParam && !ta.type.konst &&
                        !fixed.count(ta.type.name))
                        if (auto it = b.find(ta.type.name); it != b.end() && it->second.is_type)
                            it->second.konst = true;
                } else if (ta.value->kind == EK::Name && !fixed.count(ta.value->s1)) {
                    auto it = b.find(ta.value->s1);
                    if (it != b.end() && (it->second.is_type || it->second.value != cargs[i].value)) return false;
                    b[ta.value->s1] = TemplateValue{false, cargs[i].type, cargs[i].value, false, {}};
                }
            }
            return true;
        }
        default: return true;
    }
}

std::optional<std::vector<TemplateValue>> Sema::deduce_args(
    const std::vector<ParamDecl>& fparams, const std::vector<TemplateParam>& params, bool has_targs,
    const std::vector<TemplateArg>& targs, const std::vector<TExprP>& args, Span span, bool forwarding) {
    std::map<std::string, TemplateValue> b;
    std::set<std::string> fixed;
    bool ok = true;
    bool variadic = !params.empty() && params.back().is_pack;
    if (has_targs) {
        if (targs.size() > params.size() && !variadic) return std::nullopt;
        for (size_t i = 0; i < targs.size() && ok; ++i) {
            if (params[std::min(i, params.size() - 1)].is_pack && i >= params.size() - 1) {
                // remaining explicit arguments belong to the pack
                const TemplateParam& pp = params.back();
                TemplateValue pack;
                pack.is_pack = true;
                pack.is_type = pp.is_type;
                for (size_t j = i; j < targs.size() && ok; ++j) {
                    if (targs[j].is_type != pp.is_type) ok = false;
                    else if (pp.is_type) pack.elems.push_back(TemplateValue{true, resolve_type(targs[j].type, span), 0, false, {}});
                    else
                        pack.elems.push_back(
                            TemplateValue{false, value_type(pp), const_value(*targs[j].value), false, {}});
                }
                b[pp.name] = pack;
                fixed.insert(pp.name);
                break;
            }
            if (targs[i].is_type != params[i].is_type) {
                ok = false;
            } else if (targs[i].is_type) {
                b[params[i].name] = TemplateValue{true, resolve_type(targs[i].type, span), 0, false,
                                                  {},   atype_const(targs[i].type)};
            } else {
                b[params[i].name] =
                    TemplateValue{false, value_type(params[i], b), const_value(*targs[i].value), false, {}};
            }
            fixed.insert(params[i].name);
        }
    }
    bool fn_pack = !fparams.empty() && fparams.back().is_pack;
    size_t fixed_n = fn_pack ? fparams.size() - 1 : fparams.size();
    if (args.size() > fparams.size() && !fn_pack) return std::nullopt;
    // too few arguments: the candidate does not fit (before its return type is instantiated:
    // `take(3)` against `take(const R& r, long n)`)
    for (size_t i = args.size(); i < fixed_n; ++i)
        if (!fparams[i].def) return std::nullopt;
    // `T&` from a `const` lvalue: `T` is `const X` (C++), so the parameter is `const X&`
    auto const_lvalue = [&](const AType& pat, const TExprP& arg, std::map<std::string, TemplateValue>& m) {
        if (pat.kind != AType::Ref || pat.rvalue || pat.konst || !pat.inner ||
            pat.inner->kind != AType::TParam)
            return;
        if (!arg->lvalue || !arg->konst || fixed.count(pat.inner->name)) return;
        if (auto it = m.find(pat.inner->name); it != m.end() && it->second.is_type) it->second.konst = true;
    };
    // `T (&)[N]` from a `const` array: `T` is `const X`
    auto const_array = [&](const AType& pat, const TExprP& arg, std::map<std::string, TemplateValue>& m) {
        if (pat.kind != AType::Ref || !pat.inner || pat.inner->kind != AType::Array || !pat.inner->inner)
            return;
        const AType& el = *pat.inner->inner;
        if (el.kind != AType::TParam || el.konst || fixed.count(el.name)) return;
        if (!arg->konst && !(arg->ty.is(TypeKind::Array) && arg->ty.konst)) return;
        if (auto it = m.find(el.name); it != m.end() && it->second.is_type) it->second.konst = true;
    };
    // `T&&` (a forwarding reference) from an lvalue of type `A`: `T` is `A&` (C++), so the
    // parameter is `A&` (reference collapsing); from an rvalue `T` is `A`
    auto deduce_param = [&](const AType& pat, const TExprP& arg, std::map<std::string, TemplateValue>& m) {
        // `f({1, 2, 3})` for `initializer_list<T>`: `T` from the elements (they must agree)
        if (arg->kind == TKind::BraceArgs && pat.kind == AType::TemplateId && pat.targs.size() == 1 &&
            pat.targs[0].is_type &&
            (pat.name == "initializer_list" || pat.name.ends_with("::initializer_list"))) {
            if (arg->args.empty()) return false;
            for (const TArg& x : arg->args)
                if (!deduce(pat.targs[0].type, x.e->ty, fixed, m, true)) return false;
            return true;
        }
        // `{}` or `{a, b}` otherwise is no context for deduction (C++): a parameter `C comp` takes
        // its type from elsewhere or from its default (`ranges::sort(v, {}, &P::age)`)
        if (arg->kind == TKind::BraceArgs) return true;
        if (forwarding && is_forwarding_ref(pat) && !fixed.count(pat.inner->name) && arg->lvalue &&
            !arg->xvalue && !arg->ty.is(TypeKind::Array) && !arg->ty.is(TypeKind::Ref) &&
            !arg->ty.is(TypeKind::Ostream) && !arg->ty.is(TypeKind::Func) && !arg->ty.is_void())
            return deduce(*pat.inner, Type::ref(arg->ty, arg->konst), fixed, m, false);
        return deduce(pat, arg->ty, fixed, m, true);
    };
    for (size_t i = 0; i < args.size() && i < fixed_n && ok; ++i) {
        ok = deduce_param(fparams[i].ty, args[i], b);
        if (ok) const_lvalue(fparams[i].ty, args[i], b);
        if (ok) const_array(fparams[i].ty, args[i], b);
    }
    if (ok && fn_pack) {
        // `Ts... args`: every further argument yields one element of the pack
        std::set<std::string> used;
        Subst::names_in(fparams.back().ty, used);
        std::string pn;
        for (const auto& p : params)
            if (p.is_pack && used.count(p.name)) pn = p.name;
        if (pn.empty()) {
            ok = false;
        } else if (!fixed.count(pn)) {
            TemplateValue pack;
            pack.is_pack = true;
            for (size_t i = fixed_n; i < args.size() && ok; ++i) {
                std::map<std::string, TemplateValue> tmp = b;
                tmp.erase(pn);
                ok = deduce_param(fparams.back().ty, args[i], tmp) && tmp.count(pn);
                if (!ok) break;
                const_lvalue(fparams.back().ty, args[i], tmp);
                pack.elems.push_back(tmp[pn]);
                for (const auto& [kk, v] : tmp)
                    if (kk != pn) b[kk] = v;
            }
            b[pn] = pack;
        }
    }
    if (!ok) return std::nullopt;
    std::vector<TemplateValue> vals;
    Subst s;
    s.b = b;
    for (const auto& p : params) {
        auto f = b.find(p.name);
        if (f != b.end()) {
            vals.push_back(f->second);
        } else if (p.is_pack) {
            TemplateValue empty;  // a pack that was not deduced is empty
            empty.is_pack = true;
            empty.is_type = p.is_type;
            vals.push_back(empty);
        } else if (p.def) {
            TemplateArg d = s.targs({*p.def})[0];
            TemplateValue v;
            v.is_type = p.is_type;
            if (p.is_type) v.type = resolve_type(d.type, span);
            else {
                // `std::enable_if_t<cond, int> = 0`: resolving the type checks the condition (SFINAE)
                if (p.value_type.kind == AType::TypeOp) resolve_type(s.type(p.value_type), span);
                v.value = const_value(*d.value);
                v.type = value_type(p);
            }
            vals.push_back(v);
        } else {
            ok = false;
            break;
        }
        s.b[p.name] = vals.back();
    }
    if (!ok) return std::nullopt;
    return vals;
}

std::vector<FnId> Sema::template_candidates(const std::string& name, bool has_targs,
                                            const std::vector<TemplateArg>& targs, const std::vector<TExprP>& args,
                                            Span span) {
    std::vector<FnId> out;
    auto it = fn_templates_.find(name);
    if (it == fn_templates_.end()) return out;
    for (size_t k = 0; k < it->second.size(); ++k) {
        const FuncTemplate ft = it->second[k];
        // SFINAE: a failed substitution (e.g. `enable_if_t<false>`) drops the candidate
        std::optional<std::vector<TemplateValue>> vals;
        size_t hard = failed_instances_;
        try {
            vals = deduce_args(ft.decl->params, *ft.params, has_targs, targs, args, span);
        } catch (const CompileError&) {
            rethrow_hard(hard);
            vals.reset();
        }
        if (vals && !signature_ok(*ft.decl, *ft.params, *vals, template_display(name, *vals))) vals.reset();
        if (vals) {
            if (!constraint_ok(ft.decl->constraint.get(), *ft.params, *vals, template_display(name, *vals),
                               span, &ft.decl->params))
                continue;
            FnId f = instantiate_function(name, k, *vals, span);
            funcs_[f].constraint_atoms = constraint_atoms(ft.decl->constraint.get(), *ft.params, *vals);
            out.push_back(f);
        }
    }
    return out;
}

// ----- Constraints (concepts and `requires`) ------------------------------------------

namespace {

/// Bindings of template parameters to values (a pack takes the remaining values).
Subst bind_params(const std::vector<TemplateParam>& params, const std::vector<TemplateValue>& vals) {
    Subst s;
    for (size_t i = 0; i < params.size(); ++i) {
        if (params[i].is_pack && !(i < vals.size() && vals[i].is_pack)) {
            TemplateValue pack;
            pack.is_pack = true;
            pack.is_type = params[i].is_type;
            for (size_t j = i; j < vals.size(); ++j) pack.elems.push_back(vals[j]);
            s.b[params[i].name] = pack;
            break;
        }
        if (i < vals.size()) s.b[params[i].name] = vals[i];
    }
    return s;
}

/// Restores the context after a tentative check (expressions of a requires expression
/// or `decltype`: their code is not used).
struct SavedCtx {
    Ctx& ref;
    Ctx saved;
    explicit SavedCtx(Ctx& c) : ref(c), saved(c) {}
    ~SavedCtx() { ref = std::move(saved); }
};

}  // namespace

Type Sema::member_type(ClassId c, const std::string& name, Span span) {
    const Class& k = classes_[c];
    // in the class: `using type = ratio<num, den>;` uses its static members
    SavedCtx saved(cx_);
    cx_.cls = c;
    cx_.has_this = false;
    // names in the alias are those of the class's namespace (`decltype(__declval<F>()...)` in
    // `std::ranges`, used from the global namespace)
    enter_ns(k.ns, span);
    if (k.spec_decl) {  // a specialization: its own `using name = ...;` with its own parameters
        if (auto a = k.spec_decl->member_aliases.find(name); a != k.spec_decl->member_aliases.end()) {
            Subst s;
            s.b = k.spec_bindings;
            return resolve_type(s.type(a->second), span);
        }
    }
    std::string owner = k.tmpl ? *k.tmpl : k.key;
    auto it = member_types_ ? member_types_->find(owner + "::" + name) : decltype(member_types_->end()){};
    if (!member_types_ || it == member_types_->end()) {
        // inherited: `flat_map<K, V>::mapped_type` of its base class
        const auto bases = direct_bases(c);
        for (size_t i = 0; i < bases.size(); ++i) {
            ClassId b = bases[i].second;
            if (auto n = class_ids_.find(classes_[b].key + "::" + name); n != class_ids_.end())
                return Type::class_(n->second);
            if (i + 1 == bases.size()) return member_type(b, name, span);
            try {  // a further base may have it
                return member_type(b, name, span);
            } catch (const CompileError&) {
            }
        }
        fail("`" + k.name + "` has no member type `" + name + "`", span);
    }
    if (!k.tmpl) return resolve_type(it->second, span);
    const ClassTemplate& ct = class_templates_.at(*k.tmpl);
    // the primary template's own alias (a partial specialization's `using type = T;` has other names)
    const AType* ty = &it->second;
    if (!k.spec_decl)
        if (auto a = ct.decl->member_aliases.find(name); a != ct.decl->member_aliases.end()) ty = &a->second;
    return resolve_type(bind_params(*ct.params, k.targs).type(*ty), span);
}

TExprP Sema::var_template_object(const std::string& name, const std::vector<TemplateArg>& targs, Span span) {
    auto it = var_templates_.find(name);
    if (it == var_templates_.end()) return nullptr;
    const Item& item = *it->second.item;
    std::vector<TemplateValue> vals = template_values(item.tparams, targs, span, name, true);
    std::string key = name + "<" + template_key(vals) + ">";
    auto known = var_template_objects_.find(key);
    if (known == var_template_objects_.end()) {
        SavedCtx saved(cx_);
        cx_ = Ctx{};
        enter_ns(it->second.ns, item.span);
        Subst s = bind_params(item.tparams, vals);
        Type ty;
        try {
            ty = resolve_type(s.type(item.ty), item.span);
            if (!ty.is_class()) return nullptr;  // a number: `var_template_value`
            require_complete(ty, item.span);
            require_concrete(ty.cls, item.span);
        } catch (const CompileError& e) {
            throw with_context(e, "in `" + template_display(name, vals) + "`");
        }
        // in the namespace of the template (`ns_of` of the name), without `::` in the arguments
        std::string gname = name + "<" + std::to_string(var_template_objects_.size()) + ">";
        const ast::Init& init = var_template_inits_.emplace_back(s.init(item.init));
        GlobalVar g{mangled_data(name, std::nullopt, item.span, &vals),
                    ty,
                    item.ty.konst,
                    &init,
                    item.span,
                    definitions_++};
        globals_[gname] = g;
        global_order_.push_back(gname);
        known = var_template_objects_.emplace(key, gname).first;
    }
    GlobalVar& g = globals_.at(known->second);
    g.used = true;
    auto v = mk_lv(TKind::Var, g.ty, g.konst);
    v->s = g.c_name;
    return v;
}

std::pair<Type, ConstNum> Sema::var_template_value(const std::string& name,
                                                   const std::vector<TemplateArg>& targs, Span span) {
    auto it = var_templates_.find(name);
    if (it == var_templates_.end()) fail("unknown variable template `" + name + "`", span);
    const Item& item = *it->second.item;
    std::vector<TemplateValue> vals = template_values(item.tparams, targs, span, name, true);
    std::string key = name + "<" + template_key(vals) + ">";
    if (auto c = var_template_cache_.find(key); c != var_template_cache_.end()) return c->second;
    SavedCtx saved(cx_);
    cx_ = Ctx{};
    enter_ns(it->second.ns, item.span);
    Subst s = bind_params(item.tparams, vals);
    std::pair<Type, ConstNum> r;
    try {
        r.first = resolve_type(s.type(item.ty), item.span);
        if (!r.first.is_arith()) fail("variable templates must have a number type (or `bool`)", item.span);
        const ast::Expr* init = item.init.expr               ? item.init.expr.get()
                                : item.init.list.size() == 1 ? item.init.list[0].get()
                                                             : nullptr;
        if (!init) fail("a variable template needs one initial value", item.span);
        r.second = const_convert(const_num(*s.expr(*init)), r.first);
    } catch (const CompileError& e) {
        throw with_context(e, "in `" + template_display(name, vals) + "`");
    }
    var_template_cache_[key] = r;
    return r;
}

Type Sema::type_op(const AType& t, Span span) {
    const std::string& n = t.name;
    const std::string shown = n.substr(2);  // `__make_unsigned` → `make_unsigned`
    auto type_arg = [&](size_t i) {
        if (i >= t.targs.size() || !t.targs[i].is_type) fail("`" + shown + "`: type argument expected", span);
        return resolve_type(t.targs[i].type, span);
    };
    auto value_arg = [&](size_t i) {
        if (i >= t.targs.size() || t.targs[i].is_type) fail("`" + shown + "`: constant expected", span);
        return const_value(*t.targs[i].value);
    };
    auto prim_kind = [&](const Type& x, bool want_unsigned) {
        if (!x.is_integer() || x.is_prim(Prim::Bool)) fail("`" + shown + "` needs an integer type", span);
        static const std::pair<Prim, Prim> pairs[] = {
            {Prim::SChar, Prim::UChar}, {Prim::Char, Prim::UChar}, {Prim::Short, Prim::UShort},
            {Prim::Int, Prim::UInt},    {Prim::Long, Prim::ULong}, {Prim::LLong, Prim::ULLong},
        };
        Prim p = x.is_enum() ? x.underlying().prim : x.prim;
        for (const auto& [s, u] : pairs)
            if (p == s || p == u) return Type::of(want_unsigned ? u : (s == Prim::Char ? Prim::SChar : s));
        return Type::of(p);
    };
    if (n == "__conditional") return value_arg(0) ? type_arg(1) : type_arg(2);
    if (n == "__enable_if") {
        if (!value_arg(0)) fail("`enable_if`: the condition is false", span);
        return t.targs.size() > 1 ? type_arg(1) : Type::void_();
    }
    if (n == "__common_type") {
        Type a = type_arg(0).unref(), b = type_arg(1).unref();
        if (a == b) return a;
        if (a.is_arith() && b.is_arith())
            return Type::of(common(a.is_enum() ? a.underlying().prim : a.prim,
                                   b.is_enum() ? b.underlying().prim : b.prim));
        if (a.is(TypeKind::NullPtr) && b.is(TypeKind::Ptr)) return b;
        if (b.is(TypeKind::NullPtr) && a.is(TypeKind::Ptr)) return a;
        fail("`common_type` of `" + type_name(a) + "` and `" + type_name(b) + "` is not supported", span);
    }
    Type x = type_arg(0);
    if (n == "__remove_reference" || n == "__remove_cvref") return x.unref();
    if (n == "__remove_cv" || n == "__remove_const" || n == "__remove_volatile" || n == "__add_const")
        return x;
    if (n == "__remove_pointer") return x.is(TypeKind::Ptr) ? x.elem() : x;
    if (n == "__remove_extent") return x.is(TypeKind::Array) ? x.elem() : x;
    if (n == "__add_pointer") return Type::ptr(x.unref(), x.is(TypeKind::Ref) && x.konst);
    if (n == "__add_lvalue_reference") {
        if (x.is_void()) return x;
        return x.is(TypeKind::Ref) ? Type::ref(x.elem(), x.konst) : Type::ref(x, false);
    }
    if (n == "__add_rvalue_reference") {
        if (x.is_void() || x.is(TypeKind::Ref)) return x;
        return Type::rref(x, false);
    }
    if (n == "__decay") {
        Type u = x.unref();
        if (u.is(TypeKind::Array)) return Type::ptr(u.elem(), false);
        return u;
    }
    if (n == "__make_signed") return prim_kind(x, false);
    if (n == "__make_unsigned") return prim_kind(x, true);
    if (n == "__underlying_type") {
        if (!x.is_enum()) fail("`underlying_type` needs an enum", span);
        return x.underlying();
    }
    fail("unknown type operator `" + n + "`", span);
}

bool Sema::signature_ok(const FuncDecl& fd, const std::vector<TemplateParam>& params,
                        const std::vector<TemplateValue>& vals, const std::string& what) {
    size_t hard = failed_instances_;
    try {
        Subst s = bind_params(params, vals);
        FuncDecl sig;
        sig.params = s.params(fd.params);
        sig.ret = s.type(fd.ret);
        sig.span = fd.span;
        std::vector<Param> ps = resolve_params(sig.params);
        if (auto_return(sig.ret) == 0) ret_type(sig, ps);
        return true;
    } catch (const CompileError& e) {
        rethrow_hard(hard);
        constraint_failure_ = "`" + what + "` is not possible: " + e.msg();
        return false;
    }
}

bool Sema::constraint_ok(const Expr* c, const std::vector<TemplateParam>& params,
                         const std::vector<TemplateValue>& vals, const std::string& what, Span span,
                         const std::vector<ParamDecl>* fparams, std::optional<ClassId> cls) {
    (void)span;
    if (!c) return true;
    bool ok = false;
    size_t hard = failed_instances_;
    try {
        Subst s = bind_params(params, vals);
        SavedCtx saved(cx_);
        // a member template: `requires(sizeof...(I) == rank())` sees the class's static members
        if (cls) cx_.cls = cls;
        if (fparams) {  // a trailing `requires` may use the function's parameters (unevaluated)
            cx_.scopes.emplace_back();
            for (const auto& p : resolve_params(s.params(*fparams))) {
                if (!p.name) continue;
                if (p.ty.is(TypeKind::Ref))
                    declare_local(*p.name, p.ty.elem(), p.ty.konst, LocalMode::Deref, p.span, true,
                                  p.ty.rvalue);
                else
                    declare_local(*p.name, p.ty, p.konst,
                                  p.ty.is_class() ? LocalMode::Deref : LocalMode::Direct, p.span);
            }
        }
        ExprP e = s.expr(*c);
        ok = eval_constraint(*e);
    } catch (const CompileError&) {
        rethrow_hard(hard);
        ok = false;  // substitution failure: not satisfied
    }
    if (!ok) constraint_failure_ = "the constraints of `" + what + "` are not satisfied";
    return ok;
}

bool Sema::eval_constraint(const Expr& e) {
    if (e.kind == EK::Binary && (e.bop == BinOp::And || e.bop == BinOp::Or)) {
        bool l = eval_constraint(*e.a);
        if (e.bop == BinOp::And ? !l : l) return l;  // short-circuit: the rest is not checked
        return eval_constraint(*e.b);
    }
    if (e.kind == EK::ConceptId) return concept_satisfied(e.s1, e.targs, e.span);
    size_t hard = failed_instances_;
    try {
        return const_value(e) != 0;
    } catch (const CompileError&) {
        rethrow_hard(hard);
        return false;
    }
}

bool Sema::concept_satisfied(const std::string& name, const std::vector<TemplateArg>& targs, Span span) {
    std::vector<TemplateValue> vals;
    size_t hard = failed_instances_;
    try {
        for (const auto& a : targs) {
            if (a.is_type)
                vals.push_back(TemplateValue{true, resolve_type(a.type, span), 0, false, {}});
            else
                vals.push_back(TemplateValue{false, Type::of(Prim::Long), const_value(*a.value), false, {}});
        }
    } catch (const CompileError&) {
        rethrow_hard(hard);
        return false;  // e.g. `typename T::value_type` of a T without it
    }
    return concept_satisfied(name, vals, span);
}

bool Sema::concept_satisfied(const std::string& name, const std::vector<TemplateValue>& vals, Span span) {
    auto it = concepts_.find(name);
    if (it == concepts_.end()) fail("unknown concept `" + name + "`", span);
    const ConceptInfo& ci = it->second;
    size_t fixed = ci.params->size() - (!ci.params->empty() && ci.params->back().is_pack ? 1 : 0);
    if (vals.size() < fixed || (vals.size() > ci.params->size() && fixed == ci.params->size()))
        fail("wrong number of arguments for the concept `" + name + "`", span);
    std::string key = name + "<" + template_key(vals) + ">";
    if (auto c = concept_cache_.find(key); c != concept_cache_.end()) return c->second;
    if (constraint_depth_ > 64) fail("the concept `" + name + "` refers to itself", span);
    ++constraint_depth_;
    struct Depth {
        int& d;
        ~Depth() { --d; }
    } depth{constraint_depth_};
    SavedCtx saved(cx_);
    cx_ = Ctx{};
    enter_ns(ci.ns, ci.span);
    bool ok;
    size_t hard = failed_instances_;
    try {
        ExprP e = bind_params(*ci.params, vals).expr(*ci.body);
        ok = eval_constraint(*e);
    } catch (const CompileError&) {
        rethrow_hard(hard);
        ok = false;
    }
    concept_cache_[key] = ok;
    return ok;
}

bool Sema::requires_satisfied(const ast::RequiresExpr& r) {
    // its own parameters in a new scope; names around it stay visible (the parameters of a
    // function in its trailing `requires`)
    SavedCtx saved(cx_);
    cx_.scopes.emplace_back();
    size_t hard = failed_instances_;
    try {
        for (const auto& p : resolve_params(r.params)) {
            if (!p.name) continue;
            if (p.ty.is(TypeKind::Ref))
                declare_local(*p.name, p.ty.elem(), p.ty.konst, LocalMode::Deref, p.span, true, p.ty.rvalue);
            else
                declare_local(*p.name, p.ty, p.konst, p.ty.is_class() ? LocalMode::Deref : LocalMode::Direct,
                              p.span);
        }
    } catch (const CompileError&) {
        rethrow_hard(hard);
        return false;
    }
    for (const auto& q : r.reqs) {
        try {
            switch (q.kind) {
                case Requirement::Simple: expr(*q.expr); break;
                case Requirement::Type: resolve_type(q.type, q.span); break;
                case Requirement::Nested:
                    if (!eval_constraint(*q.expr)) return false;
                    break;
                case Requirement::Compound: {
                    TExprP v = expr(*q.expr);
                    if (q.concept_name.empty()) break;
                    // the type is `decltype((expr))`
                    Type t = v->xvalue   ? Type::rref(v->ty, v->konst)
                             : v->lvalue ? Type::ref(v->ty, v->konst)
                                         : v->ty;
                    std::vector<TemplateValue> vals{TemplateValue{true, t, 0, false, {}}};
                    for (const auto& a : q.concept_args) {
                        if (a.is_type)
                            vals.push_back(TemplateValue{true, resolve_type(a.type, q.span), 0, false, {}});
                        else
                            vals.push_back(
                                TemplateValue{false, Type::of(Prim::Long), const_value(*a.value), false, {}});
                    }
                    if (!concept_satisfied(q.concept_name, vals, q.span)) return false;
                    break;
                }
            }
        } catch (const CompileError&) {
            rethrow_hard(hard);
            return false;
        }
    }
    return true;
}

/// Built-in type traits for `<concepts>` (`__is_same(T, U)`, ...).
bool Sema::trait_value(const Expr& e) {
    std::vector<Type> ts;
    for (const auto& a : e.targs) ts.push_back(resolve_type(a.type, e.span));
    auto want = [&](size_t n) {
        if (ts.size() != n) fail("`" + e.s1 + "` takes " + std::to_string(n) + " type(s)", e.span);
    };
    const std::string& n = e.s1;
    auto is_unsigned = [](const Type& t) {
        switch (t.prim) {
            case Prim::Bool:
            case Prim::UChar:
            case Prim::UShort:
            case Prim::UInt:
            case Prim::ULong:
            case Prim::ULLong: return true;
            default: return false;
        }
    };
    if (n == "__is_same") {
        want(2);
        return ts[0] == ts[1] && ts[0].konst == ts[1].konst;
    }
    if (n == "__is_base_of") {
        want(2);
        if (!ts[0].is_class() || !ts[1].is_class()) return false;
        return ts[1].cls == ts[0].cls || is_derived(ts[1].cls, ts[0].cls);
    }
    if (n == "__is_convertible") {
        want(2);
        if (ts[0].is_void() || ts[1].is_void()) return ts[0].is_void() && ts[1].is_void();
        auto v = mk(TKind::Lit, ts[0].unref());
        v->lvalue = ts[0].is(TypeKind::Ref) && !ts[0].rvalue;
        v->konst = ts[0].is(TypeKind::Ref) && ts[0].konst;
        if (rank(v, ts[1])) return true;
        return ts[1].unref().is_class() && !v->ty.is_class() &&
               converting_ctor(v, ts[1].unref().cls).has_value();
    }
    want(1);
    const Type& t = ts[0];
    const Type& u = t.unref();
    if (n == "__is_integral") return u.is_integer() && !u.is_enum();
    if (n == "__is_floating_point") return u.is_arith() && !u.is_integer();
    if (n == "__is_arithmetic") return u.is_arith() && !u.is_enum();
    if (n == "__is_signed") return u.is_arith() && !u.is_enum() && !is_unsigned(u);
    if (n == "__is_unsigned") return u.is_integer() && !u.is_enum() && is_unsigned(u);
    if (n == "__is_class") return t.is_class();
    if (n == "__is_void") return t.is_void();
    if (n == "__is_null_pointer") return t.is(TypeKind::NullPtr);
    if (n == "__is_array") return t.is(TypeKind::Array);
    if (n == "__is_lvalue_reference") return t.is(TypeKind::Ref) && !t.rvalue;
    if (n == "__is_rvalue_reference") return t.is(TypeKind::Ref) && t.rvalue;
    if (n == "__is_fundamental")
        return t.is_void() || t.is(TypeKind::NullPtr) || (t.is_arith() && !t.is_enum());
    if (n == "__is_scalar")
        return t.is_arith() || t.is(TypeKind::Ptr) || t.is(TypeKind::NullPtr) || t.is_member_ptr();
    if (n == "__is_member_pointer") return t.is_member_ptr();
    if (n == "__is_member_object_pointer") return t.is_member_ptr() && !t.is_method_ptr();
    if (n == "__is_member_function_pointer") return t.is_method_ptr();
    if (n == "__is_object") return !t.is_void() && !t.is(TypeKind::Ref) && !t.is(TypeKind::Func);
    if (n == "__is_polymorphic") return t.is_class() && classes_[t.cls].polymorphic;
    if (n == "__is_abstract") return t.is_class() && classes_[t.cls].is_abstract;
    if (n == "__is_enum") return t.is_enum();
    if (n == "__is_pointer") return t.is(TypeKind::Ptr);
    if (n == "__is_reference") return t.is(TypeKind::Ref);
    if (n == "__is_trivially_copyable") {  // numbers, pointers, and classes copied byte by byte
        Type b = u;
        while (b.is(TypeKind::Array)) b = b.elem();
        if (t.is(TypeKind::Ref) || b.is_void()) return false;
        if (!b.is_class()) return true;
        require_complete(b, e.span);
        const Class& k = classes_[b.cls];
        return k.trivial_copy && k.trivial_assign && k.trivial_dtor;
    }
    if (n == "__is_nothrow_move_constructible") return nothrow_move(t, e.span);
    if (n == "__is_copy_constructible") {
        Type b = t;
        while (b.is(TypeKind::Array)) b = b.elem();
        if (t.is(TypeKind::Ref)) return !t.rvalue;
        if (!b.is_class()) return !b.is_void() && !b.is(TypeKind::Func);
        require_complete(b, e.span);
        const Class& k = classes_[b.cls];
        return k.copy_ctor && !funcs_[*k.copy_ctor].is_deleted;
    }
    if (n == "__is_default_constructible") {
        if (!t.is_class()) return !t.is(TypeKind::Ref) && !t.is_void();
        for (FnId f : classes_[t.cls].ctors)
            if (std::ranges::all_of(funcs_[f].params, [](const Param& p) { return p.def != nullptr; }) &&
                !funcs_[f].is_deleted)
                return !classes_[t.cls].is_abstract;
        return false;
    }
    fail("unknown type trait `" + n + "`", e.span);
}

bool Sema::nothrow_move(const Type& t, Span sp) {
    if (t.is(TypeKind::Ref)) return true;
    if (t.is(TypeKind::Array)) return nothrow_move(t.elem(), sp);
    if (!t.is_class()) return !t.is_void() && !t.is(TypeKind::Func);
    require_complete(t, sp);
    const Class& k = classes_[t.cls];
    std::optional<FnId> c = k.move_ctor ? k.move_ctor : k.copy_ctor;
    if (!c || funcs_[*c].is_deleted) return false;
    const Func& f = funcs_[*c];
    if (f.noexcept_spec == 1) return true;
    if (f.noexcept_spec == 0) return false;
    if (!f.implicit && !(f.noexcept_spec == 2 || in_library(f.span))) return false;
    // implicit (or `= default`), or of the library: as its bases and fields
    for (ClassId b : k.decl_bases)
        if (!nothrow_move(Type::class_(b), sp)) return false;
    for (const auto& fl : k.fields)
        if (!fl.is_ref && !nothrow_move(fl.ty, sp)) return false;
    return true;
}

/// Normal form of a constraint for the choice between overloads: the conjunction of its
/// atoms, with concepts expanded. An atom of a concept is identified by its place in the
/// concept and the arguments; other atoms by their place in the template.
void Sema::atoms_of(const Expr& e, const void* sub, const std::string& key, std::set<std::string>& out) {
    const Subst& s = *static_cast<const Subst*>(sub);
    if (e.kind == EK::Binary && e.bop == BinOp::And) {
        atoms_of(*e.a, sub, key, out);
        atoms_of(*e.b, sub, key, out);
        return;
    }
    if (e.kind == EK::ConceptId) {
        size_t hard = failed_instances_;
        try {
            std::vector<TemplateValue> vals;
            for (const auto& a : s.targs(e.targs)) {
                if (!a.is_type) throw CompileError("", e.span);
                vals.push_back(TemplateValue{true, resolve_type(a.type, e.span), 0, false, {}});
            }
            const ConceptInfo& ci = concepts_.at(e.s1);
            Subst inner = bind_params(*ci.params, vals);
            atoms_of(*ci.body, &inner, e.s1 + "<" + template_key(vals) + ">", out);
            return;
        } catch (const CompileError&) {
            rethrow_hard(hard);
        } catch (const std::out_of_range&) {
        }
    }
    char addr[32];
    std::snprintf(addr, sizeof addr, "%p", static_cast<const void*>(&e));
    out.insert(std::string(addr) + "@" + key);
}

std::set<std::string> Sema::constraint_atoms(const Expr* c, const std::vector<TemplateParam>& params,
                                             const std::vector<TemplateValue>& vals) {
    std::set<std::string> out;
    if (!c) return out;
    Subst s = bind_params(params, vals);
    atoms_of(*c, &s, "", out);
    return out;
}

// ----- Member templates -----------------------------------------------------------

void Sema::attach_member_template_def(ClassId c, const Item& item, const std::vector<TemplateParam>& params) {
    if (!classes_[c].defined) fail("class `" + classes_[c].name + "` is not defined yet", item.span);
    bool is_ctor = item.oo == OOK::Ctor;
    if (item.oo == OOK::Dtor) fail("destructors cannot be templates", item.span);
    std::string name = is_ctor ? short_name(c) : item.func.name.display();
    const auto& dparams = is_ctor ? item.ctor.params : item.func.params;
    std::vector<size_t> found;
    for (size_t k = 0; k < classes_[c].member_templates.size(); ++k) {
        const MemberTemplate& mt = classes_[c].member_templates[k];
        if (mt.is_ctor != is_ctor || mt.name != name || mt.params->size() != params.size()) continue;
        const auto& mp = is_ctor ? mt.ctor->params : mt.func->params;
        if (mp.size() != dparams.size()) continue;
        if (!is_ctor && mt.func->is_const != item.func.is_const) continue;
        found.push_back(k);
    }
    if (found.empty()) {
        fail("no matching declaration of the member template `" + classes_[c].name + "::" + name + "` in the class",
             item.span);
    }
    if (found.size() > 1) fail("definition matches several member templates `" + name + "`", item.span);
    MemberTemplate& mt = classes_[c].member_templates[found[0]];
    bool has_body = mt.def_func || mt.def_ctor || (mt.func && mt.func->body) || (mt.ctor && mt.ctor->body);
    if (has_body) fail("`" + classes_[c].name + "::" + name + "` is already defined", item.span);
    if (is_ctor) mt.def_ctor = &item.ctor;
    else mt.def_func = &item.func;
    mt.def_params = &params;
}

FnId Sema::instantiate_member_template(ClassId c, size_t k, const std::vector<TemplateValue>& vals, Span span) {
    const MemberTemplate mt = classes_[c].member_templates[k];  // copy: `classes_` may grow
    std::string key = template_key(vals);
    if (auto f = mt.instances.find(key); f != mt.instances.end()) return f->second;
    const std::vector<TemplateParam>& params = mt.def_params ? *mt.def_params : *mt.params;
    std::string ctx =
        "in the instantiation of `" + classes_[c].name + "::" + template_display(mt.name, vals) + "`";
    Subst s;
    for (size_t i = 0; i < vals.size(); ++i) s.b[params[i].name] = vals[i];
    auto item = std::make_unique<Item>();
    Func f;
    f.name = mt.name;
    f.cls = c;
    f.self_class = c;
    f.const_through_ref = const_through_ref(mt.is_ctor ? mt.ctor->params : mt.func->params, *mt.params, vals);
    f.forwards_lvalue = forwards_lvalue(mt.is_ctor ? mt.ctor->params : mt.func->params, *mt.params, vals);
    f.access = mt.access;
    f.span = mt.is_ctor ? mt.ctor->span : mt.func->span;
    try {
        if (mt.is_ctor) {
            const CtorDecl& src = mt.def_ctor ? *mt.def_ctor : *mt.ctor;
            if (!src.body) fail("constructor template `" + mt.name + "` is declared but not defined", span);
            item->ctor = s.ctor(src);
            f.kind = FnKind::Ctor;
            f.is_explicit = mt.ctor->is_explicit;  // the declaration in the class carries `explicit`
            f.params = resolve_params(item->ctor.params);
            f.body = Body{&item->ctor.inits, item->ctor.body.get()};
            if (!item->ctor.contracts.empty()) f.contracts = &item->ctor.contracts;
        } else {
            const FuncDecl& src = mt.def_func ? *mt.def_func : *mt.func;
            if (!src.body) fail("member template `" + mt.name + "` is declared but not defined", span);
            item->func = s.func(src);
            f.kind = FnKind::Method;
            f.params = resolve_params(item->func.params);
            int ar = auto_return(item->func.ret);
            f.auto_ret = ar != 0;
            f.auto_ref = static_cast<uint8_t>(ar > 1 ? ar - 1 : 0);
            f.ret = f.auto_ret ? Type::void_() : ret_type(item->func, f.params);
            f.is_static = mt.func->is_static;
            f.is_const = mt.func->is_const;
            f.body = Body{nullptr, item->func.body.get()};
            if (!item->func.contracts.empty()) f.contracts = &item->func.contracts;
        }
    } catch (const CompileError& e) {
        throw with_context(e, ctx);
    }
    owned_.push_back(std::move(item));
    f.from_template = true;
    f.from_variadic = !params.empty() && params.back().is_pack;
    f.lazy = true;
    f.inst_depth = instance_depth(span);
    f.context = ctx;
    // for the mangled name: the parameters as declared in the class (`mt.params` name them)
    f.tmpl_params = mt.is_ctor ? &mt.ctor->params : &mt.func->params;
    f.tmpl_ret = mt.is_ctor ? nullptr : &mt.func->ret;
    f.tparams = mt.params;
    f.targs = vals;
    FnId id = add_func(std::move(f));
    name_function(id);
    classes_[c].member_templates[k].instances[key] = id;
    return id;
}

std::optional<std::vector<FnId>> Sema::method_candidates(ClassId cls, const std::string& name,
                                                         const std::vector<TExprP>& args, bool has_targs,
                                                         const std::vector<TemplateArg>& targs, Span span) {
    // the class that declares `name` (name hiding: its bases are not looked at), along each path
    auto declares = [&](ClassId k) {
        const Class& x = classes_[k];
        return x.using_members.count(name) ||
               std::ranges::any_of(x.methods, [&](FnId m) { return funcs_[m].name == name; }) ||
               std::ranges::any_of(x.member_templates,
                                   [&](const MemberTemplate& t) { return !t.is_ctor && t.name == name; });
    };
    std::vector<std::pair<ClassId, std::string>> where;
    find_in_bases(cls, "", declares, where);
    if (where.empty()) return std::nullopt;
    if (where.size() > 1) ambiguous_member(cls, name, where, span);
    ClassId c = where[0].first;
    {
        std::vector<FnId> out;
        bool found = false;
        // `using Base::name;`: the base's candidates as well
        if (auto u = classes_[c].using_members.find(name); u != classes_[c].using_members.end()) {
            found = true;
            for (ClassId b : std::vector<ClassId>(u->second))
                if (auto bm = method_candidates(b, name, args, has_targs, targs, span))
                    out.insert(out.end(), bm->begin(), bm->end());
        }
        for (FnId m : classes_[c].methods) {
            if (funcs_[m].name != name) continue;
            found = true;
            if (!has_targs) out.push_back(m);
        }
        for (size_t k = 0; k < classes_[c].member_templates.size(); ++k) {
            const MemberTemplate mt = classes_[c].member_templates[k];
            if (mt.is_ctor || mt.name != name) continue;
            found = true;
            const auto& fparams = (mt.def_func ? mt.def_func : mt.func)->params;
            const auto& params = mt.def_params ? *mt.def_params : *mt.params;
            if (auto vals = deduce_args(fparams, params, has_targs, targs, args, span)) {
                const Expr* cons = mt.func->constraint.get();
                if (!constraint_ok(cons, *mt.params, *vals, template_display(name, *vals), span,
                                   &mt.func->params, c))
                    continue;
                auto f = try_member_template(c, k, *vals, span);
                if (!f) continue;
                funcs_[*f].constraint_atoms = constraint_atoms(cons, *mt.params, *vals);
                out.push_back(*f);
            }
        }
        (void)found;
        return out;
    }
}

std::vector<FnId> Sema::ctor_template_candidates(ClassId c, const std::vector<TExprP>& args, Span span) {
    std::vector<FnId> out;
    for (size_t k = 0; k < classes_[c].member_templates.size(); ++k) {
        const MemberTemplate mt = classes_[c].member_templates[k];
        if (!mt.is_ctor) continue;
        const auto& fparams = (mt.def_ctor ? mt.def_ctor : mt.ctor)->params;
        const auto& params = mt.def_params ? *mt.def_params : *mt.params;
        if (auto vals = deduce_args(fparams, params, false, {}, args, span)) {
            const Expr* cons = mt.ctor->constraint.get();
            if (!constraint_ok(cons, *mt.params, *vals, template_display(classes_[c].name, *vals), span,
                               &mt.ctor->params, c))
                continue;
            auto f = try_member_template(c, k, *vals, span);
            if (!f) continue;
            funcs_[*f].constraint_atoms = constraint_atoms(cons, *mt.params, *vals);
            out.push_back(*f);
        }
    }
    return out;
}

/// SFINAE: an instance whose parameter or return type cannot be formed (`owning_view<R>` with
/// `R = vector<int>&` for an lvalue) is no candidate. A class that fails to instantiate is
/// still an error (see `failed_instances_`).
std::optional<FnId> Sema::try_member_template(ClassId c, size_t k, const std::vector<TemplateValue>& vals,
                                              Span span) {
    size_t hard = failed_instances_;
    std::string saved = constraint_failure_;
    try {
        return instantiate_member_template(c, k, vals, span);
    } catch (const CompileError& e) {
        rethrow_hard(hard);
        constraint_failure_ = saved.empty()
                                  ? "`" + classes_[c].name + "::" + classes_[c].member_templates[k].name +
                                        "` is not possible: " + e.msg()
                                  : saved;
        return std::nullopt;
    }
}

// ----- Specializations ---------------------------------------------------------

namespace {

/// Textual representation of a type pattern (for partial ordering).
std::string atype_key(const AType& t) {
    std::string k = std::to_string(std::to_underlying(t.kind)) + ":" + t.name + ":" +
                    std::to_string(std::to_underlying(t.prim)) + (t.konst ? "c" : "");
    if (t.inner) k += "(" + atype_key(*t.inner) + ")";
    if (t.len) k += "[" + std::to_string(*t.len) + "]";
    if (!t.len_param.empty()) k += "[" + t.len_param + "]";
    if (t.resolved) k += "{" + std::to_string(std::to_underlying(t.resolved->kind)) + "}";
    for (const auto& a : t.targs) k += a.is_type ? "<" + atype_key(a.type) + ">" : "<v>";
    return k;
}

bool mentions_name(const TemplateArg& a, const std::string& n);

bool mentions_name(const AType& t, const std::string& n) {
    if ((t.kind == AType::TParam && t.name == n) || t.len_param == n) return true;
    if (t.inner && mentions_name(*t.inner, n)) return true;
    for (const auto& a : t.targs)
        if (mentions_name(a, n)) return true;
    return false;
}

bool mentions_name(const TemplateArg& a, const std::string& n) {
    if (a.is_type) return mentions_name(a.type, n);
    return a.value->kind == EK::Name && a.value->s1 == n;
}

/// Does the pattern `pat` (parameters `names`) match the pattern `arg` (parameters `anames`)?
struct PatternMatcher {
    const std::set<std::string>& names;
    const std::set<std::string>& anames;
    std::map<std::string, std::string> b;
    Sema& sema;

    bool bind(const std::string& n, const std::string& v) {
        auto it = b.find(n);
        if (it != b.end()) return it->second == v;
        b[n] = v;
        return true;
    }

    bool type(const AType& pat, const AType& arg) {
        if (pat.kind == AType::TParam && names.count(pat.name)) return bind(pat.name, atype_key(arg));
        if (arg.kind == AType::TParam && anames.count(arg.name)) return false;
        if (pat.kind != arg.kind) return false;
        switch (pat.kind) {
            case AType::Ptr:
            case AType::Ref: {
                // `T*` is more general than `const U*` (`T` can be `const U`), not the reverse
                bool const_param = !pat.konst && arg.konst && pat.inner->kind == AType::TParam &&
                                   names.count(pat.inner->name);
                if (pat.konst != arg.konst && !const_param) return false;
                return pat.rvalue == arg.rvalue && type(*pat.inner, *arg.inner);
            }
            case AType::Array:
                if (!pat.len_param.empty() && names.count(pat.len_param)) {
                    if (!bind(pat.len_param, arg.len_param.empty() ? std::to_string(arg.len.value_or(0)) : "P:" + arg.len_param)) {
                        return false;
                    }
                } else if (pat.len != arg.len || !arg.len_param.empty()) {
                    return false;
                }
                return type(*pat.inner, *arg.inner);
            case AType::TemplateId: return pat.name == arg.name && list(pat.targs, arg.targs);
            default: return atype_key(pat) == atype_key(arg);
        }
    }

    /// Does the pattern list `pats` match `args`? A pack `Rest...` in `pats` takes the rest.
    bool list(const std::vector<TemplateArg>& pats, const std::vector<TemplateArg>& args) {
        size_t ai = 0;
        for (size_t pi = 0; pi < pats.size(); ++pi) {
            if (pats[pi].pack_expand) {
                if (pi + 1 != pats.size()) return false;
                TemplateArg single = pats[pi];
                single.pack_expand = false;
                for (; ai < args.size(); ++ai) {
                    TemplateArg a = args[ai];
                    a.pack_expand = false;
                    auto saved = b;
                    if (!targ(single, a)) return false;
                    b = saved;  // pack elements are bound individually
                }
                return true;
            }
            if (ai >= args.size() || args[ai].pack_expand) return false;  // there `args` is more general
            if (!targ(pats[pi], args[ai++])) return false;
        }
        return ai == args.size();
    }

    bool targ(const TemplateArg& pat, const TemplateArg& arg) {
        if (pat.is_type != arg.is_type) return false;
        if (pat.is_type) return type(pat.type, arg.type);
        bool arg_param = arg.value->kind == EK::Name && anames.count(arg.value->s1);
        if (pat.value->kind == EK::Name && names.count(pat.value->s1)) {
            return bind(pat.value->s1, arg_param ? "P:" + arg.value->s1 : std::to_string(sema_value(*arg.value)));
        }
        if (arg_param) return false;
        return sema_value(*pat.value) == sema_value(*arg.value);
    }

    int64_t sema_value(const Expr& e) { return sema.const_value_public(e); }
};

}  // namespace

bool Sema::more_specialized(const PartialSpec& a, const PartialSpec& b) {
    // `a` is at least as specialized as `b` if `b`'s patterns match `a`'s patterns.
    std::set<std::string> an, bn;
    for (const auto& p : *a.params) an.insert(p.name);
    for (const auto& p : *b.params) bn.insert(p.name);
    PatternMatcher m{bn, an, {}, *this};
    return m.list(b.decl->spec_args, a.decl->spec_args);
}

bool Sema::match_spec(const AType& pat, const Type& t, const std::set<std::string>& names,
                      std::map<std::string, TemplateValue>& b, Span span) {
    switch (pat.kind) {
        case AType::TParam: {
            if (!names.count(pat.name)) return false;
            auto it = b.find(pat.name);
            if (it != b.end()) return it->second.is_type && it->second.type == t;
            b[pat.name] = TemplateValue{true, t, 0, false, {}};
            return true;
        }
        case AType::Ptr:
        case AType::Ref: {
            if (t.kind != (pat.kind == AType::Ptr ? TypeKind::Ptr : TypeKind::Ref)) return false;
            if (pat.kind == AType::Ref && t.rvalue != pat.rvalue) return false;
            // `T*` against `const int*`: `T` is `const int`
            bool const_param = !pat.konst && t.konst && pat.inner->kind == AType::TParam;
            if (t.konst != pat.konst && !const_param) return false;
            if (!match_spec(*pat.inner, t.elem(), names, b, span)) return false;
            if (const_param)
                if (auto it = b.find(pat.inner->name); it != b.end() && it->second.is_type)
                    it->second.konst = true;
            return true;
        }
        case AType::Array:
            if (!t.is(TypeKind::Array)) return false;
            if (!pat.len_param.empty() && names.count(pat.len_param)) {
                auto it = b.find(pat.len_param);
                int64_t n = static_cast<int64_t>(t.len);
                if (it != b.end() && (it->second.is_type || it->second.value != n)) return false;
                b[pat.len_param] = TemplateValue{false, Type{}, n, false, {}};
            } else if (pat.len != t.len) {
                return false;
            }
            return match_spec(*pat.inner, t.elem(), names, b, span);
        case AType::TemplateId: {
            if (!t.is_class()) return false;
            const Class& c = classes_[t.cls];
            if (!c.tmpl || *c.tmpl != pat.name) return false;
            std::vector<TemplateValue> targs = flatten(c.targs);
            return match_spec_list(pat.targs, targs, names, b, span);
        }
        case AType::Func: {
            // `R(Args...)` against `int(int, double)`
            if (!t.is(TypeKind::Func) || !match_spec(*pat.inner, *t.inner, names, b, span)) return false;
            std::vector<TemplateValue> ps;
            for (const auto& p : *t.params) ps.push_back(TemplateValue{true, p, 0, false, {}});
            return match_spec_list(pat.targs, ps, names, b, span);
        }
        default: return resolve_type(pat, span) == t;
    }
}

bool Sema::match_spec_arg(const TemplateArg& pat, const TemplateValue& v, const std::set<std::string>& names,
                          std::map<std::string, TemplateValue>& b, Span span) {
    if (pat.is_type) {
        if (!v.is_type) return false;
        // `K<const T>` takes only a `const` argument (types carry no top-level `const`, the
        // template value does); `T` against `const int` keeps the `const`
        bool pat_const = atype_const(pat.type);
        if (pat_const && !v.konst) return false;
        if (!match_spec(pat.type, v.type, names, b, span)) return false;
        if (!pat_const && v.konst && pat.type.kind == AType::TParam)
            if (auto it = b.find(pat.type.name); it != b.end()) it->second.konst = true;
        return true;
    }
    if (v.is_type) return false;
    if (pat.value->kind == EK::Name && names.count(pat.value->s1)) {
        auto it = b.find(pat.value->s1);
        if (it != b.end()) return !it->second.is_type && it->second.value == v.value;
        b[pat.value->s1] = TemplateValue{false, v.type, v.value, false, {}};
        return true;
    }
    return const_value(*pat.value) == v.value;
}

bool Sema::match_spec_list(const std::vector<TemplateArg>& pats, const std::vector<TemplateValue>& vals,
                           const std::set<std::string>& names, std::map<std::string, TemplateValue>& b, Span span) {
    size_t vi = 0;
    for (size_t pi = 0; pi < pats.size(); ++pi) {
        const TemplateArg& pat = pats[pi];
        if (!pat.pack_expand) {
            if (vi >= vals.size() || !match_spec_arg(pat, vals[vi++], names, b, span)) return false;
            continue;
        }
        // `Rest...` (or a pattern with exactly one pack) takes all remaining arguments
        if (pi + 1 != pats.size()) return false;
        std::set<std::string> used;
        Subst::names_in(pat, used);
        std::vector<std::string> packs;
        for (const auto& n : used)
            if (names.count(n)) packs.push_back(n);
        if (packs.size() != 1) return false;
        const std::string pn = packs[0];
        TemplateArg single = pat;
        single.pack_expand = false;
        TemplateValue pack;
        pack.is_pack = true;
        pack.is_type = pat.is_type;
        for (; vi < vals.size(); ++vi) {
            std::map<std::string, TemplateValue> tmp = b;
            tmp.erase(pn);
            if (!match_spec_arg(single, vals[vi], names, tmp, span)) return false;
            pack.elems.push_back(tmp[pn]);
            for (const auto& [k, v] : tmp)
                if (k != pn) b[k] = v;
        }
        b[pn] = pack;
        return true;
    }
    return vi == vals.size();
}

void Sema::declare_template_item(const Item& item) {
    switch (item.kind) {
        case IK::Guide: guides_[item.name].push_back(&item); return;
        case IK::Class: {
            const std::string& n = item.cls.name;
            if (!item.cls.has_spec_args) {
                auto ex = class_templates_.find(n);
                if (ex != class_templates_.end() && ex->second.decl->forward) {
                    if (ex->second.params->size() != item.tparams.size()) {
                        fail("template parameters of `" + n + "` do not match the forward declaration", item.span);
                    }
                    if (!item.cls.forward) {
                        ex->second.decl = &item.cls;
                        // default arguments given in the forward declaration
                        // (`template <class Rep, class Period = ratio<1>> class duration;`)
                        std::vector<TemplateParam> merged = item.tparams;
                        for (size_t i = 0; i < merged.size(); ++i)
                            if (!merged[i].def && (*ex->second.params)[i].def)
                                merged[i].def = (*ex->second.params)[i].def;
                        ex->second.params = &merged_tparams_.emplace_back(std::move(merged));
                    }
                    return;
                }
                if (ex != class_templates_.end() || class_ids_.count(n)) fail("`" + n + "` is defined more than once", item.span);
                class_templates_[n] = ClassTemplate{&item.cls, &item.tparams, {}, {}, {}, {}, {}};
                return;
            }
            auto it = class_templates_.find(n);
            if (it == class_templates_.end()) fail("specialization of `" + n + "` without a primary template", item.span);
            ClassTemplate& ct = it->second;
            if (item.tparams.empty()) {
                std::vector<TemplateValue> vals = template_values(*ct.params, item.cls.spec_args, item.span, n);
                std::string key = template_key(vals);
                std::string disp = template_display(n, vals);
                if (ct.instances.count(key)) fail("specialization of `" + disp + "` after its first use", item.span);
                if (ct.explicit_specs.count(key)) fail("`" + disp + "` is specialized more than once", item.span);
                ct.explicit_specs[key] = &item.cls;
                return;
            }
            bool variadic_primary = !ct.params->empty() && ct.params->back().is_pack;
            if (!variadic_primary && item.cls.spec_args.size() != ct.params->size()) {
                fail("partial specialization needs " + std::to_string(ct.params->size()) + " template argument(s)",
                     item.span);
            }
            for (const auto& p : item.tparams) {
                bool used = std::ranges::any_of(
                    item.cls.spec_args, [&](const TemplateArg& a) { return mentions_name(a, p.name); });
                if (!used) fail("template parameter `" + p.name + "` does not occur in the partial specialization", p.span);
            }
            ct.partials.push_back(PartialSpec{&item.cls, &item.tparams});
            return;
        }
        case IK::Function:
            if (item.tparams.empty()) return declare_function_spec(item);
            if (item.func.has_spec_args) {
                fail("partial specializations of function templates do not exist in C++ (overload instead)",
                     item.span);
            }
            fn_templates_[item.func.name.display()].push_back(FuncTemplate{&item.func, &item.tparams, {}, {}});
            return;
        case IK::OutOfLine:
        case IK::StaticFieldDef: {
            auto it = class_templates_.find(item.class_name);
            if (it == class_templates_.end() && item.kind == IK::OutOfLine && class_ids_.count(item.class_name)) {
                // `template <typename U> void K::f(U x) {...}`: member template of an ordinary class
                return attach_member_template_def(class_ids_.at(item.class_name), item, item.tparams);
            }
            if (it == class_templates_.end()) fail("`" + item.class_name + "` is not a class template", item.span);
            ClassTemplate& ct = it->second;
            if (item.tparams.empty()) {
                // `template <> void K<int>::f() {...}`: specialize only this one member of K<int>
                std::vector<TemplateValue> vals = template_values(*ct.params, item.class_targs, item.span, item.class_name);
                std::string key = template_key(vals);
                ct.member_specs.emplace_back(key, &item);
                if (auto f = ct.instances.find(key); f != ct.instances.end()) apply_member_spec(item, f->second);
                return;
            }
            bool primary = item.class_targs.size() == item.tparams.size();
            for (size_t i = 0; primary && i < item.tparams.size(); ++i) {
                const TemplateArg& a = item.class_targs[i];
                primary = a.is_type ? (a.type.kind == AType::TParam && a.type.name == item.tparams[i].name)
                                    : (a.value->kind == EK::Name && a.value->s1 == item.tparams[i].name);
            }
            if (!primary) {
                fail("definitions outside of a partial specialization are not supported – please define "
                     "them inside the class body",
                     item.span);
            }
            ct.members.push_back(&item);
            std::vector<ClassId> existing;
            for (const auto& [k, id] : ct.instances)
                if (classes_[id].from_primary) existing.push_back(id);
            for (ClassId id : existing) apply_template_member(item, id);
            return;
        }
        case IK::Globals: fail("variable templates are not supported", item.span);
        case IK::Enum: fail("enum templates do not exist", item.span);
        case IK::StaticAssert: fail("`static_assert` cannot be a template", item.span);
        case IK::Concept: fail("a concept is not declared like a template", item.span);
        case IK::VarTemplate:
            if (var_templates_.count(item.name))
                fail("`" + item.name + "` is defined more than once", item.span);
            var_templates_[item.name] = VarTemplateInfo{&item, ns_of(item.name)};
            return;
    }
}

void Sema::apply_member_spec(const Item& item, ClassId inst) {
    const Class& c = classes_[inst];
    Subst s;
    s.inj_from = *c.tmpl;
    s.inj_to = c.c_name;
    auto clone = std::make_unique<Item>(s.item(item));
    clone->class_name = c.c_name;
    const Item& ref = *clone;
    owned_.push_back(std::move(clone));
    if (ref.kind == IK::OutOfLine) attach_out_of_line(ref, /*replace=*/c.from_primary);
    else declare_item(ref);
}

void Sema::declare_function_spec(const Item& item) {
    const FuncDecl& sf = item.func;
    const std::string name = sf.name.display();
    auto it = fn_templates_.find(name);
    if (it == fn_templates_.end()) fail("`" + name + "` is not a function template – `template <>` does not fit", item.span);
    if (!sf.body) fail("explicit specializations need a body here", item.span);
    std::vector<Param> sp = resolve_params(sf.params);
    Type sret = resolve_type(sf.ret, sf.span);
    std::vector<std::pair<size_t, std::vector<TemplateValue>>> found;
    for (size_t k = 0; k < it->second.size(); ++k) {
        const FuncTemplate ft = it->second[k];
        const auto& params = *ft.params;
        if (ft.decl->params.size() != sp.size()) continue;
        std::set<std::string> names;
        for (const auto& p : params) names.insert(p.name);
        std::map<std::string, TemplateValue> b;
        bool ok = !sf.has_spec_args || sf.spec_args.size() <= params.size();
        for (size_t i = 0; ok && sf.has_spec_args && i < sf.spec_args.size(); ++i) {
            const TemplateArg& a = sf.spec_args[i];
            if (a.is_type != params[i].is_type) ok = false;
            else if (a.is_type) b[params[i].name] = TemplateValue{true, resolve_type(a.type, sf.span), 0, false, {}};
            else b[params[i].name] = TemplateValue{false, Type{}, const_value(*a.value), false, {}};
        }
        for (size_t i = 0; ok && i < sp.size(); ++i) ok = match_spec(ft.decl->params[i].ty, sp[i].ty, names, b, sf.span);
        ok = ok && match_spec(ft.decl->ret, sret, names, b, sf.span);
        std::vector<TemplateValue> vals;
        for (const auto& p : params) {
            if (!ok) break;
            auto f = b.find(p.name);
            if (f == b.end()) ok = false;
            else vals.push_back(f->second);
        }
        if (ok) found.emplace_back(k, vals);
    }
    if (found.empty()) fail("no matching function template declaration for this specialization", item.span);
    if (found.size() > 1) fail("this specialization matches several function templates", item.span);
    FuncTemplate& ft = it->second[found[0].first];
    std::string key = template_key(found[0].second);
    std::string disp = template_display(name, found[0].second);
    if (ft.instances.count(key)) fail("specialization of `" + disp + "` after its first use", item.span);
    if (ft.explicit_specs.count(key)) fail("`" + disp + "` is specialized more than once", item.span);
    ft.explicit_specs[key] = &sf;
}

// ----- Names and final checks ------------------------------------------------------

void Sema::name_class(ClassId id) {
    std::vector<FnId> all = classes_[id].methods;
    all.insert(all.end(), classes_[id].ctors.begin(), classes_[id].ctors.end());
    for (auto f : {classes_[id].copy_ctor, classes_[id].assign, classes_[id].dtor, classes_[id].move_ctor,
                   classes_[id].move_assign})
        if (f) all.push_back(*f);
    for (FnId f : all) name_function(f);
}

void Sema::name_late_free(FnId f) {
    name_function(f);
}

void Sema::check_class_complete(ClassId id) const {
    const Class& c = classes_[id];
    for (const auto& slot : c.vtable) {
        if (slot.imp && !funcs_[*slot.imp].is_defined()) {
            const Func& f = funcs_[*slot.imp];
            fail("virtual method `" + f.name + "` is declared but not defined", f.span);
        }
    }
}

ClassId Sema::scoped_class(const Expr& e) {
    if (e.type().kind == AType::TemplateId) return resolve_type(e.type(), e.span).cls;
    // `T::value`, `M::num` (`M` an alias of a type)
    if (e.type().kind == AType::TParam || e.type().kind == AType::Resolved ||
        (e.type().kind != AType::Void && !class_ids_.count(e.s1))) {
        Type t = resolve_type(e.type(), e.span);
        if (!t.is_class())
            fail("`" + type_name(t) + "` is not a class: it has no member `" + e.s2 + "`", e.span);
        return t.cls;
    }
    auto it = class_ids_.find(e.s1);
    if (it == class_ids_.end()) fail("`" + e.s1 + "` is not a class", e.span);
    return it->second;
}

/// Class template argument deduction: `X` in `X x(args);`, `X(args)`, `new X(args)` (C++17).
/// As in C++, in this order: the copy (`X y = x;` keeps the arguments of `x`), the deduction
/// guides (`template <class T> X(T) -> X<T>;`), for `{...}` a constructor with an
/// `initializer_list<T>`, the constructors of the primary template, and for an aggregate its
/// fields (C++20). A candidate counts only if all arguments convert to its parameters.
Type Sema::deduce_class(const AType& t, const std::vector<TExprP>& args, bool brace, Span span) {
    auto it = class_templates_.find(t.name);
    if (it == class_templates_.end()) fail("`" + t.name + "` is not a class template", span);
    const ClassTemplate& ct = it->second;
    auto done = [&](Type ty) {
        ctad_types_[&t] = ty;
        return ty;
    };
    for (const TExprP& a : args)
        if (a->kind == TKind::BraceArgs)
            fail("the template arguments of `" + t.name + "` cannot be deduced from `{...}`", span);
    if (args.size() == 1 && args[0]->ty.is_class() && classes_[args[0]->ty.cls].tmpl == t.name)
        return done(Type::class_(args[0]->ty.cls));
    int score = 0;  // of the last candidate: lower is better
    // the class instance of a candidate with the parameters `fps` (templates `tps`) or nothing
    auto candidate = [&](const std::vector<ParamDecl>& fps, const std::vector<TemplateParam>& tps,
                         const AType* result, const Expr* constraint = nullptr) -> std::optional<ClassId> {
        std::string saved = constraint_failure_;
        size_t errors = diag_.size();
        std::optional<ClassId> out;
        score = 0;
        size_t hard = failed_instances_;
        try {
            // in a constructor, `T&&` of the class's `T` is no forwarding reference; in a guide it is
            auto vals = deduce_args(fps, tps, false, {}, args, span, result != nullptr);
            if (!vals) return std::nullopt;
            if (constraint && !constraint_ok(constraint, tps, *vals, t.name, span)) return std::nullopt;
            Subst s = bind_params(tps, *vals);
            std::vector<Param> ps = resolve_params(s.params(fps));
            if (args.size() > ps.size()) return std::nullopt;
            for (size_t i = args.size(); i < ps.size(); ++i)
                if (!ps[i].def) return std::nullopt;
            for (size_t i = 0; i < args.size(); ++i) {
                if (!rank(args[i], ps[i].ty)) return std::nullopt;
                // as in overload resolution: `const` added to a modifiable lvalue is worse, and
                // (partial ordering) `const R&` is more specialized than `R&`
                if (ps[i].ty.is(TypeKind::Ref) && ps[i].ty.konst && !args[i]->konst && args[i]->lvalue)
                    score += 2;
                if (i < fps.size() && fps[i].ty.kind == AType::Ref && fps[i].ty.konst) score -= 1;
            }
            if (result) {
                AType r = s.type(*result);
                out = instantiate_class(r.name, r.targs, span);
            } else {
                std::vector<TemplateArg> targs;
                for (const TemplateValue& v : flatten(*vals)) {
                    TemplateArg a;
                    if (v.is_type) {
                        a.type = AType::simple(AType::Resolved);
                        a.type.resolved = make_ref_count_ptr<const Type>(v.type);
                        a.type.konst = v.konst;
                    } else {
                        a.is_type = false;
                        auto n = make_arena_unique<Expr>();
                        n->kind = EK::Int;
                        n->span = span;
                        n->ival = v.value;
                        a.value = share(std::move(n));
                    }
                    targs.push_back(std::move(a));
                }
                out = instantiate_class(t.name, targs, span);
            }
        } catch (const CompileError&) {
            rethrow_hard(hard);
            out.reset();
        }
        constraint_failure_ = saved;
        if (diag_.size() != errors) out.reset();
        return out;
    };
    auto pick = [&](const std::vector<ClassId>& found) -> std::optional<Type> {
        if (found.empty()) return std::nullopt;
        for (ClassId c : found)
            if (c != found[0])
                fail("the template arguments of `" + t.name + "` are ambiguous: `" + classes_[found[0]].name +
                         "` or `" + classes_[c].name + "`",
                     span);
        return done(Type::class_(found[0]));
    };
    std::vector<ClassId> found;
    if (auto g = guides_.find(t.name); g != guides_.end()) {
        int best = 0;
        for (const Item* guide : g->second) {
            auto c = candidate(guide->func.params, guide->tparams, &guide->ty, guide->func.constraint.get());
            if (!c) continue;
            if (found.empty() || score < best) {
                found = {*c};
                best = score;
            } else if (score == best) {
                found.push_back(*c);
            }
        }
    }
    if (auto r = pick(found)) return *r;
    std::vector<const Member*> ctors;
    for (const Member& m : ct.decl->members)
        if (m.kind == MK::Ctor && m.tparams.empty()) ctors.push_back(&m);
    if (brace && !args.empty()) {  // `X x{1, 2, 3}` with `X(initializer_list<T>)`
        bool has_list = false;
        for (const Member* m : ctors) {
            const auto& ps = m->ctor.params;
            if (ps.empty() ||
                !std::all_of(ps.begin() + 1, ps.end(), [](const ParamDecl& p) { return p.def != nullptr; }))
                continue;
            const AType* pt = &ps[0].ty;
            if (pt->kind == AType::Ref) pt = pt->inner.get();
            if (pt->kind != AType::TemplateId || pt->name != "initializer_list" || pt->targs.size() != 1 ||
                !pt->targs[0].is_type)
                continue;
            has_list = true;
            std::vector<ParamDecl> each(args.size());
            for (ParamDecl& p : each) p.ty = pt->targs[0].type;
            if (auto c = candidate(each, *ct.params, nullptr)) found.push_back(*c);
        }
        if (auto r = pick(found)) return *r;
        if (has_list) {  // as g++: `std::vector v{1, 2.5};` is not a `vector<double>` of one element
            std::string types;
            for (size_t i = 0; i < args.size(); ++i) types += (i ? ", " : "") + type_name(args[i]->ty);
            fail("the template arguments of `" + t.name + "` cannot be deduced from {" + types +
                     "} (the elements need one type)",
                 span);
        }
    }
    for (const Member* m : ctors)
        if (auto c = candidate(m->ctor.params, *ct.params, nullptr)) found.push_back(*c);
    if (auto r = pick(found)) return *r;
    if (ctors.empty() && brace) {  // aggregate: `Point p{1, 2};` with fields `T x, y;`
        std::vector<ParamDecl> fields;
        bool pack = false;
        for (const BaseSpec& b : ct.decl->bases) {  // the bases first (`overloaded{f, g}` of `: Ts...`)
            ParamDecl p;
            p.ty = b.type;
            p.is_pack = b.pack_expand;
            pack = pack || b.pack_expand;
            fields.push_back(std::move(p));
        }
        for (const Member& m : ct.decl->members) {
            if (m.kind != MK::Field || m.is_static) continue;
            ParamDecl p;
            p.ty = m.decl.ty;
            fields.push_back(std::move(p));
        }
        if (args.size() == fields.size() || (pack && fields.size() == 1))
            if (auto c = candidate(fields, *ct.params, nullptr)) found.push_back(*c);
        if (auto r = pick(found)) return *r;
    }
    std::string types;
    for (size_t i = 0; i < args.size(); ++i) types += (i ? ", " : "") + type_name(args[i]->ty);
    fail("the template arguments of `" + t.name + "` cannot be deduced from (" + types + ")", span);
}

void Sema::deduce_class_init(const AType& t, const ast::Init& init, Span span) {
    std::vector<TExprP> args;
    switch (init.kind) {
        case ast::Init::Assign: args.push_back(expr(*init.expr)); break;
        case ast::Init::Paren:
        case ast::Init::Brace:
            for (const auto& e : init.list) args.push_back(expr(*e));
            break;
        default:
            fail("class template `" + t.name +
                     "` needs template arguments or an initializer to deduce them from",
                 span);
    }
    deduce_class(t, args, init.kind == ast::Init::Brace, span);
}

}  // namespace cpp2c::sema
