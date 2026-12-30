// Error messages of the compiler.

#include "compiler.hpp"
#include "test.hpp"

using cpp2c::CompileError;

namespace {

std::string error_of(const std::string& src) {
    try {
        cpp2c::compile(src);
    } catch (const CompileError& e) {
        return e.msg();
    }
    throw test::Failure{"  should have failed:\n  " + src};
}

void expect(const std::string& src, const std::string& part) {
    std::string m = error_of(src);
    if (m.find(part) == std::string::npos) {
        throw test::Failure{"  expected `" + part + "`, message was: " + m};
    }
}

/// All messages, in the order reported.
std::vector<std::string> all_errors(const std::string& src) {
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

TEST(access_rights) {
    expect("class A { int x; }; int main() { A a; a.x = 1; }", "`A::x` is private");
    expect("class A { protected: int x; }; class B : public A {}; int main() { B b; return b.x; }", "protected");
    expect("class A { A() {} }; int main() { A a; }", "`A::A` is private");
    CHECK(ok("class A { int x = 1; friend int f(A& a); }; int f(A& a) { return a.x; }"
             "class B { protected: int y = 2; }; class C : public B { public: int g() { return y; } };"
             "int main() { A a; C c; return f(a) + c.g(); }"));
}

TEST(abstract_classes_and_override) {
    expect("class A { public: virtual void f() = 0; }; int main() { A a; }", "abstract class `A`");
    expect("class A { public: virtual void f() = 0; }; class B : public A {}; int main() { B* b = new B(); }",
            "abstract class `B`");
    expect("class A { public: void f() override {} }; int main() {}", "but does not override");
    expect("class A { public: virtual int f() { return 1; } }; class B : public A { public: double f() { return 1; } };"
            " int main() {}",
            "different return type");
}

TEST(constructors) {
    expect("class A { public: A(int x) {} }; int main() { A a; }", "no default constructor");
    expect("class A { public: A(int) {} }; class B : public A { public: B() {} }; int main() {}",
            "no default constructor");
    expect("class A { public: A(int a) : y(a) {} int x; }; int main() {}", "neither a base class nor a field");
    expect("class A {}; int main() { A a(); }", "declares a function in C++");
}

TEST(const_correctness) {
    expect("class A { public: void f() {} }; int main() { const A a; a.f(); }", "not a `const` method");
    expect("class A { int x; public: void f() const { x = 1; } }; int main() {}", "assignment to a `const` value");
    expect("int main() { const int x = 1; x = 2; }", "`const` value");
    expect("void f(int& r) {} int main() { const int x = 1; f(x); }", "no matching overload");
}

TEST(overloading) {
    expect("int f(int a) { return a; } int f(double a) { return 1; } int main() { f(1L); }", "ambiguous");
    expect("void f(int& r) {} int main() { f(3); }", "no matching overload of `f` for (int)");
    expect("int main() { undefined_fn(); }", "unknown function `undefined_fn`");
    expect("class A { public: int g(); }; int main() { A a; a.g(); }", "declared but not defined");
}

TEST(type_errors) {
    expect("class A {}; class B : public A {}; int main() { B* b = new A(); }", "`A*` cannot be converted to `B*`");
    expect("int main() { int x = 1; x.y = 2; }", "`.` needs an object");
    expect("class A {}; int main() { A a; A* p = &a; p.x; }", "`->` instead of `.`");
    expect("class A {}; int main() { A a, b; a + b; }", "no matching `operator+`");
    expect("int main() { const char* s = \"x\"; char* t = s; }", "`const` would be lost");
}

TEST(unsupported) {
    expect("int main() { co_await 1; }", "`co_await` is not supported by this C++ subset");
    expect("#include <string>\nthread_local std::string s;\nint main() {}",
           "`thread_local` is only supported for numbers, pointers and arrays of numbers, not for `string`");
    expect("int f() { return 3; }\nint main() { thread_local int x = f(); return x; }",
           "`thread_local` is only supported for numbers, pointers and arrays of numbers with a constant "
           "initializer");
    expect("thread_local int f() { return 1; }\nint main() {}",
           "`thread_local` is only allowed for variables");
    expect("struct K { thread_local int x; };\nint main() {}", "`thread_local` fields are not supported");
    expect("int main() { for (thread_local int i = 0; i < 2; ++i) {} }",
           "`thread_local` is not allowed here");
    expect("template<> struct Z {}; int main() {}", "explicit specializations");
    expect("struct A { template <typename T> class B {}; }; int main() {}", "member class templates");
    expect("#pragma once\n#line 3\n#foo\nint main() {}", "unknown preprocessor directive `#foo`");
    expect("int main() { std::string s; }", "std::string");
    expect("class A {}; class B : private A {}; int main() {}", "public");
}

TEST(concepts_and_decltype) {
    expect(
        "#include <concepts>\n#include <string>\ntemplate <std::integral T> T twice(T x) { return x + x; }\n"
        "int main() { twice(std::string(\"a\")); }",
        "the constraints of `twice<string>` are not satisfied");
    expect(
        "#include <concepts>\ntemplate <std::integral T> class Acc { T t; };\nint main() { Acc<double> a; }",
        "`Acc<double>`: the constraints of the class template are not satisfied");
    expect(
        "template <typename T> concept A = sizeof(T) > 1;\ntemplate <typename T> concept B = sizeof(T) < 8;\n"
        "template <A T> int f(T) { return 1; }\ntemplate <B T> int f(T) { return 2; }\n"
        "int main() { return f(4); }",
        "call of `f` is ambiguous");
    expect("template <Foo T> void f(T) {}\nint main() {}", "unknown concept `Foo`");
    expect(
        "#include <concepts>\nint main() { auto t = [](std::integral auto x) { return x * 2; }; return "
        "t(1.5); }",
        "the constraints of `operator()<double>` are not satisfied");
    expect(
        "#include <concepts>\ntemplate <std::integral... Ts> int sum(Ts... xs) { return (0 + ... + xs); }\n"
        "int main() { return sum(1, 2.5); }",
        "the constraints of `sum<int, double>` are not satisfied");
    expect(
        "#include <concepts>\ntemplate <typename T> requires !std::integral<T> void f(T) {}\nint main() {}",
        "a negation in a requires clause needs parentheses");
    expect("int main() { int x = 1; decltype(auto) y = x; y = 2.5; decltype(auto) z; }",
           "`decltype(auto)` needs exactly one initializer");
    expect("#include <utility>\nint g;\ndecltype(auto) f() { return std::move(g); }\nint main() { f(); }",
           "`decltype(auto)` returning `int&&` is not supported");
    expect("template <typename T> concept C = true;\ntemplate <typename T> concept C = false;\nint main() {}",
           "concept `C` is defined more than once");
    expect("template <typename T> concept C = true;\nint main() { return C<int, int>; }",
           "wrong number of arguments for the concept `C`");
}

TEST(enums) {
    expect("enum C { A }; int main() { C c = 1; }", "`int` cannot be converted to `C`");
    expect("enum class D { U }; int main() { int i = D::U; }", "`D` cannot be converted to `int`");
    expect("enum class D { U }; int main() { auto x = D::U + 1; }", "an `enum class` has only comparisons");
    expect("#include <iostream>\nenum class D { U }; int main() { std::cout << D::U; }", "cannot be printed");
    expect("enum class D : char { U = 300 }; int main() {}", "does not fit into `char`");
    expect("enum A { X }; enum B { X }; int main() {}", "`X` is declared more than once");
    expect("void a() { enum E { Q }; }\nvoid b() { enum E { R }; }\nint main() {}",
           "enum `E` is defined more than once (cpp2c declares the enums of functions in the enclosing scope)");
    expect("enum D; int main() {}", "an `enum` without a fixed underlying type cannot be declared without its values");
    expect("template <typename T> struct B { enum { size = sizeof(T) }; };\nint main() {}",
           "the value of `size` depends on a template parameter: not supported in an enum of a class template");
    expect("enum class D : int;\nint main() { return D::A; }", "unknown name `D::A`");
    expect("enum class D : double { U }; int main() {}", "must be an integer type");
}

TEST(switch_and_goto) {
    expect("int main() { int x = 1; switch (x) { case 1: int y = 2; break; case 2: break; } }",
           "jump to a `case` label crosses the initialization of `y`");
    expect("int main() { switch (1) { case 1: case 1: break; } }", "duplicate `case` value 1");
    expect("int main() { switch (1) { default: default: break; } }", "more than one `default`");
    expect("int main() { case 3: ; }", "`case` outside of a `switch`");
    expect("int main() { double d = 1; switch (d) { default: break; } }", "`switch` needs an integer value");
    expect("int main() { int n = 2; switch (1) { case n: break; } }",
           "a constant expression is required here");
    expect("int main() { goto nowhere; }", "label `nowhere` is not defined");
    expect("int main() { a: ; a: ; }", "label `a` is defined more than once");
}

TEST(templates) {
    expect("template <typename T> T g(T a, T b) { return a; } int main() { g(1, 2.5); }",
            "no matching overload of `g` for (int, double)");
    expect("template <typename T, int N> struct F { T d[N]; }; int main() { F<int> f; }", "too few template arguments");
    expect("template <typename T> struct B { T x; }; int main() { B<int, int> b; }", "too many template arguments");
    expect("template <int N> struct A {}; int main() { A<int> a; }", "must be a constant value");
    expect("template <typename T> struct A {}; int main() { A a; }", "needs template arguments");
    // errors in the body are reported with the instance
    expect("template <typename T> T h(T a) { return a.value(); } int main() { h(3); }",
            "(in the instantiation of `h<int>`)");
    expect("template <typename T> struct S { void f() { T x = 1; x.y(); } }; int main() { S<int> s; s.f(); }",
            "(in the instantiation of `S<int>`)");
    // ... but only if the method is used
    CHECK(ok("template <typename T> struct S { void f() { T x = 1; x.y(); } }; int main() { S<int> s; }"));
    expect("struct K { static int n; }; int main() { return K::n; }", "is used but never defined");
    expect("struct P { int x; }; struct K { static P p; }; int main() { return K::p.x; }",
           "static field `K::p` is used but never defined (e.g. `P K::p;`)");
    CHECK(ok("struct K { static int n; }; int main() { return 0; }"));
}

TEST(forwarding_references) {
    // `T&&` from an lvalue deduces `T = int&`, from an rvalue `T = int`: they conflict
    expect("template <typename T> void f(T&& a, T&& b) {}\nint main() { int x = 1; f(x, 1); }",
           "no matching overload of `f` for (int, int)");
    // in a constructor of a class template, `T&&` is no forwarding reference (no `Box<int&>`)
    expect("template <typename T> struct Box { Box(T&& t) {} };\nint main() { int x = 1; Box b(x); }",
           "the template arguments of `Box` cannot be deduced from (int)");
    CHECK(ok("template <typename T> struct Box { Box(T&& t) {} };\nint main() { Box b(1); }"));
}

TEST(typeid_errors) {
    expect("int main() { return typeid(int) == typeid(int); }", "`typeid` needs `#include <typeinfo>`");
    expect("#include <typeinfo>\nstruct S;\nint main() { return typeid(S) == typeid(int); }",
           "class `S` is still incomplete at this point");
    expect("#include <typeinfo>\nint main() { std::type_info t = typeid(int); }",
           "`type_info` cannot be copied (its copy constructor is deleted)");
}

TEST(function_pointers) {
    const std::string h = "int twice(int x) { return 2 * x; }\nint add(int a, int b) { return a + b; }\n"
                          "double half(double x) { return x / 2; }\nint half(int x, int y) { return x / y; }\n";
    expect(h + "int main() { int (*f)(int) = add; }", "`int (*)(int, int)` cannot be converted to `int (*)(int)`");
    expect(h + "int main() { void* p = twice; }", "`int (*)(int)` cannot be converted to `void*`");
    expect(h + "int main() { int (*f)(int) = twice; return f(1, 2); }", "`int (*)(int)` takes 1 argument, not 2");
    expect(h + "int main() { int (*f)(int) = twice; return f(\"x\"); }",
           "argument 1: `const char*` cannot be converted to `int`");
    expect(h + "int main() { int (*f)(int) = twice; auto g = f + 1; }",
           "operator `+` is not applicable to `int (*)(int)` and `int`");
    // overloaded functions: the pointer's type chooses one
    expect(h + "int main() { auto p = half; }", "`half` is overloaded: the type of the pointer is needed");
    expect(h + "int main() { int (*f)(int) = half; }", "no overload of `half` has the type `int(int)`");
    expect(h + "template <typename F> void call(F f) {}\nint main() { call(half); }",
           "no matching overload of `call` for (the overloaded function `half`)");
    // lambdas
    expect(h + "int main() { int k = 1; int (*f)(int) = [k](int x) { return x + k; }; }",
           "only a lambda without captures converts to a function pointer");
    expect(h + "int main() { int (*f)(int) = [](double x) { return 1; }; }",
           "the lambda cannot be converted to `int (*)(int)`: its parameters or its result are different");
}

TEST(multiple_inheritance) {
    const std::string s =
        "struct A { int x = 1; void f() {} virtual ~A() = default; };\n"
        "struct B { int x = 2; void f() {} };\n"
        "struct C : A, B {};\nstruct D : A {};\nstruct E : C, D {};\n";
    expect(s + "int main() { C c; return c.x; }",
           "`x` is ambiguous in `C`: it is a member of `A` and of `B` (name one: `A::x`)");
    expect(s + "int main() { C c; c.f(); }", "`f` is ambiguous in `C`: it is a member of `A` and of `B` (name one: `A::f`)");
    expect(s + "int main() { E e; A* a = &e; (void)a; }", "`A` is an ambiguous base of `E` (it occurs more than once)");
    expect(s + "int main() { C c; return c.D::x; }", "`D` is not a base class of `C`");
    expect(s + "struct X : A, A {};\nint main() {}", "`A` is a direct base class more than once");
    expect(s + "struct X : virtual A {};\nint main() {}", "virtual inheritance is not supported");
    expect(s + "struct X : A { using B::f; };\nint main() {}", "`using B::f;` needs a base class of `X`");
    expect(s + "struct X : A { using A::x; };\nint main() {}", "`using` of the field `x` is not supported (only of methods)");
    expect(s + "struct X : A { using A::nope; };\nint main() {}", "`A` has no member `nope`");
    expect("struct P { virtual void g() final {} };\nstruct Q { virtual void g() {} };\n"
           "struct R : Q, P { void g() override {} };\nint main() {}",
           "`g` overrides a `final` method");
    expect("struct P { virtual int g() { return 0; } };\nstruct Q { int q; };\n"
           "struct R : Q, P { double g() { return 1; } };\nint main() {}",
           "`g` overrides a virtual method with a different return type");
    expect("struct P { virtual void g() = 0; };\nstruct Q { int q; };\nstruct R : Q, P {};\nint main() { R r; }",
           "cannot create an object of the abstract class `R`");
    expect("struct P { int p; void g() {} };\nstruct Q { virtual ~Q() = default; };\nstruct R : Q, P {};\n"
           "int main() { void (R::*m)() = &P::g; }",
           "a pointer to a method of `P` cannot become one of `R` (the base class is not at the start of the object)");
}

TEST(cpp26_language) {
    // `= delete("reason")`
    expect("int f(int) = delete(\"use g(double)\");\nint main() { return f(1); }",
           "`f` is deleted (`= delete`): use g(double)");
    expect("template <typename T> void g(T) = delete(\"only int\");\nvoid g(int) {}\nint main() { g(1.5); }",
           "`g` is deleted (`= delete`): only int");
    expect("struct S { S() = default; S(const S&) = delete(\"unique\"); };\nvoid take(S) {}\nint main() { S s; take(s); }",
           "cannot be copied (its copy constructor is deleted): unique");
    expect("int f() = delete(42);\nint main() {}", "the reason of `= delete` must be a string literal");
    // a `static_assert` message made by the program
    expect("#include <string_view>\nstatic_assert(sizeof(int) == 2, std::string_view(\"int has 2 bytes\"));\nint main() {}",
           "static assertion failed: int has 2 bytes");
    expect("int n = 1;\nstatic_assert(false, n);\nint main() {}", "only from a string literal");
    // the placeholder `_`
    expect("int main() { int _ = 5; int _ = 6; return _; }", "reference to `_` is ambiguous");
    expect("struct S { int _; int _; };\nint main() { S s{1, 2}; return s._; }", "reference to `_` is ambiguous");
    expect("int main() { auto f = [_ = 1, _ = 2] { return _; }; return f(); }", "reference to `_` is ambiguous");
    expect("int main() { int x = 5; int x = 6; return x; }", "`x` is already declared in this block");
    // pack indexing
    expect("template <typename... T> int f(T... t) { return t...[3]; }\nint main() { return f(1, 2); }",
           "index 3 is out of bounds for the pack `t` of 2 elements");
    expect("template <typename... T> using A = T...[2];\nint main() { A<int> x = 0; return x; }",
           "index 2 is out of bounds for the pack `T` of 1 element");
    expect("template <typename T> int f(T t) { return t...[0]; }\nint main() { return f(1); }",
           "`t` is not a parameter pack");
    // structured bindings
    expect("#include <utility>\nint main() { if (auto [a, b] = std::pair(1, 2)) return a; }",
           "condition of type `pair<int, int>` is not allowed");
    expect("struct P { int a, b; };\nint main() { static auto [x, y] = P{1, 2}; return x; }",
           "a `static` or `thread_local` structured binding is not supported");
}

TEST(cpp26_library) {
    expect("#include <functional>\nint main() { std::move_only_function<int()> a = [] { return 1; }; auto b = a; return b(); }",
           "a move_only_function cannot be copied");
    expect("#include <numeric>\nint main() { return std::add_sat(true, false); }",
           "the constraints of `add_sat<bool>` are not satisfied");
    expect("#include <numeric>\nint main() { return std::add_sat(1, 2L); }", "no matching overload of `add_sat`");
    expect("#include <ranges>\nint main() { for (int i : std::views::indices(2.5)) return i; }",
           "no matching overload of `ranges::views::indices`");
}

TEST(embed) {
    expect("const char a[] = {\n#embed \"nothing.bin\"\n};\nint main() {}",
           "file \"nothing.bin\" of `#embed` not found");
    expect("const char a[] = {\n#embed \"x.bin\" size(3)\n};\nint main() {}",
           "unknown parameter `size` of `#embed`");
    expect("const char a[] = {\n#embed \"x.bin\" limit(-1)\n};\nint main() {}",
           "the `limit` of `#embed` cannot be negative");
    expect("const char a[] = {\n#embed \"x.bin\" gnu::offset(1)\n};\nint main() {}",
           "the parameter `gnu::offset` of `#embed` is not supported");
    expect("const char a[] = {\n#embed\n};\nint main() {}",
           "`#embed` expects \"file\" or <file>");
    expect("const char a[2] = {1, 2, 3};\nint main() {}",
           "too many initializers for `char[2]`");
    expect("const char a[3] = \"hello\";\nint main() {}",
           "the string is too long for `char[3]`");
    expect("struct P { int x; };\nP* ps[2] = {nullptr, nullptr};\nint main() {}",
           "global arrays of `P*` with an initializer are not supported");
}

TEST(contracts) {
    expect("void f(int x) post(r: r > 0) { (void)x; }\nint main() { f(1); }",
           "`post(r: …)` needs a function with a result");
    expect("int f(int x) post(x > 0) { return x; }\nint main() { return f(1) - 1; }",
           "a value parameter used in a postcondition must be `const`: `x`");
    expect("constexpr int half(int v) { contract_assert(v % 2 == 0); return v / 2; }\nstatic_assert(half(3) == 1);\nint main() {}",
           "contract violation: `v % 2 == 0`");
    expect("auto f(const int x) post(r: r > 0) { return x; }\nint main() { return f(1) - 1; }",
           "of a function with a deduced return type is not supported");
    expect("int f(const int x) post(r: r = 2) { return x; }\nint main() { return f(1) - 1; }",
           "assignment to a `const` value");
    expect("int main() { contract_assert(nothing); }",
           "unknown name `nothing`");
}

TEST(reflection) {
    expect("struct P { int x; };\nint main() { auto r = ^^P; (void)r; }",
           "`^^` needs `#include <meta>`");
    expect("#include <meta>\nint main() { return [:^^int:]; }",
           "is not a value: use `typename [: r :]`");
    expect("#include <meta>\nstruct P { int x; };\nint main() { P p{1}; return p.[:^^int:]; }",
           "`obj.[: r :]` needs a reflection of a member");
    expect("#include <meta>\n#include <iostream>\nint main() { std::cout << std::meta::identifier_of(^^int); }",
           "`int` has no identifier");
    expect("#include <meta>\nint main() { template for (auto x : 5) (void)x; return 0; }",
           "`template for` needs a list of reflections");
    expect("#include <meta>\nint v = 1;\nint main() { typename [:^^v:] k = 2; return k; }",
           "`typename [: r :]` needs a reflection of a type");
    expect("#include <meta>\nstruct P { int x; };\nint main() { P p{1}; return [:^^P::x:]; }",
           "can only be spliced with an object");
    expect("#include <meta>\nint main() { return std::meta::enumerators_of(^^int).size(); }",
           "needs a reflection of an enumeration");
    expect("#include <meta>\nint main() { auto r = ^^nothing; (void)r; }",
           "`nothing` is not a type, namespace, variable, function, enumerator or member");
}

TEST(charconv) {
    expect("#include <charconv>\nint main() { char b[8]; std::to_chars(b, b + 8, true); }",
           "`std::to_chars` of a `bool` is deleted");
    expect("#include <charconv>\nint main() { const char* s = \"1\"; bool v; std::from_chars(s, s + 1, v); }",
           "the constraints of `from_chars<bool>` are not satisfied");
    expect("int main() { char b[8]; std::to_chars(b, b + 8, 5); }", "unknown function `to_chars`");
}

TEST(comma_operator) {
    expect("struct S { int v; };\nS operator,(S a, S b) { return b; }\nint main() { S x{1}, y{2}; S z = (x, y); }",
           "operator `,` cannot be overloaded");
    expect("int main() { int a = 1; int b = (a, ); }", "expected");
}

TEST(stream_manipulators) {
    expect("#include <iostream>\nint main() { std::cout << std::setw(4) << 1; }",
           "`std::setw` needs `#include <iomanip>`");
    expect("#include <iostream>\nint main() { auto m = std::hex; }", "`hex` can only be output with `<<`");
    expect("#include <iostream>\nint main() { std::cout.setf(1); }",
           "`std::ostream` has no method `setf` in cpp2c");
    expect("#include <iostream>\nint main() { std::cout.precision(1, 2); }",
           "`precision` of a stream takes 0 or 1 argument");
    expect("#include <iomanip>\n#include <iostream>\nint main() { std::cout << std::setw(1, 2); }",
           "`std::setw` takes one argument");
}

TEST(vector_needs_only_what_is_used) {
    expect("#include <vector>\nstruct N { N(int) {} };\nint main() { std::vector<N> v; v.emplace_back(1); v.resize(3); }",
           "`N` has no default constructor (in the instantiation of `vector<N>`)");
    expect("#include <vector>\nstruct N { N(int) {} N& operator=(const N&) = delete; };\n"
           "int main() { std::vector<N> v; v.emplace_back(1); v.emplace_back(2); v.erase(v.begin()); }",
           "`N` cannot be assigned (its `operator=` is deleted)");
}

TEST(local_classes) {
    expect("template <typename T> T f(T x) { struct W { T v; }; return W{x}.v; }\nint main() { return f(1); }",
           "classes inside templates (function templates, methods of class templates, generic lambdas) are not "
           "supported");
    expect("int main() { struct A { int v; }; { struct A { double d; }; } }",
           "class `A` is defined twice in this function");
    expect("int main() { int k = 3; struct S { int g() { return k; } }; return S{}.g(); }", "unknown name `k`");
    expect("int main() { struct S { int v; }; S s{1}; return s.w; }", "`main()::S` has no member `w`");
}

TEST(string_literal_suffixes_and_nullptr) {
    expect("#include <string>\n#include <string_view>\nusing namespace std::literals;\n"
           "int main() { auto s = \"a\"s \"b\"sv; }",
           "string literals with different suffixes cannot be joined");
    expect("template <typename T> void f(T, T) {}\nint main() { int* p = nullptr; f(p, nullptr); }",
           "no matching overload of `f`");
    expect("#include <cstddef>\nint main() { std::nullptr_t z = nullptr; int i = z; }",
           "`std::nullptr_t` cannot be converted to `int`");
}

TEST(random) {
    const std::string h = "#include <random>\n#include <algorithm>\n#include <vector>\n";
    expect(h + "int main() { std::uniform_int_distribution<double> d(1, 2); }",
           "static assertion failed: template argument must be an integral type");
    expect(h + "int main() { std::mt19937 g; std::uniform_real_distribution<int> d(0, 1); return d(g); }",
           "static assertion failed: result_type must be a floating point type");
    expect(h + "int main() { std::random_device a; std::random_device b = a; }",
           "`random_device` cannot be copied");
    expect(h + "int main() { std::vector<int> v; std::shuffle(v.begin(), v.end(), 5); }",
           "`int` has no member type `result_type`");
    expect("#include <iostream>\nint main() { std::mt19937 g; }", "unknown type `mt19937`");
}

TEST(pointers_to_members) {
    const std::string s = "struct S { int x = 1; int f() { return 2; } int g(int); int g(double); };\n";
    expect(s + "int main() { const S s; int (S::*p)() = &S::f; return (s.*p)(); }",
           "`int (S::*)()` points to a method that is not `const`: it cannot be called on a `const` object");
    expect(s + "int main() { S s; int (S::*p)() = &S::f; auto x = s.*p; }",
           "a pointer to a method can only be called: `(obj.*pm)(args)`");
    expect(s + "struct T { int y; };\nint main() { T t; int S::*p = &S::x; return t.*p; }",
           "`int S::*` points to a member of `S`, not of `T`");
    expect(s + "int main() { auto p = &S::g; }",
           "`S::g` is overloaded: the type of the pointer is needed to choose one");
    expect(s + "int main() { long (S::*p)() = &S::f; }", "`int (S::*)()` cannot be converted to `long (S::*)()`");
    expect(s + "int main() { int S::*p = &S::x; p++; }",
           "operator is not applicable to the pointer to member `int S::*`");
    expect(s + "int main() { int S::*p = &S::x; int* q = p; }", "`int S::*` cannot be converted to `int*`");
    expect(s + "int main() { int S::*p = &S::x; int k = 1; return k->*p; }",
           "`->*` needs a pointer to an object on its left, not `int`");
    expect("class S { int x = 0; };\nint main() { int S::*p = &S::x; }", "`S::x` is private");
    const std::string f = "#include <functional>\n";
    expect(f + s + "int main() { const S s; std::invoke(&S::f, s); }",
           "`int (S::*)()` points to a method that is not `const`: it cannot be called on a `const` object "
           "(in the instantiation of `__invoke_method<int (S::*)(), const S&>`)");
    expect(f + s + "int main() { const S s; std::invoke(&S::x, s) = 5; }", "assignment to a `const` value");
    expect("struct S { int& r; };\nint main() { int& S::*p = &S::r; }",
           "there are no pointers to members of reference type");
    expect("struct S { int& r; };\nint main() { auto p = &S::r; }",
           "`S::r` is a reference: there are no pointers to reference members");
}

TEST(algorithms) {
    const std::string h = "#include <algorithm>\n#include <list>\n#include <vector>\n";
    // `std::sort` needs random-access iterators
    expect(h + "int main() { std::list<int> l{2, 1}; std::sort(l.begin(), l.end()); }",
           "no matching `operator-` for `__list_iterator<int>` and `__list_iterator<int>`");
    expect(h + "struct P { int x; };\nint main() { std::vector<P> v{{2}, {1}}; std::sort(v.begin(), v.end()); }",
           "no matching `operator<` for `P` and `P`");
    expect(h + "int main() { std::vector<int> v{2, 1}; return *std::find_if(v.begin(), v.end(), 3); }",
           "`pred` is not a function");
    expect("#include <vector>\nint main() { std::vector<int> v{2, 1}; std::sort(v.begin(), v.end()); }",
           "unknown function `sort`");
}

TEST(failed_class_instantiation_is_not_a_substitution_failure) {
    // `View<Vec>` has a field `Cache<int&>`: a reference is not allowed for a class with fields.
    // The instance fails after it was registered; where it is only tried (a candidate's return
    // type, a concept), this must not be swallowed, nor hidden behind follow-up errors.
    const std::string decls =
        "template <typename T> struct Cache { T v; };\n"
        "template <typename V> struct View {\n"
        "    Cache<typename V::reference> c;\n"
        "    int* begin() { return nullptr; }\n"
        "    int* end() { return nullptr; }\n"
        "};\n"
        "struct Vec { using reference = int&; };\n"
        "template <typename R> View<R> view(R&) { return View<R>(); }\n";
    const std::string msg = "`int&` is not allowed as a template argument (in the instantiation of `View<Vec>`)";
    auto first_is = [&](const std::string& src) {
        std::vector<std::string> es = all_errors(src);
        if (es[0].find(msg) == std::string::npos) throw test::Failure{"  first error: " + es[0]};
        if (es.size() != 1) throw test::Failure{"  follow-up error: " + es[1]};
    };
    // in a concept: used to be "the constraints of `count<Vec>` are not satisfied"
    first_is(decls +
             "template <typename R> concept viewable = requires(R& r) { view(r); };\n"
             "template <typename R> requires viewable<R> int count(R& r) {\n"
             "    int n = 0;\n"
             "    for (int x : view(r)) n += x;\n"
             "    return n;\n"
             "}\n"
             "int main() { Vec v; return count(v); }");
    // the return type of a candidate
    first_is(decls + "int main() { Vec v; for (int x : view(v)) {} }");
    // from within another template's member function
    first_is(decls +
             "template <typename R> struct Holder { R r; int sum() { int n = 0; for (int x : view(r)) n += x; "
             "return n; } };\n"
             "int main() { Holder<Vec> h; return h.sum(); }");
}

TEST(specializations) {
    expect(
        "template <typename T> struct A {}; void f(A<int>* p) {} template <> struct A<int> {}; int main() {}",
        "specialization of `A<int>` after its first use");
    expect(
        "template <typename T> struct A {}; template <> struct A<int> {}; template <> struct A<int> {}; int "
        "main() {}",
        "`A<int>` is specialized more than once");
    expect(
        "template <typename A, typename B> struct P {}; template <typename T> struct P<T, int> {};"
        " template <typename T> struct P<int, T> {}; int main() { P<int, int> p; }",
        "several partial specializations match `P<int, int>` equally well");
    expect(
        "template <typename T> T f(T x) { return x; } template <typename T> T* f<T*>(T* x) { return x; } int "
        "main() {}",
        "partial specializations of function templates do not exist in C++");
    expect("template <> struct Nothing<int> {}; int main() {}", "`Nothing` is not a known class template");
    expect("template <int N> struct E { static const int w = E<N + 1>::w; }; int main() { return E<0>::w; }",
            "nested too deeply");
    expect(
        "template <typename T, typename U> struct Q {}; template <typename T, typename U> struct Q<T, int> "
        "{}; int main() {}",
        "template parameter `U` does not occur in the partial specialization");
    expect(
        "template <typename T> T g(T x) { return x; } template <> double g(int x) { return x; } int main() "
        "{}",
        "no matching function template declaration");
    expect("template <typename T> struct K { void f(); }; void K<int>::f() {} int main() {}",
           "`K<int>` is not an explicit specialization");
    expect("template <int N> struct F { int d[N - 3]; }; int main() { F<2> f; }", "array length must be positive");
    // an error in the primary template does no harm if a specialization applies
    CHECK(
        ok("template <typename T> struct S { void f() { T x; x.broken(); } }; template <> struct S<int> { "
           "void f() {} };"
           " int main() { S<int> s; s.f(); }"));
}

TEST(member_templates) {
    expect("struct A { template <typename T> virtual void f(T x) {} }; int main() {}", "cannot be `virtual`");
    expect("struct A { template <typename T> void f(T x); }; int main() { A a; a.f(1); }",
           "member template `f` is declared but not defined");
    expect(
        "struct A { template <typename T> void f(T x) {} }; template <typename T> void A::g(T x) {} int "
        "main() {}",
        "no matching declaration of the member template `A::g`");
    expect("struct A { template <typename T> void f(T x) { x.broken(); } }; int main() { A a; a.f(1); }",
           "(in the instantiation of `A::f<int>`)");
    expect("struct A { template <typename T> T f() { return T(); } }; int main() { A a; return a.f(); }",
           "no matching overload of `f`");
    expect("struct A { template <typename T> A(T x) {} }; int main() { A a; }", "no default constructor");
    expect(
        "struct A { template <typename T> void f(T x) {} }; template <typename T> void A::f(T x) {} int "
        "main() {}",
        "is already defined");
    // only instantiated when used
    CHECK(ok("struct A { template <typename T> void f(T x) { x.broken(); } }; int main() { A a; }"));
}

TEST(variadic) {
    expect("void g(int x) {} template <typename... Ts> void f(Ts... a) { g(a); } int main() { f(1); }",
           "parameter pack `a` must be expanded with `...` (in the instantiation of `f<int>`)");
    expect("template <typename T> void f(T x) { f(x...); } int main() { f(1); }", "without a parameter pack");
    expect("template <typename... Ts> int f(Ts... a) { return (a + ...); } int main() { return f(); }",
           "empty fold expression with `+`");
    expect("template <typename... Ts, typename T> void f(T x) {} int main() {}",
           "must be the last template parameter");
    expect("template <typename T> int f(T x) { return sizeof...(x); } int main() { return f(1); }",
           "`sizeof...(x)` needs a parameter pack");
    expect("int main() { int x = 1; return (x + ...); }", "fold expressions are only allowed in templates");
    expect("auto f() { return f(); } int main() { return f(); }", "return type of `f` is not known yet");
    expect("template <typename... Ts> struct T; int main() { T<int> t; }", "only declared but not defined");
    CHECK(ok("auto f(int x) { return x * 2.5; } int main() { double d = f(2); return d > 4 ? 0 : 1; }"));
}

TEST(nested_classes) {
    expect("class A { struct P { int x; }; public: A() {} }; int main() { A::P p; p.x = 1; }", "`A::P` is private");
    expect("class A { public: A() {} }; int main() { A::Q q; }", "`A` has no nested class `Q`");
    expect("template <typename T> struct L { struct K { T w; }; }; int main() { L<int>::Z z; }",
           "`L<int>` has no nested class `Z`");
    expect("class A { int x; public: struct B { int f(A& a) { return a.x; } }; }; struct C { int f(A& a) { return a.x; } };"
            " int main() {}",
            "`A::x` is private");
    expect("class A { public: class B; }; int main() { A::B b; }", "incomplete");
    CHECK(ok("class A { int x; public: A() : x(1) {} struct B { int f(const A& a) const { return a.x; } }; };"
             " int main() { A a; A::B b; return b.f(a) - 1; }"));
}

TEST(deleted_functions) {
    expect("struct A { A() {} A(const A&) = delete; }; int main() { A a; A b = a; }",
           "`A` cannot be copied (its copy constructor is deleted)");
    expect("struct A { A& operator=(const A&) = delete; }; int main() { A a; A b; b = a; }",
           "`A` cannot be assigned (its `operator=` is deleted)");
    expect("struct A { A() {} A(const A&) = delete; }; void f(A) {} int main() { A a; f(a); }",
           "cannot be copied");
    expect("struct A { A() {} A(const A&) = delete; }; struct B : A {}; int main() { B a; B b = a; }",
           "`B` cannot be copied");
    expect("struct A { void f() = delete; }; int main() { A a; a.f(); }", "`f` is deleted");
    expect("#include <sstream>\nint main() { std::ostringstream a; std::ostringstream b = a; }",
           "cannot be copied");
}

TEST(unions_reference_fields_and_call_operator) {
    expect(
        "#include <string>\nstruct A { A() {} ~A() {} union { int i; std::string s; }; };\n"
        "int main() { A a; A b = a; }",
        "cannot be copied");
    expect("#include <string>\nstruct A { union { int i; std::string s; }; }; int main() { A a; }",
           "a union member has a constructor");
    expect("struct A { union { int i; int& r; }; }; int main() {}",
           "members of a union must be numbers, pointers, arrays of them or objects");
    expect("struct A { union { int i = 1; double d; }; }; int main() {}",
           "cannot have a default initializer");
    expect("union U { int i; }; struct D : U {}; int main() {}", "a union cannot be a base class");
    expect("struct A { A() : i(1), d(2) {} union { int i; double d; }; }; int main() {}",
           "only one member of a union can be initialized");
    expect("struct A { int& r; }; int main() { A a; }",
           "has no default constructor (a reference field must be");
    expect("struct A { int& r; }; int main() { A a{3}; }", "cannot be bound to a temporary value");
    expect("struct B { int& r; }; int main() { const int c = 1; B b{c}; }", "cannot be bound to `const int`");
    expect("struct A { A() {} int& r; }; int main() {}", "reference field `r` is not initialized");
    expect("struct A { int& r; }; int main() { int x = 1; A a{x}; A b{x}; b = a; }", "cannot be assigned");
    expect("struct A {}; int main() { A a; a(1); }", "`A` has no `operator()`");
    expect("int main() { int x = 1; x(2); }", "`x` is not a function");
}

TEST(lambdas_and_function_types) {
    expect("int main() { int x = 1; auto f = [] { return x; }; }", "`x` is not captured by the lambda");
    expect("int main() { auto f = [y] { return 1; }; }",
           "`y` is not a local variable and cannot be captured");
    expect("int main() { int x = 1; auto f = [x, x] { return x; }; }", "`x` is captured twice");
    expect("int main() { int x = 1; auto f = [=, x] { return x; }; }", "`x` is already captured by `=`");
    expect("struct A { int v; int f() { return [] { return v; }(); } }; int main() {}",
           "`this` is not captured by the lambda");
    expect("int main() { int x = 1; auto f = [x] { x = 2; }; }", "assignment to a `const` value");
    expect("int main() { auto f = [this] { }; }", "`this` can only be captured in a non-static method");
    expect("int main() { int a[3]; auto f = [=] { return a[0]; }; }",
           "capturing the array `a` is not supported");
    expect("int main() { auto f = [](int a) { return a; }; f(); }", "no matching overload of `operator()`");
    expect("template <typename T> struct W { T t; }; int main() { W<int(int)> w; }",
           "`int(int)` is a function type; it can only be used as a template argument");
}

TEST(preprocessor) {
    expect("#define F(a, b) a + b\nint main() { return F(1); }", "macro `F` expects 2 argument(s), got 1");
    expect("#error This is a test\n", "#error This is a test");
    expect("#include \"doesnotexist.h\"\n", "Header \"doesnotexist.h\" not found");
    expect("#include <doesnotexist>\n", "Header <doesnotexist> not found");
    expect("#include <regex>\n", "standard header <regex> is not supported: cpp2c's library has");
    expect("int main() { const char* s = R\"x(abc)\"; }\n", "unterminated raw string literal");
    expect("#if 1\nint main() {}\n", "`#if` without `#endif`");
    expect("#endif\n", "`#endif` without matching `#if`");
    expect("#define X 1\n#define X 2\n", "already defined differently");
    expect("#if 1 / 0\n#endif\n", "division by zero");
    expect("int main() { int @ = 1; }", "unexpected character `@`");
    expect("#define C(a) a##+\nint main() { C(1); }", "`##` does not produce a valid token");
    CHECK(ok("#include <iostream>\n#include <cmath>\n#if 0\nnothing here matters: @ ä \n#endif\nint main() {}"));
    std::vector<std::string> w;
    cpp2c::CompileOptions o;
    o.warnings = &w;
    cpp2c::compile("#warning careful\nint main() {}", o);
    CHECK_EQ(w.size(), 1u);
    CHECK(w[0].find("warning: careful") != std::string::npos);
}

TEST(multiple_errors_syntax) {
    // After a syntax error parsing continues at the next safe point.
    auto v = all_errors(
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
    CHECK_EQ(all_errors("int main() { return 0;").size(), 1u);
    // unsupported keywords: all at once
    CHECK_EQ(all_errors("int main() { co_await 1; asm(\"\"); }").size(), 2u);
}

TEST(multiple_errors_preprocessor) {
    auto v = all_errors(
        "#include \"doesnotexist.h\"\n"
        "#define F(x) (x)\n"
        "#define G(x, ) x\n"                 // parameter missing
        "#if 1 +\n"                          // broken condition: counts as false ...
        "int a = 1;\n"
        "#elif\n"                            // ... `#elif` without a condition
        "#endif\n"
        "#foo\n"
        "#error one\n"
        "#error two\n"
        "int main() { int q = F(1, 2); const char* s = \"open;\n"
        "  char c = 'ab'; return q; }\n"
        "#ifdef X\n");
    CHECK_EQ(v.size(), 11u);
    CHECK(v[0].find("not found") != std::string::npos);
    CHECK(v[1].find("macro parameter expected") != std::string::npos);
    CHECK(v[2].find("incomplete expression in `#if`") != std::string::npos);
    CHECK(v[3].find("`#elif` without a condition") != std::string::npos);
    CHECK(v[4].find("unknown preprocessor directive `#foo`") != std::string::npos);
    CHECK_EQ(v[5], std::string("#error one"));
    CHECK_EQ(v[6], std::string("#error two"));
    CHECK(v[7].find("macro `F` expects 1") != std::string::npos);
    CHECK(v[8].find("unterminated literal") != std::string::npos);
    CHECK(v[9].find("exactly one byte") != std::string::npos);
    CHECK(v[10].find("`#if` without `#endif`") != std::string::npos);
    // preprocessor errors end the translation before the parser: no syntax error on top
    CHECK_EQ(all_errors("#error stop\nint main( {").size(), 1u);
    CHECK_EQ(all_errors("/* open\nint main() {}").size(), 1u);
}

TEST(multiple_errors_semantics) {
    auto v = all_errors(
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
    auto w = all_errors("int f() { { int x = \"a\"; } return x; } int main() { return f(); }");
    CHECK_EQ(w.size(), 2u);
    CHECK(w[1].find("unknown name `x`") != std::string::npos);
    // errors in several functions and template instances
    auto t = all_errors(
        "template <typename T> T one(T x) { return x.value; }\n"
        "int a() { return \"a\"; }\n"
        "int main() { return one(1) + a(); }");
    CHECK_EQ(t.size(), 2u);
    CHECK(t[0].find("in the instantiation of `one<int>`") != std::string::npos);
}

TEST(multiple_errors_limit_and_rendering) {
    std::string src = "int main() {\n";
    for (int i = 0; i < 80; ++i) src += "  int x" + std::to_string(i) + " = \"a\";\n";
    src += "}\n";
    auto v = all_errors(src);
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

TEST(position_and_rendering) {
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

TEST(rvalue_references_and_moves) {
    expect("int main() { int i = 1; int&& r = i; return r; }",
           "an rvalue reference `int&&` cannot be bound to an lvalue (use `std::move`)");
    expect("struct A { A(A&&) {} A() {} }; int main() { A a; A b = a; }",
           "`A` cannot be copied (its copy constructor is deleted)");
    expect(
        "#include <memory>\nint main() { std::unique_ptr<int> p(new int(1)); std::unique_ptr<int> q = p; }",
        "`unique_ptr<int>` cannot be copied");
    CHECK(
        ok("#include <memory>\n#include <utility>\n"
           "int main() { std::unique_ptr<int> p(new int(1)); std::unique_ptr<int> q = std::move(p); return "
           "*q; }"));
}

TEST(exceptions) {
    expect("int main() { int x = 1; int y = x ? 2 : throw 3; return y; }",
           "`throw` is only supported as a statement of its own");
    expect("int main() { throw nullptr; }", "`nullptr` cannot be thrown");
    expect("int main() { try { return 1; } }", "`catch` expected after the `try` block");
    CHECK(
        ok("#include <stdexcept>\nint main() { try { throw std::runtime_error(\"x\"); } catch (...) { } }"));
}

TEST(namespaces_and_static_locals) {
    expect("namespace a { int f() { return 1; } } int main() { return a::g(); }", "unknown function `a::g`");
    expect("namespace a { int f() { return 1; } } int main() { return f(); }", "unknown function `f`");
    expect("namespace a { struct S {}; } int main() { S s; }", "unknown type `S`");
    expect("using namespace nowhere; int main() {}", "unknown namespace `nowhere`");
    expect("int main() { static auto x = 1; return x; }", "static local variables need a type");
    expect("int f(int); int f(double); int main() { auto h = f; return 0; }",
           "`f` is overloaded: the type of the pointer is needed to choose one");
    expect("void take(int& r); int main() { take({1}); }", "no matching overload of `take` for ({...})");
    CHECK(
        ok("namespace a { namespace b { int f() { return 1; } } } namespace c = a::b;"
           "int main() { using namespace a; static int n = b::f(); return n + c::f(); }"));
}

TEST(type_traits_and_boolalpha) {
    expect("#include <iostream>\nint main() { auto b = std::boolalpha; }",
           "`boolalpha` can only be output with `<<`");
    expect("template <typename T> int v = 1;\nint main() { return v<int>; }",
           "only constant variable templates with an initializer are supported");
    expect(
        "template <typename T> constexpr bool v = true;\ntemplate <> constexpr bool v<int> = false;\nint "
        "main() "
        "{}",
        "specializations of variable templates are not supported");
    expect("#include <type_traits>\nint main() { std::conditional_t<int, int, double> y = 0; return y; }",
           "`conditional_t`: argument 1 must be a constant");
    expect("#include <type_traits>\nint main() { std::make_unsigned_t<double> y = 0; return y; }",
           "`make_unsigned` needs an integer type");
    expect("#include <type_traits>\nint main() { std::enable_if_t<false, int> y = 0; return y; }",
           "`enable_if`: the condition is false");
    expect(
        "#include <type_traits>\ntemplate <typename T> std::enable_if_t<std::is_integral_v<T>, T> f(T x) { "
        "return x; }\n"
        "int main() { f(1.5); }",
        "`f<double>` is not possible: `enable_if`: the condition is false");
    CHECK(
        ok("#include <type_traits>\n"
           "int main() { return std::is_same_v<std::remove_cvref_t<const int&>, int> ? 0 : 1; }"));
}

TEST(static_assert) {
    expect("static_assert(sizeof(int) == 8, \"int is too small\");\nint main() {}",
           "static assertion failed: int is too small");
    expect("static_assert(1 + 1 == 3);\nint main() {}", "static assertion failed");
    expect(
        "template <int N> struct B { static_assert(N > 0, \"needs room\"); };\nint main() { B<0> b; (void)b; "
        "}",
        "static assertion failed: needs room (in the instantiation of `B<0>`)");
    expect(
        "#include <type_traits>\ntemplate <typename T> T half(T x) {\n"
        "    static_assert(std::is_floating_point_v<T>, \"floats only\");\n    return x / 2;\n}\n"
        "int main() { return half(4); }",
        "static assertion failed: floats only (in the instantiation of `half<int>`)");
    expect("int main() { int n = 3; static_assert(n > 1); }", "a constant expression is required here");
    expect("static_assert(true, 42);\nint main() {}",
           "a `static_assert` message only from a string literal");
    expect("struct S { static constexpr int k = 0; static_assert(k, \"k is zero\"); };\nint main() {}",
           "static assertion failed: k is zero");
    CHECK(ok("template <int N> struct B { static_assert(N > 0); };\nint main() { B<1> b; (void)b; }"));
}

TEST(constexpr_calls_and_alignof) {
    expect("constexpr int loop() { while (true) {} return 0; }\nstatic_assert(loop() == 0);\nint main() {}",
           "the evaluation at compile time takes too long (endless loop?) (in the evaluation of `loop` at "
           "compile time)");
    expect("constexpr int r(int n) { return r(n + 1); }\nstatic_assert(r(0) == 0);\nint main() {}",
           "calls at compile time are nested too deeply (endless recursion?)");
    expect("constexpr int d(int n) { return 10 / n; }\nstatic_assert(d(0) == 0);\nint main() {}",
           "division by zero in a constant expression (in the evaluation of `d` at compile time)");
    expect("constexpr const char* h() { return \"a\"; }\nstatic_assert(h() != nullptr);\nint main() {}",
           "`h` cannot be evaluated at compile time: only functions that return numbers are supported");
    expect("constexpr int f(int n) { if (n > 0) return 1; }\nstatic_assert(f(0) == 1);\nint main() {}",
           "`f` ends without `return`");
    expect(
        "constexpr int f(int n) { const int k = 2; k = n; return k; }\nstatic_assert(f(1) == 1);\nint main() "
        "{}",
        "`k` is constant");
    expect(
        "struct S { int v = 1; constexpr int get() const { return v; } };\nint main() { S s; "
        "static_assert(s.get() "
        "== 1); }",
        "a constant expression is required here (in the evaluation of `get` at compile time)");
    CHECK(ok(
        "struct S { constexpr int get() const { return 1; } };\nint main() { S s; static_assert(s.get() == "
        "1); }"));
    expect("int main() { int x = 1; return alignof(x); }", "`alignof` needs a type");
    expect("int main() { return alignof(void); }", "`alignof` cannot be applied to `void`");
    CHECK(
        ok("constexpr int sq(int x) { return x * x; }\nint main() { int a[sq(3)]; return sizeof(a) == 36 ? 0 "
           ": 1; }"));
}

TEST(alignas) {
    expect("int main() { alignas(3) int x = 1; return x; }", "requested alignment `3` is not a power of 2");
    expect("struct alignas(12) S { int x; };\nint main() {}", "requested alignment `12` is not a power of 2");
    expect("alignas(16) int f() { return 1; }\nint main() { return f(); }",
           "`alignas` is not allowed for functions");
    expect("struct S { alignas(16) void f() {} };\nint main() {}", "`alignas` is not allowed for functions");
    expect("int main() { int y = 1; alignas(8) int& r = y; return r; }",
           "`alignas` cannot be applied to a reference");
    expect("int main() { int n = 8; alignas(n) int x = 1; return x; }",
           "a constant expression is required here");
    expect("template <typename... Ts> struct P { alignas(Ts...) char c; };\nint main() {}",
           "`alignas` with a pack is not supported");
    CHECK(
        ok("struct alignas(16) V { float x; };\nint main() { alignas(V) char buf[4] = {}; return buf[0]; }"));
}

TEST(constexpr_floating_point) {
    expect("static_assert(5.0 % 2 == 1);\nint main() {}",
           "`%` needs integer operands, not floating point numbers");
    expect("static_assert((1.5 & 1) == 1);\nint main() {}",
           "`&` needs integer operands, not floating point numbers");
    expect("constexpr double d = 1.0 / 0.0;\nint main() { return d > 0; }",
           "division by zero in a constant expression");
    expect("constexpr double big = 1e308 * 10;\nint main() { return big > 0; }",
           "the constant is not a finite number");
    expect("#include <limits>\nconstexpr double big = std::numeric_limits<double>::max() * 2;\nint main() {}",
           "the constant is not a finite number");
    expect("#include <limits>\nstatic_assert(std::numeric_limits<unsigned>::max() < 0);\nint main() {}",
           "static assertion failed");
    expect("constexpr double x = 2.0;\nint a[x];\nint main() {}",
           "a constant integer expression is required here, not a floating point number");
    expect(
        "constexpr int f(double x) { switch (x) { default: return 1; } }\nstatic_assert(f(1.0) == 1);\nint "
        "main() {}",
        "an integer is required here, not a floating point number");
    expect("static_assert(0.5 > 1.0, \"too small\");\nint main() {}", "static assertion failed: too small");
    CHECK(
        ok("constexpr double half(double x) { return x / 2; }\nstatic_assert(half(3.0) == 1.5);\nint main() "
           "{}"));
}

TEST(structured_bindings) {
    expect("struct P { int a, b; };\nint main() { P p{1, 2}; auto [x] = p; }",
           "the structured binding has 1 name, but `P` has 2 members");
    expect("int main() { int a[2] = {1, 2}; auto& [x, y] = a; }",
           "structured bindings of arrays are not supported");
    expect("int main() { int [x, y] = 1; }", "a structured binding must be declared with `auto`");
    expect("int main() { auto [x, y]; }", "a structured binding needs an initializer");
    expect("struct P { int a, b; };\nint main() { auto [x, x] = P{1, 2}; }",
           "`x` appears twice in the structured binding");
    expect("int main() { auto [x, y] = 1; }", "a structured binding needs a class, not `int`");
    expect("struct B { int a; };\nstruct D : B { int b; };\nint main() { auto [x, y] = D{}; }",
           "structured bindings of `D` are not supported");
    expect("struct P { int a, b; };\nint main() { static auto [x, y] = P{1, 2}; }",
           "a `static` or `thread_local` structured binding is not supported");
    CHECK(ok("#include <utility>\nint main() { auto [a, b] = std::make_pair(1, 2.0); return a; }"));
}

TEST(containers) {
    expect("#include <set>\nstruct S {};\nint main() { std::set<S> s; s.insert(S{}); }",
           "no matching `operator<` for `S` and `S` (in the instantiation of `less<S>`)");
    expect("#include <unordered_map>\nint main() { std::unordered_map<int, int> m; m.at(1, 2); }",
           "no matching overload of `at` for (int, int)");
    expect("#include <regex>\n", "standard header <regex> is not supported");
    expect(
        "#include <regex>\n",
        "<utility>, <any>, <array>, <atomic>, <barrier>, <bitset>, <chrono>, <condition_variable>, <deque>, "
        "<expected>, <flat_map>, <flat_set>, "
        "<future>, <generator>, <latch>, "
        "<limits>, "
        "<list>, <map>, <mdspan>, <mutex>, <semaphore>, <set>, <shared_mutex>, "
        "<unordered_map>, "
        "<unordered_set>, "
        "<queue>, <ranges>, <ratio>, <stack>, <span>, <stop_token>, <string_view>, <syncstream>, <thread>, "
        "<tuple>, "
        "<variant> and "
        "some C headers");
    expect(
        "#include <unordered_set>\nstruct P { int x; };\nint main() { std::unordered_set<P> s; "
        "s.insert(P{1}); }",
        "no matching `operator==` for `P` and `P` (in the instantiation of `equal_to<P>`)");
    expect("#include <map>\nint main() { std::map<int, int> m; m[\"a\"] = 1; }",
           "no matching `operator[]` for `map<int, int, less<int>>` and `const char*`");
}

TEST(range_for_over_brace_list) {
    expect("int main() { for (auto x : {1, 2.0}) {} }",
           "the elements of the brace list have different types (`int` and `double`)");
    expect("int main() { for (int x : {}) {} }", "the element type of an empty brace list cannot be deduced");
    expect("int main() { for (int x : {{1}, {2}}) {} }",
           "the element type of this brace list cannot be deduced");
    expect("void f() {}\nint main() { for (auto x : {f(), f()}) {} }",
           "the element type of this brace list cannot be deduced");
    expect("int main() { for (int& x : {1, 2}) x = 3; }", "cannot be bound to `int&`");
    CHECK(ok("int main() { int n = 0; for (const char* s : {\"a\", \"b\"}) n += s[0]; return n; }"));
}

TEST(unordered_multimap_and_multiset) {
    expect("#include <unordered_map>\nint main() { std::unordered_multimap<int, int> m; m.at(1); }",
           "`unordered_multimap<int, int, hash<int>, equal_to<int>>` has no method `at`");
    expect(
        "#include <unordered_set>\nint main() { std::unordered_multiset<int> s; return s.insert(1).second; }",
        "`__uset_iterator<int>` has no member `second`");
}

TEST(any) {
    const std::string h = "#include <any>\n#include <string>\n";
    CHECK(ok(h + "int main() { std::any a = 1; return a.type() == typeid(int); }"));  // `<any>` has `<typeinfo>`
    expect(h + "struct NC { NC() {} NC(const NC&) = delete; };\nint main() { std::any a = NC(); }",
           "`NC` cannot be copied (its copy constructor is deleted)");
    expect(h + "int main() { std::any a = 1; int* p = std::any_cast<int>(a); }",
           "`int` cannot be converted to `int*`");
}

TEST(tuple) {
    const std::string h = "#include <string>\n#include <tuple>\n";
    expect(h + "int main() { std::tuple<int, std::string> t(1, \"a\"); return std::get<2>(t); }",
           "static assertion failed: tuple index must be in range");
    expect(h + "int main() { std::tuple<int, int> t(1, 2); return std::get<int>(t); }",
           "static assertion failed: the type T must occur exactly once in the tuple");
    expect(h + "int main() { std::tuple<int, std::string> t(1, \"a\"); auto [a, b, c] = t; }",
           "the structured binding has 3 names, but `tuple<int, string>` has 2 elements");
    expect(h + "int main() { std::tuple<int, std::string> t(1); }",
           "no matching overload of `tuple<int, string>` for (int)");
    expect(h + "int main() { int a; std::tie(a) = std::make_tuple(std::string(\"x\")); }",
           "`string` cannot be converted to `int`");
    expect(h + "int main() { std::pair p(1); }",
           "the template arguments of `pair` cannot be deduced from (int)");
    expect("struct P { int a; };\nint main() { P p{1}; p = {1, 2, 3}; }", "too many");
    expect("int main() { int x = 1; x += {2}; }", "`{...}` cannot be used with `+=`");
}

TEST(variant) {
    const std::string h = "#include <string>\n#include <variant>\n#include <vector>\n";
    expect(h + "int main() { std::variant<int, std::string> v = std::vector<int>{}; }",
           "no constructor of `variant<int, string>` converts `vector<int>`");
    expect(h + "int main() { std::variant<int, std::string> v; return (int)std::get<double>(v); }",
           "static assertion failed: T must occur exactly once in the alternatives");
    expect(h + "int main() { std::variant<int, std::string> v; return std::get<5>(v); }",
           "static assertion failed: the index must be less than the number of alternatives");
    expect(h + "int main() { std::variant<int, int> v; return std::get<int>(v); }",
           "T must occur exactly once in the alternatives");
    expect(h + "int main() { std::variant<int, std::string> v; v = 2.5; }",
           "no matching `operator=` for `variant<int, string>` and `double`");
    expect(h + "int main() { std::variant<double, std::string> v = 1; }",
           "the constraints of `variant<double, string><int>` are not satisfied");
    expect(h + "struct ND { ND(int) {} };\nint main() { std::variant<ND, int> v; }",
           "`ND` has no default constructor");
    expect("#include <string>\nint main(int argc, char**) { auto s = argc ? std::string(\"a\") : 5; }",
           "`?:` with incompatible types `string` and `int`");
    expect(h + "int main() { std::variant<int> a, b, c, d; std::visit([](auto, auto, auto, auto) {}, a, b, c, d); }",
           "no matching overload of `visit`");
    expect("auto& f() { return 1; }\nint main() { return f(); }",
           "`auto&` cannot bind to a temporary: the function would return a dangling reference");
}

TEST(string_view) {
    const std::string h = "#include <string>\n#include <string_view>\n";
    expect(h + "int main() { std::string_view sv = \"abc\"; sv[0] = 1; }", "assignment to a `const` value");
    expect(h + "int main() { std::string_view sv = \"abc\"; sv.push_back(1); }",
           "`string_view` has no method `push_back`");
    expect(h + "int main() { int x = 1; std::string_view sv = x; }",
           "no matching overload of `string_view` for (int)");
    expect(h + "int main() { std::string_view sv = \"abc\"; std::string s = sv; }",
           "the constructor of `string` for `string_view` is `explicit`");
    CHECK(ok(h + "int main() { std::string_view sv = \"abc\"; std::string s(sv); std::string t{sv}; }"));
    expect("struct A { explicit A(int) {} };\nint main() { A a = 1; }",
           "the constructor of `A` for `int` is `explicit`: write `A x(v)` or `A x{v}` instead of `= v`");
    expect("template <typename T> int get() { return T::value; }\nint main() { return get<int>(); }",
           "`int` is not a class: it has no member `value`");
}

TEST(span) {
    expect(
        "#include <span>\n#include <vector>\nint main() { const std::vector<int> v{1}; std::span<int> s(v); "
        "}",
        "no constructor of `span<int, 18446744073709551615>` converts `vector<int>`");
    expect(
        "#include <span>\n#include <vector>\nint main() { std::vector<double> v{1}; std::span<int> s(v); }",
        "no constructor of `span<int, 18446744073709551615>` converts `vector<double>`");
    expect("#include <span>\nint main() { int a[3] = {1, 2, 3}; std::span<int, 2> s(a); }",
           "static assertion failed: the array has the length of the span");
    expect(
        "#include <span>\n#include <vector>\nint main() { std::vector<int> v{1}; std::span<const int> s(v); "
        "s[0] = 2; }",
        "assignment to a `const` value");
    expect("#include <span>\nint main() { std::span<int, 2> s; }",
           "static assertion failed: a span of fixed size is not empty");
    expect("#include <span>\nint main() { int x = 1; std::span s(x); }",
           "the template arguments of `span` cannot be deduced from (int)");
    // class template argument deduction
    expect("#include <vector>\nint main() { std::vector v; }",
           "class template `vector` needs template arguments or an initializer to deduce them from");
    expect("#include <vector>\nint main() { std::vector v{1, 2.5}; }",
           "the template arguments of `vector` cannot be deduced from {int, double} (the elements need one "
           "type)");
    expect("template <typename T>\nstruct S { S(T a, T b) {} };\nint main() { S s(1, 2.5); }",
           "the template arguments of `S` cannot be deduced from (int, double)");
    expect("template <typename T>\nstruct S { S(T a) {} };\nS(int) -> int;\nint main() {}",
           "a deduction guide must end in `-> S<...>`");
    // <flat_map>
    expect("#include <flat_map>\nstruct S { int a; };\nint main() { std::flat_map<S, int> m; m[S{1}] = 2; }",
           "no matching `operator<` for `S` and `S` (in the instantiation of `less<S>`)");
    expect("#include <flat_map>\nint main() { std::flat_multimap<int, int> m; m[1] = 2; }",
           "no matching `operator[]` for `flat_multimap<int, int, less<int>>` and `int`");
    // <generator>: coroutines
    expect("#include <generator>\nint f() { co_yield 1; }\nint main() { f(); }",
           "coroutines are supported with the return type `std::generator<T>` only");
    expect("#include <generator>\nstd::generator<int> f() { co_yield 1; return; }\nint main() {}",
           "a coroutine ends with `co_return;`, not with `return`");
    expect(
        "#include <generator>\nstd::generator<int> f() { try { co_yield 1; } catch (...) {} }\nint main() {}",
        "`co_yield` in a `try` block or handler is not supported");
    expect("#include <generator>\nstd::generator<int> f() { co_return 5; }\nint main() {}",
           "`co_return` with a value is not supported (a `std::generator` returns nothing)");
    expect("int main() { co_yield 1; }",
           "coroutines are supported with the return type `std::generator<T>` only");
    expect(
        "#include <generator>\nstd::generator<int> f() { co_yield 1; }\nint main() { auto a = f(); auto b = "
        "a; }",
        "`generator<int>` cannot be copied (its copy constructor is deleted)");
    expect(
        "#include <generator>\n#include <vector>\nstd::generator<int> f() { std::vector<int> v{1}; "
        "co_yield std::ranges::elements_of(v); }\nint main() {}",
        "`co_yield std::ranges::elements_of(r)` needs a `std::generator` as `r`, not `vector<int>` (a "
        "`std::generator<T>` yields rvalues; the elements of `vector<int>` are lvalues)");
    // <ranges>: chunks of an input range are not supported
    expect(
        "#include <generator>\n#include <ranges>\nstd::generator<int> f() { co_yield 1; }\n"
        "int main() { for (auto c : f() | std::views::chunk(2)) (void)c; }",
        "cpp2c: `std::views::chunk` of an input range (a generator, `views::istream`) is not supported");
    expect(
        "#include <generator>\n#include <ranges>\nstd::generator<int> f() { co_yield 1; }\n"
        "int main() { for (auto w : f() | std::views::slide(2)) (void)w; }",
        "cpp2c: `std::views::slide` of an input range (a generator, `views::istream`) is not supported");
    expect(
        "#include <generator>\n#include <ranges>\nstd::generator<int> f() { co_yield 1; }\n"
        "int main() { for (auto p : f() | std::views::split(0)) (void)p; }",
        "cpp2c: `std::views::split` of an input range (a generator, `views::istream`) is not supported");
    expect(
        "#include <generator>\n#include <ranges>\nstd::generator<int> f() { co_yield 1; }\n"
        "int main() { for (auto w : f() | std::views::pairwise) (void)w; }",
        "cpp2c: `std::views::adjacent` of an input range (a generator, `views::istream`) is not supported");
    expect(
        "#include <generator>\n#include <ranges>\nstd::generator<int> f() { co_yield 1; }\n"
        "int main() { for (int d : f() | std::views::pairwise_transform([](int a, int b) { return a - b; })) (void)d; }",
        "cpp2c: `std::views::adjacent_transform` of an input range (a generator, `views::istream`) is not supported");
    expect(
        "#include <generator>\n#include <ranges>\n#include <vector>\nstd::generator<int> f() { co_yield 1; }\n"
        "int main() { std::vector<int> v{1}; for (auto t : std::views::cartesian_product(v, f())) (void)t; }",
        "cpp2c: `std::views::cartesian_product` of an input range (a generator, `views::istream`) is only supported as the first "
        "range");
    expect(
        "#include <generator>\n#include <ranges>\nstd::generator<int> f() { co_yield 1; }\n"
        "int main() { for (auto g : f() | std::views::chunk_by([](int a, int b) { return a < b; })) (void)g; }",
        "cpp2c: `std::views::chunk_by` of an input range (a generator, `views::istream`) is not supported");
    expect("#include <ranges>\n#include <sstream>\nint main() { std::istringstream s(\"1 2\"); "
           "for (auto c : std::views::istream<int>(s) | std::views::chunk(2)) (void)c; }",
           "cpp2c: `std::views::chunk` of an input range (a generator, `views::istream`) is not supported");
    expect("#include <ranges>\nint main() { return static_cast<int>(std::views::repeat(1).size()); }",
           "cpp2c: an endless `std::views::repeat(value)` has no `size()`");
    expect("#include <ranges>\n#include <vector>\nint main() { std::vector<int> v{1, 2}; for (auto c : v | "
           "std::views::as_input | std::views::chunk(2)) (void)c; }",
           "cpp2c: `std::views::chunk` of an input range (a generator, `views::istream`) is not supported");
    expect(
        "#include <generator>\n#include <ranges>\n#include <vector>\nstd::generator<int> f() { co_yield 1; }\n"
        "int main() { std::vector<int> v{1}; for (int x : std::views::concat(v, f())) (void)x; }",
        "cpp2c: `std::views::concat` of an input range (a generator, `views::istream`) is only supported as the first range");
    expect("#include <ranges>\n#include <vector>\n"
           "int main() { std::vector<int> v{1}; for (auto&& x : v | std::views::as_const) x = 0; }",
           "assignment to a `const` value");
    expect("#include <ranges>\n#include <vector>\n"
           "int main() { std::vector<int> v{1}; for (int& x : std::views::as_const(v)) (void)x; }",
           "`const int` cannot be bound to `int&` (only to `const int&`)");
    expect("int main() { const int a = 1; int& r = a; (void)r; }",
           "`const int` cannot be bound to `int&` (only to `const int&`)");
    // `T` with `T = const int` is `const`: a field, a local variable, the key of a map entry
    expect("template <typename T> struct B { T v; };\nint main() { B<const int> b{1}; b.v = 3; }",
           "assignment to a `const` value");
    expect("template <typename T> void f() { T x = 1; x = 2; }\nint main() { f<const int>(); }",
           "assignment to a `const` value (in the instantiation of `f<const int>`)");
    expect("#include <generator>\n#include <ranges>\nstd::generator<int> f() { co_yield 1; }\n"
           "int main() { auto c = f() | std::views::common; (void)c; }",
           "cpp2c: `std::views::common` of an input range (a generator, `views::istream`) is not supported, as in C++");
    expect("#include <map>\nint main() { std::map<int, int> m{{1, 2}}; m.begin()->first = 5; }",
           "assignment to a `const` value");
    // <flat_set>: the elements cannot be changed
    expect("#include <flat_set>\nint main() { std::flat_set<int> s{1}; *s.begin() = 2; }",
           "assignment to a `const` value");
    // <mdspan>, `m[i, j]`
    expect("#include <mdspan>\nint main() { int a[6] = {}; std::mdspan m(a, 2, 3); m[0, 0, 0] = 1; }",
           "no matching `operator[]` for `mdspan<int, extents<unsigned long, 18446744073709551615, "
           "18446744073709551615>, layout_right, default_accessor<int>>` with 3 indices");
    expect("#include <mdspan>\nint main() { std::extents<double, 2> e; }",
           "static assertion failed: the index type of `extents` must be an integer type");
    expect("int main() { int a[3] = {}; return a[1, 2]; }",
           "`[i, j]` needs an object with `operator[]` of several parameters");
    expect("struct G { int operator[]() { return 0; } };\nint main() {}",
           "`operator[]` has the wrong number of parameters as a method");
    // <span>, <cstddef>
    expect(
        "#include <span>\nint main() { const int a[2] = {1, 2}; auto w = "
        "std::as_writable_bytes(std::span(a)); }",
        "the constraints of `as_writable_bytes<const int, 2>` are not satisfied");
    expect("enum E { a, b };\nint main() { E e{1}; }", "`int` cannot be converted to `E`");
    expect("#include <cstddef>\nint main() { std::byte b{1}; int x = b; }",
           "`byte` cannot be converted to `int`");
    // <syncstream>
    expect(
        "#include <iostream>\n#include <syncstream>\nint main() { std::osyncstream a(std::cout); "
        "std::osyncstream b = a; }",
        "`osyncstream` cannot be copied (its copy constructor is deleted)");
    expect("#include <syncstream>\nint main() { int x = 0; std::osyncstream s(x); }",
           "no matching overload of `osyncstream` for (int)");
    // std::atomic_ref
    expect("#include <atomic>\nstruct P { int a; };\nint main() { P p; std::atomic_ref<P> r(p); }",
           "static assertion failed: cpp2c's std::atomic_ref<T> needs a number, bool, enum or pointer type");
    expect("#include <atomic>\nint main() { int x = 1, y = 2; std::atomic_ref<int> a(x), b(y); a = b; }",
           "`atomic_ref<int>` cannot be assigned (its `operator=` is deleted)");
    expect("#include <atomic>\nint main() { std::atomic_ref<int> r(5); }",
           "no matching overload of `atomic_ref<int>` for (int)");
    // std::condition_variable_any
    expect("#include <condition_variable>\nint main() { std::condition_variable_any a; auto b = a; }",
           "`condition_variable_any` cannot be copied (its copy constructor is deleted)");
    expect(
        "#include <condition_variable>\nint main() { std::condition_variable_any cv; int x = 0; cv.wait(x); "
        "}",
        "`.` needs an object, not `int` (in the instantiation of `condition_variable_any::wait<int>`)");
    // std::jthread
    expect("#include <thread>\nint main() { std::jthread a([] {}); std::jthread b = a; }",
           "`jthread` cannot be copied (its copy constructor is deleted)");
    expect(
        "#include <stop_token>\nint main() { std::stop_source s; std::stop_callback c(s.get_token(), 5); }",
        "`int` cannot be called (in the instantiation of `stop_callback<int>`)");
    // <semaphore>
    expect("#include <semaphore>\nint main() { std::binary_semaphore a(1); std::binary_semaphore b = a; }",
           "`counting_semaphore<1>` cannot be copied (its copy constructor is deleted)");
    expect("#include <semaphore>\nint main() { std::counting_semaphore<-1> s(0); }",
           "the maximum of a semaphore must not be negative");
    // <latch>, <barrier>
    expect("#include <latch>\nint main() { std::latch a(1); std::latch b = a; }",
           "`latch` cannot be copied (its copy constructor is deleted)");
    expect("#include <barrier>\nint main() { std::barrier b(2, 5); }",
           "the completion function of a barrier must be callable as `f()`");
    // <shared_mutex>
    expect("#include <shared_mutex>\nint main() { std::shared_mutex a; std::shared_mutex b = a; }",
           "`shared_mutex` cannot be copied (its copy constructor is deleted)");
    // <future>
    expect("#include <future>\nint main() { std::promise<int> p; auto f = p.get_future(); auto g = f; }",
           "`future<int>` cannot be copied (its copy constructor is deleted)");
    expect("#include <future>\nint main() { std::promise<int> p; p.set_value(\"x\"); }",
           "no matching overload of `set_value` for (const char*)");
    expect("#include <future>\nint main() { std::promise<void> p; p.set_value(1); }",
           "`promise<void>::set_value` takes no value");
    // <atomic>, conversion operators
    expect("#include <atomic>\nint main() { std::atomic<int> a{1}; std::atomic<int> b = a; }",
           "`atomic<int>` cannot be copied (its copy constructor is deleted)");
    expect("#include <atomic>\nstruct P { int x, y; };\nint main() { std::atomic<P> p{}; p.load(); }",
           "cpp2c's std::atomic<T> needs a number, bool, enum or pointer type");
    expect("#include <atomic>\nint main() { std::atomic<bool> b{false}; b.fetch_add(1); }",
           "`fetch_add` needs a number or a pointer");
    expect("#include <atomic>\nint main() { std::atomic<double> d{1.0}; d.fetch_and(1.0); }",
           "`fetch_and` needs an integer type");
    expect("struct K { operator int(int x) const { return x; } };\nint main() {}",
           "a conversion operator takes no parameters");
    expect("struct Id { int v; explicit operator int() const { return v; } };\nint main() { int i = Id{1}; }",
           "`Id` cannot be converted to `int`");
    // <thread>, <mutex>
    expect("#include <thread>\nint main() { std::thread a([] {}); std::thread b = a; }",
           "`thread` cannot be copied (its copy constructor is deleted)");
    expect("#include <mutex>\nint main() { std::mutex m; std::mutex n = m; }",
           "`mutex` cannot be copied (its copy constructor is deleted)");
    // <chrono>, user-defined literals
    expect(
        "#include <chrono>\nusing namespace std::chrono_literals;\nint main() { std::chrono::seconds s = "
        "1500ms; }",
        "no constructor of `chrono::duration<long, ratio<1, 1>>` converts `chrono::duration<long, ratio<1, "
        "1000>>`");
    expect("#include <chrono>\nint main() { std::chrono::seconds s(1.5); }",
           "no matching overload of `chrono::duration<long, ratio<1, 1>>` for (double)");
    expect("int main() { auto x = 10ms; }",
           "unknown literal suffix `ms`: no `operator\"\"ms` (missing `using namespace "
           "std::chrono_literals;`?)");
    expect("int main() { auto x = 10_km; }", "unknown literal suffix `_km`: no `operator\"\"_km`");
    expect("int operator\"\"_a(unsigned long long a, int b, int c) { return 0; }\nint main() {}",
           "`operator\"\"_a` has the wrong number of parameters as a free function");
    // <bitset>
    expect("#include <bitset>\nint main() { std::bitset<4> a; std::bitset<8> b; auto c = a & b; }",
           "no matching `operator&` for `bitset<4>` and `bitset<8>`");
    expect("#include <bitset>\nint main() { std::bitset<4> a = \"1010\"; }",
           "the constructor of `bitset<4>` for `const char*` is `explicit`");
    expect("#include <bitset>\nint main() { std::bitset<4> a; int n = a; }",
           "`bitset<4>` cannot be converted to `int`");
    expect(
        "struct S {\n    explicit operator bool() const { return true; }\n};\nint main() { S s; bool b = s; "
        "}",
        "`S` cannot be converted to `bool`");
    // <expected>
    expect(
        "#include <expected>\n#include <string>\nint main() { std::expected<int, std::string> e = "
        "std::string(\"x\"); }",
        "no constructor of `expected<int, string>` converts `string`");
    expect(
        "#include <expected>\nint main() { std::expected<int, int> e = 1; e.and_then([](int n) { return n; "
        "}); }",
        "static assertion failed: the function passed to std::expected<T, E>::and_then must return a "
        "std::expected");
    expect("#include <expected>\nint main() { std::unexpected u; }",
           "class template `unexpected` needs template arguments or an initializer to deduce them from");
    expect("void f(int (*p)[3]) {}\nint main() {}", "pointers to arrays are not supported");
    expect("template <typename T>\nstruct R { T* p; };\nint main() { const int x = 1; R<int> r{&x}; }",
           "`const int*` → `int*`: `const` would be lost");
    CHECK(ok(
        "template <typename T>\nstruct R { T* p; };\nint main() { const int x = 1; R<const int> r{&x}; }"));
}

TEST(array) {
    expect("#include <array>\nint main() { std::array<int, 2> a{1, 2, 3}; }",
           "too many initializers for `array<int, 2>`");
    expect("#include <array>\nint main() { std::array<int, 2> a{{1, 2, 3}}; }",
           "too many initializers for the array");
    expect("#include <array>\nint main() { std::array<int, 2> a{1, 2}; std::get<2>(a); }",
           "static assertion failed: array index is within bounds");
    expect("#include <array>\nint main() { const std::array<int, 2> a{1, 2}; a[0] = 3; }",
           "assignment to a `const` value");
    expect("#include <array>\nint main() { std::array<int, 2> a{1, 2}; auto [x] = a; }",
           "the structured binding has 1 name, but `array<int, 2>` has 2 elements");
    expect("struct P { int x, y; };\nstruct L { P a; int n; };\nint main() { L l{1, 2, 3, 4}; }",
           "too many initializers for `L`");
    CHECK(
        ok("struct P { int x, y; };\nstruct L { P a, b; int n[2]; };\nint main() { L l{1, 2, {3, 4}, 5}; }"));
}

TEST(stack_and_queue) {
    expect("#include <stack>\nint main() { std::stack<int> s; s.front(); }", "has no method `front`");
    expect("#include <queue>\nint main() { std::priority_queue<int> q; q.top() = 1; }",
           "assignment to a `const` value");
    expect("#include <queue>\nint main() { std::queue<int> q; q.c.clear(); }",
           "`queue<int, deque<int>>::c` is protected");
}

TEST(deque) {
    expect("#include <deque>\nint main() { std::deque<int> d; d.push_back(1, 2); }",
           "no matching overload of `push_back` for (int, int)");
    expect("#include <deque>\nint main() { const std::deque<int> d{1}; d.front() = 2; }",
           "assignment to a `const` value");
}

TEST(list) {
    expect("#include <list>\nint main() { std::list<int> l; l[0] = 1; }", "no matching `operator[]`");
    expect(
        "#include <list>\nint main() { std::list<int> l{1}; std::list<int>::const_iterator c = l.begin(); *c "
        "= 2; }",
        "assignment to a `const` value");
    expect(
        "template <typename T> struct A {};\ntemplate <typename T> struct B { explicit B(const A<T>&) {} };\n"
        "void f(B<int>) {}\nint main() { f(A<int>{}); }",
        "no matching overload of `f` for (A<int>)");
}

// Hostile input (safety.hpp): an error message, no crash, no endless run.
TEST(hostile_input) {
    auto rep = [](const std::string& s, int n) {
        std::string r;
        for (int i = 0; i < n; ++i) r += s;
        return r;
    };
    const std::string deep = "the program is nested too deeply (more than 2000 levels)";
    expect("int main() { return " + rep("(", 100000) + "1" + rep(")", 100000) + "; }", deep);
    expect("int main() { return " + rep("-", 100000) + "1; }", deep);
    expect("int main() { return 1" + rep(" + 1", 100000) + "; }", deep);
    expect("int main() { int x = 0; x = " + rep("x = ", 100000) + "1; }", deep);
    expect("int main() { " + rep("{", 100000) + rep("}", 100000) + " }", deep);
    expect("int main() { int x = 0; " + rep("if (x) ", 100000) + "x = 1; }", deep);
    expect("int main() { int a[1] = " + rep("{", 100000) + "1" + rep("}", 100000) + "; }", deep);
    expect("template <typename T> struct A {};\nint main() { " + rep("A<", 100000) + "int" +
               rep(">", 100000) + " a; }",
           deep);
    expect("int main() { int" + rep("*", 300) + " p = 0; }",
           "too many `*` (more than 256 levels of pointers)");
    // just below the limit: fine
    CHECK(ok("int main() { return " + rep("(", 1900) + "0" + rep(")", 1900) + "; }"));
    CHECK(ok("template <typename T> T f(T x) { return x" + rep(" + x", 1900) +
             "; }\nint main() { return f(0); }"));

    // endless template recursion
    const std::string tdeep =
        "template instantiation is nested too deeply (more than 900 levels; endless recursion?)";
    expect("template <typename T> int f(T t) { return f(&t); }\nint main() { return f(1); }", tdeep);
    expect("template <typename... T> int f(T... t) { return f(t..., 1); }\nint main() { return f(); }",
           tdeep);
    expect("template <typename T> struct W { W<W<T>>* p; };\nint main() { W<int> w; }", tdeep);
    expect(
        "struct S { template <typename U> int g(U u) { return g(&u); } };\nint main() { S s; return s.g(1); "
        "}",
        tdeep);

    // macro bombs: exponential or empty
    std::string bomb = "#define A0 x\n";
    for (int i = 1; i < 40; ++i)
        bomb += "#define A" + std::to_string(i) + " A" + std::to_string(i - 1) + " A" +
                std::to_string(i - 1) + "\n";
    expect(bomb + "int main() { A39; }", "too many macro expansions (more than 4000000");
    std::string empty = "#define A0\n" + bomb.substr(bomb.find('\n') + 1);
    expect(empty + "int main() { A39; }", "too many macro expansions");
    expect("#if " + rep("(", 100000) + "1" + rep(")", 100000) + "\n#endif\nint main() {}",
           "nested too deeply");

    // constants: wrap-around instead of undefined behavior in the compiler
    CHECK(
        ok("static_assert((-9223372036854775807 - 1) / -1 == -9223372036854775807 - 1);\n"
           "static_assert((-9223372036854775807 - 1) % -1 == 0);\n"
           "static_assert(9223372036854775807 + 1 < 0);\n"
           "#if (-9223372036854775807 - 1) / -1 != -9223372036854775807 - 1\n#error wrong\n#endif\n"
           "int main() {}"));
    expect("int a[4611686018427387904];\nint main() {}",
           "the array is too large (4611686018427387904 elements of `int`)");
    expect("#include \"/dev/zero\"\nint main() {}", "not found");
}

TEST(multimap_and_multiset) {
    expect("#include <map>\nint main() { std::multimap<int, int> m; m[1] = 2; }", "no matching `operator[]`");
    expect("#include <set>\nint main() { std::multiset<int> s; auto [it, ok] = s.insert(1); }",
           "the structured binding has 2 names, but `__set_iterator<int>` has 1 member");
}

TEST_MAIN
