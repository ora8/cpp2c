// Semantik, Teil 4: Templates.
//
// Templates werden wie in einem echten C++-Compiler durch Instanziierung
// übersetzt: Für jede neue Argumentkombination wird der Syntaxbaum des
// Templates kopiert, wobei die Template-Parameter durch die Argumente ersetzt
// werden (`Subst`). Das Ergebnis ist eine gewöhnliche Klasse bzw. Funktion,
// die wie jede andere geprüft und übersetzt wird.
//
//  * Klasseninstanzen heissen in C z. B. `Stapel_i` (`Stapel<int>`),
//    Funktionsinstanzen z. B. `groesster_d` (`groesster<double>`).
//  * Methoden von Klassentemplates werden – wie in C++ – nur übersetzt,
//    wenn sie benutzt werden (`Func::lazy`).
//  * Bei Funktionstemplates werden fehlende Argumente aus den Aufruf-
//    argumenten abgeleitet (Deduktion, ohne Konvertierungen).

#include <algorithm>

#include "sema.hpp"

namespace cpp2c::sema {

using namespace ast;

namespace {

/// Kopiert Syntaxbäume und ersetzt dabei Template-Parameter.
struct Subst {
    std::map<std::string, TemplateValue> b;
    std::string inj_from, inj_to;  // eingespeister Klassenname → C-Name der Instanz

    AType type(const AType& t) const {
        AType r = t;
        switch (t.kind) {
            case AType::TParam: {
                auto it = b.find(t.name);
                if (it == b.end()) return r;
                AType x = AType::simple(AType::Resolved);
                x.resolved = std::make_shared<const Type>(it->second.type);
                return x;
            }
            case AType::Class:
                if (!inj_from.empty() && t.name == inj_from) r.name = inj_to;
                return r;
            case AType::TemplateId: r.targs = targs(t.targs); return r;
            case AType::Ptr:
            case AType::Ref: r.inner = std::make_shared<const AType>(type(*t.inner)); return r;
            case AType::Array: {
                r.inner = std::make_shared<const AType>(type(*t.inner));
                auto it = b.find(t.len_param);
                if (!t.len_param.empty() && it != b.end() && !it->second.is_type) {
                    if (it->second.value <= 0) fail("Array-Länge muss positiv sein", Span{});
                    r.len = static_cast<uint64_t>(it->second.value);
                    r.len_param.clear();
                }
                return r;
            }
            default: return r;
        }
    }

    std::vector<TemplateArg> targs(const std::vector<TemplateArg>& v) const {
        std::vector<TemplateArg> out;
        for (const auto& a : v) {
            TemplateArg n;
            n.is_type = a.is_type;
            if (a.is_type) n.type = type(a.type);
            else n.value = std::shared_ptr<const Expr>(expr(*a.value).release());
            out.push_back(std::move(n));
        }
        return out;
    }

    static ExprP literal(int64_t v, Span span) {
        auto lit = std::make_unique<Expr>();
        lit->kind = EK::Int;
        lit->span = span;
        lit->ival = static_cast<uint64_t>(v < 0 ? -v : v);
        if (v >= 0) return lit;
        auto neg = std::make_unique<Expr>();
        neg->kind = EK::Unary;
        neg->uop = UnOp::Neg;
        neg->span = span;
        neg->a = std::move(lit);
        return neg;
    }

    ExprP expr(const Expr& e) const {
        if (e.kind == EK::Name && !e.has_targs) {
            auto it = b.find(e.s1);
            if (it != b.end() && !it->second.is_type) return literal(it->second.value, e.span);
        }
        auto r = std::make_unique<Expr>();
        r->kind = e.kind;
        r->span = e.span;
        r->ival = e.ival;
        r->suf = e.suf;
        r->fval = e.fval;
        r->flag = e.flag;
        r->s1 = e.s1;
        r->s2 = e.s2;
        r->type = type(e.type);
        r->uop = e.uop;
        r->bop = e.bop;
        r->has_bop = e.has_bop;
        r->has_targs = e.has_targs;
        r->targs = targs(e.targs);
        if (e.kind == EK::Scoped && !inj_from.empty() && e.s1 == inj_from && e.type.kind != AType::TemplateId) {
            r->s1 = inj_to;
        }
        if (e.a) r->a = expr(*e.a);
        if (e.b) r->b = expr(*e.b);
        if (e.c) r->c = expr(*e.c);
        for (const auto& x : e.args) r->args.push_back(expr(*x));
        return r;
    }

    Init init(const Init& i) const {
        Init r;
        r.kind = i.kind;
        if (i.expr) r.expr = expr(*i.expr);
        for (const auto& x : i.list) r.list.push_back(expr(*x));
        return r;
    }

    VarDecl var(const VarDecl& d) const {
        VarDecl r;
        r.name = d.name;
        r.ty = type(d.ty);
        r.konst = d.konst;
        r.init = init(d.init);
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
        auto r = std::make_unique<Stmt>();
        r->kind = s.kind;
        r->span = s.span;
        for (const auto& d : s.decls) r->decls.push_back(var(d));
        if (s.e) r->e = expr(*s.e);
        if (s.step) r->step = expr(*s.step);
        if (s.s1) r->s1 = stmt(*s.s1);
        if (s.s2) r->s2 = stmt(*s.s2);
        r->block = block(s.block);
        return r;
    }

    std::vector<ParamDecl> params(const std::vector<ParamDecl>& ps) const {
        std::vector<ParamDecl> out;
        for (const auto& p : ps) {
            ParamDecl r;
            r.name = p.name;
            r.ty = type(p.ty);
            r.konst = p.konst;
            if (p.def) r.def = expr(*p.def);
            r.span = p.span;
            out.push_back(std::move(r));
        }
        return out;
    }

    FuncDecl func(const FuncDecl& f) const {
        FuncDecl r;
        r.name = f.name;
        r.params = params(f.params);
        r.ret = type(f.ret);
        r.body = block(f.body);
        r.is_const = f.is_const;
        r.is_virtual = f.is_virtual;
        r.is_override = f.is_override;
        r.is_pure = f.is_pure;
        r.is_static = f.is_static;
        r.span = f.span;
        return r;
    }

    CtorDecl ctor(const CtorDecl& c) const {
        CtorDecl r;
        r.params = params(c.params);
        for (const auto& mi : c.inits) {
            MemInit m;
            m.name = mi.name;
            m.span = mi.span;
            for (const auto& a : mi.args) m.args.push_back(expr(*a));
            r.inits.push_back(std::move(m));
        }
        r.body = block(c.body);
        r.is_default = c.is_default;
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
        r.name = c.name;
        r.is_struct = c.is_struct;
        r.forward = c.forward;
        if (c.base) {
            BaseSpec bs = *c.base;
            bs.type = type(c.base->type);
            r.base = bs;
        }
        for (const auto& m : c.members) {
            Member n;
            n.kind = m.kind;
            n.access = m.access;
            n.decl = var(m.decl);
            n.is_static = m.is_static;
            n.func = func(m.func);
            n.ctor = ctor(m.ctor);
            n.dtor = dtor(m.dtor);
            n.name = m.name;
            n.span = m.span;
            r.members.push_back(std::move(n));
        }
        r.span = c.span;
        return r;
    }

    Item item(const Item& it) const {
        Item r;
        r.kind = it.kind;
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
        case AType::Array: return mentions_tparam(*t.inner);
        case AType::TemplateId:
            return std::any_of(t.targs.begin(), t.targs.end(),
                               [](const TemplateArg& a) { return a.is_type ? mentions_tparam(a.type) : true; });
        default: return false;
    }
}

CompileError with_context(const CompileError& e, const std::string& ctx) {
    if (ctx.empty() || e.msg().find(ctx) != std::string::npos) return e;
    return CompileError(e.msg() + " (" + ctx + ")", e.span());
}

}  // namespace

// ----- Template-Argumente ----------------------------------------------------------

int64_t Sema::const_value(const Expr& e) const {
    switch (e.kind) {
        case EK::Int:
        case EK::Char: return static_cast<int64_t>(e.ival);
        case EK::Bool: return e.flag ? 1 : 0;
        case EK::Unary: {
            int64_t v = const_value(*e.a);
            switch (e.uop) {
                case UnOp::Neg: return -v;
                case UnOp::Plus: return v;
                case UnOp::Not: return !v;
                case UnOp::BitNot: return ~v;
                default: break;
            }
            break;
        }
        case EK::Binary: {
            int64_t l = const_value(*e.a), r = const_value(*e.b);
            switch (e.bop) {
                case BinOp::Add: return l + r;
                case BinOp::Sub: return l - r;
                case BinOp::Mul: return l * r;
                case BinOp::Div:
                case BinOp::Rem:
                    if (r == 0) fail("Division durch null im Template-Argument", e.span);
                    return e.bop == BinOp::Div ? l / r : l % r;
                case BinOp::Shl: return l << (r & 63);
                case BinOp::Shr: return l >> (r & 63);
                case BinOp::Lt: return l < r;
                case BinOp::Le: return l <= r;
                case BinOp::Gt: return l > r;
                case BinOp::Ge: return l >= r;
                case BinOp::Eq: return l == r;
                case BinOp::Ne: return l != r;
                case BinOp::BitAnd: return l & r;
                case BinOp::BitOr: return l | r;
                case BinOp::BitXor: return l ^ r;
                case BinOp::And: return l && r;
                case BinOp::Or: return l || r;
            }
            break;
        }
        case EK::Cond: return const_value(*e.a) ? const_value(*e.b) : const_value(*e.c);
        default: break;
    }
    fail("hier ist ein konstanter ganzzahliger Ausdruck nötig (Template-Argument)", e.span);
}

std::vector<TemplateValue> Sema::template_values(const std::vector<TemplateParam>& params,
                                                 const std::vector<TemplateArg>& args, Span span,
                                                 const std::string& what) {
    if (args.size() > params.size()) fail("zu viele Template-Argumente für `" + what + "`", span);
    Subst s;
    std::vector<TemplateValue> vals;
    for (size_t i = 0; i < params.size(); ++i) {
        const TemplateParam& p = params[i];
        TemplateArg a;
        if (i < args.size()) {
            a = args[i];
        } else if (p.def) {
            a = s.targs({*p.def})[0];  // Standardwert darf frühere Parameter benutzen
        } else {
            fail("zu wenige Template-Argumente für `" + what + "`", span);
        }
        TemplateValue v;
        if (p.is_type) {
            if (!a.is_type) fail("Template-Argument " + std::to_string(i + 1) + " von `" + what + "` muss ein Typ sein", span);
            v.type = resolve_type(a.type, span);
            if (v.type.is_void() || v.type.is(TypeKind::Ref) || v.type.is(TypeKind::Ostream)) {
                fail("`" + type_name(v.type) + "` ist als Template-Argument nicht erlaubt", span);
            }
        } else {
            if (a.is_type) {
                fail("Template-Argument " + std::to_string(i + 1) + " von `" + what + "` muss ein konstanter Wert sein",
                     span);
            }
            v.is_type = false;
            v.value = const_value(*a.value);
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
        if (vals[i].is_type) {
            k += type_code(vals[i].type);
        } else {
            k += vals[i].value < 0 ? "m" + std::to_string(-vals[i].value) : std::to_string(vals[i].value);
        }
    }
    return k;
}

std::string Sema::template_display(const std::string& name, const std::vector<TemplateValue>& vals) const {
    std::string d = name + "<";
    for (size_t i = 0; i < vals.size(); ++i) {
        if (i) d += ", ";
        d += vals[i].is_type ? type_name(vals[i].type) : std::to_string(vals[i].value);
    }
    return d + ">";
}

// ----- Klassentemplates --------------------------------------------------------

ClassId Sema::instantiate_class(const std::string& name, const std::vector<TemplateArg>& args, Span span) {
    auto it = class_templates_.find(name);
    if (it == class_templates_.end()) fail("`" + name + "` ist kein Klassentemplate", span);
    ClassTemplate& ct = it->second;
    std::vector<TemplateValue> vals = template_values(*ct.params, args, span, name);
    std::string key = template_key(vals);
    if (auto f = ct.instances.find(key); f != ct.instances.end()) return f->second;

    std::string c_name = name + "_" + key;
    while (class_ids_.count(c_name)) c_name += "_";
    ClassId id = classes_.size();
    Class c;
    c.name = template_display(name, vals);
    c.c_name = c_name;
    c.tmpl = name;
    c.targs = vals;
    c.span = ct.decl->span;
    classes_.push_back(std::move(c));
    class_ids_[c_name] = id;
    ct.instances[key] = id;

    Subst s;
    for (size_t i = 0; i < vals.size(); ++i) s.b[(*ct.params)[i].name] = vals[i];
    s.inj_from = name;
    s.inj_to = c_name;
    auto item = std::make_unique<Item>();
    item->kind = IK::Class;
    item->cls = s.cls(*ct.decl);
    item->cls.name = c_name;
    const ClassDecl& decl = item->cls;
    owned_.push_back(std::move(item));

    std::string ctx = "bei der Instanziierung von `" + classes_[id].name + "`";
    try {
        declare_class(decl);
        for (const Item* m : std::vector<const Item*>(ct.members)) apply_template_member(*m, id);
    } catch (const CompileError& e) {
        throw with_context(e, ctx);
    }
    // Methoden nur übersetzen, wenn sie benutzt werden; Destruktor, Kopie,
    // Zuweisung und virtuelle Methoden braucht der erzeugte Code immer.
    const Class& cls = classes_[id];
    std::vector<FnId> all = cls.methods;
    all.insert(all.end(), cls.ctors.begin(), cls.ctors.end());
    if (cls.dtor) all.push_back(*cls.dtor);
    for (FnId f : all) {
        Func& fn = funcs_[f];
        fn.context = ctx;
        bool always = fn.is_virtual || fn.implicit || fn.kind == FnKind::Dtor || cls.copy_ctor == f ||
                      (fn.name == "operator=" && fn.params.size() == 1 && fn.params[0].ty.unref() == Type::class_(id));
        fn.lazy = !always;
    }
    if (declarations_done_) {
        name_class(id);
        check_class_complete(id);
    }
    return id;
}

void Sema::apply_template_member(const Item& item, ClassId inst) {
    const Class& c = classes_[inst];
    const ClassTemplate& ct = class_templates_.at(*c.tmpl);
    if (item.tparams.size() != ct.params->size()) {
        fail("Template-Parameterliste passt nicht zu `" + *c.tmpl + "`", item.span);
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

// ----- Funktionstemplates ------------------------------------------------------

FnId Sema::instantiate_function(const std::string& name, size_t index, const std::vector<TemplateValue>& vals,
                                Span span) {
    FuncTemplate& ft = fn_templates_.at(name)[index];
    std::string key = template_key(vals);
    if (auto f = ft.instances.find(key); f != ft.instances.end()) return f->second;
    const std::vector<TemplateParam>& tparams = *ft.params;
    const FuncDecl& tdecl = *ft.decl;
    bool several = fn_templates_.at(name).size() > 1;

    Subst s;
    for (size_t i = 0; i < vals.size(); ++i) s.b[tparams[i].name] = vals[i];
    auto item = std::make_unique<Item>();
    item->kind = IK::Function;
    item->func = s.func(tdecl);
    const FuncDecl& fd = item->func;
    owned_.push_back(std::move(item));

    std::string ctx = "bei der Instanziierung von `" + template_display(name, vals) + "`";
    Func f;
    f.name = name;
    f.kind = FnKind::Free;
    f.span = fd.span;
    try {
        f.params = resolve_params(fd.params);
        f.ret = resolve_type(fd.ret, fd.span);
    } catch (const CompileError& e) {
        throw with_context(e, ctx);
    }
    if (!fd.body) fail("Funktionstemplates müssen bei der Deklaration definiert werden", fd.span);
    f.body = Body{nullptr, fd.body.get()};
    f.from_template = true;
    f.lazy = true;
    f.context = ctx;
    std::string base = fd.name.is_operator ? "op_" + op_word(fd.name.name, f.params.size() == 1) : c_safe(name);
    f.c_name = base + (several ? "_t" + std::to_string(index) : "") + "_" + key;
    (void)span;
    FnId id = add_func(std::move(f));
    fn_templates_.at(name)[index].instances[key] = id;
    return id;
}

bool Sema::deduce(const AType& pattern, const Type& arg, const std::set<std::string>& fixed,
                  std::map<std::string, TemplateValue>& b, bool top) const {
    switch (pattern.kind) {
        case AType::TParam: {
            Type a = arg;
            if (top && a.is(TypeKind::Array)) a = Type::ptr(a.elem(), false);
            if (a.is(TypeKind::NullPtr) || a.is_void() || a.is(TypeKind::Ostream)) return false;
            if (fixed.count(pattern.name)) return true;  // explizit angegeben: keine Deduktion
            auto it = b.find(pattern.name);
            if (it != b.end()) return it->second.is_type && it->second.type == a;
            b[pattern.name] = TemplateValue{true, a, 0};
            return true;
        }
        case AType::Ref: return deduce(*pattern.inner, arg, fixed, b, false);
        case AType::Ptr: {
            Type a = arg.is(TypeKind::Array) ? Type::ptr(arg.elem(), false) : arg;
            if (!a.is(TypeKind::Ptr)) return !mentions_tparam(pattern);
            return deduce(*pattern.inner, a.elem(), fixed, b, false);
        }
        case AType::TemplateId: {
            if (!arg.is_class()) return !mentions_tparam(pattern);
            const Class& c = classes_[arg.cls];
            if (!c.tmpl || *c.tmpl != pattern.name) return !mentions_tparam(pattern);
            for (size_t i = 0; i < pattern.targs.size() && i < c.targs.size(); ++i) {
                const TemplateArg& ta = pattern.targs[i];
                if (ta.is_type) {
                    if (!c.targs[i].is_type || !deduce(ta.type, c.targs[i].type, fixed, b, false)) return false;
                } else if (ta.value->kind == EK::Name && !fixed.count(ta.value->s1)) {
                    auto it = b.find(ta.value->s1);
                    if (it != b.end() && (it->second.is_type || it->second.value != c.targs[i].value)) return false;
                    b[ta.value->s1] = TemplateValue{false, Type{}, c.targs[i].value};
                }
            }
            return true;
        }
        default: return true;
    }
}

std::vector<FnId> Sema::template_candidates(const std::string& name, bool has_targs,
                                            const std::vector<TemplateArg>& targs, const std::vector<TExprP>& args,
                                            Span span) {
    std::vector<FnId> out;
    auto it = fn_templates_.find(name);
    if (it == fn_templates_.end()) return out;
    for (size_t k = 0; k < it->second.size(); ++k) {
        const FuncTemplate ft = it->second[k];
        const auto& params = *ft.params;
        std::map<std::string, TemplateValue> b;
        std::set<std::string> fixed;
        bool ok = true;
        if (has_targs) {
            if (targs.size() > params.size()) continue;
            for (size_t i = 0; i < targs.size() && ok; ++i) {
                if (targs[i].is_type != params[i].is_type) {
                    ok = false;
                } else if (targs[i].is_type) {
                    b[params[i].name] = TemplateValue{true, resolve_type(targs[i].type, span), 0};
                } else {
                    b[params[i].name] = TemplateValue{false, Type{}, const_value(*targs[i].value)};
                }
                fixed.insert(params[i].name);
            }
        }
        const auto& fparams = ft.decl->params;
        if (args.size() > fparams.size()) continue;
        for (size_t i = 0; i < args.size() && ok; ++i) ok = deduce(fparams[i].ty, args[i]->ty, fixed, b, true);
        if (!ok) continue;
        std::vector<TemplateValue> vals;
        Subst s;
        s.b = b;
        for (const auto& p : params) {
            auto f = b.find(p.name);
            if (f != b.end()) {
                vals.push_back(f->second);
            } else if (p.def) {
                TemplateArg d = s.targs({*p.def})[0];
                TemplateValue v;
                v.is_type = p.is_type;
                if (p.is_type) v.type = resolve_type(d.type, span);
                else v.value = const_value(*d.value);
                vals.push_back(v);
            } else {
                ok = false;
                break;
            }
            s.b[p.name] = vals.back();
        }
        if (ok) out.push_back(instantiate_function(name, k, vals, span));
    }
    return out;
}

// ----- Namen und Abschlussprüfungen ------------------------------------------------

void Sema::name_class(ClassId id) {
    const std::string cname = classes_[id].c_name;
    std::vector<FnId> methods, ctors;
    for (FnId m : classes_[id].methods)
        if (funcs_[m].implicit != Implicit::Assign) methods.push_back(m);
    assign_names(methods, [&](const Func& f) {
        if (f.name.rfind("operator", 0) == 0) return cname + "_op_" + op_word(f.name.substr(8), f.params.empty());
        return cname + "_" + f.name;
    });
    for (FnId c : classes_[id].ctors)
        if (funcs_[c].implicit != Implicit::CopyCtor) ctors.push_back(c);
    assign_names(ctors, [&](const Func&) { return cname + "_ctor"; });
    std::pair<std::optional<FnId>, std::string> named[] = {
        {classes_[id].copy_ctor, cname + "_copy"},
        {classes_[id].assign, cname + "_assign"},
        {classes_[id].dtor, cname + "_dtor"},
    };
    for (auto& [fid, n] : named)
        if (fid && funcs_[*fid].c_name.empty()) funcs_[*fid].c_name = n;
}

void Sema::name_late_free(FnId f) {
    Func& fn = funcs_[f];
    std::string base = fn.name.rfind("operator", 0) == 0 ? "op_" + op_word(fn.name.substr(8), fn.params.size() == 1)
                                                         : c_safe(fn.name);
    std::string n = base + "_";
    if (fn.params.empty()) n += "v";
    for (size_t i = 0; i < fn.params.size(); ++i) n += (i ? "_" : "") + type_code(fn.params[i].ty);
    fn.c_name = n;
}

void Sema::check_class_complete(ClassId id) const {
    const Class& c = classes_[id];
    for (const auto& slot : c.vtable) {
        if (slot.imp && !funcs_[*slot.imp].is_defined()) {
            const Func& f = funcs_[*slot.imp];
            fail("virtuelle Methode `" + f.name + "` ist deklariert, aber nicht definiert", f.span);
        }
    }
}

ClassId Sema::scoped_class(const Expr& e) {
    if (e.type.kind == AType::TemplateId) return resolve_type(e.type, e.span).cls;
    return class_ids_.at(e.s1);
}

}  // namespace cpp2c::sema
