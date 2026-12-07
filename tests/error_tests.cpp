// Error messages of the compiler.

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
    throw test::Failure{"  should have failed:\n  " + src};
}

void erwarte(const std::string& src, const std::string& teil) {
    std::string m = fehler(src);
    if (m.find(teil) == std::string::npos) {
        throw test::Failure{"  expected `" + teil + "`, message was: " + m};
    }
}

/// All messages, in the order reported.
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
    throw test::Failure{"  should have failed:\n  " + src};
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
    erwarte("class A { int x; }; int main() { A a; a.x = 1; }", "`A::x` is private");
    erwarte("class A { protected: int x; }; class B : public A {}; int main() { B b; return b.x; }", "protected");
    erwarte("class A { A() {} }; int main() { A a; }", "`A::A` is private");
    CHECK(ok("class A { int x = 1; friend int f(A& a); }; int f(A& a) { return a.x; }"
             "class B { protected: int y = 2; }; class C : public B { public: int g() { return y; } };"
             "int main() { A a; C c; return f(a) + c.g(); }"));
}

TEST(abstrakte_klassen_und_override) {
    erwarte("class A { public: virtual void f() = 0; }; int main() { A a; }", "abstract class `A`");
    erwarte("class A { public: virtual void f() = 0; }; class B : public A {}; int main() { B* b = new B(); }",
            "abstract class `B`");
    erwarte("class A { public: void f() override {} }; int main() {}", "but does not override");
    erwarte("class A { public: virtual int f() { return 1; } }; class B : public A { public: double f() { return 1; } };"
            " int main() {}",
            "different return type");
}

TEST(konstruktoren) {
    erwarte("class A { public: A(int x) {} }; int main() { A a; }", "no default constructor");
    erwarte("class A { public: A(int) {} }; class B : public A { public: B() {} }; int main() {}",
            "no default constructor");
    erwarte("class A { public: A(int a) : y(a) {} int x; }; int main() {}", "neither a base class nor a field");
    erwarte("class A {}; int main() { A a(); }", "declares a function in C++");
}

TEST(const_korrektheit) {
    erwarte("class A { public: void f() {} }; int main() { const A a; a.f(); }", "not a `const` method");
    erwarte("class A { int x; public: void f() const { x = 1; } }; int main() {}", "assignment to a `const` value");
    erwarte("int main() { const int x = 1; x = 2; }", "`const` value");
    erwarte("void f(int& r) {} int main() { const int x = 1; f(x); }", "no matching overload");
}

TEST(ueberladung) {
    erwarte("int f(int a) { return a; } int f(double a) { return 1; } int main() { f(1L); }", "ambiguous");
    erwarte("void f(int& r) {} int main() { f(3); }", "no matching overload of `f` for (int)");
    erwarte("int main() { undefiniert(); }", "unknown function `undefiniert`");
    erwarte("class A { public: int g(); }; int main() { A a; a.g(); }", "declared but not defined");
}

TEST(typfehler) {
    erwarte("class A {}; class B : public A {}; int main() { B* b = new A(); }", "`A*` cannot be converted to `B*`");
    erwarte("int main() { int x = 1; x.y = 2; }", "`.` needs an object");
    erwarte("class A {}; int main() { A a; A* p = &a; p.x; }", "`->` instead of `.`");
    erwarte("class A {}; int main() { A a, b; a + b; }", "no matching `operator+`");
    erwarte("int main() { const char* s = \"x\"; char* t = s; }", "`const` would be lost");
}

TEST(nicht_unterstuetztes) {
    erwarte("enum Farbe { Rot }; int main() {}", "`enum` is not supported by this C++ subset");
    erwarte("int main() { switch (1) {} }", "`switch`");
    erwarte("template<> struct Z {}; int main() {}", "explicit specializations");
    erwarte("struct A { template <class T> class B {}; }; int main() {}", "member class templates");
    erwarte("#pragma once\n#line 3\n#foo\nint main() {}", "unknown preprocessor directive `#foo`");
    erwarte("int main() { std::string s; }", "std::string");
    erwarte("class A {}; class B : private A {}; int main() {}", "public");
}

TEST(templates) {
    erwarte("template <typename T> T g(T a, T b) { return a; } int main() { g(1, 2.5); }",
            "no matching overload of `g` for (int, double)");
    erwarte("template <typename T, int N> struct F { T d[N]; }; int main() { F<int> f; }", "too few template arguments");
    erwarte("template <typename T> struct B { T x; }; int main() { B<int, int> b; }", "too many template arguments");
    erwarte("template <int N> struct A {}; int main() { A<int> a; }", "must be a constant value");
    erwarte("template <typename T> struct A {}; int main() { A a; }", "needs template arguments");
    // errors in the body are reported with the instance
    erwarte("template <typename T> T h(T a) { return a.wert(); } int main() { h(3); }",
            "(in the instantiation of `h<int>`)");
    erwarte("template <typename T> struct S { void f() { T x = 1; x.y(); } }; int main() { S<int> s; s.f(); }",
            "(in the instantiation of `S<int>`)");
    // ... but only if the method is used
    CHECK(ok("template <typename T> struct S { void f() { T x = 1; x.y(); } }; int main() { S<int> s; }"));
    erwarte("struct K { static int n; }; int main() { return K::n; }", "is used but never defined");
    CHECK(ok("struct K { static int n; }; int main() { return 0; }"));
}

TEST(spezialisierungen) {
    erwarte("template <class T> struct A {}; void f(A<int>* p) {} template <> struct A<int> {}; int main() {}",
            "specialization of `A<int>` after its first use");
    erwarte("template <class T> struct A {}; template <> struct A<int> {}; template <> struct A<int> {}; int main() {}",
            "`A<int>` is specialized more than once");
    erwarte("template <class A, class B> struct P {}; template <class T> struct P<T, int> {};"
            " template <class T> struct P<int, T> {}; int main() { P<int, int> p; }",
            "several partial specializations match `P<int, int>` equally well");
    erwarte("template <class T> T f(T x) { return x; } template <class T> T* f<T*>(T* x) { return x; } int main() {}",
            "partial specializations of function templates do not exist in C++");
    erwarte("template <> struct Nix<int> {}; int main() {}", "`Nix` is not a known class template");
    erwarte("template <int N> struct E { static const int w = E<N + 1>::w; }; int main() { return E<0>::w; }",
            "nested too deeply");
    erwarte("template <class T, class U> struct Q {}; template <class T, class U> struct Q<T, int> {}; int main() {}",
            "template parameter `U` does not occur in the partial specialization");
    erwarte("template <class T> T g(T x) { return x; } template <> double g(int x) { return x; } int main() {}",
            "no matching function template declaration");
    erwarte("template <class T> struct K { void f(); }; void K<int>::f() {} int main() {}",
            "`K<int>` is not an explicit specialization");
    erwarte("template <int N> struct F { int d[N - 3]; }; int main() { F<2> f; }", "array length must be positive");
    // an error in the primary template does no harm if a specialization applies
    CHECK(ok("template <class T> struct S { void f() { T x; x.kaputt(); } }; template <> struct S<int> { void f() {} };"
             " int main() { S<int> s; s.f(); }"));
}

TEST(member_templates) {
    erwarte("struct A { template <class T> virtual void f(T x) {} }; int main() {}", "cannot be `virtual`");
    erwarte("struct A { template <class T> void f(T x); }; int main() { A a; a.f(1); }",
            "member template `f` is declared but not defined");
    erwarte("struct A { template <class T> void f(T x) {} }; template <class T> void A::g(T x) {} int main() {}",
            "no matching declaration of the member template `A::g`");
    erwarte("struct A { template <class T> void f(T x) { x.kaputt(); } }; int main() { A a; a.f(1); }",
            "(in the instantiation of `A::f<int>`)");
    erwarte("struct A { template <class T> T f() { return T(); } }; int main() { A a; return a.f(); }",
            "no matching overload of `f`");
    erwarte("struct A { template <class T> A(T x) {} }; int main() { A a; }", "no default constructor");
    erwarte("struct A { template <class T> void f(T x) {} }; template <class T> void A::f(T x) {} int main() {}",
            "is already defined");
    // only instantiated when used
    CHECK(ok("struct A { template <class T> void f(T x) { x.kaputt(); } }; int main() { A a; }"));
}

TEST(variadisch) {
    erwarte("void g(int x) {} template <class... Ts> void f(Ts... a) { g(a); } int main() { f(1); }",
            "parameter pack `a` must be expanded with `...` (in the instantiation of `f<int>`)");
    erwarte("template <class T> void f(T x) { f(x...); } int main() { f(1); }", "without a parameter pack");
    erwarte("template <class... Ts> int f(Ts... a) { return (a + ...); } int main() { return f(); }",
            "empty fold expression with `+`");
    erwarte("template <class... Ts, class T> void f(T x) {} int main() {}", "must be the last template parameter");
    erwarte("template <class T> int f(T x) { return sizeof...(x); } int main() { return f(1); }",
            "`sizeof...(x)` needs a parameter pack");
    erwarte("int main() { int x = 1; return (x + ...); }", "fold expressions are only allowed in templates");
    erwarte("auto f() { return f(); } int main() { return f(); }", "return type of `f` is not known yet");
    erwarte("template <class... Ts> struct T; int main() { T<int> t; }", "only declared but not defined");
    CHECK(ok("auto f(int x) { return x * 2.5; } int main() { double d = f(2); return d > 4 ? 0 : 1; }"));
}

TEST(verschachtelte_klassen) {
    erwarte("class A { struct P { int x; }; public: A() {} }; int main() { A::P p; p.x = 1; }", "`A::P` is private");
    erwarte("class A { public: A() {} }; int main() { A::Q q; }", "`A` has no nested class `Q`");
    erwarte("template <class T> struct L { struct K { T w; }; }; int main() { L<int>::Z z; }",
            "`L<int>` has no nested class `Z`");
    erwarte("class A { int x; public: struct B { int f(A& a) { return a.x; } }; }; struct C { int f(A& a) { return a.x; } };"
            " int main() {}",
            "`A::x` is private");
    erwarte("class A { public: class B; }; int main() { A::B b; }", "incomplete");
    CHECK(ok("class A { int x; public: A() : x(1) {} struct B { int f(const A& a) const { return a.x; } }; };"
             " int main() { A a; A::B b; return b.f(a) - 1; }"));
}

TEST(praeprozessor) {
    erwarte("#define F(a, b) a + b\nint main() { return F(1); }", "macro `F` expects 2 argument(s), got 1");
    erwarte("#error This is a test\n", "#error This is a test");
    erwarte("#include \"gibtsnicht.h\"\n", "Header \"gibtsnicht.h\" not found");
    erwarte("#include <gibtsnicht>\n", "Header <gibtsnicht> not found");
    erwarte("#if 1\nint main() {}\n", "`#if` without `#endif`");
    erwarte("#endif\n", "`#endif` without matching `#if`");
    erwarte("#define X 1\n#define X 2\n", "already defined differently");
    erwarte("#if 1 / 0\n#endif\n", "division by zero");
    erwarte("int main() { int @ = 1; }", "unexpected character `@`");
    erwarte("#define C(a) a##+\nint main() { C(1); }", "`##` does not produce a valid token");
    CHECK(ok("#include <iostream>\n#include <cmath>\n#if 0\nhier stört nichts: @ ä \n#endif\nint main() {}"));
    std::vector<std::string> w;
    cpp2c::CompileOptions o;
    o.warnings = &w;
    cpp2c::compile("#warning careful\nint main() {}", o);
    CHECK_EQ(w.size(), 1u);
    CHECK(w[0].find("warning: careful") != std::string::npos);
}

TEST(mehrere_fehler_syntax) {
    // After a syntax error parsing continues at the next safe point.
    auto v = alle(
        "class A {\n"
        "  int f() { return 1 }\n"          // `;` missing before `}`
        "  int g() { return 2; }\n"
        "}\n"                               // `;` after the class is missing
        "int main() {\n"
        "  int a = 1\n"                     // `;` missing at end of line
        "  int b = (a + 2;\n"               // `)` missing
        "  for (int i = 0; i < 3; i++ { }\n"
        "  return a;\n"
        "}\n");
    CHECK_EQ(v.size(), 5u);
    CHECK(v[0].find("`;` expected, found `}`") != std::string::npos);
    CHECK(v[1].find("`;` expected, found `int`") != std::string::npos);
    CHECK(v[3].find("`)` expected") != std::string::npos);
    CHECK(v[4].find("`)` expected") != std::string::npos);
    // error at end of file: only one message
    CHECK_EQ(alle("int main() { return 0;").size(), 1u);
    // unsupported keywords: all at once
    CHECK_EQ(alle("int main() { switch (1) {} goto x; }").size(), 2u);
}

TEST(mehrere_fehler_praeprozessor) {
    auto v = alle(
        "#include \"gibtsnicht.h\"\n"
        "#define F(x) (x)\n"
        "#define G(x, ) x\n"                 // parameter missing
        "#if 1 +\n"                          // broken condition: counts as false ...
        "int a = 1;\n"
        "#elif\n"                            // ... `#elif` without a condition
        "#endif\n"
        "#foo\n"
        "#error eins\n"
        "#error zwei\n"
        "int main() { int q = F(1, 2); const char* s = \"offen;\n"
        "  char c = 'ab'; return q; }\n"
        "#ifdef X\n");
    CHECK_EQ(v.size(), 11u);
    CHECK(v[0].find("not found") != std::string::npos);
    CHECK(v[1].find("macro parameter expected") != std::string::npos);
    CHECK(v[2].find("incomplete expression in `#if`") != std::string::npos);
    CHECK(v[3].find("`#elif` without a condition") != std::string::npos);
    CHECK(v[4].find("unknown preprocessor directive `#foo`") != std::string::npos);
    CHECK_EQ(v[5], std::string("#error eins"));
    CHECK_EQ(v[6], std::string("#error zwei"));
    CHECK(v[7].find("macro `F` expects 1") != std::string::npos);
    CHECK(v[8].find("unterminated literal") != std::string::npos);
    CHECK(v[9].find("exactly one byte") != std::string::npos);
    CHECK(v[10].find("`#if` without `#endif`") != std::string::npos);
    // preprocessor errors end the translation before the parser: no syntax error on top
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
        "  K z(\"z\");\n"                 // z is unknown afterwards ...
        "  z.f(1);\n"                       // ... but that is not an error of its own
        "  int y = k.g();\n"
        "  y = 3;\n"                        // follow-up error, is discarded
        "  return w;\n"
        "}\n");
    CHECK_EQ(v.size(), 6u);
    CHECK(v[0].find("not applicable") != std::string::npos);      // line 2, before main
    CHECK(v[1].find("overload of `f`") != std::string::npos);
    CHECK(v[2].find("`K::x_` is private") != std::string::npos);
    CHECK(v[3].find("overload of `K`") != std::string::npos);
    CHECK(v[4].find("no method `g`") != std::string::npos);
    CHECK(v[5].find("unknown name `w`") != std::string::npos);
    // A poisoned name is only poisoned within its block
    auto w = alle("int f() { { int x = \"a\"; } return x; } int main() { return f(); }");
    CHECK_EQ(w.size(), 2u);
    CHECK(w[1].find("unknown name `x`") != std::string::npos);
    // errors in several functions and template instances
    auto t = alle("template <class T> T eins(T x) { return x.wert; }\n"
                  "int a() { return \"a\"; }\n"
                  "int main() { return eins(1) + a(); }");
    CHECK_EQ(t.size(), 2u);
    CHECK(t[0].find("in the instantiation of `eins<int>`") != std::string::npos);
}

TEST(mehrere_fehler_hoechstzahl_und_darstellung) {
    std::string src = "int main() {\n";
    for (int i = 0; i < 80; ++i) src += "  int x" + std::to_string(i) + " = \"a\";\n";
    src += "}\n";
    auto v = alle(src);
    CHECK_EQ(v.size(), cpp2c::Diagnostics::kLimit + 1);
    CHECK(v.back().find("too many errors") != std::string::npos);
    try {
        cpp2c::compile("int main() { int a = \"x\"; return b; }");
        CHECK(false);
    } catch (const CompileError& e) {
        std::string text = e.render("int main() { int a = \"x\"; return b; }", "t.cpp");
        CHECK(text.find("2 errors found.") != std::string::npos);
        CHECK(text.find("unknown name `b`") != std::string::npos);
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
