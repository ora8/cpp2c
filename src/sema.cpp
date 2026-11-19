// Semantik, Teil 1: Deklarationen, Klassen, vtables, implizite Elemente,
// C-Namen und das Zusammensetzen des Ergebnisses.

#include <algorithm>
#include <functional>
#include <unordered_set>

#include "sema.hpp"

namespace cpp2c {

TProgram analyze(const ast::Program& program) { return sema::Sema().run(program); }

namespace sema {

namespace {

/// Namen, die im erzeugten C-Code schon vergeben sind (Schlüsselwörter von C,
/// Funktionen und Makros aus stdio.h, stdlib.h, string.h, math.h).
constexpr std::string_view C_RESERVED[] = {  // string_view: Vergleich ohne strlen
    "restrict", "_Bool", "_Noreturn", "NULL", "EOF", "stdin", "stdout", "stderr", "errno",
    "assert", "printf", "fprintf", "sprintf", "snprintf", "puts", "fputs", "putchar", "fputc",
    "getchar", "fflush", "fopen", "fclose", "remove", "rename", "malloc", "calloc", "realloc",
    "free", "exit", "abort", "atoi", "atol", "atof", "abs", "labs", "div", "rand", "srand",
    "qsort", "system", "getenv", "memset", "memcpy", "memcmp", "strlen", "strcpy", "strcmp",
    "sqrt", "pow", "sin", "cos", "tan", "exp", "log", "log10", "floor", "ceil", "fabs", "fmod",
    "round", "trunc", "fmin", "fmax", "main", "this", "signed", "unsigned", "inline",
};

bool starts_with(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }

}  // namespace

std::string c_safe(const std::string& name) {
    // Hash-Menge statt linearer Suche: c_safe läuft für jeden lokalen Namen und jedes Feld.
    static const std::unordered_set<std::string_view> reserved_names(std::begin(C_RESERVED), std::end(C_RESERVED));
    bool reserved = reserved_names.count(name) > 0;
    if (reserved || (!name.empty() && name[0] == '_')) return name + "_";
    return name;
}

std::string op_word(const std::string& sym, bool unary) {
    if (unary && sym == "-") return "neg";
    if (unary && sym == "+") return "pos";
    static const std::pair<const char*, const char*> words[] = {
        {"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"/", "div"}, {"%", "mod"}, {"==", "eq"},
        {"!=", "ne"}, {"<", "lt"}, {"<=", "le"}, {">", "gt"}, {">=", "ge"}, {"!", "not"},
        {"=", "assign"}, {"+=", "add_assign"}, {"-=", "sub_assign"}, {"*=", "mul_assign"},
        {"/=", "div_assign"}, {"[]", "index"}, {"<<", "shl"},
    };
    for (const auto& [s, w] : words)
        if (sym == s) return w;
    return "op";
}

// ----- Einstieg ------------------------------------------------------------------

TProgram Sema::run(const ast::Program& program) {
    // TIR-Knoten und die bei der Instanziierung erzeugten AST-Knoten kommen in
    // diese Arena; das Ergebnis hält sie am Leben.
    auto arena = std::make_shared<Arena>();
    ArenaScope scope(*arena);
    add_builtins();
    for (const auto& item : program.items) {
        if (item.kind == ast::IK::Class && !item.is_template && !class_ids_.count(item.cls.name) &&
            item.cls.name.find("::") == std::string::npos) {
            class_ids_[item.cls.name] = classes_.size();
            Class c;
            c.name = item.cls.name;
            c.c_name = item.cls.name;
            c.key = item.cls.name;
            c.span = item.cls.span;
            classes_.push_back(std::move(c));
        }
    }
    TProgram prog;
    try {
        for (const auto& item : program.items)
            if (!guarded([&] { declare_item(item); })) poison_item(item);
        finish_declarations();
        prog = check_all();
    } catch (const Diagnostics::LimitReached&) {
    } catch (const Diagnostics::Fatal&) {
    }
    diag_.raise_if_any();
    prog.arena = std::move(arena);
    return prog;
}

void Sema::report(const CompileError& e) {
    for (const auto& name : poisoned_)
        if (e.msg().find("`" + name + "`") != std::string::npos) return;
    if (!err_context_.empty() && e.msg().find(err_context_) == std::string::npos) {
        diag_.add(CompileError(e.msg() + " (" + err_context_ + ")", e.span()));
    } else {
        diag_.add(e);
    }
    // Endlosrekursion: jede schon erzeugte Instanz würde sie von neuem auslösen
    if (e.msg().find("zu tief verschachtelt") != std::string::npos) throw Diagnostics::Fatal{};
}

void Sema::poison_item(const ast::Item& item) {
    switch (item.kind) {
        case ast::IK::Class: poisoned_.insert(item.cls.name); break;
        case ast::IK::Function: poisoned_.insert(item.func.name.display()); break;
        case ast::IK::Globals:
            for (const auto& g : item.globals) poisoned_.insert(g.name);
            break;
        case ast::IK::StaticFieldDef: poisoned_.insert(item.name); break;
        case ast::IK::OutOfLine: break;
    }
}

void Sema::add_builtins() {
    Type cstr = Type::ptr(Type::of(Prim::Char), true);
    Type d = Type::of(Prim::Double);
    Type i = Type::of(Prim::Int);
    struct B {
        const char* name;
        std::vector<Type> params;
        Type ret;
        bool variadic;
    };
    std::vector<B> list = {
        {"printf", {cstr}, i, true},       {"puts", {cstr}, i, false},
        {"putchar", {i}, i, false},        {"abs", {i}, i, false},
        {"sqrt", {d}, d, false},           {"pow", {d, d}, d, false},
        {"fabs", {d}, d, false},           {"floor", {d}, d, false},
        {"ceil", {d}, d, false},           {"rand", {}, i, false},
        {"srand", {Type::of(Prim::UInt)}, Type::void_(), false},
        {"exit", {i}, Type::void_(), false},
        {"strlen", {cstr}, Type::of(Prim::ULong), false},
    };
    for (auto& b : list) {
        Func f;
        f.name = b.name;
        f.c_name = b.name;
        for (auto& t : b.params) {
            Param p;
            p.ty = t;
            f.params.push_back(p);
        }
        f.ret = b.ret;
        f.builtin = true;
        f.variadic = b.variadic;
        free_fns_[b.name].push_back(add_func(std::move(f)));
    }
}

// ----- Typen -----------------------------------------------------------------

Type Sema::resolve_type(const ast::AType& t, Span span) {
    switch (t.kind) {
        case ast::AType::Void: return Type::void_();
        case ast::AType::PrimT: return Type::of(t.prim);
        case ast::AType::Ostream: return Type::ostream();
        case ast::AType::Auto: fail("`auto` ist hier nicht erlaubt", span);
        case ast::AType::Class: {
            auto it = class_ids_.find(t.name);
            if (it == class_ids_.end()) fail("unbekannte Klasse `" + t.name + "`", span);
            const Class& c = classes_[it->second];
            // private verschachtelte Klasse ausserhalb benutzt?
            if (c.outer && c.member_access != Access::Public && cx_.fid) {
                check_access(*c.outer, c.member_access, t.name.substr(t.name.rfind("::") + 2), span);
            }
            return Type::class_(it->second);
        }
        case ast::AType::Nested: {
            ClassId o = resolve_type(*t.inner, span).cls;
            auto it = class_ids_.find(classes_[o].key + "::" + t.name);
            if (it == class_ids_.end()) fail("`" + classes_[o].name + "` hat keine verschachtelte Klasse `" + t.name + "`", span);
            return Type::class_(it->second);
        }
        case ast::AType::TemplateId: return Type::class_(instantiate_class(t.name, t.targs, span));
        case ast::AType::Resolved: return *t.resolved;
        case ast::AType::TParam: fail("Template-Parameter `" + t.name + "` ausserhalb einer Instanziierung", span);
        case ast::AType::Ptr: {
            Type it = resolve_type(*t.inner, span);
            if (it.is(TypeKind::Ref)) fail("Zeiger auf Referenzen gibt es nicht", span);
            return Type::ptr(it, t.konst);
        }
        case ast::AType::Ref: {
            Type it = resolve_type(*t.inner, span);
            if (it.is(TypeKind::Ref) || it.is_void()) fail("ungültiger Referenztyp", span);
            return Type::ref(it, t.konst);
        }
        case ast::AType::Array: {
            Type it = resolve_type(*t.inner, span);
            if (!it.is_scalar() && !it.is_class()) fail("Arrays sind nur aus Zahlen, Zeigern und Objekten erlaubt", span);
            if (t.len_expr) {
                int64_t n = const_value(*t.len_expr);
                if (n <= 0) fail("Array-Länge muss positiv sein (ist " + std::to_string(n) + ")", span);
                return Type::array(it, static_cast<uint64_t>(n));
            }
            return Type::array(it, t.len.value_or(0));
        }
    }
    fail("unbekannter Typ", span);
}

std::string Sema::type_name(const Type& t) const {
    switch (t.kind) {
        case TypeKind::Void: return "void";
        case TypeKind::Prim: return prim_name(t.prim);
        case TypeKind::Class: return classes_[t.cls].name;
        case TypeKind::Ptr: return (t.konst ? "const " : "") + type_name(*t.inner) + "*";
        case TypeKind::Ref: return (t.konst ? "const " : "") + type_name(*t.inner) + "&";
        case TypeKind::Array: return type_name(*t.inner) + "[" + std::to_string(t.len) + "]";
        case TypeKind::Ostream: return "std::ostream";
        case TypeKind::NullPtr: return "std::nullptr_t";
    }
    return "?";
}

void Sema::require_complete(const Type& t, Span span) const {
    if (t.is_class() && !classes_[t.cls].defined) {
        fail("Klasse `" + classes_[t.cls].name + "` ist an dieser Stelle noch unvollständig", span);
    }
}

std::optional<std::string> Sema::base_path(ClassId d, ClassId b) const {
    std::string path;
    ClassId c = d;
    for (;;) {
        if (c == b) {
            if (!path.empty()) path.pop_back();  // letzter Punkt
            return path;
        }
        if (!classes_[c].base) return std::nullopt;
        c = *classes_[c].base;
        path += "_base.";
    }
}

std::vector<Param> Sema::resolve_params(const std::vector<ast::ParamDecl>& params) {
    std::vector<Param> out;
    for (const auto& p : params) {
        Param q;
        q.ty = resolve_type(p.ty, p.span);
        if (q.ty.is_void()) fail("Parameter vom Typ `void`", p.span);
        if (p.name) {
            for (const auto& o : out)
                if (o.name == p.name) fail("Parameter `" + *p.name + "` ist doppelt", p.span);
        }
        q.name = p.name;
        q.konst = p.konst;
        q.def = p.def.get();
        q.span = p.span;
        out.push_back(std::move(q));
    }
    return out;
}

FnId Sema::add_func(Func f) {
    funcs_.push_back(std::move(f));
    return funcs_.size() - 1;
}

// ----- Deklarationen -----------------------------------------------------------

void Sema::declare_item(const ast::Item& item) {
    if (item.is_template) return declare_template_item(item);
    // Member-Template einer Template-Instanz, ausserhalb definiert (Kopie mit eingesetzten Klassenparametern)
    if (!item.member_tparams.empty()) {
        return attach_member_template_def(class_ids_.at(item.class_name), item, item.member_tparams);
    }
    // Methode einer expliziten Spezialisierung, ausserhalb definiert: `void K<int>::f() {...}`
    if ((item.kind == ast::IK::OutOfLine || item.kind == ast::IK::StaticFieldDef) &&
        class_templates_.count(item.class_name)) {
        ClassId id = instantiate_class(item.class_name, item.class_targs, item.span);
        if (!classes_[id].explicit_spec) {
            fail("`" + classes_[id].name + "` ist keine explizite Spezialisierung – die Definition braucht `template <...>`",
                 item.span);
        }
        apply_member_spec(item, id);
        return;
    }
    switch (item.kind) {
        case ast::IK::Class: declare_class(item.cls); return;
        case ast::IK::Function: declare_free(item.func); return;
        case ast::IK::OutOfLine: attach_out_of_line(item); return;
        case ast::IK::StaticFieldDef: {
            ClassId cid = class_ids_.at(item.class_name);
            Type t = resolve_type(item.ty, item.span);
            StaticInfo* st = nullptr;
            for (auto& s : classes_[cid].statics)
                if (s.name == item.name) st = &s;
            if (!st) fail("`" + item.class_name + "` hat kein statisches Feld `" + item.name + "`", item.span);
            if (st->defined) fail("`" + item.class_name + "::" + item.name + "` ist mehrfach definiert", item.span);
            if (!(st->ty == t)) {
                fail("Typ von `" + item.class_name + "::" + item.name + "` stimmt nicht mit der Deklaration überein", item.span);
            }
            st->defined = true;
            st->init = item.init.kind == ast::Init::None ? nullptr : &item.init;
            return;
        }
        case ast::IK::Globals:
            for (const auto& d : item.globals) {
                Type ty = resolve_type(d.ty, d.span);
                if (!(ty.is_scalar() || (ty.is(TypeKind::Array) && ty.elem().is_scalar()))) {
                    fail("globale Variablen sind nur für Zahlen, Zeiger und Arrays davon erlaubt", d.span);
                }
                if (globals_.count(d.name)) fail("`" + d.name + "` ist mehrfach definiert", d.span);
                globals_[d.name] = GlobalVar{c_safe(d.name), ty, d.konst, &d.init, d.span};
                global_order_.push_back(d.name);
            }
            return;
    }
}

FnId Sema::declare_free(const ast::FuncDecl& f) {
    std::string name = f.name.display();
    std::vector<Param> params = resolve_params(f.params);
    bool auto_ret = f.ret.kind == ast::AType::Auto;
    Type ret = auto_ret ? Type::void_() : resolve_type(f.ret, f.span);
    if (ret.is(TypeKind::Array)) fail("Funktionen können keine Arrays zurückgeben", f.span);
    if (f.is_static) fail("`static` bei freien Funktionen wird nicht unterstützt", f.span);
    if (f.name.is_operator) {
        const std::string& op = f.name.name;
        bool ok = op == "!" ? params.size() == 1
                  : (op == "-" || op == "+") ? (params.size() == 1 || params.size() == 2)
                  : (op == "=" || op == "[]") ? false
                                              : params.size() == 2;
        if (!ok) fail("`operator" + op + "` hat als freie Funktion die falsche Anzahl Parameter", f.span);
        bool has_class = std::any_of(params.begin(), params.end(), [](const Param& p) {
            return p.ty.unref().is_class() || p.ty.unref().is(TypeKind::Ostream);
        });
        if (!has_class) fail("ein überladener Operator braucht einen Klassenparameter", f.span);
    }
    if (name == "main") {
        Type argv = Type::ptr(Type::ptr(Type::of(Prim::Char), false), false);
        bool ok_params = params.empty() ||
                         (params.size() == 2 && params[0].ty == Type::of(Prim::Int) && params[1].ty == argv);
        if (!(ret == Type::of(Prim::Int)) || !ok_params) {
            fail("`main` muss `int main()` oder `int main(int, char**)` sein", f.span);
        }
    }
    std::vector<Type> types;
    for (const auto& p : params) types.push_back(p.ty);
    auto& entry = free_fns_[name];
    entry.erase(std::remove_if(entry.begin(), entry.end(), [&](FnId id) { return funcs_[id].builtin; }),
                entry.end());
    for (FnId existing : entry) {
        Func& e = funcs_[existing];
        if (e.param_types() != types) continue;
        if (!(e.ret == ret)) fail("`" + name + "` wurde mit anderem Rückgabetyp deklariert", f.span);
        if (f.body) {
            if (e.body) fail("`" + name + "` ist mehrfach definiert", f.span);
            e.body = Body{nullptr, f.body.get()};
        }
        bool new_defaults = std::any_of(params.begin(), params.end(), [](const Param& p) { return p.def; });
        if (new_defaults) {
            bool old_defaults = std::any_of(e.params.begin(), e.params.end(), [](const Param& p) { return p.def; });
            if (old_defaults) fail("Standardargumente dürfen nur einmal angegeben werden", f.span);
            e.params = params;
        }
        return existing;
    }
    if (name == "main" && !entry.empty()) fail("`main` kann nicht überladen werden", f.span);
    Func func;
    func.name = name;
    func.kind = FnKind::Free;
    func.span = f.span;
    func.params = std::move(params);
    func.ret = ret;
    func.auto_ret = auto_ret;
    if (f.body) func.body = Body{nullptr, f.body.get()};
    FnId id = add_func(std::move(func));
    free_fns_[name].push_back(id);
    if (declarations_done_) name_late_free(id);  // z. B. `friend` in einer späten Template-Instanz
    return id;
}

ClassId Sema::register_nested(ClassId outer, const ast::ClassDecl& decl, Access access) {
    auto it = class_ids_.find(decl.name);
    if (it != class_ids_.end()) return it->second;  // schon vorwärts deklariert
    const std::string simple = decl.name.substr(decl.name.rfind("::") + 2);
    Class c;
    c.name = classes_[outer].name + "::" + simple;
    c.c_name = classes_[outer].c_name + "_" + simple;
    c.key = decl.name;
    c.outer = outer;
    c.member_access = access;
    c.span = decl.span;
    ClassId id = classes_.size();
    classes_.push_back(std::move(c));
    class_ids_[decl.name] = id;
    return id;
}

bool Sema::is_nested_in(std::optional<ClassId> inner, ClassId outer) const {
    for (auto c = inner; c; c = classes_[*c].outer)
        if (*c == outer) return true;
    return false;
}

void Sema::declare_class(const ast::ClassDecl& decl) {
    ClassId id = class_ids_.at(decl.name);
    if (decl.forward) return;
    // Eine Instanziierung kann mitten in einer Funktion ausgelöst werden; die
    // Deklaration der Klasse gehört aber nicht zu deren Kontext.
    struct CtxGuard {
        Ctx& ref;
        Ctx saved;
        ~CtxGuard() { ref = std::move(saved); }
    } guard{cx_, std::move(cx_)};
    cx_ = Ctx{};
    if (classes_[id].defined) fail("Klasse `" + decl.name + "` ist mehrfach definiert", decl.span);
    if (decl.base) {
        if (decl.base->access != Access::Public) {
            fail("nur `public`-Vererbung wird unterstützt (`class B : public A`)", decl.base->span);
        }
        ClassId bid = resolve_type(decl.base->type, decl.base->span).cls;
        if (bid == id || !classes_[bid].defined) {
            fail("Basisklasse `" + decl.base->name + "` ist an dieser Stelle unvollständig", decl.base->span);
        }
        classes_[id].base = bid;
    }
    classes_[id].span = decl.span;
    // Verschachtelte Klassen zuerst: Felder und Methoden der äusseren Klasse dürfen sie benutzen.
    for (const auto& m : decl.members)
        if (m.kind == ast::MK::Nested) register_nested(id, *m.nested, m.access);
    for (const auto& m : decl.members)
        if (m.kind == ast::MK::Nested && !m.nested->forward) declare_class(*m.nested);
    for (const auto& m : decl.members) {
        if (!m.tparams.empty()) {
            MemberTemplate mt;
            mt.is_ctor = m.kind == ast::MK::Ctor;
            mt.name = mt.is_ctor ? short_name(id) : m.func.name.display();
            mt.access = m.access;
            mt.func = mt.is_ctor ? nullptr : &m.func;
            mt.ctor = mt.is_ctor ? &m.ctor : nullptr;
            mt.params = &m.tparams;
            if (!mt.is_ctor && m.func.is_static && m.func.is_const) fail("statische Methoden können nicht `const` sein", m.span);
            if (mt.is_ctor) classes_[id].has_user_ctor = true;  // unterdrückt den impliziten Standardkonstruktor
            classes_[id].member_templates.push_back(std::move(mt));
            continue;
        }
        switch (m.kind) {
            case ast::MK::Nested: break;  // schon oben deklariert
            case ast::MK::Field: declare_field(id, m.decl, m.is_static, m.access); break;
            case ast::MK::Method: {
                FnId fid = declare_method(id, m.func, m.access);
                classes_[id].methods.push_back(fid);
                break;
            }
            case ast::MK::Ctor: declare_ctor(id, m.ctor, m.access); break;
            case ast::MK::Dtor: {
                if (classes_[id].dtor) fail("mehrere Destruktoren", m.dtor.span);
                Func f;
                f.name = "~" + short_name(id);
                f.kind = FnKind::Dtor;
                f.cls = id;
                f.self_class = id;
                f.span = m.dtor.span;
                f.is_virtual = m.dtor.is_virtual;
                f.access = m.access;
                if (m.dtor.is_default) f.implicit = Implicit::Dtor;
                else if (m.dtor.body) f.body = Body{nullptr, m.dtor.body.get()};
                classes_[id].dtor = add_func(std::move(f));
                break;
            }
            case ast::MK::FriendFunction:
                classes_[id].friends.push_back(m.func.name.display());
                declare_free(m.func);
                break;
            case ast::MK::FriendClass: classes_[id].friend_classes.push_back(m.name); break;
        }
    }
    add_implicit_members(id);
    build_vtable(id);
    compute_traits(id);
    classes_[id].defined = true;
    class_order_.push_back(id);
}

void Sema::declare_field(ClassId id, const ast::VarDecl& v, bool is_static, Access access) {
    Type ty = resolve_type(v.ty, v.span);
    if (ty.is(TypeKind::Ref)) fail("Referenzen als Felder werden nicht unterstützt", v.span);
    if (ty.is_void() || ty.is(TypeKind::Ostream)) fail("ungültiger Feldtyp", v.span);
    if (ty.is(TypeKind::Array) && ty.len == 0) fail("Array-Feld braucht eine Länge", v.span);
    Class& c = classes_[id];
    for (const auto& f : c.fields)
        if (f.name == v.name) fail("Feld `" + v.name + "` ist mehrfach deklariert", v.span);
    for (const auto& f : c.statics)
        if (f.name == v.name) fail("Feld `" + v.name + "` ist mehrfach deklariert", v.span);
    const ast::Init* init = v.init.kind == ast::Init::None ? nullptr : &v.init;
    if (is_static) {
        if (!ty.is_scalar() && !(ty.is(TypeKind::Array) && ty.elem().is_scalar())) {
            fail("statische Felder sind nur für Zahlen, Zeiger und Arrays davon erlaubt", v.span);
        }
        StaticInfo s;
        s.name = v.name;
        s.c_name = c.c_name + "_" + v.name;
        s.ty = ty;
        s.konst = v.konst;
        s.access = access;
        s.init = init;
        s.defined = init != nullptr;
        s.span = v.span;
        c.statics.push_back(std::move(s));
        return;
    }
    const Type& base_ty = ty.is(TypeKind::Array) ? ty.elem() : ty;
    if (base_ty == Type::class_(id)) fail("eine Klasse kann sich nicht selbst als Feld enthalten", v.span);
    require_complete(base_ty, v.span);
    FieldInfo f;
    f.name = v.name;
    f.c_name = c_safe(v.name);
    f.ty = ty;
    f.konst = v.konst;
    f.access = access;
    f.init = init;
    f.span = v.span;
    c.fields.push_back(std::move(f));
}

FnId Sema::declare_method(ClassId id, const ast::FuncDecl& f, Access access) {
    std::string name = f.name.display();
    std::vector<Param> params = resolve_params(f.params);
    bool auto_ret = f.ret.kind == ast::AType::Auto;
    Type ret = auto_ret ? Type::void_() : resolve_type(f.ret, f.span);
    if (ret.is(TypeKind::Array)) fail("Methoden können keine Arrays zurückgeben", f.span);
    if (f.is_static && (f.is_virtual || f.is_const)) {
        fail("statische Methoden können nicht `virtual` oder `const` sein", f.span);
    }
    if (f.name.is_operator) {
        const std::string& op = f.name.name;
        bool ok = op == "!" ? params.empty() : (op == "-" || op == "+") ? params.size() <= 1 : params.size() == 1;
        if (!ok || f.is_static) fail("`operator" + op + "` hat als Methode die falsche Anzahl Parameter", f.span);
    }
    std::vector<Type> types;
    for (const auto& p : params) types.push_back(p.ty);
    for (FnId m : classes_[id].methods) {
        const Func& g = funcs_[m];
        if (g.name == name && g.param_types() == types && g.is_const == f.is_const) {
            fail("`" + name + "` ist mehrfach deklariert", f.span);
        }
    }
    for (const auto& x : classes_[id].fields)
        if (x.name == name) fail("`" + name + "` ist schon ein Feld", f.span);
    Func func;
    func.name = name;
    func.kind = FnKind::Method;
    func.cls = id;
    func.self_class = id;
    func.span = f.span;
    func.params = std::move(params);
    func.ret = ret;
    func.auto_ret = auto_ret;
    func.is_static = f.is_static;
    func.is_const = f.is_const;
    func.is_virtual = f.is_virtual;
    func.is_pure = f.is_pure;
    func.is_override = f.is_override;
    func.access = access;
    if (f.body) func.body = Body{nullptr, f.body.get()};
    return add_func(std::move(func));
}

void Sema::declare_ctor(ClassId id, const ast::CtorDecl& c, Access access) {
    std::vector<Param> params = resolve_params(c.params);
    std::vector<Type> types;
    for (const auto& p : params) types.push_back(p.ty);
    for (FnId f : classes_[id].ctors) {
        if (funcs_[f].param_types() == types) fail("Konstruktor mit diesen Parametern ist mehrfach deklariert", c.span);
    }
    bool is_copy = types.size() == 1 && types[0].is(TypeKind::Ref) && types[0].elem() == Type::class_(id);
    if (types.size() == 1 && types[0] == Type::class_(id)) {
        fail("Kopierkonstruktor muss eine Referenz nehmen: `T(const T&)`", c.span);
    }
    bool is_default = std::all_of(params.begin(), params.end(), [](const Param& p) { return p.def; });
    Func f;
    f.name = classes_[id].name;
    f.kind = FnKind::Ctor;
    f.cls = id;
    f.self_class = id;
    f.span = c.span;
    f.params = std::move(params);
    f.access = access;
    if (c.is_default) {
        if (types.empty()) f.implicit = Implicit::DefaultCtor;
        else if (is_copy) f.implicit = Implicit::CopyCtor;
        else fail("`= default` nur für Standard- und Kopierkonstruktor", c.span);
    } else if (c.body) {
        f.body = Body{&c.inits, c.body.get()};
    }
    FnId fid = add_func(std::move(f));
    Class& cls = classes_[id];
    cls.ctors.push_back(fid);
    cls.has_user_ctor = true;
    if (is_copy) cls.copy_ctor = fid;
    if (is_default) cls.default_ctor = fid;
}

void Sema::add_implicit_members(ClassId id) {
    const std::string name = classes_[id].name;
    const Span span = classes_[id].span;
    Type self_ref = Type::ref(Type::class_(id), true);
    auto other = [&](const Type& ty) {
        Param p;
        p.name = "other";
        p.ty = ty;
        p.konst = true;
        p.span = span;
        return p;
    };
    auto base_func = [&](std::string n, FnKind k) {
        Func f;
        f.name = std::move(n);
        f.kind = k;
        f.cls = id;
        f.self_class = id;
        f.span = span;
        return f;
    };
    if (!classes_[id].has_user_ctor) {
        Func f = base_func(name, FnKind::Ctor);
        f.implicit = Implicit::DefaultCtor;
        FnId fid = add_func(std::move(f));
        classes_[id].ctors.push_back(fid);
        classes_[id].default_ctor = fid;
    }
    if (!classes_[id].copy_ctor) {
        Func f = base_func(name, FnKind::Ctor);
        f.implicit = Implicit::CopyCtor;
        f.params = {other(self_ref)};
        FnId fid = add_func(std::move(f));
        classes_[id].ctors.push_back(fid);
        classes_[id].copy_ctor = fid;
    }
    if (!classes_[id].dtor) {
        Func f = base_func("~" + short_name(id), FnKind::Dtor);
        f.implicit = Implicit::Dtor;
        classes_[id].dtor = add_func(std::move(f));
    }
    bool has_user_assign = false;
    for (FnId m : classes_[id].methods) {
        const Func& f = funcs_[m];
        if (f.name == "operator=" && f.params.size() == 1 && f.params[0].ty.unref() == Type::class_(id)) {
            has_user_assign = true;
        }
    }
    if (!has_user_assign) {
        Func f = base_func("operator=", FnKind::Method);
        f.implicit = Implicit::Assign;
        f.params = {other(self_ref)};
        f.ret = Type::ref(Type::class_(id), false);
        FnId fid = add_func(std::move(f));
        classes_[id].methods.push_back(fid);
        classes_[id].assign = fid;
    }
}

namespace {
std::string slot_field_name(const std::vector<Slot>& vt, const std::string& base) {
    std::string name = base;
    int i = 2;
    auto taken = [&](const std::string& n) {
        return std::any_of(vt.begin(), vt.end(), [&](const Slot& s) { return s.field == n; });
    };
    while (taken(name)) name = base + "_" + std::to_string(i++);
    return name;
}
}  // namespace

void Sema::build_vtable(ClassId id) {
    std::vector<Slot> vt;
    if (classes_[id].base) vt = classes_[*classes_[id].base].vtable;
    for (FnId fid : std::vector<FnId>(classes_[id].methods)) {
        Func f = funcs_[fid];
        if (f.is_static || f.implicit) continue;
        std::vector<Type> types = f.param_types();
        std::optional<size_t> found;
        for (size_t i = 0; i < vt.size(); ++i) {
            if (!vt[i].is_dtor && vt[i].name == f.name && vt[i].params == types && vt[i].is_const == f.is_const) {
                found = i;
                break;
            }
        }
        if (found) {
            size_t i = *found;
            if (!(vt[i].ret == f.ret)) {
                fail("`" + f.name + "` überschreibt eine virtuelle Methode mit anderem Rückgabetyp", f.span);
            }
            vt[i].imp = f.is_pure ? std::nullopt : std::optional<FnId>(fid);
            Func& g = funcs_[fid];
            g.is_virtual = true;
            g.slot = i;
            g.self_class = vt[i].introducer;
        } else if (f.is_virtual) {
            std::string base = starts_with(f.name, "operator")
                                   ? "op_" + op_word(f.name.substr(8), f.params.empty())
                                   : c_safe(f.name);
            Slot s;
            s.name = f.name;
            s.params = types;
            s.is_const = f.is_const;
            s.ret = f.ret;
            s.introducer = id;
            if (!f.is_pure) s.imp = fid;
            s.field = slot_field_name(vt, base);
            vt.push_back(std::move(s));
            funcs_[fid].slot = vt.size() - 1;
        } else if (f.is_override) {
            fail("`" + f.name + "` ist mit `override` markiert, überschreibt aber keine virtuelle Methode", f.span);
        }
    }
    FnId dtor = *classes_[id].dtor;
    auto dslot = std::find_if(vt.begin(), vt.end(), [](const Slot& s) { return s.is_dtor; });
    if (dslot != vt.end()) {
        dslot->imp = dtor;
        Func& d = funcs_[dtor];
        d.is_virtual = true;
        d.slot = static_cast<size_t>(dslot - vt.begin());
        d.self_class = dslot->introducer;
    } else if (funcs_[dtor].is_virtual) {
        Slot s;
        s.name = "~" + classes_[id].name;
        s.ret = Type::void_();
        s.introducer = id;
        s.imp = dtor;
        s.field = slot_field_name(vt, "_dtor");
        s.is_dtor = true;
        vt.push_back(std::move(s));
        funcs_[dtor].slot = vt.size() - 1;
    }
    bool polymorphic = !vt.empty();
    bool base_poly = classes_[id].base && classes_[*classes_[id].base].polymorphic;
    Class& c = classes_[id];
    c.is_abstract = std::any_of(vt.begin(), vt.end(), [](const Slot& s) { return !s.imp; });
    c.polymorphic = polymorphic;
    c.owns_vptr = polymorphic && !base_poly;
    c.vtable = std::move(vt);
}

void Sema::compute_traits(ClassId id) {
    const Class& c = classes_[id];
    std::vector<ClassId> parts;
    if (c.base) parts.push_back(*c.base);
    for (const auto& f : c.fields) {
        if (f.ty.is_class()) parts.push_back(f.ty.cls);
        if (f.ty.is(TypeKind::Array) && f.ty.elem().is_class()) parts.push_back(f.ty.elem().cls);
    }
    auto all = [&](bool Class::*flag) {
        return std::all_of(parts.begin(), parts.end(), [&](ClassId p) { return classes_[p].*flag; });
    };
    auto implicit = [&](std::optional<FnId> f, Implicit k) { return f && funcs_[*f].implicit == k; };
    bool dtor_virtual = c.dtor && funcs_[*c.dtor].is_virtual;
    bool no_field_inits = std::all_of(c.fields.begin(), c.fields.end(), [](const FieldInfo& f) { return !f.init; });
    bool all_public = std::all_of(c.fields.begin(), c.fields.end(),
                                  [](const FieldInfo& f) { return f.access == Access::Public; });
    bool trivial_dtor = implicit(c.dtor, Implicit::Dtor) && !dtor_virtual && all(&Class::trivial_dtor);
    bool trivial_copy = implicit(c.copy_ctor, Implicit::CopyCtor) && !c.polymorphic && all(&Class::trivial_copy);
    bool trivial_default = implicit(c.default_ctor, Implicit::DefaultCtor) && !c.polymorphic && no_field_inits &&
                           all(&Class::trivial_default);
    bool trivial_assign = c.assign.has_value() && !c.polymorphic && all(&Class::trivial_assign);
    bool aggregate = !c.has_user_ctor && !c.base && !c.polymorphic && all_public;
    Class& m = classes_[id];
    m.trivial_dtor = trivial_dtor;
    m.trivial_copy = trivial_copy;
    m.trivial_default = trivial_default;
    m.trivial_assign = trivial_assign;
    m.aggregate = aggregate;
}

void Sema::attach_out_of_line(const ast::Item& item, bool replace) {
    const std::string& cname = item.class_name;
    ClassId id = class_ids_.at(cname);
    Span span = item.span;
    if (!classes_[id].defined) fail("Klasse `" + cname + "` ist noch nicht definiert", span);
    auto copy_names = [](std::vector<Param>& to, const std::vector<Param>& from) {
        for (size_t i = 0; i < to.size() && i < from.size(); ++i) to[i].name = from[i].name;
    };
    switch (item.oo) {
        case ast::OOK::Method: {
            const ast::FuncDecl& f = item.func;
            if (f.is_static || f.is_virtual) fail("`static`/`virtual` stehen nur in der Klassendefinition", span);
            std::string name = f.name.display();
            std::vector<Param> params = resolve_params(f.params);
            for (const auto& p : params)
                if (p.def) fail("Standardargumente gehören in die Deklaration in der Klasse", span);
            std::vector<Type> types;
            for (const auto& p : params) types.push_back(p.ty);
            Type ret = resolve_type(f.ret, span);
            std::optional<FnId> found;
            for (FnId m : classes_[id].methods) {
                const Func& g = funcs_[m];
                if (g.name == name && g.param_types() == types && g.is_const == f.is_const && !g.implicit) found = m;
            }
            if (!found) fail("keine passende Deklaration von `" + cname + "::" + name + "` in der Klasse", span);
            Func& g = funcs_[*found];
            if (!(g.ret == ret)) fail("Rückgabetyp von `" + cname + "::" + name + "` weicht von der Deklaration ab", span);
            if ((g.body && !replace) || g.is_pure) fail("`" + cname + "::" + name + "` ist schon definiert", span);
            copy_names(g.params, params);
            if (f.body) g.body = Body{nullptr, f.body.get()};
            return;
        }
        case ast::OOK::Ctor: {
            std::vector<Param> params = resolve_params(item.ctor.params);
            std::vector<Type> types;
            for (const auto& p : params) types.push_back(p.ty);
            std::optional<FnId> found;
            for (FnId f : classes_[id].ctors)
                if (funcs_[f].param_types() == types && !funcs_[f].implicit) found = f;
            if (!found) fail("kein passender Konstruktor in `" + cname + "` deklariert", span);
            Func& g = funcs_[*found];
            if (g.body && !replace) fail("Konstruktor ist schon definiert", span);
            if (!item.ctor.body) fail("Konstruktor ohne Rumpf", span);
            copy_names(g.params, params);
            g.body = Body{&item.ctor.inits, item.ctor.body.get()};
            return;
        }
        case ast::OOK::Dtor: {
            Func& g = funcs_[*classes_[id].dtor];
            if (g.implicit) fail("`~" + cname + "` ist in der Klasse nicht deklariert", span);
            if (g.body && !replace) fail("Destruktor ist schon definiert", span);
            if (item.dtor.body) g.body = Body{nullptr, item.dtor.body.get()};
            return;
        }
    }
}

// ----- C-Namen -------------------------------------------------------------------

std::string Sema::type_code(const Type& t) const {
    switch (t.kind) {
        case TypeKind::Void: return "v";
        case TypeKind::Prim:
            switch (t.prim) {
                case Prim::Bool: return "b";
                case Prim::Char: return "c";
                case Prim::SChar: return "sc";
                case Prim::UChar: return "uc";
                case Prim::Short: return "s";
                case Prim::UShort: return "us";
                case Prim::Int: return "i";
                case Prim::UInt: return "u";
                case Prim::Long: return "l";
                case Prim::ULong: return "ul";
                case Prim::LLong: return "ll";
                case Prim::ULLong: return "ull";
                case Prim::Float: return "f";
                case Prim::Double: return "d";
            }
            return "?";
        case TypeKind::Class: return classes_[t.cls].c_name;
        case TypeKind::Ptr: return type_code(*t.inner) + "p";
        case TypeKind::Ref: return (t.konst ? "c" : "") + type_code(*t.inner) + "r";
        case TypeKind::Array: return type_code(*t.inner) + "a";
        case TypeKind::Ostream: return "os";
        case TypeKind::NullPtr: return "n";
    }
    return "?";
}

void Sema::assign_names(const std::vector<FnId>& ids, const std::function<std::string(const Func&)>& base) {
    std::map<std::string, std::vector<FnId>> groups;
    for (FnId id : ids) groups[base(funcs_[id])].push_back(id);
    for (const auto& [b, group] : groups) {
        for (FnId id : group) {
            if (group.size() == 1) {
                funcs_[id].c_name = b;
                continue;
            }
            const Func& f = funcs_[id];
            std::string n = b + "_";
            if (f.params.empty()) n += "v";
            for (size_t i = 0; i < f.params.size(); ++i) n += (i ? "_" : "") + type_code(f.params[i].ty);
            if (f.is_const) n += "_c";
            funcs_[id].c_name = n;
        }
    }
}

void Sema::finish_declarations() {
    for (ClassId id = 0; id < classes_.size(); ++id) {
        if (!classes_[id].defined) continue;
        guarded([&] {
            name_class(id);
            check_class_complete(id);
        });
    }
    std::vector<FnId> free;
    for (const auto& [n, ids] : free_fns_)
        for (FnId f : ids)
            if (!funcs_[f].builtin) free.push_back(f);
    assign_names(free, [](const Func& f) -> std::string {
        if (starts_with(f.name, "operator")) return "op_" + op_word(f.name.substr(8), f.params.size() == 1);
        if (f.name == "main") return "main";
        return c_safe(f.name);
    });
    auto it = free_fns_.find("main");
    bool has_main = it != free_fns_.end() &&
                    std::any_of(it->second.begin(), it->second.end(), [&](FnId f) { return funcs_[f].body.has_value(); });
    if (!has_main) report(CompileError("keine Funktion `main` gefunden", Span{1, 1}));
    declarations_done_ = true;
}

// ----- Ergebnis ------------------------------------------------------------------

TProgram Sema::check_all() {
    TProgram prog;
    // Arbeitsliste: Template-Methoden werden erst übersetzt, wenn ein anderer
    // Rumpf sie benutzt. Auch statische Konstanten können beim Auswerten neue
    // Instanzen erzeugen (`Fak<N - 1>::wert`) – darum so lange wiederholen,
    // bis nichts mehr dazukommt.
    std::vector<bool> done;
    size_t classes_done = 0;
    bool globals_done = false;
    for (bool progress = true; progress;) {
        progress = false;
        for (FnId fid = 0; fid < funcs_.size(); ++fid) {
            done.resize(funcs_.size(), false);
            if (done[fid]) continue;
            const Func& f = funcs_[fid];
            if (f.builtin || (f.is_pure && !f.body) || (f.lazy && !f.used)) continue;
            bool needed;
            if (!f.implicit) {
                needed = f.body.has_value();
            } else {
                const Class& c = classes_[*f.cls];
                switch (*f.implicit) {
                    case Implicit::DefaultCtor: needed = !c.trivial_default; break;
                    case Implicit::CopyCtor: needed = !c.trivial_copy; break;
                    case Implicit::Assign: needed = !c.trivial_assign; break;
                    case Implicit::Dtor: needed = !c.trivial_dtor; break;
                    default: needed = false;
                }
            }
            if (!needed) continue;
            done[fid] = true;
            progress = true;
            err_context_ = f.context;
            guarded([&] {
                auto pre = prechecked_.find(fid);
                if (pre != prechecked_.end()) prog.functions.push_back(pre->second);
                else prog.functions.push_back(check_function(fid));
            });
            err_context_.clear();
        }
        // Globale Variablen und statische Felder
        cx_ = Ctx{};
        if (!globals_done) {
            globals_done = true;
            progress = true;
            for (const auto& name : global_order_) {
                const GlobalVar g = globals_.at(name);
                guarded([&] {
                    prog.globals.push_back(TGlobal{g.c_name, g.ty, constant_init(g.ty, g.init, g.konst, g.span)});
                });
            }
        }
        for (; classes_done < classes_.size(); ++classes_done) {
            progress = true;
            std::vector<StaticInfo> statics = classes_[classes_done].statics;
            for (const auto& st : statics) {
                guarded([&] {
                    TExprP init = st.init ? constant_init(st.ty, st.init, st.konst, st.span) : nullptr;
                    prog.globals.push_back(TGlobal{st.c_name, st.ty, init});
                });
            }
        }
    }
    for (ClassId id = 0; id < classes_.size(); ++id) prog.classes.push_back(layout(id));
    prog.class_order = class_order_;
    return prog;
}

TExprP Sema::constant_init(const Type& ty, const ast::Init* init, bool konst, Span span) {
    const ast::Expr* e = nullptr;
    if (!init || init->kind == ast::Init::None) {
        if (konst) fail("`const`-Variable muss initialisiert werden", span);
        return nullptr;
    }
    if (init->kind == ast::Init::Assign) e = init->expr.get();
    else if (init->list.size() == 1) e = init->list[0].get();
    else fail("globale Variablen brauchen einen einzelnen konstanten Wert", span);
    if (ty.is(TypeKind::Array)) fail("globale Arrays können nicht initialisiert werden", span);
    if (konst && ty.is_integer()) {
        // Konstante zur Übersetzungszeit, z. B. `static const int wert = N * Fak<N - 1>::wert;`
        bool constant = true;
        int64_t v = 0;
        try {
            v = const_value(*e);
        } catch (const CompileError& err) {
            if (err.msg().find("zu tief verschachtelt") != std::string::npos) throw;
            constant = false;
        }
        if (constant) {
            std::string text = ty.is_prim(Prim::Bool) ? (v ? "true" : "false")
                               : v < 0                ? "(" + std::to_string(v) + ")"
                                                      : std::to_string(v);
            return mk_text(TKind::Lit, text, ty);
        }
    }
    TExprP te = convert(expr(*e), ty, e->span);
    std::function<bool(const TExprP&)> is_const = [&](const TExprP& x) {
        switch (x->kind) {
            case TKind::Lit: return true;
            case TKind::Unary:
            case TKind::Cast: return is_const(x->a);
            case TKind::Binary: return is_const(x->a) && is_const(x->b);
            default: return false;
        }
    };
    if (!is_const(te)) fail("hier ist ein konstanter Ausdruck nötig", e->span);
    return te;
}

Type Sema::lower_param(const Type& t) const {
    if (t.is(TypeKind::Ref)) {
        if (t.elem().is(TypeKind::Ostream)) return Type::ostream();
        return Type::ptr(t.elem(), false);
    }
    if (t.is_class()) return Type::ptr(t, false);
    return t;
}

Type Sema::lower_ret(const Type& t) const {
    if (t.is(TypeKind::Ref)) {
        if (t.elem().is(TypeKind::Ostream)) return Type::ostream();
        return Type::ptr(t.elem(), false);
    }
    if (t.is_class()) return Type::void_();
    return t;
}

ClassLayout Sema::layout(ClassId id) const {
    const Class& c = classes_[id];
    ClassLayout l;
    l.name = c.c_name;
    l.base = c.base;
    l.owns_vptr = c.owns_vptr;
    for (const auto& f : c.fields) l.fields.emplace_back(f.c_name, f.ty);
    if (c.polymorphic) {
        std::vector<VSlot> slots;
        for (const auto& s : c.vtable) {
            VSlot v;
            v.field = s.field;
            v.ret = lower_ret(s.ret);
            if (s.ret.is_class()) v.params.push_back(Type::ptr(s.ret, false));
            for (const auto& p : s.params) v.params.push_back(lower_param(p));
            v.self_class = s.introducer;
            if (s.imp) v.imp = funcs_[*s.imp].c_name;
            slots.push_back(std::move(v));
        }
        l.vtable = std::move(slots);
    }
    if (!c.trivial_copy && c.copy_ctor) l.copy = funcs_[*c.copy_ctor].c_name;
    if (!c.trivial_assign && c.assign) l.assign = funcs_[*c.assign].c_name;
    if (!c.trivial_assign) {
        l.assign_any = l.assign;
        for (FnId m : c.methods) {
            const Func& f = funcs_[m];
            if (!f.implicit && f.name == "operator=" && f.params.size() == 1 &&
                f.params[0].ty.is(TypeKind::Ref) && f.params[0].ty.elem() == Type::class_(id)) {
                l.assign_any = f.c_name;
            }
        }
    }
    if (!c.trivial_dtor && c.dtor) {
        const Func& f = funcs_[*c.dtor];
        l.dtor = std::make_pair(f.c_name, f.self_class.value_or(id));
    }
    return l;
}

}  // namespace sema
}  // namespace cpp2c
