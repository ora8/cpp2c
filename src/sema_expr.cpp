// Semantics, part 2: expressions – name resolution, conversions,
// overload resolution, operator overloading, direct and virtual calls.

#include <algorithm>
#include <charconv>
#include <cmath>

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
    fail("number is too large for every suitable type", span);
}

/// The shortest text that reads back as `v` (`float` values with the precision of `float`).
template <typename F>
std::string float_text(F v) {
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

// ----- Lookup ------------------------------------------------------------------

const Local* Sema::lookup_local(const std::string& name) const {
    for (auto it = cx_.scopes.rbegin(); it != cx_.scopes.rend(); ++it) {
        auto f = it->find(name);
        if (f != it->end()) return &f->second;
    }
    // in a lambda: static locals of the enclosing function (they are not captured)
    if (cx_.cls && cx_.cls < classes_.size()) {
        const auto& st = classes_[*cx_.cls].static_locals;
        if (auto f = st.find(name); f != st.end()) return &f->second;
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
    if (cx_.this_ptr) return deref(cx_.this_ptr, ct, cx_.this_const);
    return deref(mk_text(TKind::Var, "this", Type::ptr(ct, cx_.this_const)), ct, cx_.this_const);
}

void Sema::ambiguous_member(ClassId cls, const std::string& name,
                            const std::vector<std::pair<ClassId, std::string>>& found, Span span) const {
    fail("`" + name + "` is ambiguous in `" + classes_[cls].name + "`: it is a member of `" +
             classes_[found[0].first].name + "` and of `" + classes_[found[1].first].name + "` (name one: `" +
             classes_[found[0].first].name + "::" + name + "`)",
         span);
}

bool Sema::find_field(ClassId cls, const std::string& name, ClassId& owner, FieldInfo& f, std::string& path,
                      Span span) const {
    auto own = [&](ClassId c) -> const FieldInfo* {
        for (const auto& x : classes_[c].fields)
            if (x.name == name) return &x;
        return nullptr;
    };
    std::vector<std::pair<ClassId, std::string>> found;
    find_in_bases(cls, "", [&](ClassId c) { return own(c) != nullptr; }, found);
    if (found.empty()) return false;
    if (found.size() > 1) ambiguous_member(cls, name, found, span);
    owner = found[0].first;
    f = *own(owner);
    if (std::ranges::count_if(classes_[owner].fields, [&](const FieldInfo& x) { return x.name == name; }) > 1)
        fail("reference to `" + name + "` is ambiguous (it is declared more than once in `" +
                 classes_[owner].name + "`)",
             span);
    path = found[0].second.empty() ? f.c_name : found[0].second + "." + f.c_name;
    return true;
}

bool Sema::find_static(ClassId cls, const std::string& name, ClassId& owner, StaticInfo& s, Span span) const {
    auto own = [&](ClassId c) -> const StaticInfo* {
        for (const auto& x : classes_[c].statics)
            if (x.name == name) return &x;
        return nullptr;
    };
    std::vector<std::pair<ClassId, std::string>> found;
    find_in_bases(cls, "", [&](ClassId c) { return own(c) != nullptr; }, found);
    if (found.empty()) return false;
    // the same static member through two paths is one entity (not ambiguous)
    for (const auto& x : found)
        if (x.first != found[0].first) ambiguous_member(cls, name, {found[0], x}, span);
    owner = found[0].first;
    s = *own(owner);
    return true;
}

std::optional<std::vector<FnId>> Sema::find_methods(ClassId cls, const std::string& name, Span span) const {
    auto own = [&](ClassId c) {
        std::vector<FnId> ms;
        for (FnId m : classes_[c].methods)
            if (funcs_[m].name == name) ms.push_back(m);
        // `using Base::name;`: the base's methods as well (unless hidden by one of the class)
        if (auto u = classes_[c].using_members.find(name); u != classes_[c].using_members.end())
            for (ClassId b : u->second)
                if (auto bm = find_methods(b, name, span))
                    for (FnId m : *bm)
                        if (std::ranges::none_of(ms, [&](FnId x) {
                                return funcs_[x].param_types() == funcs_[m].param_types() &&
                                       funcs_[x].is_const == funcs_[m].is_const;
                            }))
                            ms.push_back(m);
        return ms;
    };
    std::vector<std::pair<ClassId, std::string>> found;
    find_in_bases(cls, "", [&](ClassId c) { return !own(c).empty(); }, found);  // name hiding as in C++
    if (found.empty()) return std::nullopt;
    if (found.size() > 1) {
        // static methods found through two paths to the same class are not ambiguous
        bool same = std::ranges::all_of(found, [&](const auto& x) { return x.first == found[0].first; });
        if (!same || !std::ranges::all_of(own(found[0].first), [&](FnId m) { return funcs_[m].is_static; }))
            ambiguous_member(cls, name, found, span);
    }
    return own(found[0].first);
}

bool Sema::is_friend(ClassId owner) const {
    const Class& c = classes_[owner];
    std::optional<ClassId> mine = access_class();
    if (!mine && std::ranges::contains(c.friends, cx_.fn_name)) return true;
    if (!mine) return false;
    const std::string& me = classes_[*mine].name;
    const std::string simple = me.substr(me.rfind("::") == std::string::npos ? 0 : me.rfind("::") + 2);
    return std::ranges::contains(c.friend_classes, me) || std::ranges::contains(c.friend_classes, simple);
}

void Sema::check_access(ClassId owner, Access access, const std::string& what, Span span) const {
    std::optional<ClassId> mine = access_class();  // in a lambda: the class of the enclosing method
    bool ok =
        access == Access::Public ||
        (access == Access::Private && (mine == owner || is_nested_in(mine, owner) || is_friend(owner))) ||
        (access == Access::Protected &&
         ((mine && is_derived(*mine, owner)) || is_nested_in(mine, owner) || is_friend(owner)));
    if (ok) return;
    std::string kind = access == Access::Private ? "private" : "protected";
    fail("`" + classes_[owner].name + "::" + what + "` is " + kind, span);
}

void Sema::require_defined(ClassId owner, const StaticInfo& st, Span span) const {
    if (st.defined) return;
    const std::string& c = classes_[owner].name;
    const Type& et = st.ty.is(TypeKind::Array) ? st.ty.elem() : st.ty;
    std::string def = et.is_class()
                          ? type_name(et) + " " + c + "::" + st.name +
                                (st.ty.is(TypeKind::Array) ? "[" + std::to_string(st.ty.len) + "]" : "") + ";"
                          : "int " + c + "::" + st.name + " = 0;";
    fail("static field `" + c + "::" + st.name + "` is used but never defined (e.g. `" + def + "`)", span);
}

// ----- Conversions -------------------------------------------------------------

/// Library stream classes (`std::ostringstream`, … in lib/sstream) have a method
/// `ostream& __stream()`. Like the derived class in C++, such an object can be used
/// wherever a `std::ostream&` is expected: with `<<`, as an argument, for a reference.
std::optional<FnId> Sema::stream_method(ClassId cls) const {
    auto ms = find_methods(cls, "__stream");
    if (!ms) return std::nullopt;
    for (FnId f : *ms)
        if (funcs_[f].params.empty() && funcs_[f].ret.is(TypeKind::Ref) &&
            funcs_[f].ret.elem().is(TypeKind::Ostream))
            return f;
    return std::nullopt;
}

/// `e` as a stream: a stream itself or the stream of a library stream object, else null.
TExprP Sema::as_stream(const TExprP& e, Span span) {
    if (e->ty.is(TypeKind::Ostream)) return e;
    if (!e->ty.is_class()) return nullptr;
    auto f = stream_method(e->ty.cls);
    if (!f) return nullptr;
    if (e->konst) fail("cannot write to a `const` stream", span);
    return make_call(*f, e, {}, false, span);
}

/// An object with `operator bool()` in a condition, with `!`, `&&` or `||`
/// (C++ "contextual conversion to bool", also for `explicit operator bool`).
/// A class with a non-`explicit` `operator bool()`: converts implicitly to `bool` (and on to
/// other arithmetic types), as `std::bitset<N>::reference`.
bool Sema::implicit_bool(const Type& t) const {
    if (!t.is_class()) return false;
    auto ms = find_methods(t.cls, "operator bool");
    if (!ms) return false;
    for (FnId f : *ms)
        if (!funcs_[f].is_explicit) return true;
    return false;
}

/// A non-`explicit` conversion operator: `operator T()` (or else `operator bool()`). The object
/// converts implicitly to that number, enum or pointer, as `std::atomic<int>` to `int`.
std::optional<FnId> Sema::implicit_conv(const Type& t) const {
    if (!t.is_class()) return std::nullopt;
    for (const char* n : {"operator cast", "operator bool"})
        if (auto ms = find_methods(t.cls, n))
            for (FnId f : *ms)
                if (!funcs_[f].is_explicit) return f;
    return std::nullopt;
}

TExprP Sema::conv_call(const TExprP& v, FnId f, Span span) {
    FnId g = resolve({f}, &v, {}, funcs_[f].name, span);
    return make_call(g, v, {}, false, span);
}

/// GCC's atomic builtins, used by lib/atomic: `__atomic_load(&v, &r, order)`, … They are
/// generic, so there is one builtin function for each type of object (the first argument).
TExprP Sema::atomic_builtin(const std::string& n, const std::vector<TExprP>& args, Span span) {
    const Type i = Type::of(Prim::Int), b = Type::of(Prim::Bool), v = Type::void_();
    std::vector<Type> params;
    Type ret = v;
    std::string key = n;
    if (n == "__atomic_thread_fence" || n == "__atomic_signal_fence") {
        params = {i};
    } else {
        if (args.empty() || !args[0]->ty.is(TypeKind::Ptr))
            fail("`" + n + "` needs a pointer to the atomic object", span);
        const Type t = args[0]->ty.elem();
        if (!t.is_scalar())
            fail("`" + n + "` needs a number, enum or pointer, not `" + type_name(t) + "`", span);
        const Type p = Type::ptr(t, false), cp = Type::ptr(t, true);
        key += "|" + type_name(t);
        if (n == "__atomic_load")
            params = {cp, p, i};
        else if (n == "__atomic_store")
            params = {p, cp, i};
        else if (n == "__atomic_exchange")
            params = {p, cp, p, i};
        else if (n == "__atomic_compare_exchange") {
            params = {p, p, cp, b, i, i};
            ret = b;
        } else if (n == "__atomic_fetch_add" || n == "__atomic_fetch_sub" || n == "__atomic_fetch_and" ||
                   n == "__atomic_fetch_or" || n == "__atomic_fetch_xor") {
            if (!(t.is_integer() || t.is(TypeKind::Ptr)) || t.is_prim(Prim::Bool) || t.is_enum())
                fail("`" + n + "` needs an integer or a pointer, not `" + type_name(t) + "`", span);
            params = {p, t.is(TypeKind::Ptr) ? Type::of(Prim::Long) : t, i};  // a pointer: bytes
            ret = t;
        } else {
            fail("unknown function `" + n + "`", span);
        }
    }
    auto [it, fresh] = atomic_fns_.try_emplace(key, 0);
    if (fresh) {
        Func f;
        f.name = n;
        f.c_name = n;
        for (auto& t : params) {
            Param p;
            p.ty = t;
            f.params.push_back(p);
        }
        f.ret = ret;
        f.builtin = true;
        it->second = add_func(std::move(f));
    }
    FnId f = resolve({it->second}, nullptr, args, n, span);
    return make_call(f, nullptr, args, false, span);
}

TExprP Sema::truth(const TExprP& v, Span span) {
    if (!v->ty.is_class()) return v;
    auto ms = find_methods(v->ty.cls, "operator bool");
    if (!ms) {  // `if (ready)` for a `std::atomic<bool>`: through `operator T()`
        if (auto f = implicit_conv(v->ty)) return truth(conv_call(v, *f, span), span);
        return v;
    }
    FnId f = resolve(*ms, &v, {}, "operator bool", span);
    return make_call(f, v, {}, false, span);
}

/// `std::move(e)`: a copy of the node that is marked as movable. A temporary already is.
TExprP Sema::as_xvalue(const TExprP& e) {
    if (!e->lvalue) return e;
    TExprP x = mk(e->kind, e->ty);
    *x = *e;
    x->xvalue = true;
    return x;
}

/// Converting constructor of `cls` for the value `e` (a "user-defined conversion" in C++):
/// a constructor that is not `explicit` and can be called with `e` as its only argument
/// through a standard conversion. Only one conversion is applied, so arguments of class
/// type are not converted further.
std::optional<FnId> Sema::converting_ctor(const TExprP& e, ClassId cls) const {
    if (e->ty.is_class()) return std::nullopt;
    std::optional<FnId> best;
    int best_rank = 0;
    bool ambiguous = false;
    for (FnId f : classes_[cls].ctors) {
        const Func& fn = funcs_[f];
        if (fn.is_explicit || fn.params.empty()) continue;
        if (!std::all_of(fn.params.begin() + 1, fn.params.end(),
                         [](const Param& p) { return p.def != nullptr; }))
            continue;
        const Type& pt = fn.params[0].ty;
        if ((pt.is(TypeKind::Ref) ? pt.elem() : pt).is_class()) continue;
        auto r = rank(e, pt);
        if (!r) continue;
        if (!best || *r < best_rank) {
            best = f;
            best_rank = *r;
            ambiguous = false;
        } else if (*r == best_rank) {
            ambiguous = true;
        }
    }
    if (ambiguous) return std::nullopt;
    return best;
}

/// Can `e` (of another class) become a `cls` through a constructor: one that takes `e`'s
/// class or a base of it (`const_iterator(const iterator& it)`), or a constructor template
/// such as `template <typename F> function(F f)`? A template is instantiated only when the
/// conversion is actually made (`convert_to_class`). For an array `e`, only a constructor
/// template that takes an array (`template <size_t N> span(T (&arr)[N])`).
bool Sema::template_converts(const TExprP& e, ClassId cls) const {
    // a function pointer is a callable, as an object (`std::function<void()> f = run;`)
    const bool callable = e->ty.is_class() || e->ty.is_fn_ptr();
    if (!callable && !e->ty.is(TypeKind::Array)) {
        // deduction and constraints instantiate templates and fill caches, but change nothing
        // that overload resolution has already seen
        return const_cast<Sema*>(this)->constrained_template_converts(e, cls);
    }
    if (e->ty.is_class())
        for (FnId f : classes_[cls].ctors) {
            const Func& fn = funcs_[f];
            if (fn.is_explicit || fn.params.empty()) continue;
            if (!std::all_of(fn.params.begin() + 1, fn.params.end(),
                             [](const Param& p) { return p.def != nullptr; }))
                continue;
            const Type& pt = fn.params[0].ty;
            const Type& p = pt.is(TypeKind::Ref) ? pt.elem() : pt;
            if (!p.is_class() || p.cls == cls) continue;  // copy and move constructors do not convert
            if (p.cls != e->ty.cls && !is_derived(e->ty.cls, p.cls)) continue;
            bool movable = !e->lvalue || e->xvalue;
            if (pt.is(TypeKind::Ref) && pt.rvalue && !movable) continue;
            if (pt.is(TypeKind::Ref) && !pt.rvalue && !pt.konst && (e->konst || movable)) continue;
            return true;
        }
    for (const MemberTemplate& mt : classes_[cls].member_templates) {
        if (!mt.is_ctor) continue;
        const ast::CtorDecl* c = mt.def_ctor ? mt.def_ctor : mt.ctor;
        const auto& tps = mt.def_params ? *mt.def_params : *mt.params;
        if (c->is_explicit || c->params.empty()) continue;
        if (!std::all_of(c->params.begin() + 1, c->params.end(),
                         [](const auto& p) { return p.def != nullptr; }))
            continue;
        const ast::AType* t = &c->params[0].ty;
        if (t->kind == ast::AType::Ref) t = t->inner.get();
        if (!callable && t->kind != ast::AType::Array) continue;
        if (t->kind == ast::AType::TParam) {
            if (std::ranges::any_of(
                    tps, [&](const ast::TemplateParam& p) { return p.name == t->name && !p.is_pack; }))
                return true;
            continue;
        }
        // `template <typename U> unique_ptr(unique_ptr<U>&& other)`: can `U` be deduced from `e`?
        std::map<std::string, TemplateValue> b;
        if (deduce(*t, e->ty, {}, b, true) && std::ranges::all_of(tps, [&](const ast::TemplateParam& p) {
                return p.is_pack || b.count(p.name);
            }))
            return true;
    }
    return false;
}

/// For a number or pointer `e`: a constructor template with a constraint that accepts it, as
/// `template <typename U> requires(...) variant(const U& u)`. Without a constraint a template
/// such as `template <typename F> function(F f)` would take any value, so it does not count.
bool Sema::constrained_template_converts(const TExprP& e, ClassId cls) {
    for (const MemberTemplate& mt : classes_[cls].member_templates) {
        if (!mt.is_ctor || !mt.ctor->constraint) continue;
        const ast::CtorDecl* c = mt.def_ctor ? mt.def_ctor : mt.ctor;
        const auto& tps = mt.def_params ? *mt.def_params : *mt.params;
        if (c->is_explicit || c->params.empty()) continue;
        if (!std::all_of(c->params.begin() + 1, c->params.end(),
                         [](const auto& p) { return p.def != nullptr; }))
            continue;
        std::string saved = constraint_failure_;
        bool ok = false;
        size_t hard = failed_instances_;
        try {
            if (auto vals = deduce_args(c->params, tps, false, {}, {e}, c->span))
                ok = constraint_ok(mt.ctor->constraint.get(), *mt.params, *vals,
                                   template_display(classes_[cls].name, *vals), c->span, &mt.ctor->params,
                                   cls);
        } catch (const CompileError&) {
            rethrow_hard(hard);
            ok = false;
        }
        constraint_failure_ = saved;
        if (ok) return true;
    }
    return false;
}

/// Temporary object `cls(e)` through a converting constructor.
TExprP Sema::convert_to_class(const TExprP& e, ClassId cls, Span span) {
    // `template_converts` does not check constraints: when no constructor template fits, the
    // copy constructor would ask for the same conversion again
    std::string key = std::to_string(cls) + ":" + type_code(e->ty);
    if (!converting_.insert(key).second) {
        fail("no constructor of `" + classes_[cls].name + "` converts `" + type_name(e->ty) + "`", span);
    }
    struct Done {
        std::set<std::string>& s;
        std::string k;
        ~Done() { s.erase(k); }
    } done{converting_, key};
    auto c = mk(TKind::Construct, Type::class_(cls));
    c->cls = cls;
    c->init = ctor_init(cls, {e}, false, span);
    return c;
}

Type Sema::sizeof_type(const ast::Expr& e) {
    Type t = e.flag ? resolve_type(e.type(), e.span) : expr(*e.a)->ty;
    t = t.unref();  // `sizeof(T&)` is `sizeof(T)`
    if (t.is_void() || t.is(TypeKind::Func) || t.is(TypeKind::Ostream)) {
        fail(std::string(e.ival == 1 ? "`alignof`" : "`sizeof`") + " cannot be applied to `" + type_name(t) +
                 "`",
             e.span);
    }
    if (t.is_class()) require_complete(t, e.span);
    if (t.is(TypeKind::Array) && t.len == 0 && e.ival != 1)
        fail("`sizeof` of an array without a length", e.span);
    return t;
}

/// `sizeof(T)` / `sizeof x`: computed by the C compiler (`sizeof` of the C type), which lays out
/// the classes exactly as they are declared in C.
TExprP Sema::expr_sizeof(const ast::Expr& e) {
    Type t = sizeof_type(e);
    if (e.ival == 1) {  // `alignof(T)`: the alignment cpp2c's layout gives the type (as in C)
        return mk_text(TKind::Lit, std::to_string(size_align(t).second) + "ul", Type::of(Prim::ULong));
    }
    auto r = mk(TKind::SizeOf, Type::of(Prim::ULong));
    // `sizeof x` of a variable keeps the variable (it counts as used in C); otherwise only the type
    if (!e.flag && e.a->kind == ast::EK::Name) {
        TExprP v = expr(*e.a);
        if (v->kind == TKind::Var && v->ty == t) {
            r->a = v;
            return r;
        }
    }
    r->a = mk(TKind::Lit, t);  // only carries the type
    return r;
}

/// The `std::type_info` object of `t` (without reference and `const`): `_ZTIi`, created in C
/// with the name as g++ gives it (`typeid(int).name()` is `"i"`).
std::string Sema::type_info_object(const Type& t) {
    std::string c_name = mangled_typeinfo(t);
    if (type_info_names_.insert(c_name).second) type_infos_.emplace_back(c_name, c_name.substr(4));
    return c_name;
}

/// `typeid(T)`, `typeid(x)`: the `std::type_info` of the type; of an lvalue of a polymorphic class,
/// that of its dynamic type (from its vtable; `typeid(*p)` throws `std::bad_typeid` for null).
/// Otherwise the operand is not evaluated.
TExprP Sema::expr_typeid(const ast::Expr& e) {
    auto ti = class_ids_.find("type_info");
    if (ti == class_ids_.end()) fail("`typeid` needs `#include <typeinfo>`", e.span);
    type_info_class_ = ti->second;
    const Type result = Type::class_(ti->second);
    TExprP v;
    Type t;
    if (e.flag) {
        t = resolve_type(e.type(), e.span).unref();
    } else {
        note_unevaluated(*e.a);
        v = expr(*e.a);
        t = v->ty.unref();
    }
    if (t.is(TypeKind::Ostream)) fail("`typeid` of a stream is not supported", e.span);
    if (t.is_class()) require_complete(t, e.span);
    if (v && v->lvalue && t.is_class() && classes_[t.cls].polymorphic) {
        // the object, not a copy: `typeid(*p)` asks `p` (null: `std::bad_typeid`)
        TExprP p = v->kind == TKind::Deref ? v->a : unary_node(TKind::AddrOf, "", v, Type::ptr(t, v->konst));
        typeids_.insert(t.cls);
        auto r = mk_lv(TKind::TypeId, result, true);
        r->a = p;
        r->cls = t.cls;
        return r;
    }
    auto r = mk_lv(TKind::Var, result, true);
    r->s = type_info_object(t);
    return r;
}

std::pair<uint64_t, uint64_t> Sema::size_align(const Type& t) const {
    switch (t.kind) {
        case TypeKind::Prim: {
            uint64_t n = static_cast<uint64_t>(prim_bits(t.prim) / 8);
            return {n, n};
        }
        case TypeKind::Ptr:
        case TypeKind::Ref:
        case TypeKind::NullPtr:
        case TypeKind::Member:  // an offset or a C function pointer (g++: 16 bytes for methods)
        case TypeKind::Ostream: return {8, 8};
        case TypeKind::Array: {
            auto [n, a] = size_align(t.elem());
            return {n * t.len, a};
        }
        case TypeKind::Class: {
            const Class& c = classes_[t.cls];
            if (c.layout) return *c.layout;
            check_stack(c.span);  // a chain of base classes
            uint64_t off = 0, al = 1;
            auto add = [&](uint64_t n, uint64_t a) {
                off = (off + a - 1) / a * a + n;
                al = std::max(al, a);
            };
            if (c.base) {
                auto [n, a] = size_align(Type::class_(*c.base));
                add(n, a);
            }
            if (c.owns_vptr) add(8, 8);
            for (ClassId b : c.more_bases) {
                auto [n, a] = size_align(Type::class_(b));
                add(n, a);
            }
            for (size_t i = 0; i < c.fields.size();) {
                auto [n, a] = size_align(c.fields[i].ty);
                a = std::max(a, c.fields[i].align);
                int g = c.fields[i].union_group;
                size_t j = i + 1;
                for (; g && j < c.fields.size() && c.fields[j].union_group == g; ++j) {  // a union
                    auto [n2, a2] = size_align(c.fields[j].ty);
                    a = std::max({a, a2, c.fields[j].align});
                    n = std::max(n, n2);
                }
                add((n + a - 1) / a * a, a);
                i = j;
            }
            if (off == 0) add(1, 1);  // `char _empty;`
            al = std::max(al, c.align);
            std::pair<uint64_t, uint64_t> r{(off + al - 1) / al * al, al};
            if (c.defined) c.layout = r;  // final: the members do not change any more
            return r;
        }
        default: return {1, 1};
    }
}

TExprP Sema::expr_brace_list(const ast::Expr& e) {
    auto x = mk(TKind::BraceArgs, Type::void_());
    for (const auto& a : e.args) {
        TArg t;
        t.e = expr(*a);
        x->args.push_back(t);
    }
    return x;
}

std::optional<int> Sema::brace_rank(const TExprP& e, const Type& to) const {
    if (to.is(TypeKind::Ref) && !to.konst && !to.rvalue) return std::nullopt;  // a temporary
    const Type& t = to.is(TypeKind::Ref) ? to.elem() : to;
    size_t n = e->args.size();
    if (t.is_scalar()) {
        if (n == 0) return 0;
        return n == 1 ? rank(e->args[0].e, t) : std::nullopt;
    }
    if (!t.is_class()) return std::nullopt;
    const Class& k = classes_[t.cls];
    // `initializer_list<T>`: every element must convert to `T` (`insert({"a", 1})` is no list
    // of pairs, but one pair)
    auto list_elems_ok = [&](const Type& list) {
        const Class& lc = classes_[list.cls];
        std::vector<TemplateValue> targs = flatten(lc.targs);
        if (targs.empty() || !targs[0].is_type) return true;
        return std::ranges::all_of(e->args,
                                   [&](const auto& a) { return rank(a.e, targs[0].type).has_value(); });
    };
    // to `initializer_list<T>` itself: the worst conversion of an element, no user-defined one as
    // to another class (`f(sorted_unique, {1, 2})` takes the list, not a `vector`)
    if (k.tmpl && *k.tmpl == "initializer_list") {
        if (!list_elems_ok(t)) return std::nullopt;
        std::vector<TemplateValue> targs = flatten(k.targs);
        int worst = 0;
        if (!targs.empty() && targs[0].is_type)
            for (const auto& a : e->args) worst = std::max(worst, *rank(a.e, targs[0].type));
        return std::min(worst, 2);
    }
    if (k.aggregate) return n <= k.fields.size() ? std::optional<int>(3) : std::nullopt;
    for (FnId f : k.ctors) {
        const Func& fn = funcs_[f];
        if (fn.is_explicit || fn.is_deleted) continue;  // `{...}` here is copy-list-initialization
        const auto& ps = fn.params;
        if (ps.size() == 1) {  // `initializer_list<T>`: any number of elements
            const Type& pt = ps[0].ty.is(TypeKind::Ref) ? ps[0].ty.elem() : ps[0].ty;
            if (pt.is_class() && classes_[pt.cls].tmpl && *classes_[pt.cls].tmpl == "initializer_list" &&
                list_elems_ok(pt))
                return 3;
        }
        if (ps.size() >= n && std::all_of(ps.begin() + static_cast<std::ptrdiff_t>(n), ps.end(),
                                          [](const Param& p) { return p.def != nullptr; }))
            return 3;
    }
    if (std::ranges::any_of(k.member_templates, [](const MemberTemplate& m) { return m.is_ctor; })) return 3;
    return std::nullopt;
}

std::optional<int> Sema::rank(const TExprP& e, const Type& to) const {
    if (e->kind == TKind::BraceArgs) return brace_rank(e, to);
    const Type& et = e->ty;
    switch (to.kind) {
        case TypeKind::Ref: {
            const Type& t = to.elem();
            bool c = to.konst;
            if (t.is(TypeKind::Ostream)) {
                if (et.is(TypeKind::Ostream)) return 0;
                // derived → base, as `std::ostringstream` → `std::ostream&`
                if (et.is_class() && !e->konst && stream_method(et.cls)) return 2;
                return std::nullopt;
            }
            bool const_ok = c || !e->konst;
            // a temporary or `std::move(x)`: binds to `T&&` (best) or `const T&`, not to `T&`
            bool movable = !e->lvalue || e->xvalue;
            if (to.rvalue) {
                if (!movable || !const_ok) return std::nullopt;
                if (t.is_class() && et.is_class()) {
                    if (t.cls == et.cls) return 0;
                    if (is_derived(et.cls, t.cls)) return 2;
                    return template_converts(e, t.cls) ? std::optional<int>(3) : std::nullopt;
                }
                if (t.is_class())
                    return converting_ctor(e, t.cls) || template_converts(e, t.cls) ? std::optional<int>(3)
                                                                                    : std::nullopt;
                if (t.is_scalar() && (et.is_scalar() || et.is(TypeKind::Array))) return rank(e, t);
                if (t.is_fn_ptr() && (converts_to_pointer(et) || is_overload_set(e))) return rank(e, t);
                return std::nullopt;
            }
            if (t.is_class() && et.is_class()) {
                if (t.cls != et.cls && !is_derived(et.cls, t.cls)) {
                    return c && template_converts(e, t.cls) ? std::optional<int>(3) : std::nullopt;
                }
                if (!(const_ok && ((e->lvalue && !e->xvalue) || c))) return std::nullopt;
                if (t.cls == et.cls) return 0;
                return 2;
            }
            if (t.is_class() && c && (converting_ctor(e, t.cls) || template_converts(e, t.cls)))
                return 3;  // user-defined conversion
            if (t == et && e->lvalue && !e->xvalue && const_ok) return 0;
            if (c && t.is_scalar() && (et.is_scalar() || et.is(TypeKind::Array))) return rank(e, t);  // temporary value
            // `push_back(const F&)` of a lambda or an overloaded function: a temporary pointer
            if (c && t.is_fn_ptr() && (converts_to_pointer(et) || is_overload_set(e))) return rank(e, t);
            return std::nullopt;
        }
        case TypeKind::Class:
            if (!et.is_class())
                return converting_ctor(e, to.cls) || template_converts(e, to.cls) ? std::optional<int>(3)
                                                                                  : std::nullopt;
            if (et.cls == to.cls) return 0;
            if (is_derived(et.cls, to.cls)) return 2;
            return template_converts(e, to.cls) ? std::optional<int>(3) : std::nullopt;
        case TypeKind::Prim:
            if (et.is_class()) {  // `bool b = bits[0];`, `int x = counter;`: through `operator T()`
                auto f = implicit_conv(et);
                if (!f) return std::nullopt;
                const Type r = funcs_[*f].ret.unref();
                if (r == to) return 3;
                if (to.is_enum() || is_scoped_enum(r) || !r.is_arith()) return std::nullopt;
                return 3;
            }
            if (et.is_enum() || to.is_enum()) {
                if (et == to) return 0;
                // nothing converts implicitly to an enum; a scoped enum converts to nothing
                if (to.is_enum() || !et.is_arith() || is_scoped_enum(et)) return std::nullopt;
                if (to.prim == promote(et.prim) && !to.is_prim(Prim::Bool)) return 1;  // integral promotion
                return 2;
            }
            if (et.is_arith()) {
                if (et.prim == to.prim) return 0;
                if (promotes_to(et.prim, to.prim)) return 1;
                return 2;
            }
            if ((et.is_pointer() || et.is(TypeKind::Array) || et.is_member_ptr()) && to.prim == Prim::Bool)
                return 2;
            return std::nullopt;
        case TypeKind::Member: return member_rank(e, to);
        case TypeKind::Ptr:
            if (et.is_class() && to.is_fn_ptr() && converts_to_pointer(et)) return 3;  // a lambda
            if (et.is_class()) {  // `operator T*()`
                auto f = implicit_conv(et);
                return f && funcs_[*f].ret.unref() == to ? std::optional<int>(3) : std::nullopt;
            }
            if (et.is(TypeKind::NullPtr)) return 2;
            if (is_overload_set(e))  // `int (*p)(double) = f;`: the `f` with that type
                return to.elem().is(TypeKind::Func) && pick_overload(e, to.elem()) ? std::optional<int>(0)
                                                                                   : std::nullopt;
            if (et.is_fn_ptr() || to.is_fn_ptr()) return et == to ? std::optional<int>(0) : std::nullopt;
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
        case TypeKind::NullPtr: return et.is(TypeKind::NullPtr) ? std::optional<int>(0) : std::nullopt;
        default: return std::nullopt;
    }
}

TExprP Sema::convert(const TExprP& e, const Type& to, Span span) {
    const Type& et = e->ty;
    if (et == to) return e;
    auto bad = [&]() -> TExprP {
        fail("`" + type_name(et) + "` cannot be converted to `" + type_name(to) + "`", span);
    };
    if (et.is_class() && to.is_fn_ptr() && classes_[et.cls].is_closure) return lambda_to_pointer(e, to, span);
    if (to.is_member_ptr()) return member_convert(e, to, span);
    if (is_method_set(e))
        fail("the overloaded method `" + e->s + "` cannot be converted to `" + type_name(to) + "`", span);
    if (to.is_prim(Prim::Bool) && et.is_member_ptr()) return truth(e, span);
    if (et.is_class() && (to.is_arith() || to.is(TypeKind::Ptr)))
        if (auto f = implicit_conv(et)) return convert(conv_call(e, *f, span), to, span);
    // nothing converts implicitly to an enum; an `enum class` converts to nothing
    if ((to.is_enum() || is_scoped_enum(et)) && to.kind == TypeKind::Prim) return bad();
    if (to.is_arith() && et.is_arith()) {
        // Floating → integer is implicit in C as well, but compilers warn about it
        // (clang: -Wliteral-conversion). An explicit cast has the same semantics.
        if (to.is_integer() && !et.is_integer()) {
            auto c = mk(TKind::Cast, to);
            c->a = e;
            return c;
        }
        return e;
    }
    if (to.is_prim(Prim::Bool) && (et.is(TypeKind::Ptr) || et.is(TypeKind::Array))) return e;
    if (to.is(TypeKind::Ptr) && et.is(TypeKind::NullPtr))
        return null_value(e, mk_text(TKind::Lit, "NULL", to));
    if (is_overload_set(e)) {
        if (to.is_fn_ptr())
            if (auto f = pick_overload(e, to.elem())) return function_pointer(*f, span);
        fail("no overload of `" + e->s + "` has the type `" +
                 (to.is_fn_ptr() ? type_name(to.elem()) : type_name(to)) + "`",
             span);
    }
    if (et.is_fn_ptr() || to.is_fn_ptr()) {
        if (et == to) return e;
        return bad();
    }
    if (to.is(TypeKind::Ptr) && et.is(TypeKind::Ptr)) {
        if (et.konst && !to.konst) {
            fail("`" + type_name(et) + "` → `" + type_name(to) + "`: `const` would be lost", span);
        }
        if (to.elem() == et.elem() || to.elem().is_void()) return e;
        if (to.elem().is_class() && et.elem().is_class() && is_derived(et.elem().cls, to.elem().cls))
            return base_cast(e, et.elem().cls, to.elem().cls, to, true, span);
        return bad();
    }
    if (to.is(TypeKind::Ptr) && et.is(TypeKind::Array) && to.elem() == et.elem()) return e;
    return bad();
}

TExprP Sema::class_value(const TExprP& e, ClassId to, Span span) const {
    if (!e->ty.is_class()) {
        fail("`" + type_name(e->ty) + "` cannot be converted to `" + classes_[to].name + "`", span);
    }
    std::string path = base_path_or_fail(e->ty.cls, to, span);
    if (path.empty()) return e;
    auto f = mk_lv(TKind::Field, Type::class_(to), e->konst);
    f->a = e;
    f->s = path;
    f->xvalue = e->xvalue;
    if (!e->lvalue) {  // a temporary: its base is a temporary as well (`B2(D())`)
        f->lvalue = false;
    }
    return f;
}

TExprP Sema::base_cast(const TExprP& p, ClassId from, ClassId to, const Type& ty, bool up, Span span) const {
    std::string path = up ? base_path_or_fail(from, to, span) : base_path_or_fail(to, from, span);
    auto c = mk(TKind::Cast, ty);
    c->a = p;
    if (!at_start(path)) {
        c->s = (up ? "" : "-") + path;
        c->cls = up ? from : to;
    }
    return c;
}

TArg Sema::convert_arg(const TExprP& e, const Type& to, Span span) {
    if (e->kind == TKind::BraceArgs) {  // `{args}`: a temporary of the parameter's type
        const Type& t = to.is(TypeKind::Ref) ? to.elem() : to;
        std::vector<TExprP> elems;
        for (const auto& a : e->args) elems.push_back(a.e);
        if (t.is_class()) {
            auto tmp = mk(TKind::Construct, Type::class_(t.cls));
            tmp->cls = t.cls;
            tmp->init = ctor_init(t.cls, elems, true, span);
            return convert_arg(tmp, to, span);
        }
        if (elems.size() > 1) fail("too many initializers for `" + type_name(t) + "`", span);
        return convert_arg(
            elems.empty() ? convert(mk_text(TKind::Lit, "0", Type::of(Prim::Int)), t, span) : elems[0], to,
            span);
    }
    if (const Type& target = to.is(TypeKind::Ref) ? to.elem() : to;
        target.is_class() && !e->ty.is_class() &&
        (converting_ctor(e, target.cls) || template_converts(e, target.cls))) {
        return convert_arg(convert_to_class(e, target.cls, span), to, span);
    }
    if (const Type& target = to.is(TypeKind::Ref) ? to.elem() : to;
        target.is_class() && e->ty.is_class() && e->ty.cls != target.cls &&
        !is_derived(e->ty.cls, target.cls) && template_converts(e, target.cls)) {
        return convert_arg(convert_to_class(e, target.cls, span), to, span);
    }
    TArg a;
    if (to.is(TypeKind::Ref)) {
        const Type& t = to.elem();
        bool c = to.konst;
        if (t.is(TypeKind::Ostream)) {
            TExprP s = as_stream(e, span);
            if (!s) fail("a stream (`std::ostream&`) is expected here", span);
            a.e = s;
            return a;
        }
        bool const_ok = c || !e->konst;
        if (to.rvalue) {  // `T&&`
            if (e->lvalue && !e->xvalue) {
                fail("an rvalue reference `" + type_name(to) +
                         "` cannot be bound to an lvalue (use `std::move`)",
                     span);
            }
            if (!const_ok) fail("`const` object cannot be bound to a non-const reference", span);
            if (t.is_class()) {
                a.kind = ArgK::Ref;
                a.e = class_value(e, t.cls, span);
                return a;
            }
            if (t == e->ty && e->lvalue) {
                a.kind = ArgK::Ref;
                a.e = e;
                return a;
            }
            a.kind = ArgK::RefTemp;
            a.e = convert(e, t, span);
            a.ty = t;
            return a;
        }
        if (t.is_class() && e->ty.is_class()) {
            if (!const_ok) fail("`const` object cannot be bound to a non-const reference", span);
            if ((!e->lvalue || e->xvalue) && !c)
                fail("temporary object cannot be bound to a non-const reference", span);
            a.kind = ArgK::Ref;
            a.e = class_value(e, t.cls, span);
            return a;
        }
        if (t == e->ty && e->lvalue && !e->xvalue && const_ok) {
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
        fail("`" + type_name(e->ty) + "` cannot be bound to `" + type_name(to) + "`", span);
    }
    if (to.is_class()) {
        a.kind = ArgK::ClassVal;
        a.cls = to.cls;
        VarInitP init = copy_or_move(e, to.cls, span);
        if (init->kind == VIK::Expr) {
            a.e = init->e;
        } else {  // moved: a temporary from the move constructor
            a.e = mk(TKind::Construct, to);
            a.e->cls = to.cls;
            a.e->init = init;
        }
        return a;
    }
    a.e = convert(e, to, span);
    return a;
}

// ----- Overload resolution -------------------------------------------------------

std::optional<std::vector<int>> Sema::score(FnId f, const TExprP* obj, const std::vector<TExprP>& args) const {
    const Func& func = funcs_[f];
    std::vector<int> ranks;
    if (func.kind == FnKind::Method && !func.is_static) {
        if (!obj || !*obj) return std::nullopt;
        if ((*obj)->konst && !func.is_const) return std::nullopt;
        // As in C++: for a non-const object the non-const method is the better match
        // (`T& operator[](size_t)` beats `const T& operator[](size_t) const`).
        int r = (*obj)->ty == Type::class_(*func.cls) ? 0 : 2;
        if (!(*obj)->konst && func.is_const) ++r;
        ranks.push_back(2 * r);
    }
    size_t n = func.params.size();
    if (args.size() > n && !func.variadic) return std::nullopt;
    for (size_t i = args.size(); i < n; ++i)
        if (!func.params[i].def) return std::nullopt;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i < n) {
            const Type& pt = func.params[i].ty;
            auto r = rank(args[i], pt);
            if (!r) return std::nullopt;
            // Tie-breaker of C++: with otherwise equal conversions, a temporary or `std::move(x)`
            // prefers `T&&` to `const T&`, a non-const lvalue `T&` to `const T&`, and a pointer
            // to non-const `T*` to `const T*` (rank × 2, + 1 for the worse binding).
            bool movable = !args[i]->lvalue || args[i]->xvalue;
            bool lref = pt.is(TypeKind::Ref) && !pt.rvalue && !pt.elem().is(TypeKind::Ostream);
            bool added_const = lref && !movable && pt.konst && !args[i]->konst;
            if (pt.is(TypeKind::Ptr) && pt.konst && args[i]->ty.is(TypeKind::Ptr) && !args[i]->ty.konst)
                added_const = true;
            ranks.push_back(2 * *r + ((movable && lref) || added_const ? 1 : 0));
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
    std::string why = std::exchange(constraint_failure_, "");
    if (cands.empty()) {
        std::string types;
        for (size_t i = 0; i < args.size(); ++i)
            types +=
                (i ? ", " : "") + (args[i]->kind == TKind::BraceArgs ? std::string("{...}")
                                   : is_overload_set(args[i]) ? "the overloaded function `" + args[i]->s + "`"
                                                              : type_name(args[i]->ty));
        fail("no matching overload of `" + what + "` for (" + types + ")" + (why.empty() ? "" : ": " + why),
             span);
    }
    auto not_worse = [](const std::vector<int>& r, const std::vector<int>& s) {
        if (r.size() != s.size()) return false;
        for (size_t i = 0; i < r.size(); ++i)
            if (r[i] > s[i]) return false;
        return true;
    };
    std::vector<const Scored*> best;
    for (const auto& c : cands) {
        bool ok = std::ranges::all_of(
            cands, [&](const Scored& o) { return o.f == c.f || not_worse(c.ranks, o.ranks); });
        if (ok) best.push_back(&c);
    }
    if (best.size() == 1) {
        const Scored* b = best[0];
        bool unique =
            std::ranges::all_of(cands, [&](const Scored& o) { return o.f == b->f || o.ranks != b->ranks; });
        if (unique) return b->f;
    }
    // Equally good: an ordinary function wins over a template instance,
    // a template with fixed parameters over a variadic one (it is more specialized),
    // of equally specialized templates the more constrained one.
    if (!best.empty()) {
        bool all_equal =
            std::ranges::all_of(best, [&](const Scored* x) { return x->ranks == best[0]->ranks; });
        if (all_equal) {
            for (int level = 0; level < 3; ++level) {
                std::vector<FnId> pick_set;
                for (const auto& c : cands) {
                    if (c.ranks != best[0]->ranks) continue;
                    const Func& f = funcs_[c.f];
                    bool in_level = level == 0   ? !f.from_template
                                    : level == 1 ? f.from_template && !f.from_variadic
                                                 : f.from_template && f.from_variadic;
                    if (in_level) pick_set.push_back(c.f);
                }
                // `f(T&)` with `T = const X` against `f(const T&)`: the latter is more specialized;
                // `f(T&&)` with `T = X&` against `f(T&)` or `f(const T&)`: the latter, too
                for (bool Func::* less : {&Func::forwards_lvalue, &Func::const_through_ref}) {
                    if (level == 0 || pick_set.size() < 2) break;
                    std::vector<FnId> specific;
                    for (FnId f : pick_set)
                        if (!(funcs_[f].*less)) specific.push_back(f);
                    if (!specific.empty()) pick_set = std::move(specific);
                }
                if (pick_set.size() == 1) return pick_set[0];
                if (!pick_set.empty()) {
                    // equally good templates: the more constrained one (C++20)
                    if (level > 0)
                        if (auto m = most_constrained(pick_set)) return *m;
                    break;
                }
            }
        }
    }
    fail("call of `" + what + "` is ambiguous", span);
}

/// `std::swap(a, b)` in a class with a method `swap(other)`: cpp2c does not keep the `std::`
/// (or `::`) qualifier, so a call that no method of that name can take, but a free function
/// of that name exists, goes to the free functions.
bool Sema::free_call_instead(const std::vector<FnId>& methods, const std::string& name,
                             const std::vector<TExprP>& args) {
    const std::string q = find_ns(name);
    if (!free_fns_.count(q) && !fn_templates_.count(q)) return false;
    TExprP obj = cx_.has_this ? this_obj() : nullptr;
    if (obj && obj->konst) {  // calling a non-const method on a const object is an error, not a miss
        auto m = make_arena_ptr<TExpr>(*obj);
        m->konst = false;
        obj = m;
    }
    std::string failure = constraint_failure_;
    bool viable = std::ranges::any_of(
        methods, [&](FnId f) { return score(f, obj ? &obj : nullptr, args).has_value(); });
    constraint_failure_ = failure;
    return !viable;
}

FnId Sema::resolve(const std::vector<FnId>& cands, const TExprP* obj, const std::vector<TExprP>& args,
                   const std::string& what, Span span) const {
    std::vector<Scored> scored;
    for (FnId f : cands)
        if (auto s = score(f, obj, args)) scored.push_back(Scored{f, *s});
    if (scored.empty() && obj && *obj && (*obj)->konst) {
        auto mutable_obj = make_arena_ptr<TExpr>(**obj);
        mutable_obj->konst = false;
        TExprP m = mutable_obj;
        if (std::ranges::any_of(cands, [&](FnId f) { return score(f, &m, args).has_value(); })) {
            fail("`" + what + "` is not a `const` method and cannot be called on a const object",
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
    // Default arguments are evaluated in the scope of the function, as in C++: they see the
    // static members of its class (`size_t n = npos`), not the local variables of the caller.
    for (size_t i = args.size(); i < func.params.size(); ++i) {
        const ast::Expr& d = *func.params[i].def;
        Ctx own;
        own.fid = cx_.fid;
        own.tu = cx_.tu;
        own.cls = func.cls;
        own.ns = func.cls ? classes_[*func.cls].ns : func.ns;
        std::swap(cx_, own);
        struct Back {
            Ctx& a;
            Ctx& b;
            ~Back() { std::swap(a, b); }
        } back{cx_, own};
        TExprP v = expr(d);
        out.push_back(convert_arg(v, func.params[i].ty, d.span));
    }
    return out;
}

TExprP Sema::make_call(FnId f, TExprP obj, const std::vector<TExprP>& args, bool qualified, Span span) {
    funcs_[f].used = true;
    if (funcs_[f].builtin && funcs_[f].c_name.starts_with("cpp_eptr_"))
        exceptions_ = true;  // `std::exception_ptr`: the run time of exceptions is needed
    if (funcs_[f].builtin && funcs_[f].c_name.starts_with("cpp_co_")) {
        // `std::generator<int>` without a coroutine (its destructor): the run time of
        // coroutines (which keeps objects in cpp_cl)
        exceptions_ = true;
        coroutines_ = true;
    }
    ensure_return_type(f, span);
    const Func func = funcs_[f];
    if (func.is_deleted) fail(deleted_message(func), span);
    bool dispatch = func.is_virtual && !qualified && !func.is_static;
    if (!func.is_defined() && !dispatch && !is_meta_fn(func))
        fail("`" + func.name + "` is declared but not defined", span);
    if (func.cls) check_access(*func.cls, func.access, func.name, span);
    std::vector<TArg> targs = build_args(f, args, span);
    bool sret = func.ret.is_class();
    TExprP this_ptr;
    ClassId oc = 0;
    // a method of a further base class: `this` is the address of that base in the object
    if (obj && !func.is_static && func.cls && obj->ty.is_class() && obj->ty.cls != *func.cls &&
        is_derived(obj->ty.cls, *func.cls)) {
        if (!at_start(base_path_or_fail(obj->ty.cls, *func.cls, span)))
            obj = class_value(obj, *func.cls, span);
    }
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
        call->fid = f;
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
        TExprP r = deref(call, t, func.ret.konst);
        // a call that returns `T&&` is an xvalue, as `std::move(x)`: it may be moved from
        return func.ret.rvalue ? as_xvalue(r) : r;
    }
    call->ty = func.ret;
    return call;
}

/// `fp(args)` or `(*fp)(args)`: a call through a function pointer
TExprP Sema::call_pointer(const TExprP& fp, const std::vector<TExprP>& args, Span span, TExprP self) {
    const Type& ft = fp->ty.is_method_ptr() ? *fp->ty.inner : fp->ty.elem();
    const Type ret = *ft.inner;
    const std::vector<Type>& ps = *ft.params;
    if (args.size() != ps.size()) {
        fail("`" + type_name(fp->ty) + "` takes " + std::to_string(ps.size()) + " argument" +
                 (ps.size() == 1 ? "" : "s") + ", not " + std::to_string(args.size()),
             span);
    }
    std::vector<TArg> targs;
    for (size_t i = 0; i < args.size(); ++i) {
        if (!rank(args[i], ps[i]))
            fail("argument " + std::to_string(i + 1) + ": `" + type_name(args[i]->ty) +
                     "` cannot be converted to `" + type_name(ps[i]) + "`",
                 span);
        targs.push_back(convert_arg(args[i], ps[i], span));
    }
    auto call = mk(TKind::Call, Type::void_());
    call->b = fp;
    call->a = std::move(self);  // a method: the object
    call->args = std::move(targs);
    call->flag = ret.is_class();
    if (ret.is(TypeKind::Ref)) {
        const Type& t = ret.elem();
        if (t.is(TypeKind::Ostream)) {
            call->ty = Type::ostream();
            return call;
        }
        call->ty = Type::ptr(t, ret.konst);
        TExprP r = deref(call, t, ret.konst);
        return ret.rvalue ? as_xvalue(r) : r;
    }
    call->ty = ret;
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
    std::string types = r ? "`" + type_name(l->ty) + "` and `" + type_name((*r)->ty) + "`" : "`" + type_name(l->ty) + "`";
    fail("no matching `operator" + sym + "` for " + types, span);
}

TExprP Sema::assign_class(const TExprP& dst, const TExprP& src, Span span) {
    ClassId c = dst->ty.cls;
    auto f = find_operator("=", dst, &src, span);
    // a `const` object only through a `const` operator= (as `std::ignore` has)
    if (dst->konst && (!f || !funcs_[*f].is_const)) fail("assignment to a `const` object", span);
    if (!f) {
        if (!dst->lvalue) fail("assignment to a temporary object", span);
        fail("no matching `operator=` for `" + type_name(dst->ty) + "` and `" + type_name(src->ty) + "`", span);
    }
    // a temporary has no implicit assignment in cpp2c; an own `operator=` is a method call
    // like any other (`std::tie(a, b) = f();`)
    if (!dst->lvalue && funcs_[*f].implicit) fail("assignment to a temporary object", span);
    if (funcs_[*f].is_deleted) {
        fail("`" + classes_[c].name + "` cannot be assigned (its `operator=` is deleted)" +
                 reason_suffix(funcs_[*f]),
             span);
    }
    funcs_[*f].used = true;
    if (funcs_[*f].implicit == Implicit::Assign) {
        auto e = mk_lv(TKind::ClassAssign, Type::class_(c), false);
        e->a = dst;
        // `cit = it;`: another class becomes a temporary `c` through a converting constructor
        bool same = src->ty.is_class() && (src->ty.cls == c || is_derived(src->ty.cls, c));
        e->b = same ? class_value(src, c, span) : convert_to_class(src, c, span);
        e->cls = c;
        return e;
    }
    return operator_call(*f, dst, &src, span);
}

// ----- Initialization of objects ---------------------------------------------------

/// `: reason` of a C++26 `= delete("reason")`, empty without one.
std::string Sema::reason_suffix(const Func& f) {
    return f.delete_reason.empty() ? std::string() : ": " + f.delete_reason;
}

std::string Sema::deleted_message(const Func& f) {
    return "`" + f.name + "` is deleted (`= delete`)" + reason_suffix(f);
}

void Sema::require_concrete(ClassId c, Span span) const {
    if (classes_[c].is_abstract) {
        fail("cannot create an object of the abstract class `" + classes_[c].name + "`", span);
    }
}

/// Copying an object of class `c` (by-value argument, `auto x = obj;`, `return obj;`).
void Sema::require_copyable(ClassId c, Span span) {
    if (copy_deleted(c, false))
        fail("`" + classes_[c].name + "` cannot be copied (its copy constructor is deleted)" +
                 (classes_[c].copy_ctor ? reason_suffix(funcs_[*classes_[c].copy_ctor]) : std::string()),
             span);
    if (classes_[c].copy_ctor) funcs_[*classes_[c].copy_ctor].used = true;  // translated only when needed
}

/// A new object of class `c` from `v`: a temporary is constructed in place, `std::move(x)`
/// uses the move constructor (if there is one), everything else is copied (also
/// `std::move(x)` of a `const` object, as in C++).
VarInitP Sema::copy_or_move(const TExprP& v, ClassId c, Span span) {
    TExprP src = class_value(v, c, span);
    if (!v->lvalue) return vi_expr(src);
    if (v->xvalue && !v->konst) {
        if (auto m = classes_[c].move_ctor; m && !funcs_[*m].is_deleted)
            return ctor_call(*m, {as_xvalue(src)}, span);
    }
    require_copyable(c, span);
    return vi_expr(src);
}

VarInitP Sema::ctor_call(FnId f, const std::vector<TExprP>& args, Span span) {
    funcs_[f].used = true;
    const Func func = funcs_[f];
    if (func.is_deleted) fail(deleted_message(func), span);
    if (func.cls) check_access(*func.cls, func.access, func.name, span);
    if (!func.is_defined()) fail("constructor `" + func.name + "` is declared but not defined", span);
    auto v = vi(VIK::Ctor);
    v->func = func.c_name;
    v->args = build_args(f, args, span);
    return v;
}

VarInitP Sema::default_init(ClassId c, Span span) {
    if (classes_[c].default_ctor && funcs_[*classes_[c].default_ctor].is_deleted) {
        const auto& fs = classes_[c].fields;
        bool ref = std::ranges::any_of(fs, [](const FieldInfo& f) { return f.is_ref; });
        bool uni = std::ranges::any_of(fs, [&](const FieldInfo& f) {
            return f.union_group && f.ty.is_class() && !classes_[f.ty.cls].trivial_default;
        });
        fail("`" + classes_[c].name + "` has no default constructor (" +
                 (ref   ? "a reference field must be initialized"
                  : uni ? "a union member has a constructor"
                        : "a member or base class has no default constructor") +
                 ")",
             span);
    }
    if (classes_[c].trivial_default) return vi(VIK::None);
    if (!classes_[c].default_ctor) fail("`" + classes_[c].name + "` has no default constructor", span);
    return ctor_call(*classes_[c].default_ctor, {}, span);
}

/// `copy_init`: `T x = v;` – as in C++, `explicit` constructors do not take part.
VarInitP Sema::ctor_init(ClassId c, std::vector<TExprP> args, bool brace, Span span, bool copy_init) {
    if (args.size() == 1 && args[0]->ty.is_class() && is_derived(args[0]->ty.cls, c))
        return copy_or_move(args[0], c, span);
    if (brace && !args.empty()) {
        // `K k = {a, b, c};` with a constructor `K(initializer_list<X>)`: as in C++, that
        // constructor gets the whole list, as `initializer_list<X>` over a hidden array.
        for (FnId f : classes_[c].ctors) {
            const Func& fn = funcs_[f];
            if (fn.params.empty()) continue;
            if (!std::all_of(fn.params.begin() + 1, fn.params.end(),
                             [](const Param& p) { return p.def != nullptr; }))
                continue;
            const Type& pt = fn.params[0].ty.is(TypeKind::Ref) ? fn.params[0].ty.elem() : fn.params[0].ty;
            if (!pt.is_class() || classes_[pt.cls].tmpl != "initializer_list") continue;
            auto data = std::ranges::find_if(classes_[pt.cls].fields,
                                             [](const FieldInfo& fi) { return fi.name == "data_"; });
            if (data == classes_[pt.cls].fields.end()) fail("`initializer_list` without field `data_`", span);
            Type elem = data->ty.elem();
            // not viable if an element does not convert (`string{"text"}`: not
            // `initializer_list<char>`): the other constructors, as in C++
            if (!std::ranges::all_of(args, [&](const TExprP& a) { return rank(a, elem).has_value(); }))
                continue;
            auto il = mk_lv(TKind::InitList, pt, false);
            il->cls = pt.cls;
            for (const TExprP& a : args) {
                TArg arg = convert_arg(a, elem, span);
                arg.ty = elem;
                il->args.push_back(std::move(arg));
            }
            return ctor_init(c, {il}, false, span);
        }
    }
    if (brace && classes_[c].aggregate) return aggregate_init(c, args, span);
    if (args.empty()) {
        // value initialization
        auto d = classes_[c].default_ctor;
        if (d && !funcs_[*d].implicit) return default_init(c, span);
        if (classes_[c].trivial_default) return vi(VIK::Zero);
        auto seq = vi(VIK::Seq);
        seq->seq = {vi(VIK::Zero), default_init(c, span)};
        return seq;
    }
    std::vector<FnId> ctors = classes_[c].ctors;
    for (FnId t : ctor_template_candidates(c, args, span)) ctors.push_back(t);
    if (copy_init) {
        std::vector<FnId> implicit;
        for (FnId f : ctors)
            if (!funcs_[f].is_explicit) implicit.push_back(f);
        if (implicit.size() != ctors.size()) {
            std::vector<Scored> viable;
            for (FnId f : implicit)
                if (auto r = score(f, nullptr, args)) viable.push_back({f, *r});
            if (viable.empty()) {
                for (FnId f : ctors)
                    if (funcs_[f].is_explicit && score(f, nullptr, args)) {
                        fail("the constructor of `" + classes_[c].name + "` for `" + type_name(args[0]->ty) +
                                 "` is `explicit`: write `" + classes_[c].name + " x(v)` or `" +
                                 classes_[c].name + " x{v}` instead of `= v`",
                             span);
                    }
            }
            ctors = std::move(implicit);
        }
    }
    FnId f = resolve(ctors, nullptr, args, classes_[c].name, span);
    return ctor_call(f, args, span);
}

VarInitP Sema::aggregate_init(ClassId c, const std::vector<TExprP>& args, Span span) {
    size_t k = 0;
    VarInitP out = aggregate_from(c, args, k, span);
    if (k < args.size()) fail("too many initializers for `" + classes_[c].name + "`", span);
    return out;
}

/// The members of the aggregate `c` from `args[k]`, `args[k + 1]`, …; `k` then is behind the
/// last value used.
VarInitP Sema::aggregate_from(ClassId c, const std::vector<TExprP>& args, size_t& k, Span span) {
    std::vector<FieldInfo> fields = classes_[c].fields;
    if (classes_[c].is_union) {  // initializes the first member
        if (args.size() > 1) fail("a union is initialized by at most one value (its first member)", span);
        if (fields.size() > 1) fields.resize(1);
    }
    auto out = vi(VIK::Aggregate);
    // C++17: the base classes first, each from one value (`overloaded{lambda1, lambda2}`)
    for (const auto& [seg, b] : direct_bases(c)) {
        Type bt = Type::class_(b);
        VarInitP init;
        if (k >= args.size()) {
            init = ctor_init(b, {}, true, span);
        } else if (elided_aggregate(bt, args[k])) {
            init = element_init(bt, args, k, span);
        } else {
            const TExprP& a = args[k++];
            init = a->kind == TKind::BraceArgs                   ? brace_member(bt, a, span)
                   : a->ty.is_class() && base_path(a->ty.cls, b) ? copy_or_move(a, b, span)
                                                                 : ctor_init(b, {a}, false, span);
        }
        out->fields.push_back(AggField{seg, bt, init});
    }
    for (size_t i = 0; i < fields.size(); ++i) {
        const FieldInfo& f = fields[i];
        VarInitP init;
        if (k < args.size()) {
            if (f.ty.is(TypeKind::Array) || elided_aggregate(f.ty, args[k])) {
                init = element_init(f.ty, args, k, span);  // `{1, 2, 3}` or, without braces, the next values
            } else {
                const TExprP& a = args[k++];
                init = f.is_ref                      ? ref_field_init(f, a, span)
                       : a->kind == TKind::BraceArgs ? brace_member(f.ty, a, span)
                       : f.ty.is_class()
                           ? (a->ty.is_class() && base_path(a->ty.cls, f.ty.cls)
                                  ? copy_or_move(a, f.ty.cls, span)
                                  : ctor_init(f.ty.cls, {a}, false, span))  // converting constructor
                           : vi_expr(convert(a, f.ty, span));
            }
        } else if (f.is_ref) {
            fail("reference field `" + f.name + "` is not initialized", span);
        } else if (f.init) {
            init = init_for(f.ty, *f.init, f.span);
        } else if (f.ty.is_class() || (f.ty.is(TypeKind::Array) && f.ty.elem().is_class())) {
            std::vector<TExprP> none;
            size_t j = 0;
            init = element_init(f.ty, none, j, span);  // `{}` for each object
        } else {
            init = vi(VIK::Zero);
        }
        out->fields.push_back(AggField{f.c_name, f.ty, init});
    }
    return out;
}

/// A value for an aggregate class without braces of its own (`Line l{1, 2, 3, 4};` for
/// `struct Line { Point a, b; };`): it initializes the members of that class one by one.
bool Sema::elided_aggregate(const Type& ty, const TExprP& a) const {
    return ty.is_class() && classes_[ty.cls].aggregate && !classes_[ty.cls].is_union &&
           a->kind != TKind::BraceArgs && !a->ty.is_class();
}

/// A member initialized by its own `{...}`: `{{1, 2}, 3}`.
VarInitP Sema::brace_member(const Type& ty, const TExprP& brace, Span span) {
    size_t k = 0;
    return element_init(ty, {brace}, k, span);
}

/// Initializer of an object of type `ty` (an array member or an element) from `args[k]`,
/// which `k` then passes: `{...}` gives the initializers of the object; without braces, an
/// array takes as many of the following values as it has elements ("brace elision", as in
/// `std::array<int, 3> a{1, 2, 3};` for its member `int elems_[3]`).
VarInitP Sema::element_init(const Type& ty, const std::vector<TExprP>& args, size_t& k, Span span) {
    auto items_of = [](const TExprP& b) {
        std::vector<TExprP> v;
        for (const TArg& a : b->args) v.push_back(a.e);
        return v;
    };
    auto missing = [&](const Type& t) -> VarInitP {
        if (t.is_class()) return ctor_init(t.cls, {}, true, span);
        if (t.is(TypeKind::Array) && t.elem().is_class()) {
            std::vector<TExprP> none;
            size_t j = 0;
            return element_init(t, none, j, span);
        }
        return vi(VIK::Zero);
    };
    if (ty.is(TypeKind::Array)) {
        std::vector<TExprP> own;
        const std::vector<TExprP>* list = &args;
        size_t local = 0;
        size_t* at = &k;
        if (k < args.size() && args[k]->kind == TKind::BraceArgs) {  // `{...}` of its own
            own = items_of(args[k]);
            ++k;
            list = &own;
            at = &local;
        }
        auto v = vi(VIK::Elements);
        for (size_t e = 0; e < ty.len; ++e) {
            if (*at < list->size())
                v->seq.push_back(element_init(ty.elem(), *list, *at, span));
            else
                v->seq.push_back(missing(ty.elem()));
        }
        if (list == &own && local < own.size()) fail("too many initializers for the array", span);
        return v;
    }
    if (k >= args.size()) return missing(ty);  // no value left: `{}`
    if (elided_aggregate(ty, args[k])) return aggregate_from(ty.cls, args, k, span);
    const TExprP& a = args[k++];
    if (a->kind == TKind::BraceArgs) {
        std::vector<TExprP> inner = items_of(a);
        if (ty.is_class()) return ctor_init(ty.cls, inner, true, span);
        if (inner.empty()) return vi(VIK::Zero);
        if (inner.size() > 1) fail("too many initializers for `" + type_name(ty) + "`", span);
        return vi_expr(convert(inner[0], ty, span));
    }
    if (ty.is_class()) {
        if (a->ty.is_class() && base_path(a->ty.cls, ty.cls)) return copy_or_move(a, ty.cls, span);
        return ctor_init(ty.cls, {a}, false, span);
    }
    return vi_expr(convert(a, ty, span));
}

std::vector<TExprP> Sema::exprs(const std::vector<ast::ExprP>& list) {
    std::vector<TExprP> out;
    for (const auto& e : list) out.push_back(expr(*e));
    return out;
}

VarInitP Sema::class_init(ClassId c, const ast::Init& init, Span span) {
    switch (init.kind) {
        case ast::Init::None: return default_init(c, span);
        case ast::Init::Assign: return ctor_init(c, {expr(*init.expr)}, false, init.expr->span, true);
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
        if (init.kind != ast::Init::Brace) fail("arrays are initialized with `{...}`", span);
        if (init.list.size() > ty.len) fail("too many initializers for the array", span);
        auto v = vi(VIK::Elements);
        for (size_t k = 0; k < ty.len; ++k) {
            if (k >= init.list.size()) {
                v->seq.push_back(ctor_init(ec, {}, true, span));
                continue;
            }
            // `P ps[] = {{1, 2}}`: the element from the inner braces (no temporary to copy)
            TExprP e = expr(*init.list[k]);
            if (e->kind == TKind::BraceArgs) {
                std::vector<TExprP> items;
                for (const TArg& a : e->args) items.push_back(a.e);
                v->seq.push_back(ctor_init(ec, items, true, init.list[k]->span));
            } else {
                v->seq.push_back(ctor_init(ec, {e}, false, init.list[k]->span));
            }
        }
        return v;
    }
    if (ty.is(TypeKind::Array)) {
        if (init.kind == ast::Init::None) return vi(VIK::None);
        if (init.kind != ast::Init::Brace) fail("arrays are initialized with `{...}`", span);
        if (init.list.size() > ty.len) fail("too many initializers for the array", span);
        auto v = vi(VIK::Array);
        for (const auto& i : init.list) v->items.push_back(convert(expr(*i), ty.elem(), i->span));
        return v;
    }
    switch (init.kind) {
        case ast::Init::None: return vi(VIK::None);
        case ast::Init::Assign: return vi_expr(convert(expr(*init.expr), ty, init.expr->span));
        case ast::Init::Paren:
        case ast::Init::Brace:
            if (init.list.size() == 1) {
                TExprP v = expr(*init.list[0]);
                // `std::byte b{0x3c};`: an enum with a fixed underlying type from an integer
                if (init.kind == ast::Init::Brace && ty.is_enum() && v->ty.is_integer() && !v->ty.is_enum() &&
                    enums_[ty.enm - 1].fixed) {
                    auto c = mk(TKind::Cast, ty);
                    c->a = convert(v, ty.underlying(), init.list[0]->span);
                    return vi_expr(c);
                }
                return vi_expr(convert(v, ty, init.list[0]->span));
            }
            if (init.list.empty() && init.kind == ast::Init::Brace) return vi(VIK::Zero);
            fail("too many initializers", span);
    }
    return vi(VIK::None);
}

// ----- Expressions -----------------------------------------------------------

TExprP Sema::expr(const ast::Expr& e) {
    check_stack(e.span);
    if (const_eval_depth_ > 0 || !meta_included()) return visit_expr(e);
    // C++26 reflection (sema_meta.cpp): splices of members and functions, and values computed
    // at compile time from reflections (`std::meta::identifier_of(m)`)
    if (TExprP r = meta_rewrite(e)) return r;
    TExprP r = visit_expr(e);
    if (needs_meta_eval(r)) return meta_value_expr(const_num(e), r->ty, e.span);
    return r;
}

TExprP Sema::expr_int(const ast::Expr& e) { return int_literal(e.ival, e.suf, e.span); }

TExprP Sema::expr_float(const ast::Expr& e) {
    if (e.flag) return mk_text(TKind::Lit, float_text(e.fval) + "f", Type::of(Prim::Float));
    return mk_text(TKind::Lit, float_text(e.fval), Type::of(Prim::Double));
}

TExprP Sema::expr_char(const ast::Expr& e) {
    return mk_text(TKind::Lit, c_char(static_cast<unsigned char>(e.ival)), Type::of(Prim::Char));
}

TExprP Sema::expr_str(const ast::Expr& e) {
    return mk_text(TKind::Lit, c_string(e.s1), Type::ptr(Type::of(Prim::Char), true));
}

TExprP Sema::expr_bool(const ast::Expr& e) {
    return mk_text(TKind::Lit, e.flag ? "true" : "false", Type::of(Prim::Bool));
}

// `Concept<T>`, `requires { ... }` and `__is_same(T, U)` are constants of type bool.
TExprP Sema::expr_concept_id(const ast::Expr& e) {
    return mk_text(TKind::Lit, concept_satisfied(e.s1, e.targs, e.span) ? "true" : "false",
                   Type::of(Prim::Bool));
}
TExprP Sema::expr_requires(const ast::Expr& e) {
    return mk_text(TKind::Lit, requires_satisfied(*e.req) ? "true" : "false", Type::of(Prim::Bool));
}
TExprP Sema::expr_var_template_id(const ast::Expr& e) {
    if (TExprP obj = var_template_object(e.s1, e.targs, e.span)) return obj;  // `views::adjacent<3>`
    auto [ty, v] = var_template_value(e.s1, e.targs, e.span);
    return mk_text(TKind::Lit, const_text(v, ty, e.span), ty);
}

std::string Sema::const_text(const ConstNum& v, const Type& ty, Span /*span*/) const {
    if (ty.is_prim(Prim::Bool)) return v.truthy() ? "true" : "false";
    if (ty.is_arith() && is_floating(ty.prim)) {
        double d = v.as_double();
        if (!std::isfinite(d)) {  // GCC's builtins, as in libstdc++
            const char* f = ty.prim == Prim::Float ? "f" : "";
            if (std::isnan(d))
                return std::string(std::signbit(d) ? "(-__builtin_nan" : "(__builtin_nan") + f + "(\"\"))";
            return std::string(d < 0 ? "(-__builtin_inf" : "__builtin_inf") + f + (d < 0 ? "())" : "()");
        }
        std::string s = ty.prim == Prim::Float ? float_text(static_cast<float>(d)) + "f" : float_text(d);
        return s[0] == '-' ? "(" + s + ")" : s;
    }
    int64_t i = v.as_int();
    if (ty.is_arith() && is_unsigned(ty.prim)) {
        // as an unsigned literal: `(-9223372036854775808)` would not even be valid C
        uint64_t u = static_cast<uint64_t>(i);
        if (prim_bits(ty.prim) < 64) u &= (uint64_t{1} << prim_bits(ty.prim)) - 1;
        return std::to_string(u) + "ul";
    }
    if (i == INT64_MIN) return "(-9223372036854775807l - 1)";
    return i < 0 ? "(" + std::to_string(i) + ")" : std::to_string(i);
}

TExprP Sema::expr_trait(const ast::Expr& e) {
    return mk_text(TKind::Lit, trait_value(e) ? "true" : "false", Type::of(Prim::Bool));
}

std::optional<FnId> Sema::most_constrained(const std::vector<FnId>& fs) const {
    auto subsumes = [&](FnId a, FnId b) {  // a's constraints imply b's, and a has more
        const auto& x = funcs_[a].constraint_atoms;
        const auto& y = funcs_[b].constraint_atoms;
        return x != y && std::ranges::includes(x, y);
    };
    for (FnId c : fs)
        if (std::ranges::all_of(fs, [&](FnId o) { return o == c || subsumes(c, o); })) return c;
    return std::nullopt;
}

TExprP Sema::expr_null(const ast::Expr&) { return mk_text(TKind::Lit, "NULL", Type::nullptr_()); }

TExprP Sema::expr_this(const ast::Expr& e) {
    if (cx_.this_ptr) return cx_.this_ptr;
    if (in_closure_with_this()) return captured_this();  // `this` in a lambda: the enclosing object
    if (!cx_.has_this) fail("`this` only exists in non-static methods", e.span);
    return mk_text(TKind::Var, "this", Type::ptr(Type::class_(*cx_.cls), cx_.this_const));
}

TExprP Sema::expr_name(const ast::Expr& e) { return name_expr(e.s1, e.span); }

TExprP Sema::expr_scoped(const ast::Expr& e) {
    Span span = e.span;
    ClassId cid = scoped_class(e);
    for (ClassId c : self_and_bases(cid))  // `Shape::Circle` (unscoped enum in a class)
        if (auto it = enum_consts_.find(classes_[c].key + "::" + e.s2); it != enum_consts_.end())
            return mk_text(TKind::Lit, std::to_string(it->second.value), it->second.ty);
    if (e.type().kind == ast::AType::TemplateId)  // `Box<int>::capacity`: of an enum of the class template
        if (auto it = enum_consts_.find(e.type().name + "::" + e.s2); it != enum_consts_.end())
            return mk_text(TKind::Lit, std::to_string(it->second.value), it->second.ty);
    ClassId owner;
    StaticInfo st;
    if (!find_static(cid, e.s2, owner, st)) {
        // `&Point::make`: a static method as a function pointer
        if (auto ms = find_methods(cid, e.s2)) {
            if (std::ranges::any_of(*ms, [&](FnId m) { return !funcs_[m].is_static; }))
                fail("`" + e.s1 + "::" + e.s2 + "` is a method: `&" + e.s1 + "::" + e.s2 +
                         "` is a pointer to it",
                     span);
            if (ms->size() != 1)
                fail("the overloaded static method `" + e.s1 + "::" + e.s2 + "` cannot be used as a value",
                     span);
            check_access(*funcs_[ms->front()].cls, funcs_[ms->front()].access, e.s2, span);
            return function_pointer(ms->front(), span);
        }
        fail("`" + e.s1 + "::" + e.s2 + "` is not a static field", span);
    }
    check_access(owner, st.access, e.s2, span);
    require_defined(owner, st, span);
    auto v = mk_lv(TKind::Var, st.ty, st.konst);
    v->s = st.c_name;
    return v;
}

/// A temporary of the class template `t`, its arguments deduced from `args` (CTAD).
TExprP Sema::construct_deduced(const ast::AType& t, const std::vector<TExprP>& args, bool brace, Span span) {
    Type ty = deduce_class(t, args, brace, span);
    require_complete(ty, span);
    require_concrete(ty.cls, span);
    auto c = mk(TKind::Construct, ty);
    c->cls = ty.cls;
    c->init = ctor_init(ty.cls, args, brace, span);
    return c;
}

TExprP Sema::expr_construct(const ast::Expr& e) {
    Span span = e.span;
    if (e.type().kind == ast::AType::TemplateId && e.type().ctad)  // `std::pair{1, 2}`
        return construct_deduced(e.type(), exprs(e.args), e.flag, span);
    Type ty = resolve_type(e.type(), span);
    if (ty.is_class()) {
        require_complete(ty, span);
        require_concrete(ty.cls, span);
        auto c = mk(TKind::Construct, ty);
        c->cls = ty.cls;
        c->init = ctor_init(ty.cls, exprs(e.args), e.flag, span);
        return c;
    }
    if (ty.is(TypeKind::Ptr) && e.args.empty()) return mk_text(TKind::Lit, "NULL", ty);  // `T()`: null
    if (ty.is_member_ptr()) {
        if (e.args.empty()) return null_member(ty);
        if (e.args.size() > 1) fail("too many arguments for a conversion", span);
        return convert(expr(*e.args[0]), ty, span);
    }
    if (!ty.is_arith() && !ty.is_enum()) fail("invalid type for a construction", span);
    if (e.args.empty()) return mk_text(TKind::Lit, "0", ty);
    if (e.args.size() > 1) fail("too many arguments for a conversion", span);
    TExprP v = expr(*e.args[0]);
    // `int(counter)`, `bool(stream)`: an explicit conversion, as `static_cast`
    if (v->ty.unref().is_class()) {
        if (ty == Type::of(Prim::Bool) && find_methods(v->ty.unref().cls, "operator bool"))
            return truth(v, span);
        if (auto ms = find_methods(v->ty.unref().cls, "operator cast")) v = conv_call(v, (*ms)[0], span);
        if (ty == Type::of(Prim::Bool) && v->ty.unref().is_class()) return truth(v, span);
    }
    if (!v->ty.is_scalar()) fail("invalid conversion", span);
    auto c = mk(TKind::Cast, ty);
    c->a = v;
    return c;
}

TExprP Sema::expr_call(const ast::Expr& e) { return call_expr(*e.a, e.args, e.span); }

TExprP Sema::expr_member(const ast::Expr& e) {
    return field_access(qualified_object(e, object_of(*e.a, e.flag, e.span)), e.s1, e.span);
}

TExprP Sema::qualified_object(const ast::Expr& m, TExprP obj) {
    if (m.s2 != "::") return obj;
    Type q = resolve_type(m.type(), m.span);
    if (!q.is_class()) fail("`" + type_name(q) + "` is not a class", m.span);
    if (q.cls == obj->ty.cls) return obj;
    if (!is_derived(obj->ty.cls, q.cls))
        fail("`" + classes_[q.cls].name + "` is not a base class of `" + classes_[obj->ty.cls].name + "`",
             m.span);
    return class_value(obj, q.cls, m.span);
}

TExprP Sema::expr_index(const ast::Expr& e) {
    Span span = e.span;
    TExprP av = expr(*e.a);
    TExprP iv = expr(*e.b);
    if (!e.args.empty()) {  // `m[i, j]`
        if (!av->ty.is_class())
            fail("`[i, j]` needs an object with `operator[]` of several parameters", span);
        std::vector<TExprP> args{iv};
        for (const auto& a : e.args) args.push_back(expr(*a));
        std::vector<Scored> scored;
        if (auto ms = method_candidates(av->ty.cls, "operator[]", args, false, {}, span))
            for (FnId f : *ms)
                if (auto s = score(f, &av, args)) scored.push_back(Scored{f, *s});
        if (scored.empty())
            fail("no matching `operator[]` for `" + type_name(av->ty) + "` with " +
                     std::to_string(args.size()) + " indices",
                 span);
        return make_call(pick(scored, "operator[]", args, span), av, args, false, span);
    }
    if (av->ty.is_class()) return overloaded("[]", av, &iv, span);
    if (!iv->ty.is_integer()) fail("index must be an integer", e.b->span);
    Type elem;
    bool konst;
    if (av->ty.is(TypeKind::Ptr)) {
        elem = av->ty.elem();
        konst = av->ty.konst;
    } else if (av->ty.is(TypeKind::Array)) {
        elem = av->ty.elem();
        konst = av->konst;
    } else {
        fail("`" + type_name(av->ty) + "` cannot be indexed", span);
    }
    auto x = mk_lv(TKind::Index, elem, konst);
    x->a = av;
    x->b = iv;
    return x;
}

TExprP Sema::expr_comma(const ast::Expr& e) {
    TExprP av = expr(*e.a);
    TExprP bv = expr(*e.b);
    auto c = mk(TKind::Comma, bv->ty);
    c->a = av;
    c->b = bv;
    c->lvalue = bv->lvalue;
    c->konst = bv->konst;
    return c;
}

TExprP Sema::expr_pack_expand(const ast::Expr& e) {
    fail("`...` (pack expansion) is only allowed in templates", e.span);
}

TExprP Sema::expr_fold(const ast::Expr& e) {
    fail("fold expressions are only allowed in templates with parameter packs", e.span);
}

TExprP Sema::expr_pack_index(const ast::Expr& e) {
    fail("`" + e.a->s1 + "...[…]` needs a parameter pack", e.span);
}

TExprP Sema::expr_sizeof_pack(const ast::Expr& e) {
    fail("`sizeof...(" + e.s1 + ")` needs a parameter pack", e.span);
}

TExprP Sema::expr_unary(const ast::Expr& e) { return unary(e.uop, *e.a, e.span); }

TExprP Sema::expr_binary(const ast::Expr& e) { return binary(e.bop, *e.a, *e.b, e.span); }

TExprP Sema::expr_assign(const ast::Expr& e) { return assign(e); }

TExprP Sema::expr_cond(const ast::Expr& e) {
    TExprP cv = cond(*e.a);
    TExprP av = expr(*e.b);
    TExprP bv = expr(*e.c);
    // an array operand becomes a pointer to its first element, as in C++
    auto decay = [](const TExprP& v) {
        return v->ty.is(TypeKind::Array) ? Type::ptr(v->ty.elem(), v->konst) : v->ty;
    };
    // a value of another type that converts to the class of the other operand (but not the other
    // way round) becomes an object of that class, as in C++: `ok ? name : "none"` is a `string`
    auto converts = [&](const TExprP& v, ClassId k) {
        return !v->ty.is_class() && (converting_ctor(v, k) || template_converts(v, k));
    };
    if (av->ty.is_class() && !bv->ty.is_class() && converts(bv, av->ty.cls))
        bv = convert_to_class(bv, av->ty.cls, e.c->span);
    else if (bv->ty.is_class() && !av->ty.is_class() && converts(av, bv->ty.cls))
        av = convert_to_class(av, bv->ty.cls, e.b->span);
    else if (av->ty.is_class() && bv->ty.is_class() && av->ty.cls != bv->ty.cls) {
        if (is_derived(bv->ty.cls, av->ty.cls))
            bv = class_value(bv, av->ty.cls, e.c->span);  // to the base
        else if (is_derived(av->ty.cls, bv->ty.cls))
            av = class_value(av, bv->ty.cls, e.b->span);
    }
    const Type x = decay(av), y = decay(bv);
    Type ty;
    if (x.is_enum() && x.enm == y.enm)
        ty = x;  // `c ? E::a : E::b` is an `E`
    else if (x.is_arith() && y.is_arith())
        // the same type stays (`c ? char : char` is a `char`, not promoted); else the common one
        ty = x == y ? x : Type::of(common(x.prim, y.prim));
    else if (x.is(TypeKind::Ptr) && y.is(TypeKind::Ptr) && x.elem() == y.elem() && x.konst != y.konst)
        ty = Type::ptr(x.elem(), true);  // `char*` and `const char*` → `const char*`
    else if (x.is(TypeKind::Ptr) && y.is(TypeKind::NullPtr)) ty = x;
    else if (x.is(TypeKind::NullPtr) && y.is(TypeKind::Ptr)) ty = y;
    else if (x == y && (x.is(TypeKind::Ptr) || x.is_void() || x.is_member_ptr()))
        ty = x;
    else if (x.is_member_ptr() && member_rank(bv, x))
        ty = x;  // `c ? pm : nullptr`
    else if (y.is_member_ptr() && member_rank(av, y))
        ty = y;
    else if (x.is_class() && y.is_class() && x.cls == y.cls) ty = x;
    else fail("`?:` with incompatible types `" + type_name(x) + "` and `" + type_name(y) + "`", e.span);
    auto c = mk(TKind::Cond, ty);
    // two lvalues of the same type yield an lvalue again (without a copy): `(c ? a : b) = 1`,
    // `decltype(c ? a : b)` is `int&` of two `int` variables
    if (ty.is_class() || (av->lvalue && bv->lvalue && av->ty == bv->ty && !av->ty.is(TypeKind::Array))) {
        c->lvalue = av->lvalue && bv->lvalue;
        c->konst = av->konst || bv->konst;
    }
    c->a = cv;
    c->b = ty.is_member_ptr() ? convert(av, ty, e.span) : av;
    c->c = ty.is_member_ptr() ? convert(bv, ty, e.span) : bv;
    return c;
}

TExprP Sema::expr_cast(const ast::Expr& e) {
    Span span = e.span;
    Type ty = resolve_type(e.type(), span);
    TExprP v = expr(*e.a);
    const char* names[] = {"cast", "static_cast", "const_cast", "reinterpret_cast", "dynamic_cast"};
    const std::string what = names[e.ival < 5 ? e.ival : 0];
    if (e.ival == 4) return dynamic_cast_expr(ty, v, span);
    if (ty.is(TypeKind::Ref)) {
        // `static_cast<D&>(b)`, `const_cast<T&>(x)`, `reinterpret_cast<T&>(x)`: through the address.
        // `static_cast<T&&>(x)` is `std::move(x)`.
        const Type& target = ty.elem();
        if (ty.rvalue && v->ty == target) {
            TExprP r = as_xvalue(v);
            return r;
        }
        if (!v->lvalue) fail("`" + what + "` to a reference needs an object (an lvalue)", span);
        bool ok = v->ty == target || e.ival == 2 || e.ival == 3 || e.ival == 0 ||
                  (target.is_class() && v->ty.is_class() &&
                   (is_derived(target.cls, v->ty.cls) || is_derived(v->ty.cls, target.cls)));
        if (!ok)
            fail("`" + what + "` from `" + type_name(v->ty) + "` to `" + type_name(ty) + "` is not allowed",
                 span);
        if (v->konst && !ty.konst && e.ival != 2 && e.ival != 0)
            fail("`" + what + "` cannot remove `const` (use `const_cast`)", span);
        TExprP addr = unary_node(TKind::AddrOf, "", v, Type::ptr(v->ty, v->konst));
        if (e.ival != 3 && target.is_class() && v->ty.is_class() && target.cls != v->ty.cls &&
            (is_derived(v->ty.cls, target.cls) || is_derived(target.cls, v->ty.cls)))
            return deref(base_cast(addr, v->ty.cls, target.cls, Type::ptr(target, ty.konst),
                                   is_derived(v->ty.cls, target.cls), span),
                         target, ty.konst);
        auto c = mk(TKind::Cast, Type::ptr(target, ty.konst));
        c->a = addr;
        return deref(c, target, ty.konst);
    }
    // `static_cast<D*>(b)` / `(B2*)d`: up or down the class hierarchy (the address may change)
    if (e.ival != 3 && ty.is(TypeKind::Ptr) && ty.elem().is_class() && v->ty.is(TypeKind::Ptr) &&
        v->ty.elem().is_class() && ty.elem().cls != v->ty.elem().cls &&
        (is_derived(v->ty.elem().cls, ty.elem().cls) || is_derived(ty.elem().cls, v->ty.elem().cls))) {
        if (v->ty.konst && !ty.konst && e.ival != 2 && e.ival != 0)
            fail("`" + what + "` cannot remove `const` (use `const_cast`)", span);
        return base_cast(v, v->ty.elem().cls, ty.elem().cls, ty, is_derived(v->ty.elem().cls, ty.elem().cls),
                         span);
    }
    if (e.ival == 2 && !ty.is(TypeKind::Ptr)) fail("`const_cast` needs a pointer or reference type", span);
    if (e.ival == 2 && !(v->ty.is_pointer() || v->ty.is(TypeKind::Array))) {
        fail("`const_cast` needs a pointer, not `" + type_name(v->ty) + "`", span);
    }
    if (e.ival == 3 && ty.is_arith() && !ty.is_integer()) {
        fail("`reinterpret_cast` cannot convert to `" + type_name(ty) + "`", span);
    }
    if (e.ival == 1 && ty.is(TypeKind::Ptr) && v->ty.is_integer())
        fail("`static_cast` cannot convert an integer to a pointer (use `reinterpret_cast`)", span);
    // `(bool)stream`: an explicit conversion may use an `explicit operator bool`
    if (ty == Type::of(Prim::Bool) && v->ty.unref().is_class() &&
        find_methods(v->ty.unref().cls, "operator bool"))
        return truth(v, span);
    // `static_cast<int>(counter)`: through `operator T()`, also an `explicit` one
    if (v->ty.unref().is_class() && !ty.is_class())
        if (auto ms = find_methods(v->ty.unref().cls, "operator cast")) v = conv_call(v, (*ms)[0], span);
    if (ty == Type::of(Prim::Bool) && v->ty.unref().is_class()) return truth(v, span);
    const Type& vt = v->ty;
    bool ok = ty.is_void() || (ty.is_arith() && vt.is_arith()) ||
              (ty.is(TypeKind::Ptr) && (vt.is_pointer() || vt.is(TypeKind::Array))) ||
              (ty.is(TypeKind::Ptr) && vt.is_integer()) || (ty.is_integer() && vt.is(TypeKind::Ptr));
    if (!ok) fail("conversion from `" + type_name(vt) + "` to `" + type_name(ty) + "` is not supported", span);
    auto c = mk(TKind::Cast, ty);
    c->a = v;
    return c;
}

/// `dynamic_cast<D*>(p)`: null unless `*p` is a `D` (checked against the vtables of `D` and the
/// classes derived from it); `dynamic_cast<D&>(r)` throws `std::bad_cast` instead (through a
/// helper template of <typeinfo>).
TExprP Sema::dynamic_cast_expr(const Type& ty, const TExprP& v, Span span) {
    if (ty.is(TypeKind::Ref)) {
        const Type& target = ty.elem();
        if (!target.is_class() || !v->ty.is_class() || ty.rvalue) {
            fail("`dynamic_cast` needs a pointer or reference to a class", span);
        }
        if (v->konst && !ty.konst) fail("`dynamic_cast` cannot remove `const`", span);
        if (target.cls == v->ty.cls || is_derived(v->ty.cls, target.cls)) {  // to a base: always succeeds
            if (!v->lvalue) fail("`dynamic_cast` to a reference needs an object (an lvalue)", span);
            return class_value(v, target.cls, span);
        }
        std::string helper = ty.konst ? "__dynamic_cast_cref" : "__dynamic_cast_ref";
        if (!fn_templates_.count(helper)) {
            fail("`dynamic_cast` to a reference needs `#include <typeinfo>` (it throws `std::bad_cast`)",
                 span);
        }
        auto arg = [](const Type& t) {
            ast::TemplateArg a;
            a.type = ast::AType::simple(ast::AType::Resolved);
            a.type.resolved = make_ref_count_ptr<const Type>(t);
            return a;
        };
        std::vector<TExprP> args{v};
        auto cands = template_candidates(helper, true, {arg(target), arg(v->ty)}, args, span);
        if (cands.empty()) fail("`dynamic_cast` from `" + type_name(v->ty) + "` is not possible", span);
        return make_call(cands[0], nullptr, args, false, span);
    }
    if (!ty.is(TypeKind::Ptr) || !ty.elem().is_class()) {
        fail("`dynamic_cast` needs a pointer or reference to a class", span);
    }
    if (!v->ty.is(TypeKind::Ptr) || !v->ty.elem().is_class()) {
        fail("`dynamic_cast` needs a pointer to a class, not `" + type_name(v->ty) + "`", span);
    }
    if (v->ty.konst && !ty.konst) fail("`dynamic_cast` cannot remove `const`", span);
    ClassId d = ty.elem().cls, b = v->ty.elem().cls;
    if (d == b || is_derived(b, d)) return convert(v, ty, span);  // to a base: always succeeds
    if (!classes_[b].polymorphic) {
        fail("`dynamic_cast` needs a polymorphic class (one with a virtual method), `" + classes_[b].name +
                 "` is not",
             span);
    }
    dyncasts_.insert(d);
    auto c = mk(TKind::Cast, ty);
    c->a = v;
    c->flag = true;
    c->cls = d;
    return c;
}

TExprP Sema::expr_new(const ast::Expr& e) {
    Span span = e.span;
    if (e.type().kind == ast::AType::TemplateId && e.type().ctad && !e.b)  // `new std::pair(1, 2)`
        deduce_class(e.type(), exprs(e.args), e.flag, span);
    Type ty = resolve_type(e.type(), span);
    VarInitP init;
    if (e.b) {  // `new T[n]`: every element default- or (with `()`) value-initialized
        TExprP count = expr(*e.b);
        if (!count->ty.is_integer())
            fail("array size in `new` must be an integer, not `" + type_name(count->ty) + "`", e.b->span);
        if (ty.is_class()) {
            require_complete(ty, span);
            require_concrete(ty.cls, span);
            init = default_init(ty.cls, span);
        } else if (ty.is_scalar()) {
            init = vi(e.flag ? VIK::Zero : VIK::None);
        } else {
            fail("`new " + type_name(ty) + "[n]` is not supported", span);
        }
        auto n = mk(TKind::New, Type::ptr(ty, false));
        n->init = init;
        n->b = convert(count, Type::of(Prim::ULong), e.b->span);
        n->flag = true;
        return n;
    }
    if (ty.is_class()) {
        require_complete(ty, span);
        require_concrete(ty.cls, span);
        // `new T(...)` and `new T{...}` (only braces prefer `T(initializer_list<X>)`)
        init = e.flag ? ctor_init(ty.cls, exprs(e.args), e.brace || e.args.empty(), span)
                      : default_init(ty.cls, span);
    } else if (ty.is_scalar()) {
        if (!e.flag) init = vi(VIK::None);
        else if (e.args.empty()) init = vi(VIK::Zero);
        else if (e.args.size() == 1) init = vi_expr(convert(expr(*e.args[0]), ty, e.args[0]->span));
        else fail("too many initializers for `new`", span);
    } else {
        fail("`new " + type_name(ty) + "` is not supported", span);
    }
    auto n = mk(TKind::New, Type::ptr(ty, false));
    n->init = init;
    if (e.c) {  // placement `new (p) T(...)`: constructs at `p`
        TExprP place = expr(*e.c);
        if (!place->ty.is(TypeKind::Ptr))
            fail("placement `new` needs an address, not `" + type_name(place->ty) + "`", span);
        n->c = place;
    }
    return n;
}

TExprP Sema::expr_delete(const ast::Expr& e) {
    Span span = e.span;
    TExprP p = expr(*e.a);
    if (!p->ty.is(TypeKind::Ptr)) fail("`delete` needs a pointer, not `" + type_name(p->ty) + "`", span);
    auto d = mk(TKind::Delete, Type::void_());
    d->a = p;
    d->flag = e.flag;  // `delete[]`
    const Type& t = p->ty.elem();
    if (t.is_void()) fail("`delete` on `void*`", span);
    if (t.is_class()) {
        const Class& cls = classes_[t.cls];
        const Func df = funcs_[*cls.dtor];
        check_access(t.cls, df.access, df.name, span);
        if (cls.trivial_dtor) {
            d->del = DeleteK::Plain;
        } else if (e.flag) {
            // `delete[]` destroys the elements of the static type (through a base pointer it is
            // undefined in C++ anyway), so even a virtual destructor is called directly.
            d->del = DeleteK::Dtor;
            d->s = df.c_name;
            d->cls2 = df.self_class.value_or(t.cls);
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

TExprP Sema::cond(const ast::Expr& e) {
    TExprP v = truth(expr(e), e.span);
    if (!(v->ty.is_scalar() || v->ty.is(TypeKind::Array))) {
        fail("condition of type `" + type_name(v->ty) + "` is not allowed", e.span);
    }
    return v;
}

void Sema::check_unambiguous(const Local& l, const std::string& name, Span span) const {
    if (l.ambiguous)
        fail("reference to `" + name + "` is ambiguous (it is declared more than once in its block)", span);
}

TExprP Sema::name_expr(const std::string& name, Span span) {
    if (const Local* l = lookup_local(name)) {
        check_unambiguous(*l, name, span);
        return local_expr(*l);
    }
    if (cx_.cls) {
        ClassId owner;
        FieldInfo f;
        std::string path;
        if (find_field(*cx_.cls, name, owner, f, path)) {
            if (!cx_.has_this) fail("field `" + name + "` does not exist in a static method", span);
            check_access(owner, f.access, name, span);
            return field_node(this_obj(), f, path, cx_.this_const);
        }
        StaticInfo st;
        if (find_static(*cx_.cls, name, owner, st)) {
            check_access(owner, st.access, name, span);
            require_defined(owner, st, span);
            auto v = mk_lv(TKind::Var, st.ty, st.konst);
            v->s = st.c_name;
            return v;
        }
        if (find_methods(*cx_.cls, name)) fail("method `" + name + "` must be called", span);
        // static members of enclosing classes are visible without qualification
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
    // a lambda that captured `this`: members of the enclosing class
    if (in_closure_with_this()) return in_enclosing_method([&] { return name_expr(name, span); });
    if (const EnumConst* c = find_enum_const(name))
        return mk_text(TKind::Lit, std::to_string(c->value), c->ty);
    const std::string q = find_ns(name);
    auto g = globals_.find(q);
    if (g != globals_.end()) {
        g->second.used = true;
        auto v = mk_lv(TKind::Var, g->second.ty, g->second.konst);
        v->s = g->second.c_name;
        return v;
    }
    // C's `stdout`/`stderr` (`std::print(stderr, …)`) are the streams of `cout`/`cerr`
    if (name == "cout" || name == "stdout") return mk_text(TKind::Var, "stdout", Type::ostream());
    if (name == "cerr" || name == "clog" || name == "stderr")
        return mk_text(TKind::Var, "stderr", Type::ostream());
    static const std::set<std::string> manipulators = {
        "endl",       "boolalpha", "noboolalpha",  "dec",       "hex",         "oct",       "fixed",
        "scientific", "hexfloat",  "defaultfloat", "left",      "right",       "internal",  "showpos",
        "noshowpos",  "showbase",  "noshowbase",   "uppercase", "nouppercase", "showpoint", "noshowpoint"};
    if (manipulators.count(name)) fail("`" + name + "` can only be output with `<<`", span);
    if (free_fns_.count(q)) return function_value(q, span);
    fail("unknown name `" + name + "`", span);
}

TExprP Sema::builtin_call(const std::string& name, const std::vector<TExprP>& args, Span span) {
    auto it = free_fns_.find(name);
    if (it == free_fns_.end()) fail("internal: no built-in `" + name + "`", span);
    return make_call(resolve(it->second, nullptr, args, name, span), nullptr, args, false, span);
}

TExprP Sema::stream_call(const TExprP& os, const std::string& name, const std::vector<TExprP>& args,
                         Span span) {
    auto want = [&](size_t lo, size_t hi) {
        if (args.size() < lo || args.size() > hi)
            fail("`" + name + "` of a stream takes " + std::to_string(lo) +
                     (hi > lo ? " or " + std::to_string(hi) : std::string("")) + " argument" +
                     (hi == 1 ? "" : "s"),
                 span);
    };
    auto lit = [](const char* v, Prim p) { return mk_text(TKind::Lit, v, Type::of(p)); };
    if (name == "flush") {
        want(0, 0);
        auto p = mk(TKind::Print, Type::ostream());
        p->a = os;
        p->print = PrintK::Flush;
        return p;
    }
    if (name == "put") {  // unformatted: no padding
        want(1, 1);
        return builtin_call("cpp_io_putc", {os, args[0]}, span);
    }
    if (name == "width" || name == "precision" || name == "fill") {
        want(0, 1);
        io_format_ = true;
        Prim p = name == "fill" ? Prim::Char : Prim::Long;
        if (args.empty())
            return builtin_call("cpp_io_" + name, {os, lit("0", p), lit("false", Prim::Bool)}, span);
        return builtin_call("cpp_io_" + name, {os, args[0], lit("true", Prim::Bool)}, span);
    }
    fail("`std::ostream` has no method `" + name +
             "` in cpp2c (there are `precision`, `width`, `fill`, `flush` and `put`)",
         span);
}

TExprP Sema::object_of(const ast::Expr& o, bool arrow, Span span, bool stream_ok) {
    TExprP v = expr(o);
    if (stream_ok && !arrow && v->ty.is(TypeKind::Ostream)) return v;
    if (arrow) {
        // `p->m` with an object `p`: `p.operator->()->m`, repeated while the result is an object
        for (int depth = 0; v->ty.unref().is_class() && depth < 16; ++depth)
            v = overloaded("->", v, nullptr, span);
        if (v->ty.is(TypeKind::Ptr) && v->ty.elem().is_class()) return deref(v, v->ty.elem(), v->ty.konst);
        fail("`->` needs a pointer to an object, not `" + type_name(v->ty) + "`", span);
    }
    if (v->ty.is_class()) return v;
    if (v->ty.is(TypeKind::Ptr)) fail("use `->` instead of `.` for pointers", span);
    fail("`.` needs an object, not `" + type_name(v->ty) + "`", span);
}

TExprP Sema::field_access(const TExprP& obj, const std::string& name, Span span) {
    ClassId cls = obj->ty.cls;
    ClassId owner;
    FieldInfo f;
    std::string path;
    if (find_field(cls, name, owner, f, path)) {
        check_access(owner, f.access, name, span);
        return field_node(obj, f, path, obj->konst);
    }
    StaticInfo st;
    if (find_static(cls, name, owner, st)) {
        check_access(owner, st.access, name, span);
        require_defined(owner, st, span);
        auto v = mk_lv(TKind::Var, st.ty, st.konst);
        v->s = st.c_name;
        // `obj.count`: the object is evaluated too (and a local variable counts as used)
        auto c = mk(TKind::Comma, v->ty);
        c->a = obj;
        c->b = v;
        c->lvalue = true;
        c->konst = v->konst;
        return c;
    }
    if (find_methods(cls, name)) fail("method `" + name + "` must be called", span);
    fail("`" + classes_[cls].name + "` has no member `" + name + "`", span);
}

/// Field `f` of `obj`; a reference field is dereferenced (its target is not `const`
/// just because the object is).
TExprP Sema::field_node(const TExprP& obj, const FieldInfo& f, const std::string& path,
                        bool obj_const) const {
    auto x = mk_lv(TKind::Field, f.ty, (obj_const && !f.is_ref && !f.is_mutable) || f.konst);
    x->a = obj;
    x->s = path;
    if (!f.is_ref) return x;
    return deref(x, f.ty.elem(), f.ty.konst);
}

/// Binds reference field `f` to `v`: stores its address.
VarInitP Sema::ref_field_init(const FieldInfo& f, const TExprP& v, Span span) {
    if (!v->lvalue) fail("reference field `" + f.name + "` cannot be bound to a temporary value", span);
    TExprP addr = unary_node(TKind::AddrOf, "", v, Type::ptr(v->ty, v->konst));
    if (!rank(addr, f.ty)) {
        fail("reference field `" + f.name + "` of type `" + type_name(Type::ref(f.ty.elem(), f.ty.konst)) +
                 "` cannot be bound to `" + (v->konst ? "const " : std::string()) + type_name(v->ty) + "`",
             span);
    }
    return vi_expr(convert(addr, f.ty, span));
}

/// `obj(args)`: calls `operator()` of a class object.
TExprP Sema::call_object(const TExprP& obj, const std::vector<TExprP>& args, Span span) {
    if (obj->ty.is_fn_ptr()) return call_pointer(obj, args, span);
    if (is_overload_set(obj)) {  // `(*f)(1)`, `(&f)(1)` of an overloaded `f`
        FnId f = resolve(free_fns_.at(obj->s), nullptr, args, obj->s, span);
        return make_call(f, nullptr, args, false, span);
    }
    if (!obj->ty.is_class()) fail("`" + type_name(obj->ty) + "` cannot be called", span);
    auto ms = method_candidates(obj->ty.cls, "operator()", args, false, {}, span);
    if (!ms) fail("`" + classes_[obj->ty.cls].name + "` has no `operator()`", span);
    FnId f = resolve(*ms, &obj, args, "operator()", span);
    return make_call(f, obj, args, false, span);
}

TExprP Sema::call_expr(const ast::Expr& callee, const std::vector<ast::ExprP>& args_ast, Span span) {
    if (callee.kind == EK::Binary && (callee.bop == BinOp::PtrMem || callee.bop == BinOp::PtrMemArrow))
        return member_call(callee.bop, *callee.a, *callee.b, exprs(args_ast), span);
    switch (callee.kind) {
        case EK::Name: {
            const std::string& n = callee.s1;
            if (const Local* l = lookup_local(n)) {
                check_unambiguous(*l, n, span);
                if ((!l->ty.unref().is_class() && !l->ty.unref().is_fn_ptr()) || callee.has_targs)
                    fail("`" + n + "` is not a function", span);
                TExprP obj = local_expr(*l);
                return call_object(obj, exprs(args_ast), span);
            }
            std::vector<TExprP> args = exprs(args_ast);
            if (cx_.cls) {
                auto ms = method_candidates(*cx_.cls, n, args, callee.has_targs, callee.targs, span);
                if (ms && !free_call_instead(*ms, n, args)) {
                    TExprP obj = cx_.has_this ? this_obj() : nullptr;
                    FnId f = resolve(*ms, obj ? &obj : nullptr, args, n, span);
                    return make_call(f, obj, args, false, span);
                }
                ClassId owner;
                FieldInfo fi;
                std::string path;
                if (find_field(*cx_.cls, n, owner, fi, path))
                    return call_object(name_expr(n, span), args, span);
                if (in_closure_with_this()) {
                    // a lambda that captured `this`: methods of the enclosing class
                    ClassId oc = *classes_[*cx_.cls].lambda_this;
                    TExprP r = in_enclosing_method([&]() -> TExprP {
                        if (auto ms = method_candidates(oc, n, args, callee.has_targs, callee.targs, span)) {
                            TExprP obj = this_obj();
                            FnId f = resolve(*ms, &obj, args, n, span);
                            return make_call(f, obj, args, false, span);
                        }
                        if (find_field(oc, n, owner, fi, path))
                            return call_object(name_expr(n, span), args, span);
                        return nullptr;
                    });
                    if (r) return r;
                }
                // static methods of enclosing classes
                for (auto o = classes_[*cx_.cls].outer; o; o = classes_[*o].outer) {
                    if (auto ms = method_candidates(*o, n, args, callee.has_targs, callee.targs, span)) {
                        FnId f = resolve(*ms, nullptr, args, n, span);
                        return make_call(f, nullptr, args, false, span);
                    }
                }
            }
            // `std::move(x)` and `std::forward<T>(x)`: the same object, but it may be moved from.
            // A function of that name of the program takes over; the library's `move(first, last,
            // out)` of <algorithm> has three parameters.
            auto own_template = [&] {
                auto t = fn_templates_.find(n);
                if (t == fn_templates_.end()) return false;
                for (const FuncTemplate& ft : t->second)
                    if (!in_library(ft.decl->span) || ft.decl->params.size() == 1) return true;
                return false;
            };
            if ((n == "move" || (n == "forward" && callee.has_targs)) && args.size() == 1 &&
                !free_fns_.count(n) && !own_template()) {
                if (n == "forward" && resolve_type(callee.targs.at(0).type, span).is(TypeKind::Ref))
                    return args[0];
                return as_xvalue(args[0]);
            }
            if (n.starts_with("__atomic_") && !free_fns_.count(find_ns(n)))
                return atomic_builtin(n, args, span);  // GCC's builtins for <atomic>
            const std::string q = find_ns(n);  // `f`, `ns::f`, also through `using`
            if (callee.has_targs) {
                // `std::views::adjacent<3>(v)`: an object of a variable template with `operator()`
                if (std::string vq =
                        find_in_ns(n, [&](const std::string& x) { return var_templates_.count(x) > 0; });
                    var_templates_.count(vq) && !fn_templates_.count(q))
                    if (TExprP obj = var_template_object(vq, callee.targs, span))
                        return call_object(obj, args, span);
                // `floor<hours>(t)` after `using namespace std::chrono;`: a function template, not C's
                // `floor`
                std::string tq = fn_templates_.count(q) ? q : find_in_ns(n, [&](const std::string& x) {
                    return fn_templates_.count(x) > 0;
                });
                std::vector<FnId> cands = template_candidates(tq, true, callee.targs, args, span);
                FnId f = resolve(cands, nullptr, args, n, span);
                return make_call(f, nullptr, args, false, span);
            }
            auto it = free_fns_.find(q);
            if (it == free_fns_.end() && !fn_templates_.count(q)) {
                // `std::views::reverse(v)`: an object (of a namespace) with `operator()`
                if (std::string g =
                        find_in_ns(n, [&](const std::string& x) { return globals_.count(x) > 0; });
                    globals_.count(g))
                    return call_object(name_expr(n, span), args, span);
                // `std::pair(1, 2)`, `std::unexpected(e)`: a class template, its arguments deduced
                std::string ct =
                    find_in_ns(n, [&](const std::string& x) { return class_templates_.count(x) > 0; });
                if (class_templates_.count(ct)) {
                    ast::AType& tid = ctad_calls_.emplace_back(ast::AType::simple(ast::AType::TemplateId));
                    tid.name = ct;
                    tid.ctad = true;
                    return construct_deduced(tid, args, false, span);
                }
                if (n.starts_with("operator\"\"")) {  // `10_ms`
                    std::string suf = n.substr(10);
                    bool chrono =
                        suf == "h" || suf == "min" || suf == "s" || suf == "ms" || suf == "us" || suf == "ns";
                    fail("unknown literal suffix `" + suf + "`: no `" + n + "`" +
                             (chrono ? " (missing `using namespace std::chrono_literals;`?)" : ""),
                         span);
                }
                fail("unknown function `" + n + "`", span);
            }
            std::vector<FnId> fs;
            if (it != free_fns_.end()) fs = it->second;
            for (FnId f : template_candidates(q, false, {}, args, span)) fs.push_back(f);
            FnId f = resolve(fs, nullptr, args, n, span);
            return make_call(f, nullptr, args, false, span);
        }
        case EK::Scoped: {
            ClassId cid = scoped_class(callee);
            std::vector<TExprP> args = exprs(args_ast);
            auto ms = method_candidates(cid, callee.s2, args, callee.has_targs, callee.targs, span);
            if (!ms) fail("`" + callee.s1 + "` has no method `" + callee.s2 + "`", span);
            TExprP obj = (cx_.has_this && cx_.cls && is_derived(*cx_.cls, cid)) ? this_obj() : nullptr;
            FnId f = resolve(*ms, obj ? &obj : nullptr, args, callee.s2, span);
            return make_call(f, obj, args, true, span);
        }
        case EK::Member: {
            if (callee.s1 == "~") {
                // explicit destructor call `x.~T()` / `p->~T()`; for a number (`T = int`) it does nothing
                if (!args_ast.empty()) fail("a destructor has no parameters", span);
                TExprP v = expr(*callee.a);
                if (callee.flag) {
                    if (!v->ty.is(TypeKind::Ptr))
                        fail("`->` needs a pointer, not `" + type_name(v->ty) + "`", span);
                    v = deref(v, v->ty.elem(), v->ty.konst);
                }
                Type t = resolve_type(callee.type(), span);
                if (!(t == v->ty))
                    fail("`~" + type_name(t) + "` does not match `" + type_name(v->ty) + "`", span);
                if (!t.is_class() || classes_[t.cls].trivial_dtor) {
                    auto c = mk(TKind::Cast, Type::void_());
                    c->a = mk_text(TKind::Lit, "0", Type::of(Prim::Int));
                    return c;
                }
                auto d = mk(TKind::Destroy, Type::void_());
                d->a = v;
                d->cls = t.cls;
                return d;
            }
            TExprP obj = object_of(*callee.a, callee.flag, span, true);
            if (obj->ty.is(TypeKind::Ostream)) return stream_call(obj, callee.s1, exprs(args_ast), span);
            obj = qualified_object(callee, obj);
            ClassId oc = obj->ty.cls;
            std::vector<TExprP> margs = exprs(args_ast);
            auto ms = method_candidates(oc, callee.s1, margs, callee.has_targs, callee.targs, span);
            if (!ms) {
                static const std::set<std::string> stream_methods = {"flush", "put", "width", "precision",
                                                                     "fill"};
                if (stream_methods.count(callee.s1))  // `oss.precision(3)`: of its stream
                    if (TExprP st = as_stream(obj, span)) return stream_call(st, callee.s1, margs, span);
                ClassId owner;
                FieldInfo fi;
                std::string path;
                if (find_field(oc, callee.s1, owner, fi, path)) {
                    TExprP fv = field_access(obj, callee.s1, span);
                    if (fv->ty.is_class() || fv->ty.is_fn_ptr()) return call_object(fv, margs, span);
                    fail("`" + callee.s1 + "` is a field, not a method", span);
                }
                fail("`" + classes_[oc].name + "` has no method `" + callee.s1 + "`", span);
            }
            FnId f = resolve(*ms, &obj, margs, callee.s1, span);
            return make_call(f, obj, margs, callee.s2 == "::", span);  // `p->Base::f()`: not virtual
        }
        default: {
            TExprP v = expr(callee);
            if (!v->ty.is_class() && !v->ty.is_fn_ptr() && !is_overload_set(v))
                fail("only functions, methods and objects with `operator()` can be called", span);
            return call_object(v, exprs(args_ast), span);
        }
    }
}

TExprP Sema::unary(UnOp op, const ast::Expr& x, Span span) {
    if (op == UnOp::Addr && x.kind == EK::Scoped)  // `&S::x`, `&S::f`: a pointer to a member
        if (TExprP m = member_pointer(x, span)) return m;
    TExprP v = expr(x);
    if (v->ty.is_member_ptr() && op == UnOp::Not) {  // `!pm`
        return unary_node(TKind::Unary, "!", truth(v, span), Type::of(Prim::Bool));
    }
    if ((v->ty.is_member_ptr() || is_method_set(v)) && op != UnOp::Addr)
        fail("operator is not applicable to the pointer to member `" + type_name(v->ty) + "`", span);
    // a function: `&f` and `*f` are the function again (it decays to a pointer); `*fp` of a
    // function pointer is the function it points to, which decays back to the pointer
    bool designator = is_overload_set(v) || (v->fid && v->kind == TKind::Var && v->ty.is_fn_ptr());
    if ((op == UnOp::Addr && designator) || (op == UnOp::Deref && (designator || v->ty.is_fn_ptr()))) {
        if (!v->lvalue) return v;
        auto r = mk(TKind::Cast, v->ty);  // the value of the pointer
        r->a = v;
        return r;
    }
    if (v->ty.is_fn_ptr() && op != UnOp::Not && op != UnOp::Addr && op != UnOp::Plus)
        fail("operator is not applicable to the function pointer `" + type_name(v->ty) + "`", span);
    if (v->ty.is_enum() && (op == UnOp::Neg || op == UnOp::Plus || op == UnOp::BitNot || op == UnOp::Not)) {
        // `~flags` with `Flags operator~(Flags)` (`std::byte`)
        const char* sym = op == UnOp::Neg ? "-" : op == UnOp::Plus ? "+" : op == UnOp::BitNot ? "~" : "!";
        if (auto f = find_operator(sym, v, nullptr, span)) return operator_call(*f, v, nullptr, span);
    }
    if (v->ty.is_class() && op == UnOp::Plus && converts_to_pointer(v->ty) &&
        !find_methods(v->ty.cls, "operator+")) {
        // `+[](int x) { … }`: the function pointer of a lambda without captures
        for (FnId m : classes_[v->ty.cls].methods)
            if (funcs_[m].name == "operator()") {
                ensure_return_type(m, span);
                return lambda_to_pointer(v, Type::ptr(function_type_of(m), false), span);
            }
    }
    if (v->ty.is_class()) {
        const char* sym = nullptr;
        if (op == UnOp::Neg) sym = "-";
        else if (op == UnOp::Plus) sym = "+";
        else if (op == UnOp::BitNot)
            sym = "~";
        else if (op == UnOp::Deref)
            sym = "*";
        else if (op == UnOp::Not) {
            sym = "!";
            if (!find_methods(v->ty.cls, "operator!") && find_methods(v->ty.cls, "operator bool")) {
                return unary_node(TKind::Unary, "!", truth(v, span), Type::of(Prim::Bool));
            }
        } else if (op == UnOp::Addr) {
            if (!v->lvalue) fail("address of a temporary object", span);
            return unary_node(TKind::AddrOf, "", v, Type::ptr(v->ty, v->konst));
        } else if (op == UnOp::PreInc || op == UnOp::PreDec) {  // `++it`: `it.operator++()`
            return overloaded(op == UnOp::PreInc ? "++" : "--", v, nullptr, span);
        } else if (op == UnOp::PostInc || op == UnOp::PostDec) {  // `it++`: `it.operator++(0)`
            TExprP zero = mk_text(TKind::Lit, "0", Type::of(Prim::Int));
            return overloaded(op == UnOp::PostInc ? "++" : "--", v, &zero, span);
        } else {
            fail("this operator cannot be overloaded for objects", span);
        }
        if (auto f = find_operator(sym, v, nullptr, span)) return operator_call(*f, v, nullptr, span);
        auto conv = implicit_conv(v->ty);  // `-counter`: the built-in operator on `operator T()`
        if (!conv) return overloaded(sym, v, nullptr, span);
        v = conv_call(v, *conv, span);
    }
    auto bad = [&]() -> TExprP { fail("operator is not applicable to `" + type_name(v->ty) + "`", span); };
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
            if (!v->lvalue) fail("address of a value without a storage location", span);
            if (v->ty.is(TypeKind::Array)) fail("address of an array is not supported", span);
            return unary_node(TKind::AddrOf, "", v, Type::ptr(v->ty, v->konst));
        case UnOp::PreInc:
        case UnOp::PreDec:
        case UnOp::PostInc:
        case UnOp::PostDec: {
            if (!v->lvalue || v->konst || !(v->ty.is_arith() || v->ty.is(TypeKind::Ptr))) {
                fail("`++`/`--` needs a modifiable number or a pointer", span);
            }
            const char* sym = (op == UnOp::PreInc || op == UnOp::PostInc) ? "++" : "--";
            TKind k = (op == UnOp::PreInc || op == UnOp::PreDec) ? TKind::Unary : TKind::Postfix;
            return unary_node(k, sym, v, v->ty);
        }
    }
    return bad();
}

TExprP Sema::binary(BinOp op, const ast::Expr& l, const ast::Expr& r, Span span) {
    if (op == BinOp::PtrMem || op == BinOp::PtrMemArrow) return member_access(op, l, r, span);
    TExprP lv = expr(l);
    if (op == BinOp::Shl && lv->ty.is_class()) {
        if (TExprP s = as_stream(lv, span)) lv = s;  // `oss << x` writes to the stream of `oss`
    }
    if (op == BinOp::And || op == BinOp::Or) lv = truth(lv, l.span);
    if (op == BinOp::Shl && lv->ty.is(TypeKind::Ostream)) {
        auto print = mk(TKind::Print, Type::ostream());
        print->a = lv;
        // with <syncstream>, `std::endl` and `std::flush` go through `__osync_flush`, which
        // knows whether the stream is the buffer of an `osyncstream`
        auto sync_flush = [&](TExprP s) -> TExprP {
            auto it = free_fns_.find("__osync_flush");
            if (it == free_fns_.end()) return nullptr;
            return make_call(resolve(it->second, nullptr, {s}, "__osync_flush", span), nullptr, {s}, false,
                             span);
        };
        if (r.kind == EK::Name && r.s1 == "endl" && !lookup_local("endl")) {
            print->print = PrintK::Endl;
            if (free_fns_.count("__osync_flush")) {
                print->print = PrintK::Str;
                print->s = "\n";
                return sync_flush(print);
            }
            return print;
        }
        if (r.kind == EK::Name && r.s1 == "flush" && !lookup_local("flush") &&
            !free_fns_.count(find_ns("flush"))) {
            if (TExprP f = sync_flush(lv)) return f;
            print->print = PrintK::Flush;
            return print;
        }
        // a manipulator: `os << tab` with `std::ostream& tab(std::ostream&)` is `tab(os)`
        if (r.kind == EK::Name && !lookup_local(r.s1)) {
            auto it = free_fns_.find(find_ns(r.s1));
            if (it != free_fns_.end() && std::ranges::any_of(it->second, [&](FnId f) {
                    const auto& ps = funcs_[f].params;
                    return ps.size() == 1 && ps[0].ty.is(TypeKind::Ref) &&
                           ps[0].ty.elem().is(TypeKind::Ostream);
                })) {
                std::vector<TExprP> args{lv};
                return make_call(resolve(it->second, nullptr, args, r.s1, span), nullptr, args, false, span);
            }
        }
        // the manipulators of <ios>: flags of the stream's format (`cpp_io_setf`)
        if (r.kind == EK::Name && !lookup_local(r.s1) && !free_fns_.count(find_ns(r.s1))) {
            struct Manip {
                const char* name;
                unsigned set, mask;
            };
            enum : unsigned { Alpha = 1, Hex = 2, Oct = 4, Fixed = 8, Sci = 16, Left = 32, Internal = 64 };
            enum : unsigned { Pos = 128, Base = 256, Upper = 512, Point = 1024 };
            static const Manip manips[] = {
                {"dec", 0, Hex | Oct},
                {"hex", Hex, Hex | Oct},
                {"oct", Oct, Hex | Oct},
                {"fixed", Fixed, Fixed | Sci},
                {"scientific", Sci, Fixed | Sci},
                {"hexfloat", Fixed | Sci, Fixed | Sci},
                {"defaultfloat", 0, Fixed | Sci},
                {"left", Left, Left | Internal},
                {"right", 0, Left | Internal},
                {"internal", Internal, Left | Internal},
                {"boolalpha", Alpha, Alpha},
                {"noboolalpha", 0, Alpha},
                {"showpos", Pos, Pos},
                {"noshowpos", 0, Pos},
                {"showbase", Base, Base},
                {"noshowbase", 0, Base},
                {"uppercase", Upper, Upper},
                {"nouppercase", 0, Upper},
                {"showpoint", Point, Point},
                {"noshowpoint", 0, Point},
            };
            for (const Manip& m : manips) {
                if (r.s1 != m.name) continue;
                io_format_ = true;
                return builtin_call(
                    "cpp_io_setf",
                    {lv, mk_text(TKind::Lit, std::to_string(m.set) + "u", Type::of(Prim::UInt)),
                     mk_text(TKind::Lit, std::to_string(m.mask) + "u", Type::of(Prim::UInt))},
                    span);
            }
        }
        // the manipulators of <iomanip>: `std::setw(5)`, `std::setfill('0')`, …
        if (r.kind == EK::Call && r.a && r.a->kind == EK::Name && !lookup_local(r.a->s1) &&
            !free_fns_.count(find_ns(r.a->s1))) {
            static const std::map<std::string, std::string> iomanip = {
                {"setw", "cpp_io_setw"},
                {"setfill", "cpp_io_setfill"},
                {"setprecision", "cpp_io_setprecision"},
                {"setbase", "cpp_io_setbase"}};
            if (auto m = iomanip.find(r.a->s1); m != iomanip.end()) {
                if (!class_ids_.count("__iomanip"))
                    fail("`std::" + m->first + "` needs `#include <iomanip>`", r.a->span);
                if (r.args.size() != 1) fail("`std::" + m->first + "` takes one argument", r.span);
                io_format_ = true;
                return builtin_call(m->second, {lv, expr(*r.args[0])}, span);
            }
        }
        if (r.kind == EK::Str) {
            print->print = PrintK::Str;
            print->s = r.s1;
            return print;
        }
        TExprP rv = expr(r);
        if (rv->ty.is_enum()) {  // a user's `operator<<`, or (unscoped) the value as an integer
            if (auto f = find_operator("<<", lv, &rv, span)) return operator_call(*f, lv, &rv, span);
            if (is_scoped_enum(rv->ty))
                fail("`" + type_name(rv->ty) + "` (an `enum class`) cannot be printed without a conversion",
                     span);
            auto c = mk(TKind::Cast, Type::of(promote(rv->ty.prim)));
            c->a = rv;
            rv = c;
        }
        const char* conv = nullptr;
        if (rv->ty.is_class() && !find_operator("<<", lv, &rv, span))  // printed as its value
            if (auto f = implicit_conv(rv->ty)) rv = conv_call(rv, *f, span);
        if (rv->ty.is_fn_ptr() || rv->ty.is_member_ptr()) {  // `std::cout << f`: as `bool` (`1`), as in C++
            auto b = mk(TKind::Cast, Type::of(Prim::Bool));
            b->a = truth(rv, span);
            rv = b;
        }
        const Type& t = rv->ty;
        if (t.is_prim(Prim::Bool)) {
            print->print = PrintK::Bool;
            print->b = rv;
            return print;
        }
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
    if (op == BinOp::And || op == BinOp::Or) rv = truth(rv, r.span);
    if (lv->ty.is_class() || rv->ty.is_class()) {
        std::string sym = ast::binop_symbol(op);
        if (auto f = find_operator(sym, lv, &rv, span)) return operator_call(*f, lv, &rv, span);
        // `bits[0] == bits[1]`, `bits[0] + 1`: the built-in operator on the `bool` values
        // `counter + 1`: the built-in operator on the values of `operator T()`
        if ((!lv->ty.is_class() || implicit_conv(lv->ty)) && (!rv->ty.is_class() || implicit_conv(rv->ty))) {
            if (lv->ty.is_class()) lv = conv_call(lv, *implicit_conv(lv->ty), l.span);
            if (rv->ty.is_class()) rv = conv_call(rv, *implicit_conv(rv->ty), r.span);
        } else {
            return overloaded(sym, lv, &rv, span);
        }
    }
    if (lv->ty.is_enum() || rv->ty.is_enum()) {
        std::string sym = ast::binop_symbol(op);
        if (op != BinOp::And && op != BinOp::Or)
            if (auto f = find_operator(sym, lv, &rv, span)) return operator_call(*f, lv, &rv, span);
        bool scoped = is_scoped_enum(lv->ty) || is_scoped_enum(rv->ty);
        if (scoped && !(ast::is_comparison(op) && lv->ty == rv->ty) && op != BinOp::And && op != BinOp::Or) {
            fail("operator `" + sym + "` is not applicable to `" + type_name(lv->ty) + "` and `" +
                     type_name(rv->ty) + "` (an `enum class` has only comparisons)",
                 span);
        }
        // the built-in operators work on the underlying values
        auto plain = [](const TExprP& v) {
            if (!v->ty.is_enum()) return v;
            TExprP x = mk(v->kind, v->ty);
            *x = *v;
            x->ty = v->ty.underlying();
            return x;
        };
        return builtin_binary(op, plain(lv), plain(rv), span);
    }
    return builtin_binary(op, lv, rv, span);
}

TExprP Sema::builtin_binary(BinOp op, const TExprP& l, const TExprP& r, Span span) {
    auto bad = [&]() -> TExprP {
        fail(std::string("operator `") + ast::binop_symbol(op) + "` is not applicable to `" + type_name(l->ty) +
                 "` and `" + type_name(r->ty) + "`",
             span);
    };
    auto ptr_elem = [](const Type& t) -> std::optional<std::pair<Type, bool>> {
        if (t.is_fn_ptr()) return std::nullopt;  // no arithmetic on function pointers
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
                // `const int*` and `int*` too (as in C and C++: `const` does not matter)
                if (a && b && a->first == b->first) {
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
        default: {  // comparisons
            bool ok;
            if (lt.is_arith() && rt.is_arith()) {
                ok = true;
            } else if (lt.is_member_ptr() || rt.is_member_ptr()) {  // `pm == &S::x`, `pm != nullptr`
                if (op != BinOp::Eq && op != BinOp::Ne) return bad();
                auto e = mk_text(TKind::Binary, ast::binop_symbol(op), Type::of(Prim::Bool));
                e->a = lt.is(TypeKind::NullPtr) ? null_member(rt) : l;
                e->b = rt.is(TypeKind::NullPtr) ? null_member(lt) : r;
                if (!lt.is(TypeKind::NullPtr) && !rt.is(TypeKind::NullPtr)) {
                    if (member_rank(r, lt))
                        e->b = member_convert(r, lt, span);
                    else if (member_rank(l, rt))
                        e->a = member_convert(l, rt, span);
                    else
                        return bad();
                }
                return e;
            } else if (lt.is(TypeKind::NullPtr)) {
                ok = rt.is_pointer() || rt.is(TypeKind::Array);
            } else if (rt.is(TypeKind::NullPtr)) {
                ok = lt.is_pointer() || lt.is(TypeKind::Array);
            } else if (lt.is_fn_ptr() || rt.is_fn_ptr()) {  // `f == twice`
                ok = lt == rt;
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
    if (rv->kind == TKind::BraceArgs) {  // `x = {a, b};`: a temporary of the type of `x`
        if (e.has_bop) fail("`{...}` cannot be used with `" + sym + "`", span);
        if (lv->ty.is(TypeKind::Array) || lv->ty.is(TypeKind::Ostream) || lv->ty.is_void())
            fail("this expression cannot be assigned to", span);
        rv = convert_arg(rv, lv->ty, e.b->span).e;
    }
    if (lv->ty.is_class()) {
        if (!e.has_bop) return assign_class(lv, rv, span);
        return overloaded(sym, lv, &rv, span);
    }
    if (!lv->lvalue || lv->ty.is(TypeKind::Array) || lv->ty.is(TypeKind::Ostream)) {
        fail("this expression cannot be assigned to", span);
    }
    if (lv->konst) fail("assignment to a `const` value", span);
    TExprP value = rv;
    if (!e.has_bop) value = convert(rv, lv->ty, e.b->span);
    else builtin_binary(e.bop, lv, rv, span);  // type check only
    auto x = mk_text(TKind::Assign, e.has_bop ? ast::binop_symbol(e.bop) : "", lv->ty);
    x->a = lv;
    x->b = value;
    return x;
}

}  // namespace cpp2c::sema
