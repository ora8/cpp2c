// Codegenerierung: TIR → C11.
//
// Wichtigste Aufgaben neben der reinen Übersetzung:
//  * Klassen werden zu `struct`s. Die Basisklasse ist das erste Feld `_base`,
//    damit ein Zeiger auf die abgeleitete Klasse in einen Zeiger auf die Basis
//    umgewandelt werden darf.
//  * Virtuelle Methoden laufen über eine vtable (`struct K_vt`), auf die das
//    Feld `_vptr` der obersten polymorphen Klasse zeigt.
//  * Lebensdauer: Destruktoren laufen in umgekehrter Reihenfolge am Blockende
//    sowie vor `return`, `break` und `continue`; temporäre Objekte werden am
//    Ende des vollständigen Ausdrucks zerstört.

#include "codegen.hpp"

#include <cstdio>
#include <functional>
#include <utility>

namespace cpp2c {

namespace {

const char* const PRELUDE = R"(/* Erzeugt von cpp2c – nicht von Hand bearbeiten. */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define CPP_UNUSED __attribute__((unused))
#else
#define CPP_UNUSED
#endif

/* `new`: Speicher anfordern oder mit Fehlermeldung abbrechen */
static CPP_UNUSED void *cpp_new(size_t size) {
    void *p = malloc(size);
    if (!p) {
        fputs("cpp2c: kein Speicher mehr\n", stderr);
        abort();
    }
    return p;
}
)";

std::string octal(unsigned char b) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "\\%03o", b);
    return buf;
}

bool balanced(const std::string& s) {
    int depth = 0;
    for (char c : s) {
        if (c == '(') ++depth;
        if (c == ')' && --depth < 0) return false;
    }
    return depth == 0;
}

/// Entfernt ein äusseres Klammerpaar um den ganzen Ausdruck.
std::string strip_parens(const std::string& s) {
    if (s.size() >= 2 && s.front() == '(' && s.back() == ')') {
        std::string inner = s.substr(1, s.size() - 2);
        if (balanced(inner)) return inner;
    }
    return s;
}

/// Lvalue-Ausdruck → Zeiger darauf.
std::string addr(const std::string& lv) {
    if (lv.size() >= 3 && lv.compare(0, 2, "(*") == 0 && lv.back() == ')') {
        std::string inner = lv.substr(2, lv.size() - 3);
        if (balanced(inner)) return inner;
    }
    return "&" + lv;
}

bool is_ident(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return false;
    return true;
}

bool ends_with_jump(const std::vector<TStmt>& list) {
    if (list.empty()) return false;
    TSK k = list.back().kind;
    return k == TSK::Return || k == TSK::ReturnClass || k == TSK::Break || k == TSK::Continue;
}

struct LoopInfo {
    size_t depth;
    std::string cont_label;  // leer = natives `continue`
    bool cont_used = false;
};

class Gen {
public:
    explicit Gen(const TProgram& p) : p_(p) {}

    std::string run() {
        out_ = PRELUDE;
        program();
        return out_;
    }

private:
    const TProgram& p_;
    std::string out_;
    int indent_ = 0;
    int counter_ = 0;
    std::vector<std::vector<std::pair<std::string, Type>>> scopes_;  // Objekte mit Destruktor
    std::vector<LoopInfo> loops_;
    std::vector<std::pair<std::string, ClassId>> temps_;  // des laufenden vollständigen Ausdrucks
    Type ret_;
    bool has_epilogue_ = false;
    bool epilogue_used_ = false;

    void line(const std::string& s) {
        for (int i = 0; i < indent_; ++i) out_ += "    ";
        out_ += s;
        out_ += '\n';
    }

    std::string fresh(const std::string& prefix) { return prefix + std::to_string(++counter_); }

    const std::string& class_name(ClassId c) const { return p_.classes[c].name; }

    /// C-Deklaration `typ name`.
    /// C-Deklaration von `name` mit Typ `t`, z. B. `struct K *p[3]`. Zeiger und
    /// Arrays bilden den Deklarator: je ein `*` davor bzw. `[n]` dahinter. Der
    /// String wird in einem Stück aufgebaut statt über Zwischenergebnisse.
    std::string decl(const Type& t, const std::string& name) const {
        const Type* b = &t;
        size_t stars = 0;
        std::string suffix;
        while (b->kind == TypeKind::Ptr || b->kind == TypeKind::Ref || b->kind == TypeKind::Array) {
            if (b->kind == TypeKind::Array) {
                suffix += '[';
                suffix += std::to_string(b->len);
                suffix += ']';
            } else {
                ++stars;
            }
            b = b->inner.get();
        }
        std::string out;
        bool space = true;  // Leerzeichen zwischen Grundtyp und Deklarator
        switch (b->kind) {
            case TypeKind::Void: out = "void"; break;
            case TypeKind::Prim: out = prim_name(b->prim); break;
            case TypeKind::Class:
                out = "struct ";
                out += class_name(b->cls);
                break;
            case TypeKind::Ostream: out = "FILE *"; space = false; break;
            case TypeKind::NullPtr: out = "void *"; space = false; break;
            default: return "?";
        }
        bool empty = stars == 0 && name.empty() && suffix.empty();
        out.reserve(out.size() + 1 + stars + name.size() + suffix.size());
        if (space && !empty) out += ' ';
        out.append(stars, '*');
        out += name;
        out += suffix;
        return out;
    }

    std::string cty(const Type& t) const { return decl(t, ""); }

    /// Pfad von einem Objekt der Klasse `c` zu seinem `_vptr` und die Besitzerklasse.
    std::pair<std::string, ClassId> vptr_path(ClassId c) const {
        std::string path;
        ClassId k = c;
        while (!p_.classes[k].owns_vptr) {
            k = *p_.classes[k].base;
            path += "_base.";
        }
        return {path + "_vptr", k};
    }

    /// vtable eines Objekts, auf das `p` zeigt, als `struct K_vt *`.
    std::string vtable_of(const std::string& p, ClassId c) const {
        auto [path, owner] = vptr_path(c);
        if (owner == c) return p + "->" + path;
        return "((struct " + class_name(c) + "_vt *)" + p + "->" + path + ")";
    }

    // ----- Programm --------------------------------------------------------

    void program() {
        out_ += "\n/* ---- Klassen ---- */\n";
        for (const auto& c : p_.classes) {
            line("struct " + c.name + ";");
            if (c.vtable) line("struct " + c.name + "_vt;");
        }
        for (ClassId id : p_.class_order) {
            const ClassLayout& c = p_.classes[id];
            out_ += '\n';
            line("struct " + c.name + " {");
            ++indent_;
            bool empty = true;
            if (c.base) {
                line("struct " + class_name(*c.base) + " _base;");
                empty = false;
            }
            if (c.owns_vptr) {
                line("struct " + c.name + "_vt *_vptr;");
                empty = false;
            }
            for (const auto& [n, t] : c.fields) {
                line(decl(t, n) + ";");
                empty = false;
            }
            if (empty) line("char _empty;");
            --indent_;
            line("};");
            if (c.vtable) {
                out_ += '\n';
                line("struct " + c.name + "_vt {");
                ++indent_;
                for (const auto& s : *c.vtable) {
                    std::string params = "struct " + class_name(s.self_class) + " *";
                    for (const auto& t : s.params) params += ", " + cty(t);
                    line(decl(s.ret, "(*" + s.field + ")(" + params + ")") + ";");
                }
                --indent_;
                line("};");
            }
        }

        if (!p_.globals.empty()) {
            out_ += "\n/* ---- Globale und statische Variablen ---- */\n";
            for (const auto& g : p_.globals) {
                std::string d = decl(g.ty, g.c_name);
                if (g.init) line("static CPP_UNUSED " + d + " = " + expr(g.init) + ";");
                else line("static CPP_UNUSED " + d + ";");
            }
        }

        out_ += "\n/* ---- Funktionen ---- */\n";
        // Jeder Funktionskopf wird zweimal gebraucht (Prototyp und Definition),
        // aber nur einmal zusammengesetzt.
        std::vector<std::string> headers;
        headers.reserve(p_.functions.size());
        for (const auto& f : p_.functions) {
            headers.push_back(header(f));
            if (!f.is_main) line(headers.back() + ";");
        }

        bool any_poly = false;
        for (ClassId id : p_.class_order) any_poly = any_poly || p_.classes[id].vtable.has_value();
        if (any_poly) {
            out_ += "\n/* ---- vtables ---- */\n";
            for (ClassId id : p_.class_order) {
                const ClassLayout& c = p_.classes[id];
                if (!c.vtable) continue;
                std::vector<std::string> entries;
                for (const auto& s : *c.vtable)
                    if (s.imp) entries.push_back("    ." + s.field + " = " + *s.imp + ",");
                if (entries.empty()) {
                    line("static struct " + c.name + "_vt " + c.name + "_vtable;");
                    continue;
                }
                line("static struct " + c.name + "_vt " + c.name + "_vtable = {");
                for (const auto& e : entries) line(e);
                line("};");
            }
        }

        for (size_t i = 0; i < p_.functions.size(); ++i) {
            out_ += '\n';
            function(p_.functions[i], headers[i]);
        }
    }

    std::string header(const TFunction& f) const {
        std::string params;
        for (size_t i = 0; i < f.params.size(); ++i) params += (i ? ", " : "") + decl(f.params[i].second, f.params[i].first);
        if (params.empty()) params = "void";
        std::string sig = decl(f.ret, f.c_name + "(" + params + ")");
        return f.is_main ? sig : "static CPP_UNUSED " + sig;
    }

    void function(const TFunction& f, const std::string& head) {
        counter_ = 0;
        ret_ = f.ret;
        has_epilogue_ = !f.epilogue.empty();
        epilogue_used_ = false;
        line(head + " {");
        ++indent_;
        if (f.downcast_this) {
            const std::string& n = class_name(*f.downcast_this);
            line("CPP_UNUSED struct " + n + " *this = (struct " + n + " *)_self;");
        }
        scoped(f.body);
        if (has_epilogue_) {
            if (epilogue_used_) line("_epilogue:;");
            stmts(f.epilogue);
        }
        --indent_;
        line("}");
    }

    // ----- Lebensdauer -------------------------------------------------------

    std::string dtor_call(const std::string& lv, ClassId c) const {
        const auto& d = p_.classes[c].dtor;
        if (!d) return "";
        const auto& [f, sc] = *d;
        if (sc == c) return f + "(" + addr(lv) + ");";
        return f + "((struct " + class_name(sc) + " *)" + addr(lv) + ");";
    }

    void destroy(const std::string& lv, ClassId c) {
        std::string call = dtor_call(lv, c);
        if (!call.empty()) line(call);
    }

    /// Zerstört ein Objekt oder – rückwärts – alle Elemente eines Objekt-Arrays.
    void destroy_typed(const std::string& lv, const Type& ty) {
        if (ty.is_class()) return destroy(lv, ty.cls);
        if (!ty.is(TypeKind::Array) || !ty.elem().is_class()) return;
        std::string k = fresh("_k");
        std::string call = dtor_call(lv + "[" + k + "]", ty.elem().cls);
        if (!call.empty()) line("for (size_t " + k + " = " + std::to_string(ty.len) + "; " + k + "-- > 0;) " + call);
    }

    /// `for`-Schleife über alle Elemente; `body` bekommt den Elementausdruck.
    void each_element(const std::string& /*dest*/, const Type& ty, const std::function<void(const std::string&)>& body) {
        std::string i = fresh("_i");
        line("for (size_t " + i + " = 0; " + i + " < " + std::to_string(ty.len) + "; " + i + "++) {");
        ++indent_;
        body(i);
        --indent_;
        line("}");
    }

    void register_temp(const std::string& name, ClassId c) {
        if (p_.classes[c].dtor) temps_.emplace_back(name, c);
    }

    /// Ende eines vollständigen Ausdrucks: temporäre Objekte zerstören.
    void end_full_expr() {
        auto temps = std::move(temps_);
        temps_.clear();
        for (auto it = temps.rbegin(); it != temps.rend(); ++it) destroy(it->first, it->second);
    }

    /// Objekte der Blöcke ab `depth` zerstören (ohne sie zu verlassen).
    void destroy_scopes_from(size_t depth) {
        std::vector<std::pair<std::string, Type>> objs;
        for (size_t i = scopes_.size(); i-- > depth;)
            for (auto it = scopes_[i].rbegin(); it != scopes_[i].rend(); ++it) objs.push_back(*it);
        for (const auto& [o, t] : objs) destroy_typed(o, t);
    }

    void scoped(const std::vector<TStmt>& list) {
        scopes_.emplace_back();
        stmts(list);
        auto objs = std::move(scopes_.back());
        scopes_.pop_back();
        if (!ends_with_jump(list))
            for (auto it = objs.rbegin(); it != objs.rend(); ++it) destroy_typed(it->first, it->second);
    }

    /// Führt `f` aus und fängt den erzeugten Code separat ab.
    std::pair<std::string, std::string> capture(int extra, const std::function<std::string()>& f) {
        std::string saved = std::move(out_);
        out_.clear();
        indent_ += extra;
        std::string r = f();
        indent_ -= extra;
        std::string code = std::move(out_);
        out_ = std::move(saved);
        return {code, r};
    }

    // ----- Anweisungen ---------------------------------------------------

    void stmts(const std::vector<TStmt>& list) {
        for (const auto& s : list) stmt(s);
    }

    /// Bedingung auswerten; temporäre Objekte vor dem Verzweigen zerstören.
    std::string cond_value(const TExprP& e) {
        std::string c = expr(e);
        if (temps_.empty()) return c;
        std::string t = fresh("_c");
        line("bool " + t + " = " + c + ";");
        end_full_expr();
        return t;
    }

    static std::string cond_text(const std::string& c, const TExprP& e) {
        return e->kind == TKind::Assign ? c : strip_parens(c);
    }

    void stmt(const TStmt& s) {
        switch (s.kind) {
            case TSK::Expr:
                expr_stmt(s.e);
                end_full_expr();
                return;
            case TSK::Decl:
                decl_stmt(s.name, s.ty, *s.init);
                end_full_expr();
                if (s.destroy) scopes_.back().emplace_back(s.name, s.ty);
                return;
            case TSK::Init: {
                std::string d = expr(s.e);
                apply_init(d, s.ty, *s.init);
                end_full_expr();
                return;
            }
            case TSK::SetVptr: {
                std::string o = expr(s.e);
                auto [path, owner] = vptr_path(s.cls);
                const std::string& name = class_name(s.cls);
                std::string target = owner == s.cls ? "&" + name + "_vtable"
                                                    : "(struct " + class_name(owner) + "_vt *)&" + name + "_vtable";
                std::string lv;
                if (o.size() > 3 && o.compare(0, 2, "(*") == 0 && o.back() == ')' && is_ident(o.substr(2, o.size() - 3))) {
                    lv = o.substr(2, o.size() - 3) + "->" + path;
                } else {
                    lv = o + "." + path;
                }
                line(lv + " = " + target + ";");
                return;
            }
            case TSK::Destroy: destroy_typed(expr(s.e), s.e->ty); return;
            case TSK::If: {
                std::string cv = cond_value(s.e);
                line("if (" + cond_text(cv, s.e) + ") {");
                ++indent_;
                scoped(s.body);
                --indent_;
                if (s.has_else) {
                    line("} else {");
                    ++indent_;
                    scoped(s.els);
                    --indent_;
                }
                line("}");
                return;
            }
            case TSK::While: {
                auto [pre, cv] = capture(1, [&] { return cond_value(s.e); });
                if (pre.empty()) {
                    line("while (" + cond_text(cv, s.e) + ") {");
                } else {
                    line("for (;;) {");
                    out_ += pre;
                    ++indent_;
                    line("if (!(" + cv + ")) break;");
                    --indent_;
                }
                loop_body(s.body, "");
                line("}");
                return;
            }
            case TSK::DoWhile: {
                auto [pre, cv] = capture(1, [&] { return cond_value(s.e); });
                if (pre.empty()) {
                    line("do {");
                    loop_body(s.body, "");
                    line("} while (" + cond_text(cv, s.e) + ");");
                    return;
                }
                line("for (;;) {");
                std::string label = fresh("_cont");
                bool used = loop_body(s.body, label);
                ++indent_;
                if (used) line(label + ":;");
                --indent_;
                out_ += pre;
                ++indent_;
                line("if (!(" + cv + ")) break;");
                --indent_;
                line("}");
                return;
            }
            case TSK::For: for_stmt(s); return;
            case TSK::Block:
                line("{");
                ++indent_;
                scoped(s.body);
                --indent_;
                line("}");
                return;
            case TSK::Break:
            case TSK::Continue: {
                destroy_scopes_from(loops_.back().depth);
                if (s.kind == TSK::Break) {
                    line("break;");
                } else if (!loops_.back().cont_label.empty()) {
                    loops_.back().cont_used = true;
                    line("goto " + loops_.back().cont_label + ";");
                } else {
                    line("continue;");
                }
                return;
            }
            case TSK::Return: {
                bool cleanup = !temps_.empty() || has_epilogue_;
                for (const auto& sc : scopes_) cleanup = cleanup || !sc.empty();
                if (s.e) {
                    std::string val = expr(s.e);
                    if (cleanup || !temps_.empty()) {
                        std::string t = fresh("_r");
                        line(decl(ret_, t) + " = " + val + ";");
                        end_full_expr();
                        destroy_scopes_from(0);
                        line("return " + t + ";");
                    } else {
                        line("return " + val + ";");
                    }
                    return;
                }
                destroy_scopes_from(0);
                if (has_epilogue_) {
                    epilogue_used_ = true;
                    line("goto _epilogue;");
                } else {
                    line("return;");
                }
                return;
            }
            case TSK::ReturnClass:
                class_into(s.e, "(*_ret)");
                end_full_expr();
                destroy_scopes_from(0);
                line("return;");
                return;
        }
    }

    void for_stmt(const TStmt& s) {
        line("{");
        ++indent_;
        scopes_.emplace_back();
        stmts(s.init_stmts);
        std::string cpre, cv, spre, sv;
        if (s.e) {
            auto [pre, v] = capture(1, [&] { return cond_value(s.e); });
            cpre = pre;
            cv = cond_text(v, s.e);
        }
        if (s.step) {
            auto [pre, v] = capture(1, [&] {
                std::string x = expr(s.step);
                if (temps_.empty()) return x;
                line(x + ";");
                end_full_expr();
                return std::string();
            });
            spre = pre;
            sv = v;
        }
        if (cpre.empty() && spre.empty()) {
            line("for (; " + cv + "; " + strip_parens(sv) + ") {");
            loop_body(s.body, "");
            line("}");
        } else {
            line("for (;;) {");
            if (s.e) {
                out_ += cpre;
                ++indent_;
                line("if (!(" + cv + ")) break;");
                --indent_;
            }
            std::string label = fresh("_cont");
            bool used = loop_body(s.body, label);
            ++indent_;
            if (used) line(label + ":;");
            --indent_;
            out_ += spre;
            if (!sv.empty()) {
                ++indent_;
                line(strip_parens(sv) + ";");
                --indent_;
            }
            line("}");
        }
        auto objs = std::move(scopes_.back());
        scopes_.pop_back();
        for (auto it = objs.rbegin(); it != objs.rend(); ++it) destroy_typed(it->first, it->second);
        --indent_;
        line("}");
    }

    /// Schleifenrumpf; liefert, ob die `continue`-Marke benutzt wurde.
    bool loop_body(const std::vector<TStmt>& body, const std::string& cont_label) {
        loops_.push_back(LoopInfo{scopes_.size(), cont_label});
        ++indent_;
        scoped(body);
        --indent_;
        bool used = loops_.back().cont_used;
        loops_.pop_back();
        return used;
    }

    void expr_stmt(const TExprP& e) {
        std::string s = expr(e);
        bool skip = s.empty() || e->kind == TKind::Print || e->kind == TKind::Construct || e->kind == TKind::Var ||
                    e->kind == TKind::Lit || (e->ty.is_class() && !e->lvalue) ||
                    (e->kind == TKind::ClassAssign && !p_.classes[e->cls].assign);
        if (skip) return;
        bool direct = e->kind == TKind::Call || e->kind == TKind::VCall || e->kind == TKind::Assign ||
                      e->kind == TKind::Postfix || (e->kind == TKind::Unary && (e->s == "++" || e->s == "--")) ||
                      e->ty.is_void();
        if (direct) line(strip_parens(s) + ";");
        else line("(void)" + s + ";");
    }

    void decl_stmt(const std::string& name, const Type& ty, const VarInit& init) {
        std::string d = decl(ty, name);
        if (ty.is_class() || (ty.is(TypeKind::Array) && init.kind == VIK::Expr)) {
            line(d + ";");
            apply_init(name, ty, init);
        } else if (init.kind == VIK::Expr) {
            line(d + " = " + expr(init.e) + ";");
        } else if (ty.is(TypeKind::Array) && init.kind == VIK::Array) {
            std::string vals;
            for (size_t i = 0; i < init.items.size(); ++i) vals += (i ? ", " : "") + expr(init.items[i]);
            line(d + " = {" + vals + "};");
        } else if (init.kind == VIK::Zero) {
            if (ty.is(TypeKind::Array)) line(d + " = {0};");
            else if (ty.is(TypeKind::Ptr)) line(d + " = NULL;");
            else line(d + " = 0;");
        } else {
            line(d + ";");
            apply_init(name, ty, init);
        }
    }

    /// Initialisiert das Objekt `dest` (C-Lvalue).
    void apply_init(const std::string& dest, const Type& ty, const VarInit& init) {
        switch (init.kind) {
            case VIK::None: return;
            case VIK::Expr:
                if (ty.is_class()) {
                    class_into(init.e, dest);
                } else if (ty.is(TypeKind::Array) && ty.elem().is_class() && p_.classes[ty.elem().cls].copy) {
                    std::string src = expr(init.e);
                    const std::string& f = *p_.classes[ty.elem().cls].copy;
                    each_element(dest, ty, [&](const std::string& i) {
                        line(f + "(&" + dest + "[" + i + "], &" + src + "[" + i + "]);");
                    });
                } else if (ty.is(TypeKind::Array)) {
                    line("memcpy(" + dest + ", " + expr(init.e) + ", sizeof(" + dest + "));");
                } else {
                    line(dest + " = " + expr(init.e) + ";");
                }
                return;
            case VIK::AssignFrom: {
                std::string src = expr(init.e);
                if (ty.is(TypeKind::Array) && ty.elem().is_class() && p_.classes[ty.elem().cls].assign_any) {
                    const std::string& f = *p_.classes[ty.elem().cls].assign_any;
                    each_element(dest, ty, [&](const std::string& i) {
                        line(f + "(&" + dest + "[" + i + "], &" + src + "[" + i + "]);");
                    });
                } else if (ty.is(TypeKind::Array)) {
                    line("memcpy(" + dest + ", " + src + ", sizeof(" + dest + "));");
                } else {
                    line(dest + " = " + src + ";");
                }
                return;
            }
            case VIK::Each:
                each_element(dest, ty, [&](const std::string& i) { apply_init(dest + "[" + i + "]", ty.elem(), *init.seq[0]); });
                return;
            case VIK::Elements:
                for (size_t k = 0; k < init.seq.size(); ++k) apply_init(dest + "[" + std::to_string(k) + "]", ty.elem(), *init.seq[k]);
                return;
            case VIK::Ctor: {
                std::string a = addr(dest);
                for (const auto& s : args(init.args)) a += ", " + s;
                line(init.func + "(" + a + ");");
                return;
            }
            case VIK::Aggregate:
                for (const auto& f : init.fields) apply_init(dest + "." + f.path, f.ty, *f.init);
                return;
            case VIK::Zero:
                if (ty.is_class()) line("memset(" + addr(dest) + ", 0, sizeof(" + dest + "));");
                else if (ty.is(TypeKind::Array)) line("memset(" + dest + ", 0, sizeof(" + dest + "));");
                else if (ty.is(TypeKind::Ptr)) line(dest + " = NULL;");
                else line(dest + " = 0;");
                return;
            case VIK::Array:
                if (ty.is(TypeKind::Array) && init.items.size() < ty.len) {
                    line("memset(" + dest + ", 0, sizeof(" + dest + "));");
                }
                for (size_t i = 0; i < init.items.size(); ++i) {
                    line(dest + "[" + std::to_string(i) + "] = " + expr(init.items[i]) + ";");
                }
                return;
            case VIK::Seq:
                for (const auto& i : init.seq) apply_init(dest, ty, *i);
                return;
        }
    }

    /// Konstruiert ein Klassenobjekt in `dest` aus `e` – an Ort und Stelle bei
    /// temporären Werten, sonst mit dem Kopierkonstruktor.
    void class_into(const TExprP& e, const std::string& dest) {
        if (e->kind == TKind::Cond && !e->lvalue) {
            // `c ? a : b` mit Objekten: den gewählten Zweig direkt am Ziel bauen
            std::string cv = expr(e->a);
            line("if (" + strip_parens(cv) + ") {");
            for (const TExprP& branch : {e->b, e->c}) {
                if (branch == e->c) line("} else {");
                ++indent_;
                size_t mark = temps_.size();
                class_into(branch, dest);
                std::vector<std::pair<std::string, ClassId>> t(temps_.begin() + static_cast<long>(mark), temps_.end());
                temps_.resize(mark);
                for (auto it = t.rbegin(); it != t.rend(); ++it) destroy(it->first, it->second);
                --indent_;
            }
            line("}");
            return;
        }
        if (e->kind == TKind::Construct) {
            apply_init(dest, Type::class_(e->cls), *e->init);
            return;
        }
        if ((e->kind == TKind::Call || e->kind == TKind::VCall) && e->flag) {
            line(call(e, addr(dest)) + ";");
            return;
        }
        ClassId c = e->ty.cls;
        std::string src = class_lvalue(e);
        const auto& copy = p_.classes[c].copy;
        if (!copy) line(dest + " = " + src + ";");
        else line(*copy + "(" + addr(dest) + ", " + addr(src) + ");");
    }

    /// Lvalue eines Klassenausdrucks; temporäre Werte werden angelegt.
    std::string class_lvalue(const TExprP& e) {
        if (e->lvalue) return expr(e);
        std::string t = fresh("_t");
        line(decl(e->ty, t) + ";");
        class_into(e, t);
        register_temp(t, e->ty.cls);
        return t;
    }

    std::vector<std::string> args(const std::vector<TArg>& list) {
        std::vector<std::string> out;
        for (const auto& a : list) {
            switch (a.kind) {
                case ArgK::Val: out.push_back(expr(a.e)); break;
                case ArgK::ClassVal: {
                    std::string t = fresh("_t");
                    line(decl(Type::class_(a.cls), t) + ";");
                    class_into(a.e, t);
                    register_temp(t, a.cls);
                    out.push_back("&" + t);
                    break;
                }
                case ArgK::Ref: out.push_back(addr(a.e->ty.is_class() ? class_lvalue(a.e) : expr(a.e))); break;
                case ArgK::RefTemp: {
                    std::string v = expr(a.e);
                    std::string t = fresh("_t");
                    line(decl(a.ty, t) + " = " + v + ";");
                    out.push_back("&" + t);
                    break;
                }
            }
        }
        return out;
    }

    /// Aufruf als C-Ausdruck; `ret` = Zieladresse bei Klassenrückgabe.
    std::string call(const TExprP& e, const std::string& ret) {
        std::vector<std::string> parts;
        std::string fn;
        if (e->kind == TKind::Call) {
            if (e->a) parts.push_back(expr(e->a));
            fn = e->s;
        } else {
            std::string p = expr(e->a);
            if (!is_ident(p)) {
                std::string t = fresh("_o");
                line(decl(e->a->ty, t) + " = " + p + ";");
                p = t;
            }
            parts.push_back(e->cls2 == e->cls ? p : "(struct " + class_name(e->cls2) + " *)" + p);
            fn = vtable_of(p, e->cls) + "->" + e->s;
        }
        if (!ret.empty()) parts.push_back(ret);
        for (auto& s : args(e->args)) parts.push_back(std::move(s));
        std::string joined;
        for (size_t i = 0; i < parts.size(); ++i) joined += (i ? ", " : "") + parts[i];
        return fn + "(" + joined + ")";
    }

    // ----- Ausdrücke -------------------------------------------------------

    std::string expr(const TExprP& e) {
        switch (e->kind) {
            case TKind::Lit:
            case TKind::Var: return e->s;
            case TKind::Deref:
                if (e->a->kind == TKind::AddrOf) return expr(e->a->a);
                return "(*" + expr(e->a) + ")";
            case TKind::AddrOf:
                if (e->a->kind == TKind::Deref) return expr(e->a->a);
                return addr(e->a->ty.is_class() ? class_lvalue(e->a) : expr(e->a));
            case TKind::Field: {
                const TExprP& obj = e->a;
                if (obj->kind == TKind::Deref && obj->a->kind != TKind::AddrOf) {
                    std::string s = expr(obj->a);
                    bool simple = is_ident(s) || (s.size() >= 2 && s.front() == '(' && s.back() == ')' &&
                                                  balanced(s.substr(1, s.size() - 2)));
                    return (simple ? s : "(" + s + ")") + "->" + e->s;
                }
                return class_lvalue(obj) + "." + e->s;
            }
            case TKind::Index: {
                std::string a = expr(e->a);
                std::string i = expr(e->b);
                return a + "[" + strip_parens(i) + "]";
            }
            case TKind::Unary: return "(" + e->s + expr(e->a) + ")";
            case TKind::Postfix: return "(" + expr(e->a) + e->s + ")";
            case TKind::Binary: {
                std::string a = expr(e->a);
                std::string b = expr(e->b);
                return "(" + a + " " + e->s + " " + b + ")";
            }
            case TKind::Logical: return logical(e);
            case TKind::Assign: {
                std::string l = expr(e->a);
                std::string r = expr(e->b);
                return "(" + l + " " + e->s + "= " + strip_parens(r) + ")";
            }
            case TKind::Cond: return conditional(e);
            case TKind::Cast: {
                std::string s = expr(e->a);
                return "((" + cty(e->ty) + ")" + s + ")";
            }
            case TKind::Construct: return class_lvalue(e);
            case TKind::Call:
            case TKind::VCall:
                if (e->flag) return class_lvalue(e);
                return call(e, "");
            case TKind::New: {
                std::string t = fresh("_n");
                const Type& ty = e->ty.elem();
                line(decl(e->ty, t) + " = cpp_new(sizeof(" + cty(ty) + "));");
                apply_init("(*" + t + ")", ty, *e->init);
                return t;
            }
            case TKind::Delete: return delete_expr(e);
            case TKind::Comma: {
                // linker Teil als eigene Anweisung (C wertet `a, b` ebenso der Reihe nach aus)
                std::string a = expr(e->a);
                bool effect = e->a->kind == TKind::Call || e->a->kind == TKind::VCall || e->a->kind == TKind::Assign ||
                              e->a->kind == TKind::Postfix || e->a->kind == TKind::Comma ||
                              e->a->kind == TKind::Logical || e->a->kind == TKind::Cond ||
                              (e->a->kind == TKind::Unary && (e->a->s == "++" || e->a->s == "--")) ||
                              (e->a->kind == TKind::ClassAssign && p_.classes[e->a->cls].assign);
                if (effect && !a.empty()) {
                    if (e->a->ty.is_void() || e->a->kind == TKind::Call || e->a->kind == TKind::VCall ||
                        e->a->kind == TKind::Assign) {
                        line(strip_parens(a) + ";");
                    } else {
                        line("(void)" + a + ";");
                    }
                }
                return expr(e->b);
            }
            case TKind::Print: return print(e);
            case TKind::ClassAssign: {
                std::string d = class_lvalue(e->a);
                std::string s = class_lvalue(e->b);
                const auto& f = p_.classes[e->cls].assign;
                if (f) return "(*" + *f + "(" + addr(d) + ", " + addr(s) + "))";
                line(d + " = " + s + ";");
                return d;
            }
        }
        return "?";
    }

    std::string logical(const TExprP& e) {
        std::string a = expr(e->a);
        size_t mark = temps_.size();
        auto [pre, b] = capture(1, [&] { return expr(e->b); });
        std::vector<std::pair<std::string, ClassId>> new_temps(temps_.begin() + static_cast<long>(mark), temps_.end());
        temps_.resize(mark);
        const char* op = e->flag ? "&&" : "||";
        if (pre.empty() && new_temps.empty()) return "(" + a + " " + op + " " + b + ")";
        std::string t = fresh("_t");
        line("bool " + t + " = " + a + ";");
        line(std::string("if (") + (e->flag ? "" : "!") + t + ") {");
        out_ += pre;
        ++indent_;
        line(t + " = " + b + ";");
        for (auto it = new_temps.rbegin(); it != new_temps.rend(); ++it) destroy(it->first, it->second);
        --indent_;
        line("}");
        return t;
    }

    std::string conditional(const TExprP& e) {
        if (e->ty.is_class() && !e->lvalue) return class_lvalue(e);
        std::string cv = expr(e->a);
        size_t mark = temps_.size();
        auto split = [&] {
            std::vector<std::pair<std::string, ClassId>> t(temps_.begin() + static_cast<long>(mark), temps_.end());
            temps_.resize(mark);
            return t;
        };
        auto [pa, av] = capture(1, [&] { return expr(e->b); });
        auto ta = split();
        auto [pb, bv] = capture(1, [&] { return expr(e->c); });
        auto tb = split();
        if (e->ty.is_class()) {
            // Lvalue-Ergebnis: über Zeiger auswählen
            if (pa.empty() && pb.empty() && ta.empty() && tb.empty()) {
                return "(*(" + cv + " ? " + addr(av) + " : " + addr(bv) + "))";
            }
            std::string p = fresh("_p");
            line(decl(Type::ptr(e->ty, false), p) + ";");
            line("if (" + strip_parens(cv) + ") {");
            out_ += pa;
            ++indent_;
            line(p + " = " + addr(av) + ";");
            --indent_;
            line("} else {");
            out_ += pb;
            ++indent_;
            line(p + " = " + addr(bv) + ";");
            --indent_;
            line("}");
            temps_.insert(temps_.end(), ta.begin(), ta.end());
            temps_.insert(temps_.end(), tb.begin(), tb.end());
            return "(*" + p + ")";
        }
        if (pa.empty() && pb.empty() && ta.empty() && tb.empty()) return "(" + cv + " ? " + av + " : " + bv + ")";
        std::string t = e->ty.is_void() ? "" : fresh("_t");
        if (!t.empty()) line(decl(e->ty, t) + ";");
        line("if (" + strip_parens(cv) + ") {");
        auto branch = [&](const std::string& pre, const std::string& v,
                          const std::vector<std::pair<std::string, ClassId>>& temps) {
            out_ += pre;
            ++indent_;
            if (!t.empty()) line(t + " = " + v + ";");
            else if (!v.empty()) line(v + ";");
            for (auto it = temps.rbegin(); it != temps.rend(); ++it) destroy(it->first, it->second);
            --indent_;
        };
        branch(pa, av, ta);
        line("} else {");
        branch(pb, bv, tb);
        line("}");
        return t;
    }

    std::string delete_expr(const TExprP& e) {
        std::string p = expr(e->a);
        std::string t = fresh("_d");
        line(decl(e->a->ty, t) + " = " + p + ";");
        line("if (" + t + ") {");
        ++indent_;
        if (e->del == DeleteK::Dtor) {
            if (e->a->ty.elem() == Type::class_(e->cls2)) line(e->s + "(" + t + ");");
            else line(e->s + "((struct " + class_name(e->cls2) + " *)" + t + ");");
        } else if (e->del == DeleteK::Virtual) {
            std::string self = e->cls2 == e->cls ? t : "(struct " + class_name(e->cls2) + " *)" + t;
            line(vtable_of(t, e->cls) + "->" + e->s + "(" + self + ");");
        }
        line("free(" + t + ");");
        --indent_;
        line("}");
        return "";
    }

    std::string print(const TExprP& e) {
        std::string s = expr(e->a);
        // Ergebnis eines benutzerdefinierten `operator<<` nur einmal auswerten
        if (!is_ident(s)) {
            std::string t = fresh("_s");
            line("FILE *" + t + " = " + s + ";");
            s = t;
        }
        switch (e->print) {
            case PrintK::Fmt: {
                std::string v = expr(e->b);
                if (e->s == "%p") v = "(void *)" + v;
                line("fprintf(" + s + ", \"" + e->s + "\", " + strip_parens(v) + ");");
                break;
            }
            case PrintK::Str: line("fputs(" + c_string(e->s) + ", " + s + ");"); break;
            case PrintK::Endl:
                line("fputc('\\n', " + s + ");");
                line("fflush(" + s + ");");
                break;
        }
        return s;
    }
};

}  // namespace

std::string c_string(const std::string& bytes) {
    std::string out = "\"";
    unsigned char prev = 0;
    for (unsigned char b : bytes) {
        if (b == '"') out += "\\\"";
        else if (b == '\\') out += "\\\\";
        else if (b == '?' && prev == '?') out += "\\?";  // `??x` wären Trigraphen
        else if (b == '\n') out += "\\n";
        else if (b == '\t') out += "\\t";
        else if ((b >= 0x20 && b <= 0x7e) || b >= 0x80) out += static_cast<char>(b);
        else out += octal(b);
        prev = b;
    }
    return out + "\"";
}

std::string c_char(unsigned char b) {
    switch (b) {
        case '\'': return "'\\''";
        case '\\': return "'\\\\'";
        case '\n': return "'\\n'";
        case '\t': return "'\\t'";
        default:
            if (b >= 0x20 && b <= 0x7e) return std::string("'") + static_cast<char>(b) + "'";
            return "'" + octal(b) + "'";
    }
}

std::string generate(const TProgram& program) { return Gen(program).run(); }

}  // namespace cpp2c
