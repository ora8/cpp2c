// C++26 static reflection (P2996) and expansion statements (P1306).
//
// `^^x` makes a `std::meta::info`: an index into `Sema::refls_`, a table of what the program's
// reflections stand for (a type, a member, an enumerator, ...). Such values exist only while
// cpp2c translates the program: they are `ConstNum`s with `meta == Info` that `ConstEval`
// computes with, and the `std::meta` functions (declared in lib/meta) are evaluated here
// (`meta_call`). Where a run-time expression uses one (`std::meta::identifier_of(m)` in
// `std::cout << …`), the whole call is evaluated and its result written into the C code as a
// constant (`meta_value_expr`). A splice `[: r :]` is replaced by an expression that names the
// entity (`splice_expr`), `typename [: r :]` by its type. `template for` translates its body
// once for each element (`stmt_expansion`).
#include <algorithm>

#include "sema.hpp"

namespace cpp2c::sema {

using ast::AType;
using ast::EK;

namespace {

ast::ExprP node(EK kind, Span span) {
    auto e = make_arena_unique<ast::Expr>();
    e->kind = kind;
    e->span = span;
    return e;
}

ast::ExprP name_node(const std::string& n, Span span) {
    auto e = node(EK::Name, span);
    e->s1 = n;
    return e;
}

TStmt stmt_of(TSK k) {
    TStmt s;
    s.kind = k;
    return s;
}

struct ScopeGuard {
    Ctx& cx;
    explicit ScopeGuard(Ctx& c) : cx(c) { cx.scopes.emplace_back(); }
    ~ScopeGuard() { cx.scopes.pop_back(); }
};

std::string last_part(const std::string& n) {
    size_t p = n.rfind("::");
    return p == std::string::npos ? n : n.substr(p + 2);
}

}  // namespace

// ----- The table of reflections -----------------------------------------------------------

size_t Sema::add_refl(const Refl& r, const std::string& key) {
    if (auto it = refl_ids_.find(key); it != refl_ids_.end()) return it->second;
    refls_.push_back(r);
    refl_ids_[key] = refls_.size() - 1;
    return refls_.size() - 1;
}

ConstNum Sema::meta_info(size_t refl) const {
    ConstNum v(static_cast<int64_t>(refl));
    v.meta = ConstNum::Meta::Info;
    return v;
}

const Sema::Refl& Sema::refl_of(const ConstNum& v, Span span) const {
    if (v.meta != ConstNum::Meta::Info) fail("a reflection (`std::meta::info`) is required here", span);
    return refls_.at(static_cast<size_t>(v.i));
}

size_t Sema::reflect_type(const Type& t) {
    Refl r;
    r.kind = Refl::TypeK;
    r.ty = t;
    if (t.is_class()) {
        r.name = last_part(classes_[t.cls].name);
        if (size_t lt = r.name.find('<'); lt != std::string::npos) r.name.clear();  // `vector<int>`
    } else if (t.is_enum()) {
        r.name = last_part(enums_[t.enm - 1].name);
    }
    return add_refl(r, "T:" + type_code(t) + (t.konst ? "K" : ""));
}

/// The member `name` of the class `cls` (also of its bases): a field, static field, method or
/// enumerator of an enum declared in the class.
std::optional<size_t> Sema::reflect_member(ClassId cls, const std::string& name) {
    for (ClassId k : self_and_bases(cls)) {
        const Class& c = classes_[k];
        for (size_t i = 0; i < c.fields.size(); ++i)
            if (c.fields[i].name == name) {
                Refl r;
                r.kind = Refl::FieldK;
                r.ty = c.fields[i].ty;
                r.cls = k;
                r.index = i;
                r.name = name;
                r.access = c.fields[i].access;
                return add_refl(r, "F:" + std::to_string(k) + ":" + name);
            }
        for (const StaticInfo& st : c.statics)
            if (st.name == name) {
                Refl r;
                r.kind = Refl::StaticFieldK;
                r.ty = st.ty;
                r.cls = k;
                r.name = name;
                r.qual = c.key;
                r.access = st.access;
                return add_refl(r, "S:" + std::to_string(k) + ":" + name);
            }
        for (FnId f : c.methods)
            if (funcs_[f].name == name && !funcs_[f].implicit) {
                Refl r;
                r.kind = Refl::MethodK;
                r.ty = funcs_[f].ret;
                r.cls = k;
                r.fid = f;
                r.name = name;
                r.access = funcs_[f].access;
                return add_refl(r, "M:" + std::to_string(k) + ":" + name);
            }
        if (auto it = enum_consts_.find(c.key + "::" + name); it != enum_consts_.end()) {
            Refl r;
            r.kind = Refl::EnumeratorK;
            r.ty = it->second.ty;
            r.name = name;
            r.qual = it->first;
            r.value = it->second.value;
            return add_refl(r, "E:" + it->first);
        }
    }
    return std::nullopt;
}

/// `^^x`: what the operand names. Types first; a name that is not a type is looked up as a
/// local or global variable, enumerator, function, namespace or `Class::member`.
size_t Sema::reflect(const AType& t, Span span) {
    auto try_type = [&](const AType& a) -> std::optional<Type> {
        try {
            return resolve_type(a, span);
        } catch (const CompileError&) {
            return std::nullopt;
        }
    };
    if (t.kind == AType::Nested && t.inner) {  // `^^Person::age`
        if (auto whole = try_type(t)) return reflect_type(*whole);
        Type in = resolve_type(*t.inner, span);
        if (in.is_class())
            if (auto m = reflect_member(in.cls, t.name)) return *m;
        if (in.is_enum())
            for (const auto& [id, key] : enums_[in.enm - 1].items)
                if (id == t.name) {
                    Refl r;
                    r.kind = Refl::EnumeratorK;
                    r.ty = enum_consts_.at(key).ty;
                    r.name = id;
                    r.qual = key;
                    r.value = enum_consts_.at(key).value;
                    return add_refl(r, "E:" + key);
                }
        fail("`" + type_name(in) + "` has no member `" + t.name + "`", span);
    }
    if (t.kind != AType::Class) {
        Type ty = resolve_type(t, span);
        if (t.konst) ty.konst = true;
        return reflect_type(ty);
    }
    const std::string& n = t.name;
    if (const Local* l = lookup_local(n)) {
        Refl r;
        r.kind = Refl::VariableK;
        r.ty = l->ty;
        r.name = n;
        r.qual = n;
        r.local = true;
        return add_refl(r, "L:" + l->c_name);
    }
    if (auto ty = try_type(t)) return reflect_type(*ty);
    if (const EnumConst* c = find_enum_const(n)) {
        Refl r;
        r.kind = Refl::EnumeratorK;
        r.ty = c->ty;
        r.name = last_part(n);
        r.qual = n;
        r.value = c->value;
        std::string key = n;
        for (const auto& [k, v] : enum_consts_)
            if (&v == c) key = k;
        return add_refl(r, "E:" + key);
    }
    if (auto g = globals_.find(find_ns(n)); g != globals_.end()) {
        Refl r;
        r.kind = Refl::VariableK;
        r.ty = g->second.ty;
        r.name = last_part(n);
        r.qual = n;
        return add_refl(r, "G:" + g->first);
    }
    if (auto f = free_fns_.find(find_ns(n)); f != free_fns_.end() && !f->second.empty()) {
        Refl r;
        r.kind = Refl::FunctionK;
        r.fid = f->second.front();
        r.ty = funcs_[r.fid].ret;
        r.name = last_part(n);
        r.qual = n;
        return add_refl(r, "Fn:" + f->first);
    }
    for (std::string ns = cx_.ns;;
         ns = ns.find("::") == std::string::npos ? "" : ns.substr(0, ns.rfind("::"))) {
        std::string q = ns.empty() ? n : ns + "::" + n;
        if (namespaces_.count(q)) {
            Refl r;
            r.kind = Refl::NamespaceK;
            r.name = last_part(n);
            r.qual = q;
            return add_refl(r, "N:" + q);
        }
        if (ns.empty()) break;
    }
    if (size_t p = n.rfind("::"); p != std::string::npos) {  // `^^Class::member`
        AType c = AType::simple(AType::Class);
        c.name = n.substr(0, p);
        if (auto ty = try_type(c); ty && ty->is_class())
            if (auto m = reflect_member(ty->cls, n.substr(p + 2))) return *m;
    }
    fail("`" + n + "` is not a type, namespace, variable, function, enumerator or member", span);
}

// ----- Types --------------------------------------------------------------------------------

bool Sema::meta_included() {
    if (!meta_info_cls_)
        if (auto it = class_ids_.find("meta::info"); it != class_ids_.end()) meta_info_cls_ = it->second;
    return meta_info_cls_.has_value();
}

/// `std::meta::info`, `vector<std::meta::info>`: values that exist only at compile time
bool Sema::is_meta_type(const Type& t0) const {
    if (!meta_info_cls_) return false;
    Type t = t0.is(TypeKind::Ref) ? t0.elem() : t0;
    if (!t.is_class()) return false;
    if (t.cls == *meta_info_cls_) return true;
    const Class& c = classes_[t.cls];
    if (c.key == "meta::access_context") return true;
    return c.tmpl == "vector" && !c.targs.empty() && c.targs[0].is_type && c.targs[0].type.is_class() &&
           c.targs[0].type.cls == *meta_info_cls_;
}

/// Could the expression be a `std::meta` value (without translating it)? `^^x`, a call of a
/// `std::meta` function, a variable that holds a reflection, …
bool Sema::maybe_meta(const ast::Expr& e) const {
    switch (e.kind) {
        case EK::Reflect:
        case EK::MetaConst: return true;
        case EK::Name:
            if (const Local* l = lookup_local(e.s1)) return is_meta_type(l->ty);
            return e.s1.starts_with("meta::") || e.s1 == "define_static_array";
        case EK::Scoped: return e.s1.starts_with("meta::");
        case EK::Call:  // also a function of the program that returns a reflection
            if (std::any_of(e.args.begin(), e.args.end(),
                            [&](const ast::ExprP& a) { return maybe_meta(*a); }))
                return true;
            [[fallthrough]];
        case EK::Member:
        case EK::Index: return e.a && maybe_meta(*e.a);
        case EK::Binary: return (e.a && maybe_meta(*e.a)) || (e.b && maybe_meta(*e.b));
        default: return false;
    }
}

bool Sema::is_meta_fn(const Func& f) const {
    if (!meta_info_cls_) return false;
    if (f.name == "define_static_array") return true;
    if (f.cls) return classes_[*f.cls].key.starts_with("meta::") && !f.body;
    return f.ns == "meta" && !f.body;
}

std::string Sema::refl_display(const Refl& r) const {
    switch (r.kind) {
        case Refl::TypeK:
        case Refl::BaseK: {
            std::string s = type_name(r.ty);
            if (r.ty.is_class()) {
                auto file = static_cast<size_t>(classes_[r.ty.cls].span.file);
                if (file < library_files.size() && library_files[file] && !s.starts_with("const "))
                    s = "std::" + s;
            }
            if (r.ty.konst && !r.ty.is(TypeKind::Ptr) && !s.starts_with("const ")) s = "const " + s;
            return s;
        }
        case Refl::FieldK:
        case Refl::StaticFieldK:
        case Refl::MethodK: return classes_[r.cls].name + "::" + r.name;
        case Refl::EnumeratorK:
        case Refl::VariableK:
        case Refl::FunctionK:
        case Refl::NamespaceK: return r.qual.empty() ? r.name : r.qual;
    }
    return r.name;
}

/// Offset of the `index`-th field of `cls` in bytes (the layout of `size_align`).
uint64_t Sema::field_offset(ClassId cls, size_t index) {
    const Class& c = classes_[cls];
    uint64_t off = 0;
    auto add = [&](uint64_t n, uint64_t a) {
        off = (off + a - 1) / a * a;
        uint64_t at = off;
        off += n;
        return at;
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
        for (; g && j < c.fields.size() && c.fields[j].union_group == g; ++j) {
            auto [n2, a2] = size_align(c.fields[j].ty);
            a = std::max({a, a2, c.fields[j].align});
            n = std::max(n, n2);
        }
        uint64_t at = add((n + a - 1) / a * a, a);
        if (index >= i && index < j) return at;
        i = j;
    }
    return 0;
}

// ----- The std::meta functions -------------------------------------------------------------

ConstNum Sema::meta_call(const Func& f, const std::vector<ConstNum>& args, Span span) {
    std::string n = last_part(f.name);
    auto list = [](std::vector<ConstNum> v) {
        ConstNum r;
        r.meta = ConstNum::Meta::List;
        r.list = std::make_shared<const std::vector<ConstNum>>(std::move(v));
        return r;
    };
    auto str = [](std::string s) {
        ConstNum r;
        r.meta = ConstNum::Meta::Str;
        r.str = std::make_shared<const std::string>(std::move(s));
        return r;
    };
    auto arg = [&](size_t i) -> const Refl& {
        if (i >= args.size()) fail("`" + f.name + "`: too few arguments", span);
        return refl_of(args[i], span);
    };
    auto type_arg = [&](size_t i) -> Type {
        const Refl& r = arg(i);
        if (r.kind != Refl::TypeK && r.kind != Refl::BaseK)
            fail("`" + f.name + "` needs a reflection of a type", span);
        return r.ty;
    };
    auto boolean = [](bool b) { return ConstNum(b ? 1 : 0); };
    if (f.cls && classes_[*f.cls].key == "meta::access_context") {
        // 0: current, 1: unprivileged, 2: unchecked
        return ConstNum(n == "unchecked" ? 2 : n == "unprivileged" ? 1 : 0);
    }
    if (n == "define_static_array") return args.at(0);
    if (n == "operator==" || n == "operator!=") {
        bool eq = arg(0).kind == Refl::TypeK && arg(1).kind == Refl::TypeK
                      ? arg(0).ty == arg(1).ty && arg(0).ty.konst == arg(1).ty.konst
                      : args[0].i == args[1].i;
        return boolean(n == "operator==" ? eq : !eq);
    }

    // ----- names
    if (n == "identifier_of" || n == "has_identifier") {
        const Refl& r = arg(0);
        std::string id = r.kind == Refl::BaseK ? "" : r.name;
        if (n == "has_identifier") return boolean(!id.empty());
        if (id.empty())
            fail("`" + refl_display(r) + "` has no identifier (`std::meta::identifier_of`)", span);
        return str(id);
    }
    if (n == "display_string_of") return str(refl_display(arg(0)));

    // ----- what a reflection is
    const Refl& r = arg(0);
    auto is_type = r.kind == Refl::TypeK;
    if (n == "is_type") return boolean(is_type);
    if (n == "is_namespace") return boolean(r.kind == Refl::NamespaceK);
    if (n == "is_variable") return boolean(r.kind == Refl::VariableK || r.kind == Refl::StaticFieldK);
    if (n == "is_function") return boolean(r.kind == Refl::FunctionK || r.kind == Refl::MethodK);
    if (n == "is_enumerator") return boolean(r.kind == Refl::EnumeratorK);
    if (n == "is_nonstatic_data_member") return boolean(r.kind == Refl::FieldK);
    if (n == "is_static_member")
        return boolean(r.kind == Refl::StaticFieldK || (r.kind == Refl::MethodK && funcs_[r.fid].is_static));
    if (n == "is_base") return boolean(r.kind == Refl::BaseK);
    if (n == "is_class_member")
        return boolean(r.kind == Refl::FieldK || r.kind == Refl::StaticFieldK || r.kind == Refl::MethodK);
    if (n == "is_public" || n == "is_protected" || n == "is_private") {
        bool member = r.kind == Refl::FieldK || r.kind == Refl::StaticFieldK || r.kind == Refl::MethodK ||
                      r.kind == Refl::BaseK;
        Access want = n == "is_public"      ? Access::Public
                      : n == "is_protected" ? Access::Protected
                                            : Access::Private;
        return boolean(member && r.access == want);
    }
    if (n == "is_const") {
        if (is_type) return boolean(r.ty.konst);
        if (r.kind == Refl::FieldK) return boolean(classes_[r.cls].fields[r.index].konst);
        if (r.kind == Refl::MethodK) return boolean(funcs_[r.fid].is_const);
        return boolean(false);
    }
    if (n == "is_class_type") return boolean(is_type && r.ty.is_class() && !classes_[r.ty.cls].is_union);
    if (n == "is_union_type") return boolean(is_type && r.ty.is_class() && classes_[r.ty.cls].is_union);
    if (n == "is_enum_type") return boolean(is_type && r.ty.is_enum());
    if (n == "is_scoped_enum_type") return boolean(is_type && is_scoped_enum(r.ty));
    if (n == "is_pointer_type") return boolean(is_type && r.ty.is(TypeKind::Ptr));
    if (n == "is_reference_type") return boolean(is_type && r.ty.is(TypeKind::Ref));
    if (n == "is_arithmetic_type") return boolean(is_type && r.ty.is_arith() && !r.ty.is_enum());
    if (n == "is_integral_type") return boolean(is_type && r.ty.is_integer() && !r.ty.is_enum());
    if (n == "is_floating_point_type")
        return boolean(is_type && r.ty.is_arith() && !r.ty.is_enum() && is_floating(r.ty.prim));
    if (n == "is_same_type")
        return boolean(type_arg(0) == type_arg(1) && type_arg(0).konst == type_arg(1).konst);

    // ----- related reflections
    if (n == "type_of") {
        switch (r.kind) {
            case Refl::FieldK:
            case Refl::StaticFieldK:
            case Refl::VariableK:
            case Refl::EnumeratorK:
            case Refl::BaseK: return meta_info(reflect_type(r.ty));
            default: fail("`std::meta::type_of`: `" + refl_display(r) + "` has no type", span);
        }
    }
    if (n == "parent_of") {
        switch (r.kind) {
            case Refl::FieldK:
            case Refl::StaticFieldK:
            case Refl::MethodK:
            case Refl::BaseK: return meta_info(reflect_type(Type::class_(r.cls)));
            case Refl::EnumeratorK: return meta_info(reflect_type(enum_consts_.at(r.qual).ty));
            case Refl::TypeK:
                if (r.ty.is_class() && classes_[r.ty.cls].outer)
                    return meta_info(reflect_type(Type::class_(*classes_[r.ty.cls].outer)));
                [[fallthrough]];
            default: {
                std::string q = r.kind == Refl::TypeK && r.ty.is_class() ? classes_[r.ty.cls].ns : "";
                if (r.kind != Refl::TypeK)
                    q = r.qual.find("::") == std::string::npos ? "" : r.qual.substr(0, r.qual.rfind("::"));
                Refl p;
                p.kind = Refl::NamespaceK;
                p.name = last_part(q);
                p.qual = q;
                return meta_info(add_refl(p, "N:" + q));
            }
        }
    }
    if (n == "dealias") return args[0];
    if (n == "remove_cvref" || n == "remove_const" || n == "remove_reference" || n == "remove_pointer") {
        Type t = type_arg(0);
        if ((n == "remove_cvref" || n == "remove_reference") && t.is(TypeKind::Ref)) t = t.elem();
        if (n == "remove_pointer" && t.is(TypeKind::Ptr)) t = t.elem();
        if (n == "remove_cvref" || n == "remove_const") t.konst = false;
        return meta_info(reflect_type(t));
    }

    // ----- members
    auto visible = [&](Access a) {
        int ctx = args.size() > 1 ? static_cast<int>(args[1].i) : 0;
        if (ctx == 2 || a == Access::Public) return true;
        if (ctx == 1) return false;
        if (!cx_.cls) return false;  // `current()`: inside the class (or a derived one for protected)
        if (*cx_.cls == r.ty.cls) return true;
        return a == Access::Protected && is_derived(*cx_.cls, r.ty.cls);
    };
    auto class_arg = [&]() -> const Class& {
        if (!is_type || !r.ty.is_class())
            fail("`std::meta::" + n + "` needs a reflection of a class type", span);
        return classes_[r.ty.cls];
    };
    if (n == "nonstatic_data_members_of" || n == "static_data_members_of" || n == "members_of" ||
        n == "bases_of") {
        const Class& c = class_arg();
        std::vector<ConstNum> out;
        if (n == "bases_of") {
            for (size_t i = 0; i < c.decl_bases.size(); ++i) {
                Refl b;
                b.kind = Refl::BaseK;
                b.ty = Type::class_(c.decl_bases[i]);
                b.cls = r.ty.cls;
                b.index = i;
                out.push_back(
                    meta_info(add_refl(b, "B:" + std::to_string(r.ty.cls) + ":" + std::to_string(i))));
            }
            return list(std::move(out));
        }
        if (n != "static_data_members_of")
            for (const FieldInfo& fi : c.fields)
                if (visible(fi.access)) out.push_back(meta_info(*reflect_member(r.ty.cls, fi.name)));
        if (n != "nonstatic_data_members_of")
            for (const StaticInfo& st : c.statics)
                if (visible(st.access)) out.push_back(meta_info(*reflect_member(r.ty.cls, st.name)));
        if (n == "members_of")
            for (FnId fid : c.methods) {
                const Func& m = funcs_[fid];
                if (m.implicit || !visible(m.access) || m.name.starts_with("operator")) continue;
                if (auto id = reflect_member(r.ty.cls, m.name)) {
                    ConstNum v = meta_info(*id);
                    if (std::none_of(out.begin(), out.end(), [&](const ConstNum& x) { return x.i == v.i; }))
                        out.push_back(v);
                }
            }
        return list(std::move(out));
    }
    if (n == "enumerators_of") {
        if (!is_type || !r.ty.is_enum())
            fail("`std::meta::enumerators_of` needs a reflection of an enumeration", span);
        std::vector<ConstNum> out;
        for (const auto& [id, key] : enums_[r.ty.enm - 1].items) {
            Refl e;
            e.kind = Refl::EnumeratorK;
            e.ty = enum_consts_.at(key).ty;
            e.name = id;
            e.qual = key;
            e.value = enum_consts_.at(key).value;
            out.push_back(meta_info(add_refl(e, "E:" + key)));
        }
        return list(std::move(out));
    }

    // ----- layout
    if (n == "size_of" || n == "alignment_of") {
        if (r.kind == Refl::NamespaceK || r.kind == Refl::FunctionK || r.kind == Refl::MethodK)
            fail("`std::meta::" + n + "`: `" + refl_display(r) + "` has no size", span);
        auto [size, align] = size_align(r.ty);
        if (r.kind == Refl::FieldK) align = std::max(align, classes_[r.cls].fields[r.index].align);
        ConstNum v(static_cast<int64_t>(n == "size_of" ? size : align));
        v.uns = true;
        return v;
    }
    if (n == "offset_of") {
        if (r.kind != Refl::FieldK)
            fail("`std::meta::offset_of` needs a reflection of a non-static data member", span);
        return list({ConstNum(static_cast<int64_t>(field_offset(r.cls, r.index))), ConstNum(0)});
    }
    fail("`std::meta::" + n + "` is not supported by cpp2c", span);
}

// ----- Splices ------------------------------------------------------------------------------

ast::Expr* Sema::keep(ast::ExprP e) {
    meta_nodes_.push_back(std::move(e));
    return meta_nodes_.back().get();
}

/// `[: r :]` as an expression that names what `r` reflects
ast::ExprP Sema::splice_expr(const ConstNum& v, Span span) {
    const Refl& r = refl_of(v, span);
    switch (r.kind) {
        case Refl::EnumeratorK:
        case Refl::VariableK:
        case Refl::FunctionK: return name_node(r.qual, span);
        case Refl::StaticFieldK: {
            auto e = node(EK::Scoped, span);
            e->s1 = r.qual;
            e->s2 = r.name;
            return e;
        }
        case Refl::TypeK:
        case Refl::BaseK:
            fail("`[: r :]` of the type `" + refl_display(r) + "` is not a value: use `typename [: r :]`",
                 span);
        case Refl::FieldK:
        case Refl::MethodK:
            fail("the member `" + refl_display(r) + "` can only be spliced with an object: `obj.[: r :]`",
                 span);
        case Refl::NamespaceK: fail("a namespace cannot be spliced into an expression", span);
    }
    fail("this reflection cannot be spliced", span);
}

TExprP Sema::expr_splice(const ast::Expr& e) {
    ConstNum v = const_num(*e.a);
    return expr(*keep(splice_expr(v, e.span)));
}

TExprP Sema::expr_reflect(const ast::Expr& e) {
    if (!meta_included()) fail("`^^` needs `#include <meta>`", e.span);
    reflect(e.type(), e.span);
    return mk_text(TKind::Lit, "/* std::meta::info */ 0", Type::class_(*meta_info_cls_));
}

TExprP Sema::expr_meta_const(const ast::Expr& e) {
    const ConstNum& v = meta_pool_.at(e.ival);
    if (v.meta == ConstNum::Meta::Info)
        return mk_text(TKind::Lit, "/* std::meta::info */ 0", Type::class_(*meta_info_cls_));
    fail("internal: unexpected compile-time value", e.span);
}

/// `obj.[: m :]` and calls of a spliced function or member: the same expression with the
/// member's or function's name in place of the splice.
TExprP Sema::meta_rewrite(const ast::Expr& e) {
    auto member = [&](const ast::Expr& m) -> ast::ExprP {
        const Refl& r = refl_of(const_num(*m.b), m.span);
        if (r.kind != Refl::FieldK && r.kind != Refl::MethodK && r.kind != Refl::StaticFieldK)
            fail("`obj.[: r :]` needs a reflection of a member, not of `" + refl_display(r) + "`", m.span);
        auto x = node(EK::Member, m.span);
        x->flag = m.flag;
        x->a = copy_expr(*m.a);
        x->s1 = r.name;
        if (r.cls != 0 || r.kind != Refl::FieldK) {  // a member of a base class with the same name as one of
            AType q = AType::simple(AType::Class);   // the derived class: `obj.Base::x`
            q.name = classes_[r.cls].key;
            x->set_type(q);
            x->s2 = "::";
        }
        return x;
    };
    if (e.kind == EK::Member && e.b) return expr(*keep(member(e)));
    if (e.kind == EK::Call && e.a && (e.a->kind == EK::Splice || (e.a->kind == EK::Member && e.a->b))) {
        auto c = node(EK::Call, e.span);
        c->a = e.a->kind == EK::Splice ? splice_expr(const_num(*e.a->a), e.a->span) : member(*e.a);
        for (const auto& a : e.args) c->args.push_back(copy_expr(*a));
        return expr(*keep(std::move(c)));
    }
    return nullptr;
}

// ----- Run-time uses of compile-time values ------------------------------------------------

/// Does the run-time translation of an expression use a `std::meta` value? Then the whole
/// expression is evaluated while translating (`identifier_of(m)`, `members_of(r).size()`).
bool Sema::needs_meta_eval(const TExprP& r) const {
    if (!r || is_meta_type(r->ty)) return false;
    if (cx_.cls && is_meta_type(Type::class_(*cx_.cls))) return false;  // `vector<info>`'s own methods
    if (r->kind == TKind::Call && r->fid && is_meta_fn(funcs_[*r->fid])) return true;
    auto meta = [&](const TExprP& x) {  // also the object of a method call (`&obj`)
        return x && (is_meta_type(x->ty) || (x->ty.is(TypeKind::Ptr) && is_meta_type(x->ty.elem())));
    };
    if (meta(r->a) || meta(r->b) || meta(r->c)) return true;
    for (const TArg& a : r->args)
        if (meta(a.e)) return true;
    return false;
}

/// A compile-time value as C code of type `ty`
TExprP Sema::meta_value_expr(const ConstNum& v, const Type& ty, Span span) {
    switch (v.meta) {
        case ConstNum::Meta::Str: {  // `string_view("name", 4)`
            auto c = node(EK::Construct, span);
            AType t = AType::simple(AType::Class);
            t.name = "string_view";
            c->set_type(t);
            auto s = node(EK::Str, span);
            s->s1 = *v.str;
            c->args.push_back(std::move(s));
            auto len = node(EK::Int, span);
            len->ival = v.str->size();
            c->args.push_back(std::move(len));
            return expr(*keep(std::move(c)));
        }
        case ConstNum::Meta::List: {  // `member_offset{bytes, bits}`
            if (!ty.is_class()) break;
            auto c = node(EK::Construct, span);
            AType t = AType::simple(AType::Resolved);
            t.resolved = make_ref_count_ptr<const Type>(ty);
            c->set_type(t);
            c->flag = true;
            for (const ConstNum& x : *v.list) {
                auto n = node(EK::Int, span);
                n->ival = static_cast<uint64_t>(x.i);
                c->args.push_back(std::move(n));
            }
            return expr(*keep(std::move(c)));
        }
        case ConstNum::Meta::Info: break;
        case ConstNum::Meta::None: return mk_text(TKind::Lit, const_text(v, ty, span), ty);
    }
    fail("a reflection (`std::meta::info`) exists only at compile time: it cannot be used at run time", span);
}

// ----- Expansion statements -----------------------------------------------------------------

/// C++26 `template for (decl : range) body`: the body once for each element, with the loop
/// variable bound to it. The range is a list of reflections (a constant: the variable is one
/// as well), a brace list `{a, b, c}` (each element may have its own type), or a tuple-like
/// object, a C array or an aggregate (as with a structured binding).
void Sema::stmt_expansion(const ast::Stmt& s, std::vector<TStmt>& out) {
    Span span = s.span;
    const ast::VarDecl& d = s.decls.at(0);
    if (!d.bindings.empty()) fail("a structured binding in `template for` is not supported", span);
    const std::string n = std::to_string(++tmp_counter_);
    ScopeGuard g(cx_);
    TStmt whole = stmt_of(TSK::Block);
    std::vector<std::function<ast::ExprP()>> elems;
    if (s.e->kind == EK::BraceList) {
        for (const auto& a : s.e->args) {
            const ast::Expr* x = a.get();
            elems.emplace_back([this, x] { return copy_expr(*x); });
        }
    } else {
        ++const_eval_depth_;
        TExprP probe;
        try {
            probe = expr(*s.e);
        } catch (...) {
            --const_eval_depth_;
            throw;
        }
        --const_eval_depth_;
        if (is_meta_type(probe->ty)) {
            ConstNum v = const_num(*s.e);
            if (v.meta != ConstNum::Meta::List)
                fail("`template for` needs a list of reflections here", s.e->span);
            for (const ConstNum& x : *v.list) {
                meta_pool_.push_back(x);
                size_t id = meta_pool_.size() - 1;
                elems.emplace_back([id, span] {
                    auto c = node(EK::MetaConst, span);
                    c->ival = id;
                    return c;
                });
            }
        } else {
            // `auto&& [__tf3_0, __tf3_1, …] = range;`, then the element `i` is `__tf3_i`
            Type ty = probe->ty.is(TypeKind::Ref) ? probe->ty.elem() : probe->ty;
            size_t count = 0;
            if (ty.is(TypeKind::Array))
                count = ty.len;
            else if (auto k = ty.is_class() ? tuple_like_size(ty, span) : std::nullopt)
                count = *k;
            else if (ty.is_class())
                count = classes_[ty.cls].fields.size();
            else
                fail(
                    "`template for` needs a list of reflections, a brace list `{…}`, a tuple, an array or a "
                    "class here",
                    s.e->span);
            if (count > 0) {
                meta_decls_.emplace_back();
                ast::VarDecl& b = meta_decls_.back();
                b.name = "__tfr" + n;
                b.ty = AType::wrap(AType::Ref, AType::simple(AType::Auto), false);
                b.ty.rvalue = true;
                b.init.kind = ast::Init::Assign;
                b.init.expr = copy_expr(*s.e);
                b.span = span;
                for (size_t i = 0; i < count; ++i)
                    b.bindings.emplace_back("__tf" + n + "_" + std::to_string(i), span);
                var_decl(b, whole.body);
                for (size_t i = 0; i < count; ++i) {
                    std::string bn = "__tf" + n + "_" + std::to_string(i);
                    elems.emplace_back([bn, span] { return name_node(bn, span); });
                }
            }
        }
    }
    const std::string end = "L___tf" + n;
    ++cx_.loops;
    cx_.expansion_loops.push_back(cx_.loops);
    cx_.expansion_break.push_back(end);
    struct Pop {
        Sema& s;
        ~Pop() {
            --s.cx_.loops;
            s.cx_.expansion_loops.pop_back();
            s.cx_.expansion_break.pop_back();
            s.cx_.expansion_continue.pop_back();
        }
    } pop{*this};
    cx_.expansion_continue.emplace_back();
    for (size_t i = 0; i < elems.size(); ++i) {
        ScopeGuard gi(cx_);
        TStmt iter = stmt_of(TSK::Block);
        cx_.expansion_continue.back() = end + "_" + std::to_string(i);
        meta_decls_.emplace_back();
        ast::VarDecl& v = meta_decls_.back();
        v.name = d.name;
        v.ty = d.ty;
        v.konst = d.konst;
        v.maybe_unused = d.maybe_unused;
        v.span = d.span;
        v.init.kind = ast::Init::Assign;
        v.init.expr = elems[i]();
        var_decl(v, iter.body);
        std::vector<TStmt> body;
        if (s.s2->kind == ast::SK::Block) {
            TStmt bl = stmt_of(TSK::Block);
            bl.body = block(s.s2->block.stmts);
            body.push_back(std::move(bl));
        } else {
            visit_stmt(*s.s2, body);
        }
        for (auto& x : body) iter.body.push_back(std::move(x));
        if (expansion_used_.count(cx_.expansion_continue.back())) {  // `continue;`: to the next element
            TStmt next = stmt_of(TSK::Label);
            next.name = cx_.expansion_continue.back();
            iter.body.push_back(std::move(next));
        }
        whole.body.push_back(std::move(iter));
    }
    if (expansion_used_.count(end)) {  // `break;`
        TStmt done = stmt_of(TSK::Label);
        done.name = end;
        whole.body.push_back(std::move(done));
    }
    out.push_back(std::move(whole));
}

}  // namespace cpp2c::sema
