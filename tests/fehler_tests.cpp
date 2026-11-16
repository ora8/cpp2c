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
    erwarte("template<> struct Z {}; int main() {}", "Spezialisierungen");
    erwarte("struct A { template <class T> void f(T x) {} }; int main() {}", "Member-Templates");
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
