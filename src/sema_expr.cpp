// Semantik, Teil 2: Ausdrücke – Namensauflösung, Konvertierungen,
// Überladungsauflösung, Operatorüberladung, direkte und virtuelle Aufrufe.

#include <algorithm>
#include <charconv>

#include "codegen.hpp"
#include "sema.hpp"

namespace cpp2c::sema {

using ast::BinOp;
using ast::EK;
using ast::UnOp;

namespace {

TExprP int_literal(uint64_t v, IntSuffix s, Span span) {
    std::vector<Prim> cands;
    if (!s.is_unsigned && s.longs == 0) {
        cands = s.non_decimal ? std::vector<Prim>{Prim::Int, Prim::UInt, Prim::Long, Prim::ULong}
                              : std::vector<Prim>{Prim::Int, Prim::Long};
    } else if (s.is_unsigned && s.longs == 0) {
        cands = {Prim::UInt, Prim::ULong};
    } else if (!s.is_unsigned && s.longs == 1) {
        cands = s.non_decimal ? std::vector<Prim>{Prim::Long, Prim::ULong} : std::vector<Prim>{Prim::Long};
    } else if (s.is_unsigned && s.longs == 1) {
        cands = {Prim::ULong};
    } else if (!s.is_unsigned) {
        cands = s.non_decimal ? std::vector<Prim>{Prim::LLong, Prim::ULLong} : std::vector<Prim>{Prim::LLong};
    } else {
        cands = {Prim::ULLong};
    }
    auto max = [](Prim p) -> uint64_t {
        switch (p) {
            case Prim::Int: return INT32_MAX;
            case Prim::UInt: return UINT32_MAX;
            case Prim::Long:
            case Prim::LLong: return INT64_MAX;
            default: return UINT64_MAX;
        }
    };
    for (Prim p : cands) {
        if (v > max(p)) continue;
        const char* suffix = p == Prim::UInt ? "u" : p == Prim::Long ? "l" : p == Prim::ULong ? "ul"
                           : p == Prim::LLong ? "ll" : p == Prim::ULLong ? "ull" : "";
        return mk_text(TKind::Lit, std::to_string(v) + suffix, Type::of(p));
    }
    fail("Zahl ist für jeden passenden Typ zu gross", span);
}

std::string float_text(double v) {
    char buf[64];
    auto res = std::to_chars(buf, buf + sizeof buf, v);
    std::string s(buf, res.ptr);
    if (s.find_first_of(".e") == std::string::npos) s += ".0";
    return s;
}

const char* printf_conv(Prim p) {
    switch (p) {
        case Prim::Char:
        case Prim::SChar:
        case Prim::UChar: return "%c";
        case Prim::Bool:
        case Prim::Short:
        case Prim::UShort:
        case Prim::Int: return "%d";
        case Prim::UInt: return "%u";
        case Prim::Long: return "%ld";
        case Prim::ULong: return "%lu";
        case Prim::LLong: return "%lld";
        case Prim::ULLong: return "%llu";
        case Prim::Float:
        case Prim::Double: return "%g";
    }
    return "%d";
}

TExprP deref(const TExprP& p, Type ty, bool konst) {
    auto e = mk_lv(TKind::Deref, std::move(ty), konst);
    e->a = p;
    return e;
}

TExprP unary_node(TKind k, const char* sym, TExprP x, Type ty) {
    auto e = mk_text(k, sym, std::move(ty));
    e->a = std::move(x);
    return e;
}

}  // namespace

// ----- Nachschlagen ------------------------------------------------------------

const Local* Sema::lookup_local(const std::string& name) const {
    for (auto it = cx_.scopes.rbegin(); it != cx_.scopes.rend(); ++it) {
        auto f = it->find(name);
        if (f != it->end()) return &f->second;
    }
    return nullptr;
}

TExprP Sema::local_expr(const Local& l) {
    if (l.mode == LocalMode::Direct) {
        if (l.ty.is(TypeKind::Ostream)) return mk_text(TKind::Var, l.c_name, Type::ostream());
        auto e = mk_lv(TKind::Var, l.ty, l.konst);
        e->s = l.c_name;
        return e;
    }
    return deref(mk_text(TKind::Var, l.c_name, Type::ptr(l.ty, l.konst)), l.ty, l.konst);
}

TExprP Sema::this_obj() const {
    Type ct = Type::class_(*cx_.cls);
    return deref(mk_text(TKind::Var, "this", Type::ptr(ct, cx_.this_const)), ct, cx_.this_const);
}

bool Sema::find_field(ClassId cls, const std::string& name, ClassId& owner, FieldInfo& f, std::string& path) const {
    ClassId c = cls;
    std::string prefix;
    for (;;) {
        for (const auto& x : classes_[c].fields) {
            if (x.name == name) {
                owner = c;
                f = x;
                path = prefix + x.c_name;
                return true;
            }
        }
        if (!classes_[c].base) return false;
        c = *classes_[c].base;
        prefix += "_base.";
    }
}

bool Sema::find_static(ClassId cls, const std::string& name, ClassId& owner, StaticInfo& s) const {
    ClassId c = cls;
    for (;;) {
        for (const auto& x : classes_[c].statics) {
            if (x.name == name) {
                owner = c;
                s = x;
                return true;
            }
        }
        if (!classes_[c].base) return false;
        c = *classes_[c].base;
    }
}

std::optional<std::vector<FnId>> Sema::find_methods(ClassId cls, const std::string& name) const {
    ClassId c = cls;
    for (;;) {
        std::vector<FnId> ms;
        for (FnId m : classes_[c].methods)
            if (funcs_[m].name == name) ms.push_back(m);
        if (!ms.empty()) return ms;  // Namensverdeckung wie in C++
        if (!classes_[c].base) return std::nullopt;
        c = *classes_[c].base;
    }
}

bool Sema::is_friend(ClassId owner) const {
    const Class& c = classes_[owner];
    if (!cx_.cls && std::count(c.friends.begin(), c.friends.end(), cx_.fn_name)) return true;
    if (!cx_.cls) return false;
    const std::string& me = classes_[*cx_.cls].name;
    const std::string simple = me.substr(me.rfind("::") == std::string::npos ? 0 : me.rfind("::") + 2);
    return std::count(c.friend_classes.begin(), c.friend_classes.end(), me) ||
           std::count(c.friend_classes.begin(), c.friend_classes.end(), simple);
}

void Sema::check_access(ClassId owner, Access access, const std::string& what, Span span) const {
    bool ok = access == Access::Public ||
              (access == Access::Private && (cx_.cls == owner || is_nested_in(cx_.cls, owner) || is_friend(owner))) ||
              (access == Access::Protected &&
               ((cx_.cls && is_derived(*cx_.cls, owner)) || is_nested_in(cx_.cls, owner) || is_friend(owner)));
    if (ok) return;
    std::string kind = access == Access::Private ? "privat" : "geschützt (protected)";
    fail("`" + classes_[owner].name + "::" + what + "` ist " + kind, span);
}

void Sema::require_defined(ClassId owner, const StaticInfo& st, Span span) const {
    if (st.defined) return;
    const std::string& c = classes_[owner].name;
    fail("statisches Feld `" + c + "::" + st.name + "` wird benutzt, aber nie definiert (z. B. `int " + c + "::" +
             st.name + " = 0;`)",
         span);
}

// ----- Konvertierungen ---------------------------------------------------------

std::optional<int> Sema::rank(const TExprP& e, const Type& to) const {
    const Type& et = e->ty;
    switch (to.kind) {
        case TypeKind::Ref: {
            const Type& t = to.elem();
            bool c = to.konst;
            if (t.is(TypeKind::Ostream)) return et.is(TypeKind::Ostream) ? std::optional<int>(0) : std::nullopt;
            bool const_ok = c || !e->konst;
            if (t.is_class() && et.is_class()) {
                if (!(const_ok && (e->lvalue || c))) return std::nullopt;
                if (t.cls == et.cls) return 0;
                return is_derived(et.cls, t.cls) ? std::optional<int>(2) : std::nullopt;
            }
            if (t == et && e->lvalue && const_ok) return 0;
            if (c && t.is_scalar() && (et.is_scalar() || et.is(TypeKind::Array))) return rank(e, t);  // temporärer Wert
            return std::nullopt;
        }
        case TypeKind::Class:
            if (!et.is_class()) return std::nullopt;
            if (et.cls == to.cls) return 0;
            return is_derived(et.cls, to.cls) ? std::optional<int>(2) : std::nullopt;
        case TypeKind::Prim:
            if (et.is_arith()) {
                if (et.prim == to.prim) return 0;
                if (promotes_to(et.prim, to.prim)) return 1;
                return 2;
            }
            if ((et.is_pointer() || et.is(TypeKind::Array)) && to.prim == Prim::Bool) return 2;
            return std::nullopt;
        case TypeKind::Ptr:
            if (et.is(TypeKind::NullPtr)) return 2;
            if (et.is(TypeKind::Ptr) && (to.konst || !et.konst)) {
                if (et.elem() == to.elem()) return 0;
                if (to.elem().is_class() && et.elem().is_class())
                    return is_derived(et.elem().cls, to.elem().cls) ? std::optional<int>(2) : std::nullopt;
                if (to.elem().is_void()) return 2;
                return std::nullopt;
            }
            if (et.is(TypeKind::Array) && et.elem() == to.elem()) return 0;
            return std::nullopt;
        case TypeKind::Ostream: return et.is(TypeKind::Ostream) ? std::optional<int>(0) : std::nullopt;
        default: return std::nullopt;
    }
}

TExprP Sema::convert(const TExprP& e, const Type& to, Span span) {
    const Type& et = e->ty;
    if (et == to) return e;
    auto bad = [&]() -> TExprP {
        fail("`" + type_name(et) + "` kann nicht in `" + type_name(to) + "` umgewandelt werden", span);
    };
    if (to.is_arith() && et.is_arith()) return e;
    if (to.is_prim(Prim::Bool) && (et.is(TypeKind::Ptr) || et.is(TypeKind::Array))) return e;
    if (to.is(TypeKind::Ptr) && et.is(TypeKind::NullPtr)) return mk_text(TKind::Lit, "NULL", to);
    if (to.is(TypeKind::Ptr) && et.is(TypeKind::Ptr)) {
        if (et.konst && !to.konst) {
            fail("`" + type_name(et) + "` → `" + type_name(to) + "`: `const` würde verloren gehen", span);
        }
        if (to.elem() == et.elem() || to.elem().is_void()) return e;
        if (to.elem().is_class() && et.elem().is_class() && is_derived(et.elem().cls, to.elem().cls)) {
            auto c = mk(TKind::Cast, to);
            c->a = e;
            return c;
        }
        return bad();
    }
    if (to.is(TypeKind::Ptr) && et.is(TypeKind::Array) && to.elem() == et.elem()) return e;
    return bad();
}

TExprP Sema::class_value(const TExprP& e, ClassId to, Span span) const {
    if (!e->ty.is_class()) {
        fail("`" + type_name(e->ty) + "` kann nicht in `" + classes_[to].name + "` umgewandelt werden", span);
    }
    auto path = base_path(e->ty.cls, to);
    if (!path) fail("`" + classes_[e->ty.cls].name + "` ist nicht von `" + classes_[to].name + "` abgeleitet", span);
    if (path->empty()) return e;
    auto f = mk_lv(TKind::Field, Type::class_(to), e->konst);
    f->a = e;
    f->s = *path;
    return f;
}

TArg Sema::convert_arg(const TExprP& e, const Type& to, Span span) {
    TArg a;
    if (to.is(TypeKind::Ref)) {
        const Type& t = to.elem();
        bool c = to.konst;
        if (t.is(TypeKind::Ostream)) {
            if (!e->ty.is(TypeKind::Ostream)) fail("hier wird ein Stream (`std::ostream&`) erwartet", span);
            a.e = e;
            return a;
        }
        bool const_ok = c || !e->konst;
        if (t.is_class() && e->ty.is_class()) {
            if (!const_ok) fail("`const`-Objekt kann nicht an eine nicht-konstante Referenz gebunden werden", span);
            if (!e->lvalue && !c) fail("temporäres Objekt kann nicht an eine nicht-konstante Referenz gebunden werden", span);
            a.kind = ArgK::Ref;
            a.e = class_value(e, t.cls, span);
            return a;
        }
        if (t == e->ty && e->lvalue && const_ok) {
            a.kind = ArgK::Ref;
            a.e = e;
            return a;
        }
        if (c && t.is_scalar()) {
            a.kind = ArgK::RefTemp;
            a.e = convert(e, t, span);
            a.ty = t;
            return a;
        }
        fail("`" + type_name(e->ty) + "` kann nicht an `" + type_name(to) + "` gebunden werden", span);
    }
    if (to.is_class()) {
        a.kind = ArgK::ClassVal;
        a.e = class_value(e, to.cls, span);
        a.cls = to.cls;
        return a;
    }
    a.e = convert(e, to, span);
    return a;
}

// ----- Überladungsauflösung ------------------------------------------------------

std::optional<std::vector<int>> Sema::score(FnId f, const TExprP* obj, const std::vector<TExprP>& args) const {
    const Func& func = funcs_[f];
    std::vector<int> ranks;
    if (func.kind == FnKind::Method && !func.is_static) {
        if (!obj || !*obj) return std::nullopt;
        if ((*obj)->konst && !func.is_const) return std::nullopt;
        ranks.push_back((*obj)->ty == Type::class_(*func.cls) ? 0 : 2);
    }
    size_t n = func.params.size();
    if (args.size() > n && !func.variadic) return std::nullopt;
    for (size_t i = args.size(); i < n; ++i)
        if (!func.params[i].def) return std::nullopt;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i < n) {
            auto r = rank(args[i], func.params[i].ty);
            if (!r) return std::nullopt;
            ranks.push_back(*r);
        } else if (args[i]->ty.is_scalar() || args[i]->ty.is(TypeKind::Array)) {
            ranks.push_back(0);
        } else {
            return std::nullopt;
        }
    }
    return ranks;
}

FnId Sema::pick(const std::vector<Scored>& cands, const std::string& what, const std::vector<TExprP>& args,
                Span span) const {
    if (cands.empty()) {
        std::string types;
        for (size_t i = 0; i < args.size(); ++i) types += (i ? ", " : "") + type_name(args[i]->ty);
        fail("keine passende Überladung von `" + what + "` für (" + types + ")", span);
    }
    auto not_worse = [](const std::vector<int>& r, const std::vector<int>& s) {
        if (r.size() != s.size()) return false;
        for (size_t i = 0; i < r.size(); ++i)
            if (r[i] > s[i]) return false;
        return true;
    };
    std::vector<const Scored*> best;
    for (const auto& c : cands) {
        bool ok = std::all_of(cands.begin(), cands.end(),
                              [&](const Scored& o) { return o.f == c.f || not_worse(c.ranks, o.ranks); });
        if (ok) best.push_back(&c);
    }
    if (best.size() == 1) {
        const Scored* b = best[0];
        bool unique = std::all_of(cands.begin(), cands.end(),
                                  [&](const Scored& o) { return o.f == b->f || o.ranks != b->ranks; });
        if (unique) return b->f;
    }
    // Gleich gut: eine gewöhnliche Funktion hat Vorrang vor einer Template-Instanz,
    // ein Template mit festen Parametern vor einem variadischen (ist spezieller).
    if (!best.empty()) {
        bool all_equal = std::all_of(best.begin(), best.end(), [&](const Scored* x) { return x->ranks == best[0]->ranks; });
        if (all_equal) {
            for (int level = 0; level < 2; ++level) {
                std::vector<FnId> pick_set;
                for (const auto& c : cands) {
                    if (c.ranks != best[0]->ranks) continue;
                    const Func& f = funcs_[c.f];
                    if (level == 0 ? !f.from_template : (f.from_template && !f.from_variadic)) pick_set.push_back(c.f);
                }
                if (pick_set.size() == 1) return pick_set[0];
                if (!pick_set.empty()) break;
            }
        }
    }
    fail("Aufruf von `" + what + "` ist mehrdeutig", span);
}

FnId Sema::resolve(const std::vector<FnId>& cands, const TExprP* obj, const std::vector<TExprP>& args,
                   const std::string& what, Span span) const {
    std::vector<Scored> scored;
    for (FnId f : cands)
        if (auto s = score(f, obj, args)) scored.push_back(Scored{f, *s});
    if (scored.empty() && obj && *obj && (*obj)->konst) {
        auto mutable_obj = make_ref_count_ptr<TExpr>(**obj);
        mutable_obj->konst = false;
        TExprP m = mutable_obj;
        if (std::any_of(cands.begin(), cands.end(), [&](FnId f) { return score(f, &m, args).has_value(); })) {
            fail("`" + what + "` ist keine `const`-Methode und kann für ein konstantes Objekt nicht aufgerufen werden",
                 span);
        }
    }
    return pick(scored, what, args, span);
}

std::vector<TArg> Sema::build_args(FnId f, const std::vector<TExprP>& args, Span span) {
    const Func func = funcs_[f];
    std::vector<TArg> out;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i < func.params.size()) {
            out.push_back(convert_arg(args[i], func.params[i].ty, span));
        } else {
            TArg a;
            a.e = args[i];
            out.push_back(a);
        }
    }
    for (size_t i = args.size(); i < func.params.size(); ++i) {
        const ast::Expr& d = *func.params[i].def;
        out.push_back(convert_arg(expr(d), func.params[i].ty, d.span));
    }
    return out;
}

TExprP Sema::make_call(FnId f, TExprP obj, const std::vector<TExprP>& args, bool qualified, Span span) {
    funcs_[f].used = true;
    ensure_return_type(f, span);
    const Func func = funcs_[f];
    bool dispatch = func.is_virtual && !qualified && !func.is_static;
    if (!func.is_defined() && !dispatch) fail("`" + func.name + "` ist deklariert, aber nicht definiert", span);
    if (func.cls) check_access(*func.cls, func.access, func.name, span);
    std::vector<TArg> targs = build_args(f, args, span);
    bool sret = func.ret.is_class();
    TExprP this_ptr;
    ClassId oc = 0;
    if (obj && !func.is_static) {
        oc = obj->ty.cls;
        this_ptr = mk(TKind::AddrOf, Type::ptr(obj->ty, false));
        this_ptr->a = obj;
    }
    TExprP call;
    if (dispatch) {
        call = mk(TKind::VCall, Type::void_());
        call->a = this_ptr;
        call->cls = oc;
        call->cls2 = *func.self_class;
        call->s = classes_[oc].vtable[*func.slot].field;
    } else {
        call = mk(TKind::Call, Type::void_());
        call->s = func.c_name;
        if (this_ptr) {
            ClassId sc = func.self_class.value_or(oc);
            if (sc == oc) {
                call->a = this_ptr;
            } else {
                call->a = mk(TKind::Cast, Type::ptr(Type::class_(sc), false));
                call->a->a = this_ptr;
            }
        }
    }
    call->args = std::move(targs);
    call->flag = sret;
    if (func.ret.is(TypeKind::Ref)) {
        const Type& t = func.ret.elem();
        if (t.is(TypeKind::Ostream)) {
            call->ty = Type::ostream();
            return call;
        }
        call->ty = Type::ptr(t, func.ret.konst);
        return deref(call, t, func.ret.konst);
    }
    call->ty = func.ret;
    return call;
}

std::optional<FnId> Sema::find_operator(const std::string& sym, const TExprP& l, const TExprP* r, Span span) {
    std::string name = "operator" + sym;
    std::vector<TExprP> member_args, free_args{l};
    if (r) {
        member_args.push_back(*r);
        free_args.push_back(*r);
    }
    std::vector<Scored> scored;
    if (l->ty.is_class()) {
        if (auto ms = method_candidates(l->ty.cls, name, member_args, false, {}, span)) {
            for (FnId f : *ms)
                if (auto s = score(f, &l, member_args)) scored.push_back(Scored{f, *s});
        }
    }
    std::vector<FnId> frees;
    if (auto it = free_fns_.find(name); it != free_fns_.end()) frees = it->second;
    for (FnId f : template_candidates(name, false, {}, free_args, span)) frees.push_back(f);
    for (FnId f : frees)
        if (auto s = score(f, nullptr, free_args)) scored.push_back(Scored{f, *s});
    if (scored.empty()) return std::nullopt;
    return pick(scored, name, free_args, span);
}

TExprP Sema::operator_call(FnId f, const TExprP& l, const TExprP* r, Span span) {
    if (funcs_[f].kind == FnKind::Method) {
        std::vector<TExprP> args;
        if (r) args.push_back(*r);
        return make_call(f, l, args, false, span);
    }
    std::vector<TExprP> args{l};
    if (r) args.push_back(*r);
    return make_call(f, nullptr, args, false, span);
}

TExprP Sema::overloaded(const std::string& sym, const TExprP& l, const TExprP* r, Span span) {
    if (auto f = find_operator(sym, l, r, span)) return operator_call(*f, l, r, span);
    std::string types = r ? "`" + type_name(l->ty) + "` und `" + type_name((*r)->ty) + "`" : "`" + type_name(l->ty) + "`";
    fail("kein passender `operator" + sym + "` für " + types, span);
}

TExprP Sema::assign_class(const TExprP& dst, const TExprP& src, Span span) {
    ClassId c = dst->ty.cls;
    if (!dst->lvalue) fail("Zuweisung an ein temporäres Objekt", span);
    if (dst->konst) fail("Zuweisung an ein `const`-Objekt", span);
    auto f = find_operator("=", dst, &src, span);
    if (!f) {
        fail("kein passender `operator=` für `" + type_name(dst->ty) + "` und `" + type_name(src->ty) + "`", span);
    }
    if (funcs_[*f].implicit == Implicit::Assign) {
        auto e = mk_lv(TKind::ClassAssign, Type::class_(c), false);
        e->a = dst;
        e->b = class_value(src, c, span);
        e->cls = c;
        return e;
    }
    return operator_call(*f, dst, &src, span);
}

// ----- Initialisierung von Objekten ------------------------------------------------

void Sema::require_concrete(ClassId c, Span span) const {
    if (classes_[c].is_abstract) {
        fail("von der abstrakten Klasse `" + classes_[c].name + "` kann kein Objekt erzeugt werden", span);
    }
}

VarInitP Sema::ctor_call(FnId f, const std::vector<TExprP>& args, Span span) {
    funcs_[f].used = true;
    const Func func = funcs_[f];
    if (func.cls) check_access(*func.cls, func.access, func.name, span);
    if (!func.is_defined()) fail("Konstruktor `" + func.name + "` ist deklariert, aber nicht definiert", span);
    auto v = vi(VIK::Ctor);
    v->func = func.c_name;
    v->args = build_args(f, args, span);
    return v;
}

VarInitP Sema::default_init(ClassId c, Span span) {
    if (classes_[c].trivial_default) return vi(VIK::None);
    if (!classes_[c].default_ctor) fail("`" + classes_[c].name + "` hat keinen Standardkonstruktor", span);
    return ctor_call(*classes_[c].default_ctor, {}, span);
}

VarInitP Sema::ctor_init(ClassId c, std::vector<TExprP> args, bool brace, Span span) {
    if (args.size() == 1 && args[0]->ty.is_class() && is_derived(args[0]->ty.cls, c)) {
        return vi_expr(class_value(args[0], c, span));
    }
    if (brace && classes_[c].aggregate) return aggregate_init(c, args, span);
    if (args.empty()) {
        // Wert-Initialisierung
        auto d = classes_[c].default_ctor;
        if (d && !funcs_[*d].implicit) return default_init(c, span);
        if (classes_[c].trivial_default) return vi(VIK::Zero);
        auto seq = vi(VIK::Seq);
        seq->seq = {vi(VIK::Zero), default_init(c, span)};
        return seq;
    }
    std::vector<FnId> ctors = classes_[c].ctors;
    for (FnId t : ctor_template_candidates(c, args, span)) ctors.push_back(t);
    FnId f = resolve(ctors, nullptr, args, classes_[c].name, span);
    return ctor_call(f, args, span);
}

VarInitP Sema::aggregate_init(ClassId c, const std::vector<TExprP>& args, Span span) {
    std::vector<FieldInfo> fields = classes_[c].fields;
    if (args.size() > fields.size()) fail("zu viele Initialisierer für `" + classes_[c].name + "`", span);
    auto out = vi(VIK::Aggregate);
    for (size_t i = 0; i < fields.size(); ++i) {
        const FieldInfo& f = fields[i];
        VarInitP init;
        if (i < args.size()) {
            if (f.ty.is(TypeKind::Array)) fail("verschachtelte Initialisierer werden nicht unterstützt", span);
            init = f.ty.is_class() ? vi_expr(class_value(args[i], f.ty.cls, span)) : vi_expr(convert(args[i], f.ty, span));
        } else if (f.init) {
            init = init_for(f.ty, *f.init, f.span);
        } else if (f.ty.is_class()) {
            init = ctor_init(f.ty.cls, {}, true, span);
        } else {
            init = vi(VIK::Zero);
        }
        out->fields.push_back(AggField{f.c_name, f.ty, init});
    }
    return out;
}

std::vector<TExprP> Sema::exprs(const std::vector<ast::ExprP>& list) {
    std::vector<TExprP> out;
    for (const auto& e : list) out.push_back(expr(*e));
    return out;
}

VarInitP Sema::class_init(ClassId c, const ast::Init& init, Span span) {
    switch (init.kind) {
        case ast::Init::None: return default_init(c, span);
        case ast::Init::Assign: return ctor_init(c, {expr(*init.expr)}, false, init.expr->span);
        case ast::Init::Paren: return ctor_init(c, exprs(init.list), false, span);
        case ast::Init::Brace: return ctor_init(c, exprs(init.list), true, span);
    }
    return vi(VIK::None);
}

VarInitP Sema::init_for(const Type& ty, const ast::Init& init, Span span) {
    if (ty.is_class()) return class_init(ty.cls, init, span);
    if (ty.is(TypeKind::Array) && ty.elem().is_class()) {
        ClassId ec = ty.elem().cls;
        require_concrete(ec, span);
        if (init.kind == ast::Init::None) {
            VarInitP d = default_init(ec, span);
            if (d->kind == VIK::None) return d;
            auto v = vi(VIK::Each);
            v->seq = {d};
            return v;
        }
        if (init.kind != ast::Init::Brace) fail("Arrays werden mit `{...}` initialisiert", span);
        if (init.list.size() > ty.len) fail("zu viele Initialisierer für das Array", span);
        auto v = vi(VIK::Elements);
        for (size_t k = 0; k < ty.len; ++k) {
            if (k < init.list.size()) v->seq.push_back(ctor_init(ec, {expr(*init.list[k])}, false, init.list[k]->span));
            else v->seq.push_back(ctor_init(ec, {}, true, span));
        }
        return v;
    }
    if (ty.is(TypeKind::Array)) {
        if (init.kind == ast::Init::None) return vi(VIK::None);
        if (init.kind != ast::Init::Brace) fail("Arrays werden mit `{...}` initialisiert", span);
        if (init.list.size() > ty.len) fail("zu viele Initialisierer für das Array", span);
        auto v = vi(VIK::Array);
        for (const auto& i : init.list) v->items.push_back(convert(expr(*i), ty.elem(), i->span));
        return v;
    }
    switch (init.kind) {
        case ast::Init::None: return vi(VIK::None);
        case ast::Init::Assign: return vi_expr(convert(expr(*init.expr), ty, init.expr->span));
        case ast::Init::Paren:
        case ast::Init::Brace:
            if (init.list.size() == 1) return vi_expr(convert(expr(*init.list[0]), ty, init.list[0]->span));
            if (init.list.empty() && init.kind == ast::Init::Brace) return vi(VIK::Zero);
            fail("zu viele Initialisierer", span);
    }
    return vi(VIK::None);
}

// ----- Ausdrücke -------------------------------------------------------------

TExprP Sema::expr(const ast::Expr& e) {
    Span span = e.span;
    switch (e.kind) {
        case EK::Int: return int_literal(e.ival, e.suf, span);
        case EK::Float:
            if (e.flag) return mk_text(TKind::Lit, float_text(e.fval) + "f", Type::of(Prim::Float));
            return mk_text(TKind::Lit, float_text(e.fval), Type::of(Prim::Double));
        case EK::Char: return mk_text(TKind::Lit, c_char(static_cast<unsigned char>(e.ival)), Type::of(Prim::Char));
        case EK::Str: return mk_text(TKind::Lit, c_string(e.s1), Type::ptr(Type::of(Prim::Char), true));
        case EK::Bool: return mk_text(TKind::Lit, e.flag ? "true" : "false", Type::of(Prim::Bool));
        case EK::Null: return mk_text(TKind::Lit, "NULL", Type::nullptr_());
        case EK::This:
            if (!cx_.has_this) fail("`this` gibt es nur in nicht-statischen Methoden", span);
            return mk_text(TKind::Var, "this", Type::ptr(Type::class_(*cx_.cls), cx_.this_const));
        case EK::Name: return name_expr(e.s1, span);
        case EK::Scoped: {
            ClassId cid = scoped_class(e);
            ClassId owner;
            StaticInfo st;
            if (!find_static(cid, e.s2, owner, st)) fail("`" + e.s1 + "::" + e.s2 + "` ist kein statisches Feld", span);
            check_access(owner, st.access, e.s2, span);
            require_defined(owner, st, span);
            auto v = mk_lv(TKind::Var, st.ty, st.konst);
            v->s = st.c_name;
            return v;
        }
        case EK::Construct: {
            Type ty = resolve_type(e.type(), span);
            if (ty.is_class()) {
                require_complete(ty, span);
                require_concrete(ty.cls, span);
                auto c = mk(TKind::Construct, ty);
                c->cls = ty.cls;
                c->init = ctor_init(ty.cls, exprs(e.args), e.flag, span);
                return c;
            }
            if (!ty.is_arith()) fail("ungültiger Typ für eine Konstruktion", span);
            if (e.args.empty()) return mk_text(TKind::Lit, "0", ty);
            if (e.args.size() > 1) fail("zu viele Argumente für eine Umwandlung", span);
            TExprP v = expr(*e.args[0]);
            if (!v->ty.is_scalar()) fail("ungültige Umwandlung", span);
            auto c = mk(TKind::Cast, ty);
            c->a = v;
            return c;
        }
        case EK::Call: return call_expr(*e.a, e.args, span);
        case EK::Member: return field_access(object_of(*e.a, e.flag, span), e.s1, span);
        case EK::Index: {
            TExprP av = expr(*e.a);
            TExprP iv = expr(*e.b);
            if (av->ty.is_class()) return overloaded("[]", av, &iv, span);
            if (!iv->ty.is_integer()) fail("Index muss eine Ganzzahl sein", e.b->span);
            Type elem;
            bool konst;
            if (av->ty.is(TypeKind::Ptr)) {
                elem = av->ty.elem();
                konst = av->ty.konst;
            } else if (av->ty.is(TypeKind::Array)) {
                elem = av->ty.elem();
                konst = av->konst;
            } else {
                fail("`" + type_name(av->ty) + "` kann nicht indiziert werden", span);
            }
            auto x = mk_lv(TKind::Index, elem, konst);
            x->a = av;
            x->b = iv;
            return x;
        }
        case EK::Comma: {
            TExprP av = expr(*e.a);
            TExprP bv = expr(*e.b);
            auto c = mk(TKind::Comma, bv->ty);
            c->a = av;
            c->b = bv;
            c->lvalue = bv->lvalue;
            c->konst = bv->konst;
            return c;
        }
        case EK::PackExpand: fail("`...` (Pack-Expansion) ist nur in Templates erlaubt", span);
        case EK::Fold: fail("Fold-Ausdrücke sind nur in Templates mit Parameterpacks erlaubt", span);
        case EK::SizeofPack: fail("`sizeof...(" + e.s1 + ")` braucht ein Parameterpack", span);
        case EK::Unary: return unary(e.uop, *e.a, span);
        case EK::Binary: return binary(e.bop, *e.a, *e.b, span);
        case EK::Assign: return assign(e);
        case EK::Cond: {
            TExprP cv = cond(*e.a);
            TExprP av = expr(*e.b);
            TExprP bv = expr(*e.c);
            const Type &x = av->ty, &y = bv->ty;
            Type ty;
            if (x.is_arith() && y.is_arith()) ty = Type::of(common(x.prim, y.prim));
            else if (x.is(TypeKind::Ptr) && y.is(TypeKind::NullPtr)) ty = x;
            else if (x.is(TypeKind::NullPtr) && y.is(TypeKind::Ptr)) ty = y;
            else if (x == y && (x.is(TypeKind::Ptr) || x.is_void())) ty = x;
            else if (x.is_class() && y.is_class() && x.cls == y.cls) ty = x;
            else fail("`?:` mit unverträglichen Typen `" + type_name(x) + "` und `" + type_name(y) + "`", span);
            auto c = mk(TKind::Cond, ty);
            if (ty.is_class()) {
                // zwei Lvalues ergeben wieder einen Lvalue (ohne Kopie)
                c->lvalue = av->lvalue && bv->lvalue;
                c->konst = av->konst || bv->konst;
            }
            c->a = cv;
            c->b = av;
            c->c = bv;
            return c;
        }
        case EK::Cast: {
            Type ty = resolve_type(e.type(), span);
            TExprP v = expr(*e.a);
            const Type& vt = v->ty;
            bool ok = ty.is_void() || (ty.is_arith() && vt.is_arith()) ||
                      (ty.is(TypeKind::Ptr) && (vt.is_pointer() || vt.is(TypeKind::Array))) ||
                      (ty.is(TypeKind::Ptr) && vt.is_integer()) || (ty.is_integer() && vt.is(TypeKind::Ptr));
            if (!ok) fail("Umwandlung von `" + type_name(vt) + "` nach `" + type_name(ty) + "` wird nicht unterstützt", span);
            auto c = mk(TKind::Cast, ty);
            c->a = v;
            return c;
        }
        case EK::New: {
            Type ty = resolve_type(e.type(), span);
            VarInitP init;
            if (ty.is_class()) {
                require_complete(ty, span);
                require_concrete(ty.cls, span);
                init = e.flag ? ctor_init(ty.cls, exprs(e.args), true, span) : default_init(ty.cls, span);
            } else if (ty.is_scalar()) {
                if (!e.flag) init = vi(VIK::None);
                else if (e.args.empty()) init = vi(VIK::Zero);
                else if (e.args.size() == 1) init = vi_expr(convert(expr(*e.args[0]), ty, e.args[0]->span));
                else fail("zu viele Initialisierer für `new`", span);
            } else {
                fail("`new " + type_name(ty) + "` wird nicht unterstützt", span);
            }
            auto n = mk(TKind::New, Type::ptr(ty, false));
            n->init = init;
            return n;
        }
        case EK::Delete: {
            TExprP p = expr(*e.a);
            if (!p->ty.is(TypeKind::Ptr)) fail("`delete` braucht einen Zeiger, nicht `" + type_name(p->ty) + "`", span);
            auto d = mk(TKind::Delete, Type::void_());
            d->a = p;
            const Type& t = p->ty.elem();
            if (t.is_void()) fail("`delete` auf `void*`", span);
            if (t.is_class()) {
                const Class& cls = classes_[t.cls];
                const Func df = funcs_[*cls.dtor];
                check_access(t.cls, df.access, df.name, span);
                if (cls.trivial_dtor) {
                    d->del = DeleteK::Plain;
                } else if (df.is_virtual) {
                    d->del = DeleteK::Virtual;
                    d->cls = t.cls;
                    d->cls2 = df.self_class.value_or(t.cls);
                    d->s = cls.vtable[*df.slot].field;
                } else {
                    d->del = DeleteK::Dtor;
                    d->s = df.c_name;
                    d->cls2 = df.self_class.value_or(t.cls);
                }
            }
            return d;
        }
    }
    fail("unbekannter Ausdruck", span);
}

TExprP Sema::cond(const ast::Expr& e) {
    TExprP v = expr(e);
    if (!(v->ty.is_scalar() || v->ty.is(TypeKind::Array))) {
        fail("Bedingung vom Typ `" + type_name(v->ty) + "` ist nicht erlaubt", e.span);
    }
    return v;
}

TExprP Sema::name_expr(const std::string& name, Span span) {
    if (const Local* l = lookup_local(name)) return local_expr(*l);
    if (cx_.cls) {
        ClassId owner;
        FieldInfo f;
        std::string path;
        if (find_field(*cx_.cls, name, owner, f, path)) {
            if (!cx_.has_this) fail("Feld `" + name + "` gibt es in einer statischen Methode nicht", span);
            check_access(owner, f.access, name, span);
            auto x = mk_lv(TKind::Field, f.ty, cx_.this_const || f.konst);
            x->a = this_obj();
            x->s = path;
            return x;
        }
        StaticInfo st;
        if (find_static(*cx_.cls, name, owner, st)) {
            check_access(owner, st.access, name, span);
            require_defined(owner, st, span);
            auto v = mk_lv(TKind::Var, st.ty, st.konst);
            v->s = st.c_name;
            return v;
        }
        if (find_methods(*cx_.cls, name)) fail("Methode `" + name + "` muss aufgerufen werden", span);
        // statische Elemente umschliessender Klassen sind ohne Qualifikation sichtbar
        for (auto o = classes_[*cx_.cls].outer; o; o = classes_[*o].outer) {
            if (find_static(*o, name, owner, st)) {
                check_access(owner, st.access, name, span);
                require_defined(owner, st, span);
                auto v = mk_lv(TKind::Var, st.ty, st.konst);
                v->s = st.c_name;
                return v;
            }
        }
    }
    auto g = globals_.find(name);
    if (g != globals_.end()) {
        auto v = mk_lv(TKind::Var, g->second.ty, g->second.konst);
        v->s = g->second.c_name;
        return v;
    }
    if (name == "cout") return mk_text(TKind::Var, "stdout", Type::ostream());
    if (name == "cerr") return mk_text(TKind::Var, "stderr", Type::ostream());
    if (name == "endl") fail("`endl` kann nur mit `<<` ausgegeben werden", span);
    if (free_fns_.count(name)) {
        fail("Funktion `" + name + "` muss aufgerufen werden (Funktionszeiger werden nicht unterstützt)", span);
    }
    fail("unbekannter Name `" + name + "`", span);
}

TExprP Sema::object_of(const ast::Expr& o, bool arrow, Span span) {
    TExprP v = expr(o);
    if (arrow) {
        if (v->ty.is(TypeKind::Ptr) && v->ty.elem().is_class()) return deref(v, v->ty.elem(), v->ty.konst);
        fail("`->` braucht einen Zeiger auf ein Objekt, nicht `" + type_name(v->ty) + "`", span);
    }
    if (v->ty.is_class()) return v;
    if (v->ty.is(TypeKind::Ptr)) fail("für Zeiger `->` statt `.` verwenden", span);
    fail("`.` braucht ein Objekt, nicht `" + type_name(v->ty) + "`", span);
}

TExprP Sema::field_access(const TExprP& obj, const std::string& name, Span span) {
    ClassId cls = obj->ty.cls;
    ClassId owner;
    FieldInfo f;
    std::string path;
    if (find_field(cls, name, owner, f, path)) {
        check_access(owner, f.access, name, span);
        auto x = mk_lv(TKind::Field, f.ty, obj->konst || f.konst);
        x->a = obj;
        x->s = path;
        return x;
    }
    StaticInfo st;
    if (find_static(cls, name, owner, st)) {
        check_access(owner, st.access, name, span);
        require_defined(owner, st, span);
        auto v = mk_lv(TKind::Var, st.ty, st.konst);
        v->s = st.c_name;
        return v;
    }
    if (find_methods(cls, name)) fail("Methode `" + name + "` muss aufgerufen werden", span);
    fail("`" + classes_[cls].name + "` hat kein Element `" + name + "`", span);
}

TExprP Sema::call_expr(const ast::Expr& callee, const std::vector<ast::ExprP>& args_ast, Span span) {
    switch (callee.kind) {
        case EK::Name: {
            const std::string& n = callee.s1;
            if (lookup_local(n)) fail("`" + n + "` ist keine Funktion", span);
            std::vector<TExprP> args = exprs(args_ast);
            if (cx_.cls) {
                if (auto ms = method_candidates(*cx_.cls, n, args, callee.has_targs, callee.targs, span)) {
                    TExprP obj = cx_.has_this ? this_obj() : nullptr;
                    FnId f = resolve(*ms, obj ? &obj : nullptr, args, n, span);
                    return make_call(f, obj, args, false, span);
                }
                // statische Methoden umschliessender Klassen
                for (auto o = classes_[*cx_.cls].outer; o; o = classes_[*o].outer) {
                    if (auto ms = method_candidates(*o, n, args, callee.has_targs, callee.targs, span)) {
                        FnId f = resolve(*ms, nullptr, args, n, span);
                        return make_call(f, nullptr, args, false, span);
                    }
                }
            }
            if (callee.has_targs) {
                std::vector<FnId> cands = template_candidates(n, true, callee.targs, args, span);
                FnId f = resolve(cands, nullptr, args, n, span);
                return make_call(f, nullptr, args, false, span);
            }
            auto it = free_fns_.find(n);
            if (it == free_fns_.end() && !fn_templates_.count(n)) fail("unbekannte Funktion `" + n + "`", span);
            std::vector<FnId> fs;
            if (it != free_fns_.end()) fs = it->second;
            for (FnId f : template_candidates(n, false, {}, args, span)) fs.push_back(f);
            FnId f = resolve(fs, nullptr, args, n, span);
            return make_call(f, nullptr, args, false, span);
        }
        case EK::Scoped: {
            ClassId cid = scoped_class(callee);
            std::vector<TExprP> args = exprs(args_ast);
            auto ms = method_candidates(cid, callee.s2, args, callee.has_targs, callee.targs, span);
            if (!ms) fail("`" + callee.s1 + "` hat keine Methode `" + callee.s2 + "`", span);
            TExprP obj = (cx_.has_this && cx_.cls && is_derived(*cx_.cls, cid)) ? this_obj() : nullptr;
            FnId f = resolve(*ms, obj ? &obj : nullptr, args, callee.s2, span);
            return make_call(f, obj, args, true, span);
        }
        case EK::Member: {
            TExprP obj = object_of(*callee.a, callee.flag, span);
            ClassId oc = obj->ty.cls;
            std::vector<TExprP> margs = exprs(args_ast);
            auto ms = method_candidates(oc, callee.s1, margs, callee.has_targs, callee.targs, span);
            if (!ms) {
                ClassId owner;
                FieldInfo fi;
                std::string path;
                if (find_field(oc, callee.s1, owner, fi, path)) fail("`" + callee.s1 + "` ist ein Feld, keine Methode", span);
                fail("`" + classes_[oc].name + "` hat keine Methode `" + callee.s1 + "`", span);
            }
            FnId f = resolve(*ms, &obj, margs, callee.s1, span);
            return make_call(f, obj, margs, false, span);
        }
        default: fail("nur Funktionen und Methoden können aufgerufen werden", span);
    }
}

TExprP Sema::unary(UnOp op, const ast::Expr& x, Span span) {
    TExprP v = expr(x);
    if (v->ty.is_class()) {
        const char* sym = nullptr;
        if (op == UnOp::Neg) sym = "-";
        else if (op == UnOp::Plus) sym = "+";
        else if (op == UnOp::Not) sym = "!";
        else if (op == UnOp::Addr) {
            if (!v->lvalue) fail("Adresse eines temporären Objekts", span);
            return unary_node(TKind::AddrOf, "", v, Type::ptr(v->ty, v->konst));
        } else {
            fail("dieser Operator ist für Objekte nicht überladbar", span);
        }
        return overloaded(sym, v, nullptr, span);
    }
    auto bad = [&]() -> TExprP { fail("Operator ist auf `" + type_name(v->ty) + "` nicht anwendbar", span); };
    switch (op) {
        case UnOp::Neg:
        case UnOp::Plus:
        case UnOp::BitNot: {
            if (!v->ty.is_arith()) return bad();
            Prim p = v->ty.prim;
            if (op == UnOp::BitNot && !is_integer(p)) return bad();
            const char* sym = op == UnOp::Neg ? "-" : op == UnOp::Plus ? "+" : "~";
            Type ty = is_integer(p) ? Type::of(promote(p)) : v->ty;
            return unary_node(TKind::Unary, sym, v, ty);
        }
        case UnOp::Not:
            if (!(v->ty.is_scalar() || v->ty.is(TypeKind::Array))) return bad();
            return unary_node(TKind::Unary, "!", v, Type::of(Prim::Bool));
        case UnOp::Deref:
            if (v->ty.is(TypeKind::Ptr) && !v->ty.elem().is_void()) return deref(v, v->ty.elem(), v->ty.konst);
            if (v->ty.is(TypeKind::Array)) return deref(v, v->ty.elem(), v->konst);
            return bad();
        case UnOp::Addr:
            if (!v->lvalue) fail("Adresse eines Werts ohne Speicherort", span);
            if (v->ty.is(TypeKind::Array)) fail("Adresse eines Arrays wird nicht unterstützt", span);
            return unary_node(TKind::AddrOf, "", v, Type::ptr(v->ty, v->konst));
        case UnOp::PreInc:
        case UnOp::PreDec:
        case UnOp::PostInc:
        case UnOp::PostDec: {
            if (!v->lvalue || v->konst || !(v->ty.is_arith() || v->ty.is(TypeKind::Ptr))) {
                fail("`++`/`--` braucht eine veränderbare Zahl oder einen Zeiger", span);
            }
            const char* sym = (op == UnOp::PreInc || op == UnOp::PostInc) ? "++" : "--";
            TKind k = (op == UnOp::PreInc || op == UnOp::PreDec) ? TKind::Unary : TKind::Postfix;
            return unary_node(k, sym, v, v->ty);
        }
    }
    return bad();
}

TExprP Sema::binary(BinOp op, const ast::Expr& l, const ast::Expr& r, Span span) {
    TExprP lv = expr(l);
    if (op == BinOp::Shl && lv->ty.is(TypeKind::Ostream)) {
        auto print = mk(TKind::Print, Type::ostream());
        print->a = lv;
        if (r.kind == EK::Name && r.s1 == "endl" && !lookup_local("endl")) {
            print->print = PrintK::Endl;
            return print;
        }
        if (r.kind == EK::Str) {
            print->print = PrintK::Str;
            print->s = r.s1;
            return print;
        }
        TExprP rv = expr(r);
        const char* conv = nullptr;
        const Type& t = rv->ty;
        if (t.is_arith()) conv = printf_conv(t.prim);
        else if ((t.is(TypeKind::Ptr) || t.is(TypeKind::Array)) && t.elem().is_prim(Prim::Char)) conv = "%s";
        else if (t.is(TypeKind::Ptr)) conv = "%p";
        if (conv) {
            print->print = PrintK::Fmt;
            print->s = conv;
            print->b = rv;
            return print;
        }
        return overloaded("<<", lv, &rv, span);
    }
    TExprP rv = expr(r);
    if (lv->ty.is_class() || rv->ty.is_class()) return overloaded(ast::binop_symbol(op), lv, &rv, span);
    return builtin_binary(op, lv, rv, span);
}

TExprP Sema::builtin_binary(BinOp op, const TExprP& l, const TExprP& r, Span span) {
    auto bad = [&]() -> TExprP {
        fail(std::string("Operator `") + ast::binop_symbol(op) + "` ist nicht anwendbar auf `" + type_name(l->ty) +
                 "` und `" + type_name(r->ty) + "`",
             span);
    };
    auto ptr_elem = [](const Type& t) -> std::optional<std::pair<Type, bool>> {
        if (t.is(TypeKind::Ptr)) return std::make_pair(t.elem(), t.konst);
        if (t.is(TypeKind::Array)) return std::make_pair(t.elem(), false);
        return std::nullopt;
    };
    const Type &lt = l->ty, &rt = r->ty;
    Type ty;
    switch (op) {
        case BinOp::And:
        case BinOp::Or: {
            auto ok = [](const Type& t) { return t.is_scalar() || t.is(TypeKind::Array); };
            if (!ok(lt) || !ok(rt)) return bad();
            auto e = mk(TKind::Logical, Type::of(Prim::Bool));
            e->flag = op == BinOp::And;
            e->a = l;
            e->b = r;
            return e;
        }
        case BinOp::Add:
        case BinOp::Sub:
            if (auto pe = ptr_elem(lt); pe && rt.is_integer()) {
                ty = Type::ptr(pe->first, pe->second);
                break;
            }
            if (auto pe = ptr_elem(rt); op == BinOp::Add && pe && lt.is_integer()) {
                ty = Type::ptr(pe->first, pe->second);
                break;
            }
            if (op == BinOp::Sub) {
                auto a = ptr_elem(lt), b = ptr_elem(rt);
                if (a && b && a->first == b->first && a->second == b->second) {
                    ty = Type::of(Prim::Long);
                    break;
                }
            }
            [[fallthrough]];
        case BinOp::Mul:
        case BinOp::Div:
            if (!lt.is_arith() || !rt.is_arith()) return bad();
            ty = Type::of(common(lt.prim, rt.prim));
            break;
        case BinOp::Rem:
        case BinOp::BitAnd:
        case BinOp::BitOr:
        case BinOp::BitXor:
            if (!lt.is_integer() || !rt.is_integer()) return bad();
            ty = Type::of(common(lt.prim, rt.prim));
            break;
        case BinOp::Shl:
        case BinOp::Shr:
            if (!lt.is_integer() || !rt.is_integer()) return bad();
            ty = Type::of(promote(lt.prim));
            break;
        default: {  // Vergleiche
            bool ok;
            if (lt.is_arith() && rt.is_arith()) {
                ok = true;
            } else if (lt.is(TypeKind::NullPtr)) {
                ok = rt.is_pointer() || rt.is(TypeKind::Array);
            } else if (rt.is(TypeKind::NullPtr)) {
                ok = lt.is_pointer() || lt.is(TypeKind::Array);
            } else {
                auto a = ptr_elem(lt), b = ptr_elem(rt);
                ok = a && b && (a->first == b->first || a->first.is_void() || b->first.is_void());
            }
            if (!ok) return bad();
            ty = Type::of(Prim::Bool);
        }
    }
    auto e = mk_text(TKind::Binary, ast::binop_symbol(op), ty);
    e->a = l;
    e->b = r;
    return e;
}

TExprP Sema::assign(const ast::Expr& e) {
    Span span = e.span;
    TExprP lv = expr(*e.a);
    TExprP rv = expr(*e.b);
    std::string sym = e.has_bop ? std::string(ast::binop_symbol(e.bop)) + "=" : "=";
    if (lv->ty.is_class()) {
        if (!e.has_bop) return assign_class(lv, rv, span);
        return overloaded(sym, lv, &rv, span);
    }
    if (!lv->lvalue || lv->ty.is(TypeKind::Array) || lv->ty.is(TypeKind::Ostream)) {
        fail("diesem Ausdruck kann nichts zugewiesen werden", span);
    }
    if (lv->konst) fail("Zuweisung an einen `const`-Wert", span);
    TExprP value = rv;
    if (!e.has_bop) value = convert(rv, lv->ty, e.b->span);
    else builtin_binary(e.bop, lv, rv, span);  // nur Typprüfung
    auto x = mk_text(TKind::Assign, e.has_bop ? ast::binop_symbol(e.bop) : "", lv->ty);
    x->a = lv;
    x->b = value;
    return x;
}

}  // namespace cpp2c::sema
