// Wie ein echter C++-Parser muss dieser wissen, welche Bezeichner Klassen
// sind, um Deklarationen (`Punkt p(1, 2);`) von Ausdrücken zu unterscheiden.
// Klassennamen werden deshalb schon beim Lesen von `class X` registriert.
// Das Präfix `std::` wird vor dem Parsen entfernt.

#include "parser.hpp"

#include "preprocessor.hpp"

#include <map>
#include <set>
#include <unordered_set>
#include <utility>

namespace cpp2c {

using namespace ast;

const char* ast::binop_symbol(BinOp op) {
    switch (op) {
        case BinOp::Mul: return "*";
        case BinOp::Div: return "/";
        case BinOp::Rem: return "%";
        case BinOp::Add: return "+";
        case BinOp::Sub: return "-";
        case BinOp::Shl: return "<<";
        case BinOp::Shr: return ">>";
        case BinOp::Lt: return "<";
        case BinOp::Le: return "<=";
        case BinOp::Gt: return ">";
        case BinOp::Ge: return ">=";
        case BinOp::Eq: return "==";
        case BinOp::Ne: return "!=";
        case BinOp::BitAnd: return "&";
        case BinOp::BitXor: return "^";
        case BinOp::BitOr: return "|";
        case BinOp::And: return "&&";
        case BinOp::Or: return "||";
    }
    return "?";
}

bool ast::is_comparison(BinOp op) {
    return op == BinOp::Lt || op == BinOp::Le || op == BinOp::Gt || op == BinOp::Ge ||
           op == BinOp::Eq || op == BinOp::Ne;
}

namespace {

bool binop_of(const Token& t, BinOp& op, int& prec) {
    if (t.kind != TokKind::P) return false;
    switch (t.p) {
        case P::OrOr: op = BinOp::Or; prec = 1; return true;
        case P::AndAnd: op = BinOp::And; prec = 2; return true;
        case P::Pipe: op = BinOp::BitOr; prec = 3; return true;
        case P::Caret: op = BinOp::BitXor; prec = 4; return true;
        case P::Amp: op = BinOp::BitAnd; prec = 5; return true;
        case P::EqEq: op = BinOp::Eq; prec = 6; return true;
        case P::Ne: op = BinOp::Ne; prec = 6; return true;
        case P::Lt: op = BinOp::Lt; prec = 7; return true;
        case P::Le: op = BinOp::Le; prec = 7; return true;
        case P::Gt: op = BinOp::Gt; prec = 7; return true;
        case P::Ge: op = BinOp::Ge; prec = 7; return true;
        case P::Shl: op = BinOp::Shl; prec = 8; return true;
        case P::Shr: op = BinOp::Shr; prec = 8; return true;
        case P::Plus: op = BinOp::Add; prec = 9; return true;
        case P::Minus: op = BinOp::Sub; prec = 9; return true;
        case P::Star: op = BinOp::Mul; prec = 10; return true;
        case P::Slash: op = BinOp::Div; prec = 10; return true;
        case P::Percent: op = BinOp::Rem; prec = 10; return true;
        default: return false;
    }
}

/// `=` → has_op = false; `op=` → has_op = true und op.
bool assign_op_of(const Token& t, bool& has_op, BinOp& op) {
    if (t.kind != TokKind::P) return false;
    has_op = true;
    switch (t.p) {
        case P::Assign: has_op = false; return true;
        case P::PlusEq: op = BinOp::Add; return true;
        case P::MinusEq: op = BinOp::Sub; return true;
        case P::StarEq: op = BinOp::Mul; return true;
        case P::SlashEq: op = BinOp::Div; return true;
        case P::PercentEq: op = BinOp::Rem; return true;
        case P::AmpEq: op = BinOp::BitAnd; return true;
        case P::PipeEq: op = BinOp::BitOr; return true;
        case P::CaretEq: op = BinOp::BitXor; return true;
        case P::ShlEq: op = BinOp::Shl; return true;
        case P::ShrEq: op = BinOp::Shr; return true;
        default: return false;
    }
}

bool is_type_keyword(const Token& t) {
    if (t.kind != TokKind::Kw) return false;
    switch (t.kw) {
        case Kw::Void:
        case Kw::Bool:
        case Kw::Char:
        case Kw::Short:
        case Kw::Int:
        case Kw::Long:
        case Kw::Unsigned:
        case Kw::Signed:
        case Kw::Float:
        case Kw::Double: return true;
        default: return false;
    }
}

ExprP mk(EK kind, Span span) {
    auto e = make_arena_unique<Expr>();
    e->kind = kind;
    e->span = span;
    return e;
}

struct Specifiers {
    bool is_static = false;
    bool is_virtual = false;
};

class Parser {
public:
    explicit Parser(std::vector<Token> tokens) : toks_(std::move(tokens)) {}

    /// Parst das ganze Programm. Fehler werden gesammelt (siehe `diagnostics()`);
    /// nach einem Fehler geht es an der nächsten sicheren Stelle weiter.
    Program program() {
        Program prog;
        try {
            while (peek().kind != TokKind::Eof) {
                if (eat(P::Semi)) continue;
                attempt([&] { top_item(prog); });
            }
        } catch (const Stop&) {
        } catch (const Diagnostics::LimitReached&) {
        }
        return prog;
    }

    const Diagnostics& diagnostics() const { return diag_; }

private:
    void top_item(Program& prog) {
        if (eat_kw(Kw::Using)) {
            if (!eat_kw(Kw::Namespace)) error("nur `using namespace std;` wird unterstützt");
            std::string n = ident();
            if (n != "std") error("nur der Namensraum `std` ist bekannt");
            expect(P::Semi);
            return;
        }
        if (peek().is_kw(Kw::Template)) {
            prog.items.push_back(template_decl());
            return;
        }
        if (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct)) {
            Item it;
            it.kind = IK::Class;
            it.span = span();
            it.cls = class_decl();
            prog.items.push_back(std::move(it));
            return;
        }
        prog.items.push_back(top_decl());
    }

    // ----- Fehlererholung --------------------------------------------------

    /// Abbruch des Parsens (Fehler am Dateiende: es gibt nichts mehr zu retten).
    struct Stop {};

    Diagnostics diag_;

    /// Führt `f` aus. Bei einem Fehler wird er gesammelt, der Parser-Zustand
    /// zurückgesetzt und bis zur nächsten sicheren Stelle übersprungen.
    template <class F>
    void attempt(F f) {
        const size_t start = pos_;
        const size_t tparams = tparams_.size();
        const int no_gt = no_gt_;
        try {
            f();
        } catch (const CompileError& e) {
            diag_.add(e);
            tparams_.resize(tparams);
            no_gt_ = no_gt;
            if (peek().kind == TokKind::Eof) throw Stop{};
            recover(start);
        }
    }

    /// Überspringt den Rest des fehlerhaften Konstrukts: bis hinter das nächste
    /// `;` bzw. bis hinter einen vollständigen `{…}`-Block auf gleicher Ebene,
    /// oder bis vor die `}`, die den umgebenden Block schliesst.
    ///
    /// Ausnahme: Hat das Konstrukt schon Tokens verbraucht und steht der Fehler
    /// am Anfang einer Zeile (typisch: vergessenes `;`), geht es gleich dort weiter –
    /// ausser bei `else`, mit dem keine Anweisung beginnen kann: Der `else`-Zweig
    /// gehört zum fehlerhaften `if` und wird mit übersprungen.
    void recover(size_t start) {
        if (pos_ > start && peek().bol && !peek().is_kw(Kw::Else)) return;
        if (pos_ == start) bump();  // Fortschritt erzwingen
        int parens = 0, braces = 0;
        while (peek().kind != TokKind::Eof) {
            const Token& t = peek();
            if (t.is_p(P::LParen) || t.is_p(P::LBracket)) {
                ++parens;
            } else if (t.is_p(P::RParen) || t.is_p(P::RBracket)) {
                if (parens > 0) --parens;
            } else if (t.is_p(P::LBrace)) {
                ++braces;
            } else if (t.is_p(P::RBrace)) {
                if (braces == 0) return;  // schliesst den umgebenden Block
                bump();
                if (--braces == 0 && parens == 0) {
                    eat(P::Semi);
                    return;
                }
                continue;
            } else if (t.is_p(P::Semi) && parens == 0 && braces == 0) {
                bump();
                return;
            }
            bump();
        }
    }

    std::vector<Token> toks_;
    size_t pos_ = 0;
    // Hash-Mengen: Bei grossen Dateien mit tausenden Klassen ist die Suche sonst teuer
    // (jeder Bezeichner wird nachgeschlagen). Die Reihenfolge wird nirgends gebraucht.
    // Transparente Hash-Funktion: Suche direkt mit dem string_view eines Tokens,
    // ohne einen temporären std::string anzulegen.
    struct NameHash {
        using is_transparent = void;
        size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
    };
    using NameSet = std::unordered_set<std::string, NameHash, std::equal_to<>>;
    NameSet classes_;                         // qualifizierte Namen, z. B. `Aussen::Innen`
    /// Letzter Teil aller je eingetragenen Klassennamen (`Innen` für `Aussen::Innen`).
    /// Nur ein Vorfilter für lookup_class: wird nie verkleinert, enthält also höchstens zu viel.
    NameSet simple_class_names_;
    static std::string_view last_part(std::string_view q) {
        size_t p = q.rfind("::");
        return p == std::string_view::npos ? q : q.substr(p + 2);
    }
    std::vector<std::string> class_scope_;    // umschliessende Klassen beim Parsen
    NameSet class_templates_, fn_templates_, member_templates_;

    bool is_template_name(std::string_view n) const { return fn_templates_.count(n) || member_templates_.count(n); }

    /// `<` nach einem Funktionsnamen: Template-Argumente, wenn danach `(` folgt.
    bool targs_follow() const {
        if (!at(P::Lt)) return false;
        size_t k = skip_angles(0);
        return k && peek(k).is_p(P::LParen);
    }
    std::vector<std::map<std::string, bool, std::less<>>> tparams_;  // Name → ist Typparameter
    int no_gt_ = 0;  // > 0: `>` beendet Template-Argumente statt zu vergleichen

    /// Macht einen Namen für die Dauer eines Blocks zum Klassennamen
    /// (eingespeister Klassenname `K` im Rumpf von `template<...> class K`).
    struct Inject {
        NameSet& set;
        std::string name;
        bool added;
        Inject(NameSet& s, std::string n, NameSet* simple = nullptr)
            : set(s), name(std::move(n)), added(s.insert(name).second) {
            if (simple) simple->emplace(last_part(name));
        }
        ~Inject() {
            if (added) set.erase(name);
        }
    };

    bool tparam_kind(const Token& t, bool& is_type) const {
        if (!t.is_ident()) return false;
        for (auto it = tparams_.rbegin(); it != tparams_.rend(); ++it) {
            auto f = it->find(t.text);
            if (f != it->end()) {
                is_type = f->second;
                return true;
            }
        }
        return false;
    }
    bool is_type_param(const Token& t) const {
        bool ty = false;
        return tparam_kind(t, ty) && ty;
    }
    bool is_class_template(const Token& t) const { return t.is_ident() && class_templates_.count(t.text) > 0; }

    /// `peek(i)` ist `<`: Position direkt nach dem passenden `>` (0, falls keine Template-Argumente).
    size_t skip_angles(size_t i) const {
        int depth = 0, paren = 0;
        for (size_t k = i;; ++k) {
            const Token& t = peek(k);
            if (t.kind == TokKind::Eof) return 0;
            if (t.is_p(P::LParen)) {
                ++paren;
            } else if (t.is_p(P::RParen)) {
                if (paren-- == 0) return 0;
            } else if (paren == 0) {
                if (t.is_p(P::Lt)) ++depth;
                else if (t.is_p(P::Gt) && --depth == 0) return k + 1;
                else if (t.is_p(P::Shr) && (depth -= 2) <= 0) return depth == 0 ? k + 1 : 0;
                else if (t.is_p(P::Semi) || t.is_p(P::LBrace) || t.is_p(P::RBrace)) return 0;
            }
        }
    }

    /// Schliessendes `>` von Template-Argumenten; `>>` wird dabei geteilt.
    bool close_angle() {
        if (eat(P::Gt)) return true;
        if (at(P::Shr)) {
            Token& t = toks_[pos_];
            t.p = P::Gt;
            t.raw = ">";
            t.span.col += 1;
            return true;
        }
        return false;
    }

    bool looks_like_type() const {
        const Token& t = peek();
        if (is_class_template(t) && peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            return !(k && peek(k).is_p(P::ColonColon));  // `K<4>::wert` ist ein Wert
        }
        return is_type_keyword(t) || t.is_kw(Kw::Const) || is_class(t) || is_type_param(t) || t.is_ident("ostream");
    }

    std::vector<TemplateArg> template_args() {
        expect(P::Lt);
        std::vector<TemplateArg> out;
        if (close_angle()) return out;
        for (;;) {
            TemplateArg a;
            if (looks_like_type()) {
                a.is_type = true;
                a.type = cast_type();
            } else {
                a.is_type = false;
                ++no_gt_;
                a.value = share(cond());
                --no_gt_;
            }
            a.pack_expand = eat(P::Ellipsis);
            out.push_back(std::move(a));
            if (close_angle()) return out;
            expect(P::Comma);
        }
    }

    /// Parameter eines Template-Kopfs nach `template <` (Gültigkeitsbereich schon angelegt).
    /// Liefert `true` bei `template <>`.
    bool template_params(std::vector<TemplateParam>& params) {
        bool explicit_spec = close_angle();  // `template<>`
        while (!explicit_spec) {
            TemplateParam p;
            p.span = span();
            if (eat_kw(Kw::Typename) || eat_kw(Kw::Class)) {
                p.is_pack = eat(P::Ellipsis);
                p.is_type = true;
                p.name = ident();
                tparams_.back()[p.name] = true;
                if (eat(P::Assign)) {
                    TemplateArg d;
                    d.type = cast_type();
                    p.def = d;
                }
            } else {
                AType bt = base_type(false).first;
                if (bt.kind != AType::PrimT || is_floating(bt.prim)) {
                    fail("Wert-Template-Parameter müssen ganzzahlig sein", p.span);
                }
                p.is_type = false;
                p.value_type = bt;
                p.is_pack = eat(P::Ellipsis);
                p.name = ident();
                tparams_.back()[p.name] = false;
                if (eat(P::Assign)) {
                    TemplateArg d;
                    d.is_type = false;
                    ++no_gt_;
                    d.value = share(cond());
                    --no_gt_;
                    p.def = d;
                }
            }
            for (const auto& q : params)
                if (q.name == p.name) fail("Template-Parameter `" + p.name + "` ist doppelt", p.span);
            if (!params.empty() && params.back().is_pack) fail("ein Parameterpack muss der letzte Template-Parameter sein", p.span);
            if (p.is_pack && p.def) fail("ein Parameterpack kann keinen Standardwert haben", p.span);
            params.push_back(std::move(p));
            if (close_angle()) break;
            expect(P::Comma);
        }
        return explicit_spec;
    }

    Item template_decl() {
        Span sp = span();
        bump();  // template
        expect(P::Lt);
        std::vector<TemplateParam> params;
        tparams_.emplace_back();
        bool explicit_spec = template_params(params);
        // zweiter Kopf: Member-Template ausserhalb der Klasse
        std::vector<TemplateParam> inner;
        bool nested = false;
        if (peek().is_kw(Kw::Template)) {
            bump();
            expect(P::Lt);
            tparams_.emplace_back();
            if (template_params(inner)) error("explizite Spezialisierungen von Member-Templates werden nicht unterstützt");
            nested = true;
        }

        Item it;
        if (nested && (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct))) {
            error("Member-Klassentemplates (verschachtelte Klassen) werden nicht unterstützt");
        }
        if (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct)) {
            it.kind = IK::Class;
            it.span = span();
            it.cls = class_decl(true);
            if (explicit_spec && !it.cls.has_spec_args) {
                fail("`template <>` leitet explizite Spezialisierungen ein und braucht Argumente, z. B. `struct " +
                         it.cls.name + "<int>`",
                     sp);
            }
            if (it.cls.forward && it.cls.has_spec_args) fail("Vorwärtsdeklarationen von Spezialisierungen werden nicht unterstützt", sp);
        } else {
            if (peek().is_kw(Kw::Template)) error("mehr als zwei `template`-Köpfe werden nicht unterstützt");
            it = top_decl(true);
            if (it.kind == IK::Globals) fail("Variablentemplates werden nicht unterstützt", sp);
        }
        if (nested) {
            tparams_.pop_back();
            if (it.kind != IK::OutOfLine) fail("zwei `template`-Köpfe gibt es nur bei Member-Templates ausserhalb der Klasse", sp);
            it.member_tparams = std::move(inner);
        }
        tparams_.pop_back();
        it.is_template = true;
        it.tparams = std::move(params);
        return it;
    }

    // ----- Hilfsfunktionen ---------------------------------------------------

    const Token& peek(size_t n = 0) const {
        size_t i = pos_ + n;
        return i < toks_.size() ? toks_[i] : toks_.back();
    }
    Span span() const { return peek().span; }
    /// Liefert das aktuelle Token und rückt weiter. Eine Referenz statt einer
    /// Kopie: `toks_` wird während des Parsens nie vergrössert (nur close_angle
    /// ändert ein Token an Ort und Stelle), die Referenz bleibt also gültig.
    const Token& bump() {
        const Token& t = toks_[pos_];
        if (pos_ + 1 < toks_.size()) ++pos_;
        return t;
    }
    bool at(P p) const { return peek().is_p(p); }
    bool eat(P p) {
        if (!at(p)) return false;
        bump();
        return true;
    }
    bool eat_kw(Kw k) {
        if (!peek().is_kw(k)) return false;
        bump();
        return true;
    }
    [[noreturn]] void error(const std::string& msg) const { fail(msg, span()); }
    Span expect(P p) {
        if (!at(p)) error(std::string("`") + p_symbol(p) + "` erwartet, gefunden " + peek().describe());
        return bump().span;
    }
    std::string ident() {
        if (!peek().is_ident()) error("Bezeichner erwartet, gefunden " + peek().describe());
        return std::string(bump().text);
    }
    /// Einfacher Name → qualifizierter Klassenname (innerste umschliessende Klasse zuerst).
    std::optional<std::string> lookup_class(std::string_view n) const {
        // Vorfilter: Heisst keine Klasse (auch keine verschachtelte) so, ist `n` kein
        // Klassenname – ohne `Klasse::n` für jede umschliessende Klasse zusammenzusetzen.
        if (!simple_class_names_.count(n)) return std::nullopt;
        for (auto it = class_scope_.rbegin(); it != class_scope_.rend(); ++it) {
            std::string q = *it + "::";
            q += n;
            if (classes_.count(q)) return q;
        }
        if (classes_.count(n)) return std::string(n);
        return std::nullopt;
    }

    bool is_class(const Token& t) const { return t.is_ident() && lookup_class(t.text).has_value(); }

    /// `peek(k)` ist ein Klassenname: Position nach der längsten Kette `A::B::C` von Klassen.
    size_t class_chain(size_t k, std::string* name = nullptr) const {
        std::string q = *lookup_class(peek(k).text);
        ++k;
        while (peek(k).is_p(P::ColonColon) && peek(k + 1).is_ident() && classes_.count(q + "::" + std::string(peek(k + 1).text))) {
            q += "::" + std::string(peek(k + 1).text);
            k += 2;
        }
        if (name) *name = q;
        return k;
    }

    /// Liest einen (ggf. qualifizierten) Klassennamen.
    std::string qualified_class() {
        std::string q;
        size_t k = class_chain(0, &q);
        for (size_t i = 0; i < k; ++i) bump();
        return q;
    }

    static std::string last_component(const std::string& q) {
        size_t p = q.rfind("::");
        return p == std::string::npos ? q : q.substr(p + 2);
    }

    /// Macht eine Klasse und alle umschliessenden zum Gültigkeitsbereich für einfache Namen.
    struct ScopeGuard {
        std::vector<std::string>& stack;
        size_t n;
        ScopeGuard(std::vector<std::string>& s, const std::string& q) : stack(s), n(s.size()) {
            for (size_t p = q.find("::"); p != std::string::npos; p = q.find("::", p + 2)) stack.push_back(q.substr(0, p));
            stack.push_back(q);
        }
        ~ScopeGuard() { stack.resize(n); }
    };

    // ----- Deklarationen ---------------------------------------------------

    Specifiers specifiers() {
        Specifiers s;
        for (;;) {
            if (eat_kw(Kw::Static)) s.is_static = true;
            else if (eat_kw(Kw::Virtual)) s.is_virtual = true;
            else if (!(eat_kw(Kw::Inline) || eat_kw(Kw::Explicit))) return s;
        }
    }

    Item top_decl(bool in_template = false) {
        Span sp = span();
        // Konstruktor/Destruktor eines Klassentemplates: `K<T>::K(...)`, `K<T>::~K()`
        if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            if (k && peek(k).is_p(P::ColonColon) &&
                (peek(k + 1).is_p(P::Tilde) || (peek(k + 1).is_ident(peek().text) && peek(k + 2).is_p(P::LParen)))) {
                Item it;
                it.kind = IK::OutOfLine;
                it.span = sp;
                it.class_name = bump().text;
                it.class_targs = template_args();
                expect(P::ColonColon);
                Inject inject(classes_, it.class_name, &simple_class_names_);
                if (eat(P::Tilde)) {
                    if (ident() != it.class_name) error("Destruktor muss `~" + it.class_name + "` heissen");
                    it.oo = OOK::Dtor;
                    it.dtor = dtor_rest(false, sp);
                } else {
                    bump();
                    it.oo = OOK::Ctor;
                    it.ctor = ctor_rest(sp);
                }
                return it;
            }
        }
        // Konstruktor/Destruktor ausserhalb der Klasse: `K::K(...)`, `K::~K()`
        std::string qname;
        size_t qk = is_class(peek()) ? class_chain(0, &qname) : 0;
        std::string qlast = last_component(qname);
        if (qk && peek(qk).is_p(P::ColonColon) &&
            (peek(qk + 1).is_p(P::Tilde) || (peek(qk + 1).is_ident(qlast) && peek(qk + 2).is_p(P::LParen)))) {
            Item it;
            it.kind = IK::OutOfLine;
            it.span = sp;
            it.class_name = qualified_class();
            bump();
            ScopeGuard scope(class_scope_, it.class_name);
            if (eat(P::Tilde)) {
                if (ident() != qlast) error("Destruktor muss `~" + qlast + "` heissen");
                it.oo = OOK::Dtor;
                it.dtor = dtor_rest(false, sp);
            } else {
                bump();
                it.oo = OOK::Ctor;
                it.ctor = ctor_rest(sp);
            }
            return it;
        }

        Specifiers spec = specifiers();
        if (spec.is_virtual) error("`virtual` ist nur innerhalb einer Klasse erlaubt");
        auto [base, konst0] = base_type(false);
        auto [ty, konst] = declarator_type(base, konst0);

        // `Ret Klasse::name(...)` oder `int Klasse::feld = ...;` (auch `Klasse<T>::`)
        bool tmpl_qual = false;
        if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            tmpl_qual = k && peek(k).is_p(P::ColonColon);
        }
        if ((is_class(peek()) && peek(class_chain(0)).is_p(P::ColonColon)) || tmpl_qual) {
            Item it;
            it.span = sp;
            if (tmpl_qual) {
                it.class_name = bump().text;
                it.class_targs = template_args();
            } else {
                it.class_name = qualified_class();
            }
            expect(P::ColonColon);
            if (tmpl_qual && peek().is_ident() && classes_.count(it.class_name + "::" + std::string(peek().text))) {
                error("Methoden verschachtelter Klassen eines Klassentemplates bitte im Klassenrumpf definieren");
            }
            Inject inject(classes_, it.class_name, &simple_class_names_);
            ScopeGuard scope(class_scope_, it.class_name);
            FnName name = fn_name();
            if (at(P::LParen)) {
                it.kind = IK::OutOfLine;
                it.oo = OOK::Method;
                it.func = func_rest(name, ty, sp);
                it.func.is_static = spec.is_static;
                return it;
            }
            if (name.is_operator) error("`(` erwartet");
            it.kind = IK::StaticFieldDef;
            it.name = name.name;
            it.ty = array_suffix(ty);
            it.init = init();
            expect(P::Semi);
            return it;
        }

        FnName name = fn_name();
        bool has_spec_args = false;
        std::vector<TemplateArg> spec_args;
        if (in_template && at(P::Lt) && fn_templates_.count(name.display())) {
            spec_args = template_args();  // explizite Spezialisierung `f<int>(...)`
            has_spec_args = true;
        }
        if (in_template) fn_templates_.insert(name.display());
        if (at(P::LParen)) {
            Item it;
            it.kind = IK::Function;
            it.span = sp;
            it.func = func_rest(name, ty, sp);
            it.func.has_spec_args = has_spec_args;
            it.func.spec_args = std::move(spec_args);
            it.func.is_static = spec.is_static;
            if (it.func.is_const || it.func.is_override || it.func.is_pure) {
                fail("`const`, `override` und `= 0` sind nur für Methoden erlaubt", sp);
            }
            return it;
        }
        if (name.is_operator) error("`(` erwartet");
        Item it;
        it.kind = IK::Globals;
        it.span = sp;
        it.globals = var_decls_rest(name.name, ty, konst, base, konst0, sp);
        return it;
    }

    FnName fn_name() {
        FnName n;
        if (eat_kw(Kw::Operator)) {
            n.is_operator = true;
            const Token& t = bump();
            if (t.is_p(P::LBracket)) {
                expect(P::RBracket);
                n.name = "[]";
                return n;
            }
            if (t.kind == TokKind::P) {
                switch (t.p) {
                    case P::Plus: case P::Minus: case P::Star: case P::Slash: case P::Percent:
                    case P::EqEq: case P::Ne: case P::Lt: case P::Le: case P::Gt: case P::Ge:
                    case P::Bang: case P::Assign: case P::PlusEq: case P::MinusEq:
                    case P::StarEq: case P::SlashEq: case P::Shl:
                        n.name = p_symbol(t.p);
                        return n;
                    default: break;
                }
            }
            error("Operator " + t.describe() + " kann nicht überladen werden");
        }
        n.name = ident();
        return n;
    }

    // ----- Typen ---------------------------------------------------------

    std::pair<AType, bool> base_type(bool konst) {
        konst = konst || eat_kw(Kw::Const);
        AType t;
        const size_t start = pos_;
        // `typename Liste<T>::Iterator`: das Schlüsselwort ist hier nur Zierde,
        // weil verschachtelte Klassen von Instanzen ohnehin aufgelöst werden.
        if (peek().is_kw(Kw::Typename) && is_class_template(peek(1)) && peek(2).is_p(P::Lt)) bump();
        const Token& p = peek();
        if (is_type_keyword(p)) {
            t = builtin_type();
        } else if (p.is_kw(Kw::Auto)) {
            bump();
            t = AType::simple(AType::Auto);
        } else if (is_type_param(p)) {
            t = AType::simple(AType::TParam);
            t.name = bump().text;
        } else if (is_class_template(p) && peek(1).is_p(P::Lt)) {
            t = AType::simple(AType::TemplateId);
            t.name = bump().text;
            t.targs = template_args();
            // `Liste<T>::Knoten`: verschachtelte Klasse einer Instanz
            std::string rel;
            while (at(P::ColonColon) && peek(1).is_ident() &&
                   classes_.count(t.name + "::" + (rel.empty() ? "" : rel + "::") + std::string(peek(1).text))) {
                bump();
                rel += (rel.empty() ? "" : "::") + std::string(bump().text);
            }
            if (!rel.empty()) {
                AType n = AType::simple(AType::Nested);
                n.inner = make_ref_count_ptr<const AType>(t);
                n.name = rel;
                t = n;
            }
        } else if (p.is_kw(Kw::Typename)) {
            error("abhängige Namen (`typename T::...`) werden nicht unterstützt");
        } else if (is_class(p)) {
            t = AType::simple(AType::Class);
            t.name = qualified_class();
        } else if (is_class_template(p)) {
            error("Klassentemplate `" + std::string(p.text) + "` braucht Template-Argumente, z. B. `" + std::string(p.text) + "<int>`");
        } else if (p.is_ident("ostream")) {
            bump();
            t = AType::simple(AType::Ostream);
        } else if (p.is_ident("string")) {
            error("`std::string` wird nicht unterstützt (verwende `const char*`)");
        } else if (p.is_ident()) {
            error("unbekannter Typ `" + std::string(p.text) + "`");
        } else {
            error("Typ erwartet, gefunden " + p.describe());
        }
        if ((t.kind == AType::Class || t.kind == AType::TemplateId || t.kind == AType::Nested) && at(P::ColonColon) &&
            peek(1).is_ident() && peek(2).is_ident()) {
            std::string outer;
            for (size_t i = start; i < pos_; ++i) {
                if (toks_[i].space && i > start) outer += ' ';
                outer += toks_[i].raw;
            }
            if (t.kind == AType::Class) outer = t.name;
            Span sp = peek(1).span;
            fail("`" + outer + "` hat keine verschachtelte Klasse `" + std::string(peek(1).text) + "`", sp);
        }
        if (eat_kw(Kw::Const)) konst = true;
        return {t, konst};
    }

    AType builtin_type() {
        Span sp = span();
        bool is_unsigned = false, is_signed = false, is_short = false, has_int = false;
        int longs = 0;
        std::optional<Kw> single;
        while (is_type_keyword(peek())) {
            Kw k = bump().kw;
            switch (k) {
                case Kw::Unsigned: is_unsigned = true; break;
                case Kw::Signed: is_signed = true; break;
                case Kw::Short: is_short = true; break;
                case Kw::Long: ++longs; break;
                case Kw::Int: has_int = true; break;
                default:
                    if (single) fail("ungültige Typkombination", sp);
                    single = k;
            }
        }
        if (is_unsigned && is_signed) fail("`signed` und `unsigned` zugleich", sp);
        bool mods = is_unsigned || is_signed || is_short || longs > 0;
        auto prim = [](Prim p) {
            AType t = AType::simple(AType::PrimT);
            t.prim = p;
            return t;
        };
        if (single) {
            switch (*single) {
                case Kw::Void:
                    if (!mods && !has_int) return AType::simple(AType::Void);
                    break;
                case Kw::Bool:
                    if (!mods && !has_int) return prim(Prim::Bool);
                    break;
                case Kw::Float:
                    if (!mods && !has_int) return prim(Prim::Float);
                    break;
                case Kw::Double:
                    if (longs > 0) fail("`long double` wird nicht unterstützt", sp);
                    if (!mods && !has_int) return prim(Prim::Double);
                    break;
                case Kw::Char:
                    if (!is_short && longs == 0 && !has_int)
                        return prim(is_unsigned ? Prim::UChar : is_signed ? Prim::SChar : Prim::Char);
                    break;
                default: break;
            }
            fail("ungültige Typkombination", sp);
        }
        if (is_short && longs == 0) return prim(is_unsigned ? Prim::UShort : Prim::Short);
        if (!is_short && longs == 1) return prim(is_unsigned ? Prim::ULong : Prim::Long);
        if (!is_short && longs == 2) return prim(is_unsigned ? Prim::ULLong : Prim::LLong);
        if (!is_short && longs == 0) return prim(is_unsigned ? Prim::UInt : Prim::Int);
        fail("ungültige Typkombination", sp);
    }

    /// `*`, `* const` und `&` nach dem Grundtyp. Liefert den Typ und ob das
    /// Deklarierte selbst `const` ist.
    std::pair<AType, bool> declarator_type(AType base, bool konst) {
        AType t = std::move(base);
        bool cur = konst;
        while (eat(P::Star)) {
            t = AType::wrap(AType::Ptr, t, cur);
            cur = eat_kw(Kw::Const);
        }
        if (at(P::AndAnd)) error("Rvalue-Referenzen (`&&`) werden nicht unterstützt");
        if (eat(P::Amp)) {
            t = AType::wrap(AType::Ref, t, cur);
            cur = false;
        }
        return {t, cur};
    }

    AType array_suffix(AType ty) {
        if (!eat(P::LBracket)) return ty;
        std::optional<uint64_t> len;
        std::string len_param;
        bool is_ty = false;
        ref_count_ptr<const Expr> len_expr;
        if (peek().kind == TokKind::Int && peek(1).is_p(P::RBracket)) {
            uint64_t v = bump().ival;
            if (v == 0) error("Arrays der Länge 0 sind nicht erlaubt");
            len = v;
        } else if (tparam_kind(peek(), is_ty) && !is_ty && peek(1).is_p(P::RBracket)) {
            len_param = bump().text;
        } else if (!at(P::RBracket)) {
            len_expr = share(cond());  // konstanter Ausdruck, z. B. `N + 1`
        }
        expect(P::RBracket);
        if (at(P::LBracket)) error("mehrdimensionale Arrays werden nicht unterstützt");
        AType a = AType::wrap(AType::Array, ty, false);
        a.len = len;
        a.len_param = len_param;
        a.len_expr = len_expr;
        return a;
    }

    // ----- Funktionen ----------------------------------------------------

    std::vector<ParamDecl> params() {
        expect(P::LParen);
        std::vector<ParamDecl> out;
        if (peek().is_kw(Kw::Void) && peek(1).is_p(P::RParen)) bump();
        while (!at(P::RParen)) {
            ParamDecl p;
            p.span = span();
            auto [base, k0] = base_type(false);
            auto [ty, k] = declarator_type(base, k0);
            p.is_pack = eat(P::Ellipsis);
            if (peek().is_ident()) p.name = bump().text;
            AType full = array_suffix(ty);
            if (full.kind == AType::Array) ty = AType::wrap(AType::Ptr, *full.inner, k);
            p.ty = ty;
            p.konst = k;
            if (eat(P::Assign)) p.def = assign();
            out.push_back(std::move(p));
            if (!eat(P::Comma)) break;
        }
        expect(P::RParen);
        return out;
    }

    /// Rest einer Funktion ab `(`: Parameter, Qualifizierer, Rumpf.
    FuncDecl func_rest(FnName name, AType ret, Span sp) {
        FuncDecl f;
        f.name = std::move(name);
        f.ret = std::move(ret);
        f.span = sp;
        f.params = params();
        f.is_const = eat_kw(Kw::Const);
        f.is_override = eat_kw(Kw::Override);
        if (eat(P::Assign)) {
            const Token& t = bump();
            if (t.kind != TokKind::Int || t.ival != 0) error("nur `= 0` ist hier erlaubt");
            f.is_pure = true;
        }
        if (eat(P::Semi)) return f;
        if (f.is_pure) error("`;` nach `= 0` erwartet");
        f.body = std::make_unique<Block>(block());
        return f;
    }

    CtorDecl ctor_rest(Span sp) {
        CtorDecl c;
        c.span = sp;
        c.params = params();
        if (eat(P::Assign)) {
            if (!eat_kw(Kw::Default)) error("nur `= default` ist hier erlaubt");
            expect(P::Semi);
            c.is_default = true;
            return c;
        }
        if (eat(P::Colon)) {
            do {
                MemInit mi;
                mi.span = span();
                mi.name = ident();
                if (at(P::Lt) && class_templates_.count(mi.name)) template_args();  // `Basis<T>(...)`
                if (at(P::LBrace)) {
                    mi.args = brace_list();
                } else {
                    expect(P::LParen);
                    mi.args = call_args();
                }
                c.inits.push_back(std::move(mi));
            } while (eat(P::Comma));
        }
        if (eat(P::Semi)) {
            if (!c.inits.empty()) error("Initialisierungsliste ohne Rumpf");
            return c;
        }
        c.body = std::make_unique<Block>(block());
        return c;
    }

    DtorDecl dtor_rest(bool is_virtual, Span sp) {
        DtorDecl d;
        d.span = sp;
        d.is_virtual = is_virtual;
        expect(P::LParen);
        expect(P::RParen);
        if (eat(P::Assign)) {
            if (!eat_kw(Kw::Default)) error("nur `= default` ist hier erlaubt");
            expect(P::Semi);
            d.is_default = true;
            return d;
        }
        if (eat(P::Semi)) return d;
        d.body = std::make_unique<Block>(block());
        return d;
    }

    // ----- Klassen -------------------------------------------------------

    /// `outer`: qualifizierter Name der umschliessenden Klasse (leer auf oberster Ebene).
    ClassDecl class_decl(bool is_template = false, const std::string& outer = "") {
        ClassDecl c;
        c.span = span();
        c.is_struct = bump().is_kw(Kw::Struct);
        c.name = ident();
        if (!outer.empty()) {
            c.name = outer + "::" + c.name;
        } else if (at(P::ColonColon)) {
            // `class Aussen::Innen { ... };` – vorher in `Aussen` deklariert
            auto first = lookup_class(c.name);
            if (!first) error("`" + c.name + "` ist keine bekannte Klasse");
            std::string q = *first;
            while (eat(P::ColonColon)) q += "::" + ident();
            if (!classes_.count(q)) fail("`" + q + "` ist in der umschliessenden Klasse nicht deklariert", c.span);
            c.name = q;
        }
        const std::string simple = last_component(c.name);
        if (at(P::Lt)) {
            if (!class_templates_.count(c.name)) {
                error("`" + c.name + "` ist kein bekanntes Klassentemplate – das primäre Template muss vorher stehen");
            }
            if (!is_template) error("eine Spezialisierung braucht `template <...>` bzw. `template <>` davor");
            c.spec_args = template_args();
            c.has_spec_args = true;
        }
        if (is_template) class_templates_.insert(c.name);
        else {
            classes_.insert(c.name);
            simple_class_names_.emplace(last_part(c.name));
        }
        std::optional<Inject> inject;
        if (is_template) inject.emplace(classes_, c.name, &simple_class_names_);
        if (c.has_spec_args && at(P::Semi)) error("Vorwärtsdeklarationen von Spezialisierungen werden nicht unterstützt");
        if (eat(P::Semi)) {
            c.forward = true;
            return c;
        }
        Access default_access = c.is_struct ? Access::Public : Access::Private;
        if (eat(P::Colon)) {
            BaseSpec b;
            b.access = default_access;
            if (eat_kw(Kw::Public)) b.access = Access::Public;
            else if (eat_kw(Kw::Protected)) b.access = Access::Protected;
            else if (eat_kw(Kw::Private)) b.access = Access::Private;
            if (peek().is_kw(Kw::Virtual)) error("virtuelle Vererbung wird nicht unterstützt");
            b.span = span();
            if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
                b.type = AType::simple(AType::TemplateId);
                b.name = bump().text;
                b.type.name = b.name;
                b.type.targs = template_args();
            } else {
                if (is_type_param(peek())) error("ein Template-Parameter kann keine Basisklasse sein");
                if (!is_class(peek())) fail("unbekannte Basisklasse `" + std::string(peek().text) + "`", b.span);
                b.name = qualified_class();
                b.type = AType::simple(AType::Class);
                b.type.name = b.name;
            }
            if (at(P::Comma)) error("Mehrfachvererbung wird nicht unterstützt");
            c.base = b;
        }
        expect(P::LBrace);
        ScopeGuard scope(class_scope_, c.name);
        prescan_member_templates();
        Access access = default_access;
        while (!eat(P::RBrace)) {
            if (peek().kind == TokKind::Eof) error("`}` am Ende der Klasse fehlt");
            if (peek().is_kw(Kw::Public) || peek().is_kw(Kw::Protected) || peek().is_kw(Kw::Private)) {
                Kw k = bump().kw;
                access = k == Kw::Public ? Access::Public : k == Kw::Protected ? Access::Protected : Access::Private;
                expect(P::Colon);
                continue;
            }
            if (eat(P::Semi)) continue;
            attempt([&] { member(simple, c.name, access, c.members); });
        }
        expect(P::Semi);
        return c;
    }

    /// Namen aller Member-Templates im Klassenrumpf vorab merken: Methodenrümpfe
    /// dürfen wie in C++ auch später deklarierte Member-Templates aufrufen.
    void prescan_member_templates() {
        int depth = 1;
        for (size_t k = 0; depth > 0 && peek(k).kind != TokKind::Eof; ++k) {
            const Token& t = peek(k);
            if (t.is_p(P::LBrace)) ++depth;
            if (t.is_p(P::RBrace)) --depth;
            if (depth != 1 || !t.is_kw(Kw::Template)) continue;
            for (size_t j = k + 1; peek(j).kind != TokKind::Eof && !peek(j).is_p(P::LBrace) && !peek(j).is_p(P::Semi); ++j) {
                if (peek(j).is_ident() && peek(j + 1).is_p(P::LParen)) {
                    member_templates_.emplace(peek(j).text);
                    break;
                }
            }
        }
    }

    void member(const std::string& cls, const std::string& qual, Access access, std::vector<Member>& out) {
        Span sp = span();
        if (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct)) {
            Member m;
            m.kind = MK::Nested;
            m.access = access;
            m.span = sp;
            m.nested = make_ref_count_ptr<ClassDecl>(class_decl(false, qual));
            out.push_back(std::move(m));
            return;
        }
        if (eat_kw(Kw::Template)) {
            expect(P::Lt);
            tparams_.emplace_back();
            std::vector<TemplateParam> tp;
            if (template_params(tp)) error("explizite Spezialisierungen von Member-Templates werden nicht unterstützt");
            if (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct)) {
                error("Member-Klassentemplates (verschachtelte Klassen) werden nicht unterstützt");
            }
            if (peek().is_kw(Kw::Friend)) error("`friend`-Templates werden nicht unterstützt");
            // Name vorab bekannt machen, damit `f<T>(...)` auch im eigenen Rumpf geht
            for (size_t k = 0; peek(k).kind != TokKind::Eof && !peek(k).is_p(P::LParen); ++k) {
                if (peek(k).is_ident() && peek(k + 1).is_p(P::LParen)) member_templates_.emplace(peek(k).text);
            }
            size_t before = out.size();
            member(cls, qual, access, out);
            tparams_.pop_back();
            if (out.size() != before + 1 || !(out.back().kind == MK::Method || out.back().kind == MK::Ctor)) {
                fail("nur Methoden und Konstruktoren können Member-Templates sein", sp);
            }
            Member& m = out.back();
            if (m.kind == MK::Method && m.func.is_virtual) fail("Member-Templates können nicht `virtual` sein", sp);
            if (m.kind == MK::Method) member_templates_.insert(m.func.name.display());
            m.tparams = std::move(tp);
            return;
        }
        if (eat_kw(Kw::Friend)) {
            Member m;
            m.span = sp;
            m.access = access;
            if (eat_kw(Kw::Class) || eat_kw(Kw::Struct)) {
                m.kind = MK::FriendClass;
                m.span = span();
                m.name = ident();
                expect(P::Semi);
            } else {
                auto [base, k0] = base_type(false);
                auto [ty, k] = declarator_type(base, k0);
                (void)k;
                m.kind = MK::FriendFunction;
                m.func = func_rest(fn_name(), ty, sp);
            }
            out.push_back(std::move(m));
            return;
        }
        Specifiers spec = specifiers();
        if (eat(P::Tilde)) {
            if (ident() != cls) error("Destruktor muss `~" + cls + "` heissen");
            Member m;
            m.kind = MK::Dtor;
            m.access = access;
            m.span = sp;
            m.dtor = dtor_rest(spec.is_virtual, sp);
            out.push_back(std::move(m));
            return;
        }
        if (peek().is_ident(cls) && peek(1).is_p(P::LParen)) {
            bump();
            if (spec.is_virtual || spec.is_static) error("Konstruktoren können nicht `virtual` oder `static` sein");
            Member m;
            m.kind = MK::Ctor;
            m.access = access;
            m.span = sp;
            m.ctor = ctor_rest(sp);
            out.push_back(std::move(m));
            return;
        }
        auto [base, k0] = base_type(false);
        auto [ty, konst] = declarator_type(base, k0);
        FnName name = fn_name();
        if (at(P::LParen)) {
            Member m;
            m.kind = MK::Method;
            m.access = access;
            m.span = sp;
            m.func = func_rest(name, ty, sp);
            m.func.is_virtual = spec.is_virtual;
            m.func.is_static = spec.is_static;
            if (m.func.is_pure && !m.func.is_virtual) fail("`= 0` nur bei virtuellen Methoden", sp);
            out.push_back(std::move(m));
            return;
        }
        if (name.is_operator) error("`(` erwartet");
        if (spec.is_virtual) error("Felder können nicht `virtual` sein");
        for (auto& d : var_decls_rest(name.name, ty, konst, base, k0, sp)) {
            Member m;
            m.kind = MK::Field;
            m.access = access;
            m.span = d.span;
            m.is_static = spec.is_static;
            m.decl = std::move(d);
            out.push_back(std::move(m));
        }
    }

    // ----- Deklarationen ---------------------------------------------------

    /// Restliche Deklaratoren ab dem Namen des ersten: `a = 1, *b, c[3];`
    std::vector<VarDecl> var_decls_rest(std::string first, AType first_ty, bool first_konst,
                                        const AType& base, bool base_konst, Span sp) {
        std::vector<VarDecl> out;
        std::string name = std::move(first);
        AType ty = std::move(first_ty);
        bool konst = first_konst;
        Span dspan = sp;
        for (;;) {
            VarDecl d;
            d.name = name;
            d.ty = array_suffix(ty);
            d.konst = konst;
            d.span = dspan;
            d.init = init();
            out.push_back(std::move(d));
            if (!eat(P::Comma)) break;
            dspan = span();
            auto [t, k] = declarator_type(base, base_konst);
            ty = t;
            konst = k;
            name = ident();
        }
        expect(P::Semi);
        return out;
    }

    Init init() {
        Init i;
        if (eat(P::Assign)) {
            if (at(P::LBrace)) {
                i.kind = Init::Brace;
                i.list = brace_list();
            } else {
                i.kind = Init::Assign;
                i.expr = assign();
            }
        } else if (at(P::LParen)) {
            Span sp = span();
            bump();
            i.kind = Init::Paren;
            i.list = call_args();
            if (i.list.empty()) {
                fail("`T x();` deklariert in C++ eine Funktion – verwende `T x;` oder `T x{};`", sp);
            }
        } else if (at(P::LBrace)) {
            i.kind = Init::Brace;
            i.list = brace_list();
        }
        return i;
    }

    /// Listenelement, ggf. als Pack-Expansion `muster...`.
    ExprP list_item() {
        ExprP e = assign();
        if (!at(P::Ellipsis)) return e;
        ExprP x = mk(EK::PackExpand, bump().span);
        x->a = std::move(e);
        return x;
    }

    std::vector<ExprP> brace_list() {
        expect(P::LBrace);
        std::vector<ExprP> items;
        while (!at(P::RBrace)) {
            items.push_back(list_item());
            if (!eat(P::Comma)) break;
        }
        expect(P::RBrace);
        return items;
    }

    /// Argumente bis `)` (die öffnende Klammer ist schon gelesen).
    std::vector<ExprP> call_args() {
        std::vector<ExprP> args;
        while (!at(P::RParen)) {
            args.push_back(list_item());
            if (!eat(P::Comma)) break;
        }
        expect(P::RParen);
        return args;
    }

    // ----- Anweisungen ---------------------------------------------------

    Block block() {
        Block b;
        b.span = expect(P::LBrace);
        while (!eat(P::RBrace)) {
            if (peek().kind == TokKind::Eof) error("`}` fehlt");
            attempt([&] { b.stmts.push_back(stmt()); });
        }
        return b;
    }

    bool is_decl_start() const {
        const Token& t = peek();
        if (t.kind == TokKind::Kw) {
            return is_type_keyword(t) || t.kw == Kw::Const || t.kw == Kw::Auto || t.kw == Kw::Static ||
                   t.kw == Kw::Typename;
        }
        auto decl_follows = [](const Token& n) {
            return n.is_ident() || n.is_p(P::Star) || n.is_p(P::Amp) || n.is_kw(Kw::Const);
        };
        // `A::Unbekannt x;` als Deklaration lesen, damit die Meldung passt
        auto unknown_nested = [&](size_t k) {
            return peek(k).is_p(P::ColonColon) && peek(k + 1).is_ident() && peek(k + 2).is_ident();
        };
        if (is_class(t)) {
            size_t k = class_chain(0);
            return decl_follows(peek(k)) || unknown_nested(k);
        }
        if (is_type_param(t)) return decl_follows(peek(1));
        if (is_class_template(t) && peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            std::string rel(t.text);  // `Liste<int>::Knoten k;`
            while (k && peek(k).is_p(P::ColonColon) && peek(k + 1).is_ident() && classes_.count(rel + "::" + std::string(peek(k + 1).text))) {
                rel += "::" + std::string(peek(k + 1).text);
                k += 2;
            }
            return k && (decl_follows(peek(k)) || unknown_nested(k));
        }
        if (t.is_ident("ostream")) return peek(1).is_p(P::Amp);
        // `Typ name` – auch bei unbekanntem Typ, damit die Meldung passt
        if (t.is_ident()) return peek(1).is_ident();
        return false;
    }

    StmtP decl_stmt() {
        if (peek().is_kw(Kw::Static)) error("statische lokale Variablen werden nicht unterstützt");
        Span sp = span();
        auto [base, k0] = base_type(false);
        auto [ty, k] = declarator_type(base, k0);
        std::string name = ident();
        if (at(P::Colon)) error("bereichsbasierte for-Schleifen werden nicht unterstützt");
        auto s = make_arena_unique<Stmt>();
        s->kind = SK::Decl;
        s->span = sp;
        s->decls = var_decls_rest(name, ty, k, base, k0, sp);
        return s;
    }

    StmtP stmt() {
        auto s = make_arena_unique<Stmt>();
        s->span = span();
        if (at(P::LBrace)) {
            s->kind = SK::Block;
            s->block = block();
            return s;
        }
        if (eat(P::Semi)) {
            s->kind = SK::Empty;
            return s;
        }
        if (eat_kw(Kw::If)) {
            s->kind = SK::If;
            expect(P::LParen);
            s->e = expr();
            expect(P::RParen);
            s->s1 = stmt();
            if (eat_kw(Kw::Else)) s->s2 = stmt();
            return s;
        }
        if (eat_kw(Kw::While)) {
            s->kind = SK::While;
            expect(P::LParen);
            s->e = expr();
            expect(P::RParen);
            s->s1 = stmt();
            return s;
        }
        if (eat_kw(Kw::Do)) {
            s->kind = SK::DoWhile;
            s->s1 = stmt();
            if (!eat_kw(Kw::While)) error("`while` nach `do`-Rumpf erwartet");
            expect(P::LParen);
            s->e = expr();
            expect(P::RParen);
            expect(P::Semi);
            return s;
        }
        if (eat_kw(Kw::For)) {
            s->kind = SK::For;
            expect(P::LParen);
            if (!eat(P::Semi)) {
                if (is_decl_start()) {
                    s->s1 = decl_stmt();
                } else {
                    auto init = make_arena_unique<Stmt>();
                    init->kind = SK::Expr;
                    init->span = span();
                    init->e = expr();
                    expect(P::Semi);
                    s->s1 = std::move(init);
                }
            }
            if (!at(P::Semi)) s->e = expr();
            expect(P::Semi);
            if (!at(P::RParen)) s->step = expr();
            expect(P::RParen);
            s->s2 = stmt();
            return s;
        }
        if (eat_kw(Kw::Break)) {
            s->kind = SK::Break;
            expect(P::Semi);
            return s;
        }
        if (eat_kw(Kw::Continue)) {
            s->kind = SK::Continue;
            expect(P::Semi);
            return s;
        }
        if (eat_kw(Kw::Return)) {
            s->kind = SK::Return;
            if (!at(P::Semi)) {
                if (at(P::LBrace)) error("`return {...}` wird nicht unterstützt");
                s->e = expr();
            }
            expect(P::Semi);
            return s;
        }
        if (is_decl_start()) return decl_stmt();
        s->kind = SK::Expr;
        s->e = expr();
        expect(P::Semi);
        return s;
    }

    // ----- Ausdrücke -----------------------------------------------------

    ExprP expr() {
        if (at(P::Comma)) error("Ausdruck erwartet");
        ExprP e = assign();
        if (at(P::Comma)) error("der Komma-Operator wird nicht unterstützt");
        return e;
    }

    ExprP assign() {
        ExprP lhs = cond();
        bool has_op = false;
        BinOp op = BinOp::Add;
        if (!assign_op_of(peek(), has_op, op)) return lhs;
        ExprP e = mk(EK::Assign, bump().span);
        e->has_bop = has_op;
        e->bop = op;
        e->a = std::move(lhs);
        e->b = assign();
        return e;
    }

    ExprP cond() {
        ExprP c = binary(0);
        if (!at(P::Question)) return c;
        ExprP e = mk(EK::Cond, bump().span);
        e->a = std::move(c);
        e->b = assign();
        expect(P::Colon);
        e->c = assign();
        return e;
    }

    ExprP binary(int min_prec) { return binary_rest(unary(), min_prec); }

    /// Weiter wie `expr()`, wenn der erste Operand schon gelesen ist.
    ExprP expr_from(ExprP first) {
        ExprP c = binary_rest(std::move(first), 0);
        if (at(P::Question)) {
            ExprP e = mk(EK::Cond, bump().span);
            e->a = std::move(c);
            e->b = assign();
            expect(P::Colon);
            e->c = assign();
            c = std::move(e);
        }
        bool has_op = false;
        BinOp op = BinOp::Add;
        if (!assign_op_of(peek(), has_op, op)) return c;
        ExprP e = mk(EK::Assign, bump().span);
        e->has_bop = has_op;
        e->bop = op;
        e->a = std::move(c);
        e->b = assign();
        return e;
    }

    /// Operator eines Fold-Ausdrucks (binärer Operator oder Komma).
    bool fold_op(const Token& t, BinOp& op, bool& comma) const {
        int prec;
        comma = t.is_p(P::Comma);
        return comma || binop_of(t, op, prec);
    }

    /// Nach `(`: Fold-Ausdruck oder geklammerter Ausdruck.
    ExprP paren_or_fold(Span sp) {
        BinOp op = BinOp::Add;
        bool comma = false;
        auto fold = [&](int kind) {
            ExprP f = mk(EK::Fold, sp);
            f->ival = static_cast<uint64_t>(kind);
            f->bop = op;
            f->flag = comma;
            return f;
        };
        if (eat(P::Ellipsis)) {  // (... op E)
            if (!fold_op(peek(), op, comma)) error("Operator eines Fold-Ausdrucks erwartet");
            bump();
            ExprP f = fold(1);
            f->a = unary();
            return f;
        }
        ExprP first = unary();
        if (fold_op(peek(), op, comma) && peek(1).is_p(P::Ellipsis)) {
            bump();
            bump();
            if (at(P::RParen)) {  // (E op ...)
                ExprP f = fold(0);
                f->a = std::move(first);
                return f;
            }
            BinOp op2 = BinOp::Add;
            bool comma2 = false;
            if (!fold_op(peek(), op2, comma2) || op2 != op || comma2 != comma) {
                error("in `(a op ... op b)` müssen beide Operatoren gleich sein");
            }
            bump();
            ExprP f = fold(2);  // (A op ... op B)
            f->a = std::move(first);
            f->b = unary();
            return f;
        }
        return expr_from(std::move(first));
    }

    ExprP binary_rest(ExprP lhs, int min_prec) {
        BinOp op;
        int prec;
        while (binop_of(peek(), op, prec) && prec >= min_prec &&
               !(no_gt_ > 0 && (op == BinOp::Gt || op == BinOp::Shr))) {
            ExprP e = mk(EK::Binary, bump().span);
            e->bop = op;
            e->a = std::move(lhs);
            e->b = binary(prec + 1);
            lhs = std::move(e);
        }
        return lhs;
    }

    bool is_cast_start() const {
        if (!at(P::LParen)) return false;
        const Token& t = peek(1);
        if (is_type_keyword(t) || t.is_kw(Kw::Const)) return true;
        if (is_class_template(t) && peek(2).is_p(P::Lt)) {
            size_t k = skip_angles(2);
            return k && (peek(k).is_p(P::RParen) || peek(k).is_p(P::Star) || peek(k).is_p(P::Amp));
        }
        if (is_class(t) || is_type_param(t)) {
            const Token& n = peek(is_class(t) ? class_chain(1) : 2);
            return n.is_p(P::RParen) || n.is_p(P::Star) || n.is_p(P::Amp);
        }
        return false;
    }

    AType cast_type() {
        auto [base, k0] = base_type(false);
        return declarator_type(base, k0).first;
    }

    ExprP unary() {
        Span sp = span();
        std::optional<UnOp> op;
        if (at(P::Minus)) op = UnOp::Neg;
        else if (at(P::Plus)) op = UnOp::Plus;
        else if (at(P::Bang)) op = UnOp::Not;
        else if (at(P::Tilde)) op = UnOp::BitNot;
        else if (at(P::Star)) op = UnOp::Deref;
        else if (at(P::Amp)) op = UnOp::Addr;
        else if (at(P::PlusPlus)) op = UnOp::PreInc;
        else if (at(P::MinusMinus)) op = UnOp::PreDec;
        if (op) {
            bump();
            ExprP e = mk(EK::Unary, sp);
            e->uop = *op;
            e->a = unary();
            return e;
        }
        if (eat_kw(Kw::New)) {
            ExprP e = mk(EK::New, sp);
            auto [base, k0] = base_type(false);
            AType t = base;
            bool cur = k0;
            while (eat(P::Star)) {
                t = AType::wrap(AType::Ptr, t, cur);
                cur = false;
            }
            if (at(P::LBracket)) error("`new T[n]` wird nicht unterstützt");
            e->set_type(t);
            if (eat(P::LParen)) {
                e->flag = true;
                e->args = call_args();
            } else if (at(P::LBrace)) {
                e->flag = true;
                e->args = brace_list();
            }
            return e;
        }
        if (eat_kw(Kw::Delete)) {
            if (at(P::LBracket)) error("`delete[]` wird nicht unterstützt");
            ExprP e = mk(EK::Delete, sp);
            e->a = unary();
            return e;
        }
        if (is_cast_start()) {
            bump();
            ExprP e = mk(EK::Cast, sp);
            e->set_type(cast_type());
            expect(P::RParen);
            e->a = unary();
            return e;
        }
        return postfix();
    }

    ExprP postfix() {
        ExprP e = primary();
        for (;;) {
            Span sp = span();
            ExprP n;
            if (eat(P::LParen)) {
                n = mk(EK::Call, sp);
                n->a = std::move(e);
                n->args = call_args();
            } else if (eat(P::LBracket)) {
                n = mk(EK::Index, sp);
                n->a = std::move(e);
                n->b = expr();
                expect(P::RBracket);
            } else if (at(P::Dot) || at(P::Arrow)) {
                bool arrow = bump().is_p(P::Arrow);
                n = mk(EK::Member, sp);
                n->flag = arrow;
                n->a = std::move(e);
                bool forced = eat_kw(Kw::Template);  // `obj.template f<T>()`
                n->s1 = ident();
                if ((forced && at(P::Lt)) || (member_templates_.count(n->s1) && targs_follow())) {
                    n->has_targs = true;
                    n->targs = template_args();
                }
            } else if (eat(P::PlusPlus)) {
                n = mk(EK::Unary, sp);
                n->uop = UnOp::PostInc;
                n->a = std::move(e);
            } else if (eat(P::MinusMinus)) {
                n = mk(EK::Unary, sp);
                n->uop = UnOp::PostDec;
                n->a = std::move(e);
            } else {
                return e;
            }
            e = std::move(n);
        }
    }

    ExprP primary() {
        Span sp = span();
        const Token& t = peek();
        switch (t.kind) {
            case TokKind::Int: {
                ExprP e = mk(EK::Int, sp);
                e->ival = t.ival;
                e->suf = t.suf;
                bump();
                return e;
            }
            case TokKind::Float: {
                ExprP e = mk(EK::Float, sp);
                e->fval = t.fval;
                e->flag = t.fsuf;
                bump();
                return e;
            }
            case TokKind::Char: {
                ExprP e = mk(EK::Char, sp);
                e->ival = t.ival;
                bump();
                return e;
            }
            case TokKind::Str: {
                ExprP e = mk(EK::Str, sp);
                while (peek().kind == TokKind::Str) e->s1 += bump().text;
                return e;
            }
            default: break;
        }
        if (eat_kw(Kw::True) || (peek().is_kw(Kw::False) && (bump(), true))) {
            ExprP e = mk(EK::Bool, sp);
            e->flag = toks_[pos_ - 1].is_kw(Kw::True);
            return e;
        }
        if (eat_kw(Kw::Nullptr)) return mk(EK::Null, sp);
        if (eat_kw(Kw::This)) return mk(EK::This, sp);
        if (eat(P::LParen)) {
            int saved = no_gt_;
            no_gt_ = 0;
            if (at(P::Comma)) error("Ausdruck erwartet");
            ExprP e = paren_or_fold(sp);
            if (at(P::Comma)) error("der Komma-Operator wird nicht unterstützt");
            no_gt_ = saved;
            expect(P::RParen);
            return e;
        }
        if (peek().is_ident("sizeof") && peek(1).is_p(P::Ellipsis)) {
            bump();
            bump();
            expect(P::LParen);
            ExprP e = mk(EK::SizeofPack, sp);
            e->s1 = ident();
            expect(P::RParen);
            return e;
        }
        if (eat_kw(Kw::StaticCast)) {
            ExprP e = mk(EK::Cast, sp);
            expect(P::Lt);
            e->set_type(cast_type());
            expect(P::Gt);
            expect(P::LParen);
            e->a = expr();
            expect(P::RParen);
            return e;
        }
        if (is_type_keyword(peek())) {
            // funktionale Umwandlung `int(x)` bzw. `double{x}`
            ExprP e = mk(EK::Construct, sp);
            e->set_type(builtin_type());
            e->flag = at(P::LBrace);
            if (e->flag) {
                e->args = brace_list();
            } else {
                expect(P::LParen);
                e->args = call_args();
            }
            return e;
        }
        if (is_type_param(peek())) {
            // `T(x)` bzw. `T{}`
            ExprP e = mk(EK::Construct, sp);
            e->set_type(AType::simple(AType::TParam)).name = bump().text;
            e->flag = at(P::LBrace);
            if (e->flag) {
                e->args = brace_list();
            } else {
                expect(P::LParen);
                e->args = call_args();
            }
            return e;
        }
        if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
            AType t = AType::simple(AType::TemplateId);
            t.name = bump().text;
            t.targs = template_args();
            if (eat(P::ColonColon)) {
                ExprP e = mk(EK::Scoped, sp);
                e->s1 = t.name;
                e->set_type(t);
                e->s2 = fn_name().display();
                if (member_templates_.count(e->s2) && targs_follow()) {
                    e->has_targs = true;
                    e->targs = template_args();
                }
                return e;
            }
            ExprP e = mk(EK::Construct, sp);
            e->set_type(t);
            if (at(P::LBrace)) {
                e->flag = true;
                e->args = brace_list();
            } else if (eat(P::LParen)) {
                e->args = call_args();
            } else {
                error("nach `" + t.name + "<...>` wird `(`, `{` oder `::` erwartet");
            }
            return e;
        }
        if (peek().is_ident() && is_template_name(peek().text) && peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            if (k && peek(k).is_p(P::LParen)) {
                ExprP e = mk(EK::Name, sp);
                e->s1 = bump().text;
                e->has_targs = true;
                e->targs = template_args();
                return e;
            }
        }
        if (is_class(peek())) {
            std::string n = qualified_class();
            if (eat(P::ColonColon)) {
                ExprP e = mk(EK::Scoped, sp);
                e->s1 = n;
                e->s2 = fn_name().display();
                if (member_templates_.count(e->s2) && targs_follow()) {
                    e->has_targs = true;
                    e->targs = template_args();
                }
                return e;
            }
            ExprP e = mk(EK::Construct, sp);
            e->set_type(AType::simple(AType::Class)).name = n;
            if (at(P::LBrace)) {
                e->flag = true;
                e->args = brace_list();
            } else if (eat(P::LParen)) {
                e->args = call_args();
            } else {
                error("nach dem Klassennamen `" + n + "` wird `(`, `{` oder `::` erwartet");
            }
            return e;
        }
        if (peek().is_ident()) {
            ExprP e = mk(EK::Name, sp);
            e->s1 = bump().text;
            return e;
        }
        error("Ausdruck erwartet, gefunden " + peek().describe());
    }
};

}  // namespace

Program parse(std::vector<Token> raw) {
    // Gefiltert wird an Ort und Stelle (`out` <= `i`): Eine zweite Token-Liste
    // kostete bei grossen Dateien so viel Speicher wie die erste.
    size_t out = 0;
    // Tokens, die in der Teilmenge nicht vorkommen dürfen: alle melden, dann aufhören –
    // ohne sie liefe der Parser nur in Folgefehler.
    Diagnostics bad;
    auto reject = [&](std::string msg, Span sp) {
        try {
            bad.add(CompileError(std::move(msg), sp));
        } catch (const Diagnostics::LimitReached&) {
        }
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        const Token& t = raw[i];
        if (t.is_ident("std") && i + 1 < raw.size() && raw[i + 1].is_p(P::ColonColon)) {
            ++i;
            continue;
        }
        bool sizeof_pack = t.is_ident("sizeof") && i + 1 < raw.size() && raw[i + 1].is_p(P::Ellipsis);
        if (t.is_ident() && is_unsupported_keyword(t.text) && !sizeof_pack) {
            reject("`" + std::string(t.text) + "` wird von dieser C++-Teilmenge nicht unterstützt", t.span);
        } else if (t.is_p(P::Hash) || t.is_p(P::HashHash)) {
            reject("`#` ausserhalb einer Präprozessor-Direktive", t.span);
        } else if (t.kind == TokKind::Other) {
            reject("unerwartetes " + t.describe(), t.span);
        }
        bool eof = t.kind == TokKind::Eof;
        if (out != i) raw[out] = std::move(raw[i]);  // `t` ist danach leer
        ++out;
        if (eof) break;
    }
    raw.erase(raw.begin() + static_cast<std::ptrdiff_t>(out), raw.end());
    bad.raise_if_any();
    if (raw.empty() || raw.back().kind != TokKind::Eof) raw.emplace_back();
    // Alle Expr- und Stmt-Knoten kommen in diese Arena; das Programm hält sie am Leben.
    auto arena = std::make_shared<Arena>();
    ArenaScope scope(*arena);
    Parser parser(std::move(raw));
    Program prog = parser.program();
    prog.arena = std::move(arena);
    parser.diagnostics().raise_if_any();
    return prog;
}

Program parse(const std::string& src) {
    SourceManager sm;
    return parse(preprocess(src, PreprocessOptions{}, sm).tokens);
}

}  // namespace cpp2c
