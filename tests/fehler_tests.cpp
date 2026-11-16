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
    erwarte("template<class T> T f(T x) { return x; }", "nicht unterstützt");
    erwarte("#define N 3\nint main() {}", "Präprozessor");
    erwarte("int main() { std::string s; }", "std::string");
    erwarte("class A {}; class B : private A {}; int main() {}", "public");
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
