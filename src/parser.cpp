// Wie ein echter C++-Parser muss dieser wissen, welche Bezeichner Klassen
// sind, um Deklarationen (`Punkt p(1, 2);`) von Ausdrücken zu unterscheiden.
// Klassennamen werden deshalb schon beim Lesen von `class X` registriert.
// Das Präfix `std::` wird vor dem Parsen entfernt.

#include "parser.hpp"

#include <set>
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
    auto e = std::make_unique<Expr>();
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

    Program program() {
        Program prog;
        while (peek().kind != TokKind::Eof) {
            if (eat_kw(Kw::Using)) {
                if (!eat_kw(Kw::Namespace)) error("nur `using namespace std;` wird unterstützt");
                std::string n = ident();
                if (n != "std") error("nur der Namensraum `std` ist bekannt");
                expect(P::Semi);
                continue;
            }
            if (eat(P::Semi)) continue;
            if (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct)) {
                Item it;
                it.kind = IK::Class;
                it.span = span();
                it.cls = class_decl();
                prog.items.push_back(std::move(it));
                continue;
            }
            prog.items.push_back(top_decl());
        }
        return prog;
    }

private:
    std::vector<Token> toks_;
    size_t pos_ = 0;
    std::set<std::string> classes_;

    // ----- Hilfsfunktionen ---------------------------------------------------

    const Token& peek(size_t n = 0) const {
        size_t i = pos_ + n;
        return i < toks_.size() ? toks_[i] : toks_.back();
    }
    Span span() const { return peek().span; }
    Token bump() {
        Token t = toks_[pos_];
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
        return bump().text;
    }
    bool is_class(const Token& t) const { return t.is_ident() && classes_.count(t.text) > 0; }

    // ----- Deklarationen ---------------------------------------------------

    Specifiers specifiers() {
        Specifiers s;
        for (;;) {
            if (eat_kw(Kw::Static)) s.is_static = true;
            else if (eat_kw(Kw::Virtual)) s.is_virtual = true;
            else if (!(eat_kw(Kw::Inline) || eat_kw(Kw::Explicit))) return s;
        }
    }

    Item top_decl() {
        Span sp = span();
        // Konstruktor/Destruktor ausserhalb der Klasse: `K::K(...)`, `K::~K()`
        if (is_class(peek()) && peek(1).is_p(P::ColonColon) &&
            (peek(2).is_p(P::Tilde) || (peek(2).is_ident(peek().text) && peek(3).is_p(P::LParen)))) {
            Item it;
            it.kind = IK::OutOfLine;
            it.span = sp;
            it.class_name = bump().text;
            bump();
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

        Specifiers spec = specifiers();
        if (spec.is_virtual) error("`virtual` ist nur innerhalb einer Klasse erlaubt");
        auto [base, konst0] = base_type(false);
        auto [ty, konst] = declarator_type(base, konst0);

        // `Ret Klasse::name(...)` oder `int Klasse::feld = ...;`
        if (is_class(peek()) && peek(1).is_p(P::ColonColon)) {
            Item it;
            it.span = sp;
            it.class_name = bump().text;
            bump();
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
        if (at(P::LParen)) {
            Item it;
            it.kind = IK::Function;
            it.span = sp;
            it.func = func_rest(name, ty, sp);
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
            Token t = bump();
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
        const Token& p = peek();
        if (is_type_keyword(p)) {
            t = builtin_type();
        } else if (p.is_kw(Kw::Auto)) {
            bump();
            t = AType::simple(AType::Auto);
        } else if (is_class(p)) {
            t = AType::simple(AType::Class);
            t.name = bump().text;
        } else if (p.is_ident("ostream")) {
            bump();
            t = AType::simple(AType::Ostream);
        } else if (p.is_ident("string")) {
            error("`std::string` wird nicht unterstützt (verwende `const char*`)");
        } else if (p.is_ident()) {
            error("unbekannter Typ `" + p.text + "`");
        } else {
            error("Typ erwartet, gefunden " + p.describe());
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
        if (peek().kind == TokKind::Int) {
            uint64_t v = bump().ival;
            if (v == 0) error("Arrays der Länge 0 sind nicht erlaubt");
            len = v;
        } else if (!at(P::RBracket)) {
            error("Array-Länge (Zahl) erwartet, gefunden " + peek().describe());
        }
        expect(P::RBracket);
        if (at(P::LBracket)) error("mehrdimensionale Arrays werden nicht unterstützt");
        AType a = AType::wrap(AType::Array, ty, false);
        a.len = len;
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
            Token t = bump();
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

    ClassDecl class_decl() {
        ClassDecl c;
        c.span = span();
        c.is_struct = bump().is_kw(Kw::Struct);
        c.name = ident();
        classes_.insert(c.name);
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
            b.name = ident();
            if (!classes_.count(b.name)) fail("unbekannte Basisklasse `" + b.name + "`", b.span);
            if (at(P::Comma)) error("Mehrfachvererbung wird nicht unterstützt");
            c.base = b;
        }
        expect(P::LBrace);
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
            member(c.name, access, c.members);
        }
        expect(P::Semi);
        return c;
    }

    void member(const std::string& cls, Access access, std::vector<Member>& out) {
        Span sp = span();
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

    std::vector<ExprP> brace_list() {
        expect(P::LBrace);
        std::vector<ExprP> items;
        while (!at(P::RBrace)) {
            items.push_back(assign());
            if (!eat(P::Comma)) break;
        }
        expect(P::RBrace);
        return items;
    }

    /// Argumente bis `)` (die öffnende Klammer ist schon gelesen).
    std::vector<ExprP> call_args() {
        std::vector<ExprP> args;
        while (!at(P::RParen)) {
            args.push_back(assign());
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
            b.stmts.push_back(stmt());
        }
        return b;
    }

    bool is_decl_start() const {
        const Token& t = peek();
        if (t.kind == TokKind::Kw) {
            return is_type_keyword(t) || t.kw == Kw::Const || t.kw == Kw::Auto || t.kw == Kw::Static;
        }
        if (is_class(t)) {
            const Token& n = peek(1);
            return n.is_ident() || n.is_p(P::Star) || n.is_p(P::Amp) || n.is_kw(Kw::Const);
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
        auto s = std::make_unique<Stmt>();
        s->kind = SK::Decl;
        s->span = sp;
        s->decls = var_decls_rest(name, ty, k, base, k0, sp);
        return s;
    }

    StmtP stmt() {
        auto s = std::make_unique<Stmt>();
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
                    auto init = std::make_unique<Stmt>();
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

    ExprP binary(int min_prec) {
        ExprP lhs = unary();
        BinOp op;
        int prec;
        while (binop_of(peek(), op, prec) && prec >= min_prec) {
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
        if (is_class(t)) {
            const Token& n = peek(2);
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
            e->type = t;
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
            e->type = cast_type();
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
                n->s1 = ident();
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
            ExprP e = expr();
            expect(P::RParen);
            return e;
        }
        if (eat_kw(Kw::StaticCast)) {
            ExprP e = mk(EK::Cast, sp);
            expect(P::Lt);
            e->type = cast_type();
            expect(P::Gt);
            expect(P::LParen);
            e->a = expr();
            expect(P::RParen);
            return e;
        }
        if (is_type_keyword(peek())) {
            // funktionale Umwandlung `int(x)` bzw. `double{x}`
            ExprP e = mk(EK::Construct, sp);
            e->type = builtin_type();
            e->flag = at(P::LBrace);
            if (e->flag) {
                e->args = brace_list();
            } else {
                expect(P::LParen);
                e->args = call_args();
            }
            return e;
        }
        if (is_class(peek())) {
            std::string n = bump().text;
            if (eat(P::ColonColon)) {
                ExprP e = mk(EK::Scoped, sp);
                e->s1 = n;
                e->s2 = fn_name().display();
                return e;
            }
            ExprP e = mk(EK::Construct, sp);
            e->type = AType::simple(AType::Class);
            e->type.name = n;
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

Program parse(const std::string& src) {
    std::vector<Token> raw = lex(src);
    std::vector<Token> tokens;
    tokens.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i].is_ident("std") && i + 1 < raw.size() && raw[i + 1].is_p(P::ColonColon)) {
            ++i;
            continue;
        }
        tokens.push_back(raw[i]);
    }
    return Parser(std::move(tokens)).program();
}

}  // namespace cpp2c
