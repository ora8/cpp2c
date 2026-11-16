// Unit-Tests für Lexer, Parser, Typen und Codegenerierung.

#include "codegen.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "test.hpp"
#include "types.hpp"

using namespace cpp2c;
using namespace cpp2c::ast;

namespace {

bool throws(const std::function<void()>& f) {
    try {
        f();
    } catch (const CompileError&) {
        return true;
    }
    return false;
}

/// Ausdruck vollständig geklammert ausgeben.
std::string show(const Expr& e) {
    switch (e.kind) {
        case EK::Int: return std::to_string(e.ival);
        case EK::Name: return e.s1;
        case EK::Binary: return "(" + show(*e.a) + " " + binop_symbol(e.bop) + " " + show(*e.b) + ")";
        case EK::Unary: {
            static const char* names[] = {"Neg", "Plus", "Not", "BitNot", "Deref", "Addr",
                                          "PreInc", "PreDec", "PostInc", "PostDec"};
            return std::string("(") + names[static_cast<int>(e.uop)] + " " + show(*e.a) + ")";
        }
        case EK::Member: return show(*e.a) + (e.flag ? "->" : ".") + e.s1;
        case EK::Call: {
            std::string s = show(*e.a) + "(";
            for (size_t i = 0; i < e.args.size(); ++i) s += (i ? ", " : "") + show(*e.args[i]);
            return s + ")";
        }
        case EK::Assign: return "(" + show(*e.a) + " = " + show(*e.b) + ")";
        default: return "?";
    }
}

std::string expr_of(const std::string& src) {
    Program p = parse("int main() { " + src + "; }");
    const Stmt& s = *p.items.back().func.body->stmts[0];
    return show(*s.e);
}

}  // namespace

// ----- Lexer -----------------------------------------------------------------

TEST(lexer_operatoren_gierig) {
    auto t = lex("a->b::c <<= ++d");
    CHECK(t[1].is_p(P::Arrow));
    CHECK(t[3].is_p(P::ColonColon));
    CHECK(t[5].is_p(P::ShlEq));
    CHECK(t[6].is_p(P::PlusPlus));
    CHECK(t[7].is_ident("d"));
    CHECK(t[8].kind == TokKind::Eof);
}

TEST(lexer_zahlen) {
    auto t = lex("42 0x1F 010 1'000 3.5 2.0f 1e3 7ul");
    CHECK_EQ(t[0].ival, 42u);
    CHECK(!t[0].suf.non_decimal);
    CHECK_EQ(t[1].ival, 31u);
    CHECK(t[1].suf.non_decimal);
    CHECK_EQ(t[2].ival, 8u);
    CHECK_EQ(t[3].ival, 1000u);
    CHECK(t[4].kind == TokKind::Float && t[4].fval == 3.5 && !t[4].fsuf);
    CHECK(t[5].kind == TokKind::Float && t[5].fsuf);
    CHECK(t[6].kind == TokKind::Float && t[6].fval == 1000.0);
    CHECK(t[7].suf.is_unsigned && t[7].suf.longs == 1);
}

TEST(lexer_include_und_literale) {
    auto t = lex("#include <iostream>\n'a' '\\n' \"x\\ty\"");
    CHECK(t[0].kind == TokKind::Char && t[0].ival == 'a');
    CHECK(t[1].kind == TokKind::Char && t[1].ival == '\n');
    CHECK(t[2].kind == TokKind::Str && t[2].text == "x\ty");
    CHECK(throws([] { lex("#define X 1"); }));
    CHECK(throws([] { lex("template<class T>"); }));
    CHECK(throws([] { lex("/* offen"); }));
}

TEST(lexer_positionen_zaehlen_zeichen) {
    auto t = lex("// ä\n  \"ö\" x");
    CHECK(t[0].span == (Span{2, 3}));
    CHECK(t[1].span == (Span{2, 7}));
}

// ----- Parser ----------------------------------------------------------------

TEST(parser_rangfolge_wie_in_cpp) {
    CHECK_EQ(expr_of("a + b * c"), "(a + (b * c))");
    CHECK_EQ(expr_of("a & b == c"), "(a & (b == c))");  // `==` bindet stärker als `&`
    CHECK_EQ(expr_of("cout << a + 1 << b"), "((cout << (a + 1)) << b)");
    CHECK_EQ(expr_of("x = y = 3"), "(x = (y = 3))");
    CHECK_EQ(expr_of("p->f(1).g"), "p->f(1).g");
    CHECK_EQ(expr_of("-*p++"), "(Neg (Deref (PostInc p)))");
}

TEST(parser_deklaration_oder_ausdruck) {
    Program p = parse(
        "class P { public: P(int a) {} };"
        "int main() { P p(1); P* q = nullptr; P(2); int a = 1, *b, c[3]; }");
    const auto& stmts = p.items.back().func.body->stmts;
    CHECK(stmts[0]->kind == SK::Decl);
    CHECK(stmts[1]->kind == SK::Decl);
    CHECK(stmts[2]->kind == SK::Expr);
    CHECK_EQ(stmts[3]->decls.size(), 3u);
    CHECK(stmts[3]->decls[1].ty.kind == AType::Ptr);
    CHECK(stmts[3]->decls[2].ty.kind == AType::Array && stmts[3]->decls[2].ty.len == 3u);
}

TEST(parser_klasse_mit_allem) {
    Program p = parse(R"(
        class Form {
        public:
            Form(int x) : x_(x) {}
            virtual ~Form() {}
            virtual double flaeche() const = 0;
            static int anzahl;
            bool operator==(const Form& o) const { return x_ == o.x_; }
            friend ostream& operator<<(ostream& os, const Form& f);
        protected:
            int x_ = 0;
        };
        int Form::anzahl = 0;
        double Form::flaeche() const { return 0; })");
    CHECK_EQ(p.items[0].cls.members.size(), 7u);
    CHECK(p.items[1].kind == IK::StaticFieldDef);
    CHECK(p.items[2].kind == IK::OutOfLine);
}

TEST(parser_std_praefix_wird_entfernt) { CHECK_EQ(expr_of("std::cout << std::endl"), "(cout << endl)"); }

TEST(parser_fehler) {
    CHECK(throws([] { parse("int main() { int x = 1, 2; }"); }));
    CHECK(throws([] { parse("class A {}; int main() { A a(); }"); }));
    CHECK(throws([] { parse("int main() { std::string s; }"); }));
}

// ----- Typen -----------------------------------------------------------------

TEST(types_arithmetische_konvertierungen) {
    CHECK(common(Prim::Char, Prim::Short) == Prim::Int);
    CHECK(common(Prim::Int, Prim::UInt) == Prim::UInt);
    CHECK(common(Prim::Long, Prim::UInt) == Prim::Long);
    // LP64: long long kann nicht alle unsigned-long-Werte darstellen
    CHECK(common(Prim::LLong, Prim::ULong) == Prim::ULLong);
    CHECK(common(Prim::Int, Prim::Float) == Prim::Float);
    CHECK(promotes_to(Prim::Char, Prim::Int));
    CHECK(!promotes_to(Prim::Int, Prim::Long));
    CHECK(Type::ptr(Type::of(Prim::Int), true) == Type::ptr(Type::of(Prim::Int), true));
    CHECK(!(Type::ptr(Type::of(Prim::Int), true) == Type::ptr(Type::of(Prim::Int), false)));
}

// ----- Codegenerierung ---------------------------------------------------------

TEST(codegen_literale) {
    CHECK_EQ(c_string("a\"b\n??"), "\"a\\\"b\\n?\\?\"");
    CHECK_EQ(c_string("ä\x01"), "\"ä\\001\"");
    CHECK_EQ(c_char('\''), "'\\''");
    CHECK_EQ(c_char(0), "'\\000'");
}

TEST_MAIN
