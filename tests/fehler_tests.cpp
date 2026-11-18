// Fehlermeldungen des Compilers.

#include "compiler.hpp"
#include "test.hpp"

using cpp2c::CompileError;

namespace {

std::string fehler(const std::string& src) {
    try {
        cpp2c::compile(src);
    } catch (const CompileError& e) {
        return e.msg();
    }
    throw test::Failure{"  hätte fehlschlagen sollen:\n  " + src};
}

void erwarte(const std::string& src, const std::string& teil) {
    std::string m = fehler(src);
    if (m.find(teil) == std::string::npos) {
        throw test::Failure{"  erwartet `" + teil + "`, Meldung war: " + m};
    }
}

/// Alle Meldungen, in der gemeldeten Reihenfolge.
std::vector<std::string> alle(const std::string& src) {
    try {
        cpp2c::compile(src);
    } catch (const cpp2c::CompileErrors& es) {
        std::vector<std::string> v;
        for (const auto& e : es.all()) v.push_back(e.msg());
        return v;
    } catch (const CompileError& e) {
        return {e.msg()};
    }
    throw test::Failure{"  hätte fehlschlagen sollen:\n  " + src};
}

bool ok(const std::string& src) {
    try {
        cpp2c::compile(src);
        return true;
    } catch (const CompileError&) {
        return false;
    }
}

}  // namespace

TEST(zugriffsrechte) {
    erwarte("class A { int x; }; int main() { A a; a.x = 1; }", "`A::x` ist privat");
    erwarte("class A { protected: int x; }; class B : public A {}; int main() { B b; return b.x; }", "geschützt");
    erwarte("class A { A() {} }; int main() { A a; }", "`A::A` ist privat");
    CHECK(ok("class A { int x = 1; friend int f(A& a); }; int f(A& a) { return a.x; }"
             "class B { protected: int y = 2; }; class C : public B { public: int g() { return y; } };"
             "int main() { A a; C c; return f(a) + c.g(); }"));
}

TEST(abstrakte_klassen_und_override) {
    erwarte("class A { public: virtual void f() = 0; }; int main() { A a; }", "abstrakten Klasse `A`");
    erwarte("class A { public: virtual void f() = 0; }; class B : public A {}; int main() { B* b = new B(); }",
            "abstrakten Klasse `B`");
    erwarte("class A { public: void f() override {} }; int main() {}", "überschreibt aber keine");
    erwarte("class A { public: virtual int f() { return 1; } }; class B : public A { public: double f() { return 1; } };"
            " int main() {}",
            "anderem Rückgabetyp");
}

TEST(konstruktoren) {
    erwarte("class A { public: A(int x) {} }; int main() { A a; }", "keinen Standardkonstruktor");
    erwarte("class A { public: A(int) {} }; class B : public A { public: B() {} }; int main() {}",
            "keinen Standardkonstruktor");
    erwarte("class A { public: A(int a) : y(a) {} int x; }; int main() {}", "weder Basisklasse noch Feld");
    erwarte("class A {}; int main() { A a(); }", "deklariert in C++ eine Funktion");
}

TEST(const_korrektheit) {
    erwarte("class A { public: void f() {} }; int main() { const A a; a.f(); }", "keine `const`-Methode");
    erwarte("class A { int x; public: void f() const { x = 1; } }; int main() {}", "Zuweisung an einen `const`-Wert");
    erwarte("int main() { const int x = 1; x = 2; }", "`const`-Wert");
    erwarte("void f(int& r) {} int main() { const int x = 1; f(x); }", "keine passende Überladung");
}

TEST(ueberladung) {
    erwarte("int f(int a) { return a; } int f(double a) { return 1; } int main() { f(1L); }", "mehrdeutig");
    erwarte("void f(int& r) {} int main() { f(3); }", "keine passende Überladung von `f` für (int)");
    erwarte("int main() { undefiniert(); }", "unbekannte Funktion `undefiniert`");
    erwarte("class A { public: int g(); }; int main() { A a; a.g(); }", "deklariert, aber nicht definiert");
}

TEST(typfehler) {
    erwarte("class A {}; class B : public A {}; int main() { B* b = new A(); }", "`A*` kann nicht in `B*`");
    erwarte("int main() { int x = 1; x.y = 2; }", "`.` braucht ein Objekt");
    erwarte("class A {}; int main() { A a; A* p = &a; p.x; }", "`->` statt `.`");
    erwarte("class A {}; int main() { A a, b; a + b; }", "kein passender `operator+`");
    erwarte("int main() { const char* s = \"x\"; char* t = s; }", "`const` würde verloren gehen");
}

TEST(nicht_unterstuetztes) {
    erwarte("enum Farbe { Rot }; int main() {}", "`enum` wird von dieser C++-Teilmenge nicht unterstützt");
    erwarte("int main() { switch (1) {} }", "`switch`");
    erwarte("template<> struct Z {}; int main() {}", "explizite Spezialisierungen");
    erwarte("struct A { template <class T> class B {}; }; int main() {}", "Member-Klassentemplates");
    erwarte("#pragma once\n#line 3\n#foo\nint main() {}", "unbekannte Präprozessor-Direktive `#foo`");
    erwarte("int main() { std::string s; }", "std::string");
    erwarte("class A {}; class B : private A {}; int main() {}", "public");
}

TEST(templates) {
    erwarte("template <typename T> T g(T a, T b) { return a; } int main() { g(1, 2.5); }",
            "keine passende Überladung von `g` für (int, double)");
    erwarte("template <typename T, int N> struct F { T d[N]; }; int main() { F<int> f; }", "zu wenige Template-Argumente");
    erwarte("template <typename T> struct B { T x; }; int main() { B<int, int> b; }", "zu viele Template-Argumente");
    erwarte("template <int N> struct A {}; int main() { A<int> a; }", "muss ein konstanter Wert sein");
    erwarte("template <typename T> struct A {}; int main() { A a; }", "braucht Template-Argumente");
    // Fehler im Rumpf werden mit der Instanz gemeldet
    erwarte("template <typename T> T h(T a) { return a.wert(); } int main() { h(3); }",
            "(bei der Instanziierung von `h<int>`)");
    erwarte("template <typename T> struct S { void f() { T x = 1; x.y(); } }; int main() { S<int> s; s.f(); }",
            "(bei der Instanziierung von `S<int>`)");
    // ... aber nur, wenn die Methode benutzt wird
    CHECK(ok("template <typename T> struct S { void f() { T x = 1; x.y(); } }; int main() { S<int> s; }"));
    erwarte("struct K { static int n; }; int main() { return K::n; }", "wird benutzt, aber nie definiert");
    CHECK(ok("struct K { static int n; }; int main() { return 0; }"));
}

TEST(spezialisierungen) {
    erwarte("template <class T> struct A {}; void f(A<int>* p) {} template <> struct A<int> {}; int main() {}",
            "Spezialisierung von `A<int>` nach ihrer ersten Verwendung");
    erwarte("template <class T> struct A {}; template <> struct A<int> {}; template <> struct A<int> {}; int main() {}",
            "`A<int>` ist mehrfach spezialisiert");
    erwarte("template <class A, class B> struct P {}; template <class T> struct P<T, int> {};"
            " template <class T> struct P<int, T> {}; int main() { P<int, int> p; }",
            "mehrere partielle Spezialisierungen passen gleich gut zu `P<int, int>`");
    erwarte("template <class T> T f(T x) { return x; } template <class T> T* f<T*>(T* x) { return x; } int main() {}",
            "partielle Spezialisierungen von Funktionstemplates gibt es in C++ nicht");
    erwarte("template <> struct Nix<int> {}; int main() {}", "`Nix` ist kein bekanntes Klassentemplate");
    erwarte("template <int N> struct E { static const int w = E<N + 1>::w; }; int main() { return E<0>::w; }",
            "zu tief verschachtelt");
    erwarte("template <class T, class U> struct Q {}; template <class T, class U> struct Q<T, int> {}; int main() {}",
            "Template-Parameter `U` kommt in der partiellen Spezialisierung nicht vor");
    erwarte("template <class T> T g(T x) { return x; } template <> double g(int x) { return x; } int main() {}",
            "keine passende Deklaration eines Funktionstemplates");
    erwarte("template <class T> struct K { void f(); }; void K<int>::f() {} int main() {}",
            "`K<int>` ist keine explizite Spezialisierung");
    erwarte("template <int N> struct F { int d[N - 3]; }; int main() { F<2> f; }", "Array-Länge muss positiv sein");
    // ein Fehler im primären Template stört nicht, wenn eine Spezialisierung greift
    CHECK(ok("template <class T> struct S { void f() { T x; x.kaputt(); } }; template <> struct S<int> { void f() {} };"
             " int main() { S<int> s; s.f(); }"));
}

TEST(member_templates) {
    erwarte("struct A { template <class T> virtual void f(T x) {} }; int main() {}", "können nicht `virtual` sein");
    erwarte("struct A { template <class T> void f(T x); }; int main() { A a; a.f(1); }",
            "Member-Template `f` ist deklariert, aber nicht definiert");
    erwarte("struct A { template <class T> void f(T x) {} }; template <class T> void A::g(T x) {} int main() {}",
            "keine passende Deklaration des Member-Templates `A::g`");
    erwarte("struct A { template <class T> void f(T x) { x.kaputt(); } }; int main() { A a; a.f(1); }",
            "(bei der Instanziierung von `A::f<int>`)");
    erwarte("struct A { template <class T> T f() { return T(); } }; int main() { A a; return a.f(); }",
            "keine passende Überladung von `f`");
    erwarte("struct A { template <class T> A(T x) {} }; int main() { A a; }", "keinen Standardkonstruktor");
    erwarte("struct A { template <class T> void f(T x) {} }; template <class T> void A::f(T x) {} int main() {}",
            "ist schon definiert");
    // nur instanziiert, wenn benutzt
    CHECK(ok("struct A { template <class T> void f(T x) { x.kaputt(); } }; int main() { A a; }"));
}

TEST(variadisch) {
    erwarte("void g(int x) {} template <class... Ts> void f(Ts... a) { g(a); } int main() { f(1); }",
            "Parameterpack `a` muss mit `...` expandiert werden (bei der Instanziierung von `f<int>`)");
    erwarte("template <class T> void f(T x) { f(x...); } int main() { f(1); }", "ohne Parameterpack");
    erwarte("template <class... Ts> int f(Ts... a) { return (a + ...); } int main() { return f(); }",
            "leerer Fold-Ausdruck mit `+`");
    erwarte("template <class... Ts, class T> void f(T x) {} int main() {}", "muss der letzte Template-Parameter sein");
    erwarte("template <class T> int f(T x) { return sizeof...(x); } int main() { return f(1); }",
            "`sizeof...(x)` braucht ein Parameterpack");
    erwarte("int main() { int x = 1; return (x + ...); }", "Fold-Ausdrücke sind nur in Templates");
    erwarte("auto f() { return f(); } int main() { return f(); }", "Rückgabetyp von `f` ist noch nicht bekannt");
    erwarte("template <class... Ts> struct T; int main() { T<int> t; }", "nur deklariert, aber nicht definiert");
    CHECK(ok("auto f(int x) { return x * 2.5; } int main() { double d = f(2); return d > 4 ? 0 : 1; }"));
}

TEST(verschachtelte_klassen) {
    erwarte("class A { struct P { int x; }; public: A() {} }; int main() { A::P p; p.x = 1; }", "`A::P` ist privat");
    erwarte("class A { public: A() {} }; int main() { A::Q q; }", "`A` hat keine verschachtelte Klasse `Q`");
    erwarte("template <class T> struct L { struct K { T w; }; }; int main() { L<int>::Z z; }",
            "`L<int>` hat keine verschachtelte Klasse `Z`");
    erwarte("class A { int x; public: struct B { int f(A& a) { return a.x; } }; }; struct C { int f(A& a) { return a.x; } };"
            " int main() {}",
            "`A::x` ist privat");
    erwarte("class A { public: class B; }; int main() { A::B b; }", "unvollständig");
    CHECK(ok("class A { int x; public: A() : x(1) {} struct B { int f(const A& a) const { return a.x; } }; };"
             " int main() { A a; A::B b; return b.f(a) - 1; }"));
}

TEST(praeprozessor) {
    erwarte("#define F(a, b) a + b\nint main() { return F(1); }", "Makro `F` erwartet 2 Argument(e), bekommen 1");
    erwarte("#error Das ist ein Test\n", "#error Das ist ein Test");
    erwarte("#include \"gibtsnicht.h\"\n", "Header \"gibtsnicht.h\" nicht gefunden");
    erwarte("#include <gibtsnicht>\n", "Header <gibtsnicht> nicht gefunden");
    erwarte("#if 1\nint main() {}\n", "`#if` ohne `#endif`");
    erwarte("#endif\n", "`#endif` ohne passendes `#if`");
    erwarte("#define X 1\n#define X 2\n", "schon anders definiert");
    erwarte("#if 1 / 0\n#endif\n", "Division durch null");
    erwarte("int main() { int @ = 1; }", "unerwartetes Zeichen `@`");
    erwarte("#define C(a) a##+\nint main() { C(1); }", "`##` ergibt kein gültiges Token");
    CHECK(ok("#include <iostream>\n#include <cmath>\n#if 0\nhier stört nichts: @ ä \n#endif\nint main() {}"));
    std::vector<std::string> w;
    cpp2c::CompileOptions o;
    o.warnings = &w;
    cpp2c::compile("#warning achtung\nint main() {}", o);
    CHECK_EQ(w.size(), 1u);
    CHECK(w[0].find("warnung: achtung") != std::string::npos);
}

TEST(mehrere_fehler_syntax) {
    // Nach einem Syntaxfehler geht es an der nächsten sicheren Stelle weiter.
    auto v = alle(
        "class A {\n"
        "  int f() { return 1 }\n"          // `;` fehlt vor `}`
        "  int g() { return 2; }\n"
        "}\n"                               // `;` nach der Klasse fehlt
        "int main() {\n"
        "  int a = 1\n"                     // `;` fehlt am Zeilenende
        "  int b = (a + 2;\n"               // `)` fehlt
        "  for (int i = 0; i < 3; i++ { }\n"
        "  return a;\n"
        "}\n");
    CHECK_EQ(v.size(), 5u);
    CHECK(v[0].find("`;` erwartet, gefunden `}`") != std::string::npos);
    CHECK(v[1].find("`;` erwartet, gefunden `int`") != std::string::npos);
    CHECK(v[3].find("`)` erwartet") != std::string::npos);
    CHECK(v[4].find("`)` erwartet") != std::string::npos);
    // Fehler am Dateiende: nur eine Meldung
    CHECK_EQ(alle("int main() { return 0;").size(), 1u);
    // nicht unterstützte Schlüsselwörter: alle auf einmal
    CHECK_EQ(alle("int main() { switch (1) {} goto x; }").size(), 2u);
}

TEST(mehrere_fehler_praeprozessor) {
    auto v = alle(
        "#include \"gibtsnicht.h\"\n"
        "#define F(x) (x)\n"
        "#define G(x, ) x\n"                 // Parameter fehlt
        "#if 1 +\n"                          // kaputte Bedingung: gilt als falsch ...
        "int a = 1;\n"
        "#elif\n"                            // ... `#elif` ohne Bedingung
        "#endif\n"
        "#foo\n"
        "#error eins\n"
        "#error zwei\n"
        "int main() { int q = F(1, 2); const char* s = \"offen;\n"
        "  char c = 'ab'; return q; }\n"
        "#ifdef X\n");
    CHECK_EQ(v.size(), 11u);
    CHECK(v[0].find("nicht gefunden") != std::string::npos);
    CHECK(v[1].find("Makroparameter erwartet") != std::string::npos);
    CHECK(v[2].find("unvollständiger Ausdruck in `#if`") != std::string::npos);
    CHECK(v[3].find("`#elif` ohne Bedingung") != std::string::npos);
    CHECK(v[4].find("unbekannte Präprozessor-Direktive `#foo`") != std::string::npos);
    CHECK_EQ(v[5], std::string("#error eins"));
    CHECK_EQ(v[6], std::string("#error zwei"));
    CHECK(v[7].find("Makro `F` erwartet 1") != std::string::npos);
    CHECK(v[8].find("nicht abgeschlossenes Literal") != std::string::npos);
    CHECK(v[9].find("genau ein Byte") != std::string::npos);
    CHECK(v[10].find("`#if` ohne `#endif`") != std::string::npos);
    // Präprozessor-Fehler beenden die Übersetzung vor dem Parser: kein Syntaxfehler dazu
    CHECK_EQ(alle("#error halt\nint main( {").size(), 1u);
    CHECK_EQ(alle("/* offen\nint main() {}").size(), 1u);
}

TEST(mehrere_fehler_semantik) {
    auto v = alle(
        "class K { public: K(int x) : x_(x) {} void f(int) {} private: int x_; };\n"
        "int h(int a) { return *a; }\n"
        "int main() {\n"
        "  K k(1);\n"
        "  k.f(\"a\");\n"
        "  k.x_ = 2;\n"
        "  K z(\"z\");\n"                 // z ist danach unbekannt ...
        "  z.f(1);\n"                       // ... aber das ist kein eigener Fehler
        "  int y = k.g();\n"
        "  y = 3;\n"                        // Folgefehler, wird verworfen
        "  return w;\n"
        "}\n");
    CHECK_EQ(v.size(), 6u);
    CHECK(v[0].find("nicht anwendbar") != std::string::npos);      // Zeile 2, vor main
    CHECK(v[1].find("Überladung von `f`") != std::string::npos);
    CHECK(v[2].find("`K::x_` ist privat") != std::string::npos);
    CHECK(v[3].find("Überladung von `K`") != std::string::npos);
    CHECK(v[4].find("keine Methode `g`") != std::string::npos);
    CHECK(v[5].find("unbekannter Name `w`") != std::string::npos);
    // Ein vergifteter Name gilt nur in seinem Block
    auto w = alle("int f() { { int x = \"a\"; } return x; } int main() { return f(); }");
    CHECK_EQ(w.size(), 2u);
    CHECK(w[1].find("unbekannter Name `x`") != std::string::npos);
    // Fehler in mehreren Funktionen und Template-Instanzen
    auto t = alle("template <class T> T eins(T x) { return x.wert; }\n"
                  "int a() { return \"a\"; }\n"
                  "int main() { return eins(1) + a(); }");
    CHECK_EQ(t.size(), 2u);
    CHECK(t[0].find("bei der Instanziierung von `eins<int>`") != std::string::npos);
}

TEST(mehrere_fehler_hoechstzahl_und_darstellung) {
    std::string src = "int main() {\n";
    for (int i = 0; i < 80; ++i) src += "  int x" + std::to_string(i) + " = \"a\";\n";
    src += "}\n";
    auto v = alle(src);
    CHECK_EQ(v.size(), cpp2c::Diagnostics::kLimit + 1);
    CHECK(v.back().find("zu viele Fehler") != std::string::npos);
    try {
        cpp2c::compile("int main() { int a = \"x\"; return b; }");
        CHECK(false);
    } catch (const CompileError& e) {
        std::string text = e.render("int main() { int a = \"x\"; return b; }", "t.cpp");
        CHECK(text.find("2 Fehler gefunden.") != std::string::npos);
        CHECK(text.find("unbekannter Name `b`") != std::string::npos);
    }
}

TEST(position_und_darstellung) {
    std::string src = "class A {\n  int x;\n};\nint main() {\n  A a;\n  a.x = 3;\n}\n";
    try {
        cpp2c::compile(src);
        CHECK(false);
    } catch (const CompileError& e) {
        CHECK_EQ(e.span().line, 6);
        CHECK_EQ(e.span().col, 4);
        std::string text = e.render(src, "test.cpp");
        CHECK(text.find("--> test.cpp:6:4") != std::string::npos);
        CHECK(text.find("6 |   a.x = 3;") != std::string::npos);
    }
}

TEST_MAIN
