# cpp2c

[![CI](https://github.com/ora8/cpp2c/actions/workflows/ci.yml/badge.svg)](https://github.com/ora8/cpp2c/actions/workflows/ci.yml)

A compiler **written in C++20** that translates a **subset of C++ to C11**.
The focus is on **classes** and **templates**, plus a complete
**preprocessor**. It shows concretely what a C++ compiler does behind the scenes:
- classes become `struct`s and methods become functions with a `this` pointer,
- virtual methods become vtables,
- constructors and destructors are called at exactly the right moments,
- every template instance becomes a class or function of its own (`Stapel<int>` → `struct Stapel_i`).

No external dependencies, only a C++20 compiler and CMake.

There is an older version of the same project in Rust: [`../rust-cpp2c`](../rust-cpp2c)
(same architecture, but without preprocessor and templates).

```text
Source ─► Lexer ─► Preprocessor ─► Parser ─► Semantics ─► Code generation ─► C code ─► cc
          Tokens   Tokens          AST       TIR (typed, "lowered")
```

## Building

```bash
cmake -S . -B build -G Ninja
```

```bash
cmake --build build
```

Without Ninja simply leave out `-G Ninja`. The default is a Release build.

## Usage

Translate and run directly:

```bash
./build/cpp2c examples/shapes.cpp --run
```

Generate only the C code (writes `examples/shapes.c`):

```bash
./build/cpp2c examples/shapes.cpp
```

C code to standard output:

```bash
./build/cpp2c examples/point.cpp -o -
```

| Option        | Meaning                                                                  |
|---------------|--------------------------------------------------------------------------|
| `-o <file>`   | C output to `<file>` (`-` = standard output), default: `<source>.c`      |
| `-r`, `--run` | compile with the C compiler (`-lm`) and run right away                   |
| `--cc <cc>`   | choose the C compiler (default: `$CC`, otherwise `cc`)                   |
| `-I <dir>`    | search path for `#include` (repeatable, also `-Idir`)                    |
| `-D NAME[=V]` | define a macro (also `-DNAME=V`)                                         |
| `-E`          | run only the preprocessor and print the result                           |

Preprocess only, e.g. to understand macros:

```bash
./build/cpp2c -E examples/macros.cpp
```

## Example

```cpp
class Tier {
public:
    virtual ~Tier() {}
    virtual const char* laut() const = 0;
};

class Hund : public Tier {
public:
    const char* laut() const override { return "Wuff"; }
};

int main() {
    Tier* t = new Hund();
    std::cout << t->laut() << std::endl;
    delete t;
}
```

becomes (abridged):

```c
struct Tier {
    struct Tier_vt *_vptr;
};

struct Tier_vt {
    char *(*laut)(struct Tier *);
    void (*_dtor)(struct Tier *);
};

struct Hund {
    struct Tier _base;          /* base class as the first field */
};

static struct Hund_vt Hund_vtable = {
    .laut = Hund_laut,
    ._dtor = Hund_dtor,
};

static char *Hund_laut(struct Tier *_self) {
    struct Hund *this = (struct Hund *)_self;
    return "Wuff";
}

static void Hund_ctor(struct Hund *this) {
    Tier_ctor(&this->_base);                               /* first the base */
    this->_base._vptr = (struct Tier_vt *)&Hund_vtable;    /* then its own vtable */
}

int main(void) {
    struct Hund *_n1 = cpp_new(sizeof(struct Hund));
    memset(_n1, 0, sizeof(*_n1));
    Hund_ctor(_n1);
    struct Tier *t = ((struct Tier *)_n1);
    fprintf(stdout, "%s", t->_vptr->laut(t));            /* virtual call */
    ...
    _d2->_vptr->_dtor(_d2);                                /* virtual destructor */
    free(_d2);
}
```

## Preprocessor

Like in a real compiler, the preprocessor works on tokens, before the parser:

- `#include "file"` searches relative to the including file, then in the `-I` paths;
  `#include <file>` searches in the `-I` paths. Known standard headers (`<iostream>`,
  `<cmath>`, …) are skipped, the library is built in.
- `#pragma once` and classic include guards
- `#define` / `#undef` for object-like and function-like macros, with `#` (stringizing), `##`
  (pasting) and `__VA_ARGS__`. Recursion is prevented with "hide sets" as in the standard
  (`#define x x + 1` expands exactly once).
- `#if`, `#elif`, `#else`, `#endif`, `#ifdef`, `#ifndef`, `defined(X)`; expressions with all
  operators of the C language (without side effects), unknown names become 0
- `#error`, `#warning`, `#pragma once`; other pragmas and `#line` are ignored
- predefined: `__cplusplus` (201703L), `__FILE__`, `__LINE__`, `__cpp2c__`
- line continuation with `\` at the end of a line

Errors in included files are reported with the file name and line of the header file.

## Templates

As in C++, templates are translated by **instantiation**. For every new combination of
arguments the syntax tree of the template is copied, with the parameters substituted.
The result is an ordinary class or function.

```cpp
template <typename T, int N = 4>
class Feld {
public:
    void hinzu(const T& x) { if (n_ < N) daten_[n_++] = x; }
    T summe() const;
private:
    T daten_[N];
    int n_ = 0;
};

template <typename T, int N>
T Feld<T, N>::summe() const { T s = T(); for (int i = 0; i < n_; i++) s = s + daten_[i]; return s; }

template <typename T>
T groesster(T a, T b) { return a > b ? a : b; }

Feld<double, 8> f;          // → struct Feld_d_8
groesster(3, 7);            // → groesster_i (T deduced from the arguments)
groesster<double>(1, 2.5);  // explicit: → groesster_d
```

- class and function templates with type parameters (`typename`/`class`) and integral
  non-type parameters (`int N`), each also with default values
- deduction of template arguments from the call arguments, also through `T*`, `const T&`
  and template IDs (`template <class T, int N> int laenge(const Feld<T, N>&)`)
- explicit arguments (`groesster<double>(…)`), nested (`Liste<Paar<int, int>>`;
  `>>` is split correctly)
- methods, constructors and static fields outside the class:
  `template <class T> void Stapel<T>::push(const T& x) { … }`
- templates as base classes (`class B : public Basis<T>`, `: Basis<T>(x)`), virtual
  methods in templates, `friend` operators in class templates, operator templates
  (`template <class A, class B> ostream& operator<<(ostream&, const Paar<A, B>&)`)
- When two candidates match equally well, an ordinary function wins over a template.
- As in C++, methods of a template class are **only translated when they are
  used**. So `Stapel<Text>` works even if an unused method would not compile for `Text`.
- Errors inside an instance name it: `… (in the instantiation of `groesster<Bruch>`)`

### Specializations

```cpp
template <int N> struct Fak { static const long wert = N * Fak<N - 1>::wert; };
template <>      struct Fak<0> { static const long wert = 1; };          // explicit

template <class T> struct IstZeiger     { static const bool wert = false; };
template <class T> struct IstZeiger<T*> { static const bool wert = true; };   // partial

template <class T> const char* typname() { return "unbekannt"; }
template <> const char* typname<int>() { return "int"; }                  // function

template <> void Kiste<double>::beschreibe() const { ... }                // one method only
```

- **explicit specializations** of class templates (`template <> class K<int> { … };`).
  As in C++, their methods are defined outside the class *without* `template <>`
  (`void K<int>::f() { … }`).
- **partial specializations** of class templates, with patterns such as `K<T*>`, `K<T, T>`,
  `K<T, int>`, `K<T, 0>`, `K<Box<T>>`. If several match, the most specialized one wins,
  as in C++ (partial ordering). If two are equally specialized, an error is reported.
- **explicit specializations of function templates**, with arguments (`f<int>(…)`) or
  deduced (`template <> void drucke(const bool& b)`). As in C++, overload resolution
  picks the primary template; the specialization only supplies the body.
- **specialization of individual methods** (`template <> void K<double>::f() { … }`); the rest
  of the class comes from the primary template.
- **compile-time constants**: `static const` integers with an initializer (also
  recursively via other instances) and global `const int` may appear in template arguments
  and array lengths, e.g. `Feld<int, Fak<4>::wert>` or `int puffer[BASIS * 2];`.
  This makes classic template metaprogramming work. Endless recursion is detected.
- As in C++, specializations must come before their first use.

### Variadic templates

```cpp
void drucke() { cout << endl; }

template <typename T, typename... Rest>
void drucke(const T& erstes, const Rest&... rest) {
    cout << erstes << (sizeof...(rest) > 0 ? ", " : "");
    drucke(rest...);
}

template <typename... Ts>
auto summe(Ts... werte) { return (werte + ... + 0); }          // fold expression

template <typename T, typename... Rest>                         // tuple through recursion
struct Tupel<T, Rest...> : public Tupel<Rest...> {
    T kopf;
    Tupel(T k, Rest... r) : Tupel<Rest...>(r...), kopf(k) {}
};
```

Every instance gets its parameters individually: `drucke(1, 2.5, "x")` becomes the C function
`drucke_i_P2_d_cp(int *erstes, double *rest__0, char **rest__1)`.

- type and value packs (`typename... Ts`, `int... Ns`) for function and class templates,
  function parameter packs (`Ts... args`, `const Ts&... args`)
- pack expansion with arbitrary patterns in argument lists, initializer lists,
  template arguments, base classes and constructor initializer lists:
  `f(args...)`, `f(g(args)...)`, `int a[] = {args...};`, `Tupel<Rest...>`
- `sizeof...(Ts)` or `sizeof...(args)`, also as a constant (`static const int n = sizeof...(Ts);`)
- fold expressions of all four forms: `(args + ...)`, `(... && args)`, `(args + ... + 0)`,
  `(std::cout << ... << args)`, also with comma: `((std::cout << args << " "), ...)`.
  Empty folds with `&&`, `||` and `,` yield `true`, `false` or nothing, respectively.
- deduction of packs from the call arguments and through template IDs
  (`int laenge(const Liste<Ts...>&)`), explicit pack arguments `f<int, double, char>(…)`
- partial specialization with packs (`Tupel<T, Rest...>`, `Art<int, R...>`) including
  partial ordering, `Tupel<>` as an explicit specialization, forward declaration
  `template <typename... Ts> struct Tupel;`
- When two candidates match equally well, a template without a pack takes precedence over a variadic one.
- return type `auto` (C++14): it is deduced from the first `return` statement, also for
  ordinary functions.

### Member templates

```cpp
class Protokoll {
public:
    template <typename T> void schreibe(const T& wert) { ... }
    void schreibe(bool b) { ... }                     // ordinary method takes precedence
    template <typename T> static T doppelt(T x) { return x + x; }
};

template <typename T>
class Box {
public:
    template <typename U> Box(const Box<U>& andere);  // converting constructor
    template <typename U> Box<U> umwandeln() const;
};

template <typename T>
template <typename U>                                 // two headers: class and method
Box<U> Box<T>::umwandeln() const { return Box<U>(static_cast<U>(wert_)); }

p.schreibe(42);  p.schreibe<int>('A');  Protokoll::doppelt<double>(1.25);  z.template weiter<10>();
```

- method templates in ordinary classes and in class templates, also `static`, `const`,
  variadic, with return type `auto` and as operators (`template <class U> bool operator==(const Box<U>&)`)
- constructor templates; as in C++ they suppress the implicit default constructor
- calls with deduction, with explicit arguments (`obj.f<int>(…)`, `K::f<int>(…)`, `f<T>(…)`
  in the class body, even before the declaration of `f`) and with `obj.template f<T>()`
- definition outside the class: `template <class U> void K::f(U)`, or with two headers
  for class templates, also for constructors (`template <class T> template <class U> K<T>::K(const K<U>&)`)
- inheritance and name hiding as for ordinary methods; member templates must not be
  `virtual`. Every instance is only translated when it is used
  (`Box_d_umwandeln_t0_i` for `Box<double>::umwandeln<int>`).

## Nested classes

```cpp
class Bank {
public:
    class Konto {                            // public: Bank::Konto
    public:
        void zeige() const;
    private:
        long saldo_;
    };
    static const char* waehrung();
private:
    struct Pruefer;                          // private, only forward-declared
};
void Bank::Konto::zeige() const { cout << saldo_ << " " << waehrung(); }

template <typename T> class Liste {
    struct Knoten { T wert; Knoten* naechster; };   // private
public:
    class Iterator { Knoten* k_; /* … */ };
};
for (typename Liste<T>::Iterator it = l.anfang(); it.gueltig(); it.weiter()) …
```

- `class`/`struct` in classes and class templates, nested arbitrarily deep (`Aussen::Mitte::Innen`)
- forward declaration in the class body, definition later in the body or outside
  (`class Bank::Konto { … };`), methods and static members outside
  (`void Bank::Konto::zeige() const`)
- access rights: nested classes see private members of the enclosing class;
  a private nested class may only be used inside its class
- inside the body, simple names of the enclosing classes are visible: types (`Knoten`), static
  methods and static fields (`waehrung()`, `anzahl`)
- expressions `Bank::Konto(…)`, `new Bank::Konto(…)`, `Bank::Konto::statisch()`
- for class templates the nested classes belong to the instance: `Liste<int>::Iterator`
  becomes `struct Liste_i_Iterator`; its methods are likewise only translated when needed.
  `typename` in front of `Liste<T>::Iterator` is allowed
- methods of nested classes of a class template must be defined in the class body

## What cpp2c understands about classes

**Basics**
- `class` and `struct` with `public`/`protected`/`private`, access checks, `friend` functions
  and classes
- fields with initializers (`int x = 0;`) and fields of class type
- methods in the class body or outside (`double Kreis::umfang() const { ... }`)
- `const` methods with `const`-correctness checks
- `static` fields (`int Form::anzahl = 0;`) and `static` methods
- `this`, implicit `this->field`, name hiding by derived classes

**Construction and destruction (RAII)**
- constructors (overloadable, default arguments) with initializer lists; initialization in
  declaration order, as C++ requires
- destructors: in reverse order at the end of a block, on `return`, `break` and `continue`;
  fields and base class after the destructor body
- temporary objects, destroyed at the end of the full expression;
  lifetime extension for `const T& r = f();`
- copy constructor and assignment operator: user-defined or implicit (member-wise)
- implicit default constructors and `= default`
- aggregates: `Vektor v{1, 2};`, `Vektor w = {3, 4};`
- arrays of objects (`Punkt p[3];`, `Punkt q[2] = {Punkt(1, 2)};`, also as fields):
  elements are constructed, copied and assigned in order and destroyed in reverse
- `new`/`delete`

**Inheritance and polymorphism**
- single inheritance (`public`), arbitrarily deep
- `virtual`, `override`, pure virtual methods (`= 0`), abstract classes
- virtual destructors, `delete` through a base pointer
- correct behavior of virtual calls in constructors and destructors
- qualified base calls `Basis::methode()`
- conversion derived → base for pointers and references; slicing when passed by value

**Operators and overloading**
- overloading of free functions, methods and constructors by parameter types (ranking:
  exact, promotion, conversion; ambiguities are detected)
- operator overloading as a method or free function: `+ - * / % == != < <= > >= ! = += -=
  *= /= [] <<`, also `ostream& operator<<(ostream&, const T&)`

**Other**
- references `T&`/`const T&` as parameters, local variables and return values
- `int`, `long`, `unsigned`, `char`, `bool`, `double`, …, pointers, arrays of numbers and pointers
- `if`, `while`, `do … while`, `for`, `break`, `continue`, `?:` (also with objects), `auto`,
  `static_cast`, C casts
- `std::cout`/`std::cerr` with `<<` and `std::endl`, `printf`, some functions from
  `<cmath>`/`<cstdlib>`
- `using namespace std;` and `std::` are accepted

## How things are translated

| C++                           | C                                                              |
|-------------------------------|----------------------------------------------------------------|
| `class K : public B { ... }`  | `struct K { struct B _base; ... }`                             |
| method `K::f(int)`            | `K_f(struct K *this, int)`; when overloaded `K_f_i`, `K_f_d`   |
| virtual method                | entry in `struct K_vt`; call `obj->_vptr->f(obj, ...)`         |
| constructor/destructor        | `K_ctor(...)`, `K_dtor(...)`                                   |
| `T&` / `const T&`             | `T *`                                                          |
| class as a value parameter    | the caller creates a copy and passes its address               |
| class as a return value       | extra parameter `_ret`, the object is constructed there        |
| `std::cout << x`              | `fprintf(stdout, "%d", x)`                                     |
| `new K(1)` / `delete p`       | `cpp_new(sizeof(struct K))` + `K_ctor` / destructor + `free`   |
| `Stapel<int>`                 | its own struct `struct Stapel_i` with its own methods          |
| `groesster<double>(…)`        | its own function `groesster_d`                                 |

Copies are handled as in C++17: temporary values are constructed directly at the target
(`K k = K(1);`, `return K(1);`). cpp2c does not perform the *optional* elision of named
return values (NRVO). So `return local;` calls the copy constructor, like
`g++ -fno-elide-constructors`.

## Error messages

```text
error: `Konto::saldo_` is private
 --> privat.cpp:9:6
  |
9 |     k.saldo_ = 1000;
  |      ^
```

Checks include access rights, `const` correctness, abstract classes, `override` without
an overridden method, missing default constructors, ambiguous overloads, types of
arguments and return values, and functions that are declared but never defined.

### Several errors at once

cpp2c does not stop at the first error but reports all of them (at most 50) in source
order and ends with `N errors found.`:

```text
error: `;` expected, found `}`
 --> punkt.cpp:7:31
...
error: `)` expected, found `{`
  --> punkt.cpp:23:32
...
5 errors found.
```

- **Preprocessor and lexer:** a faulty directive is reported and its line
  skipped; a broken `#if`/`#elif` condition counts as false. Every `#error` is
  reported without aborting. A faulty macro call is dropped together with its arguments,
  a broken literal up to the end of the line. An open `#if` at the end of a file is reported
  and closed. If there are errors here, translation ends after the preprocessor – otherwise a
  missing header would only cause follow-up errors ("unknown type") in the parser. Only
  `#include` endless loops abort immediately.
- **Syntax:** after an error the parser skips the rest of the construct up to the next
  `;` or past the next `{…}` block and continues there – at top level, in the
  class body and in every block. If the error is at the start of a line (typically: a forgotten
  `;` on the previous line), parsing continues right there.
- **Semantics** is only checked once the syntax is error-free – an incomplete syntax tree
  would only produce follow-up errors. Errors are then reported per statement, function and declaration.
- **Follow-up errors** are suppressed: if e.g. `K z("x");` fails, later messages about
  `z` stay silent until the end of the block; likewise messages about classes and functions whose
  declaration failed. A statement ends at its first error – in `y + w` with a
  faulty `y`, `w` is only checked in the next pass.
- Endless template recursion ends the translation immediately.

Examples: `examples/preprocessor_errors.cpp`, `examples/syntax_errors.cpp` and
`examples/semantic_errors.cpp`.
In the programming interface this is a `CompileErrors` (derived from `CompileError`,
behaving like the first error to the outside); `all()` returns all of them.

## Limitations

Not supported: the standard library (`std::string`, `std::vector`, …),
methods of partial specializations outside the class, forward declarations of
specializations, several packs in one function template, the general comma operator
(only in fold expressions), member class templates, specializations of member templates,
methods of nested classes of a class template outside the class,
dependent names of template parameters (`typename T::x`), multiple and virtual inheritance, `namespace` (except
`std`), `enum`, `switch`, exceptions, lambdas, move semantics (`T&&`), `operator()`,
`++`/`--` as overloaded operators, conversion operators, `new T[n]`, global objects
of class type, static local variables, `sizeof`.

The order in which function arguments are evaluated is unspecified in C++.
cpp2c works from left to right, g++ often from right to left. With arguments that have
side effects the output may therefore differ.

## Structure

| File                      | Purpose                                                              |
|---------------------------|----------------------------------------------------------------------|
| `src/lexer.*`             | tokens with start-of-line/whitespace flags, literals, line continuation |
| `src/preprocessor.*`      | `#include`, macros, conditional compilation, `SourceManager`         |
| `src/parser.*`            | recursive descent; knows class/template names to recognize declarations |
| `src/ast.hpp`             | syntax tree                                                          |
| `src/sema.hpp`            | shared data structures of the semantic analysis                      |
| `src/sema.cpp`            | classes, inheritance, vtable layout, implicit members, name mangling |
| `src/sema_expr.cpp`       | name resolution, conversions, overload resolution, operators         |
| `src/sema_stmt.cpp`       | statements, constructor prologue, destructor epilogue, references    |
| `src/sema_template.cpp`   | instantiation (copy with substitution, pack expansion, folds), deduction, specializations and partial ordering, constants |
| `src/tir.hpp`             | typed intermediate representation (C++ concepts already resolved)    |
| `src/visitor.hpp`         | visitors over AST and TIR nodes (static dispatch on the node kind)   |
| `src/codegen.*`           | C output: structs, vtables, object lifetimes                         |
| `src/types.*`             | types and arithmetic conversions (LP64)                              |
| `src/arena.hpp`           | arena allocator for AST and TIR nodes                                |
| `src/compiler.*`          | interface `cpp2c::compile()`                                         |
| `src/main.cpp`            | command-line program                                                 |

Errors are thrown as `cpp2c::CompileError` (with position) and printed by the main
program. The nodes of both trees (AST and TIR) live in an arena (`src/arena.hpp`) that is
freed as a whole; TIR nodes are immutable and may be shared.

The passes walk these trees with visitors (`src/visitor.hpp`). Nodes are not a class
hierarchy but one struct per family with a kind field, so the visitors use static CRTP
dispatch instead of a virtual `accept()`: `visit_expr()`, `visit_stmt()`, `visit_texpr()`,
`visit_tstmt()` and `visit_var_init()` call the derived class's handler for the kind
(`expr_call()`, `tstmt_if()`, …); kinds without a handler go to `<family>_default()`.

| Visitor                          | Family        | Used by                                          |
|----------------------------------|---------------|--------------------------------------------------|
| `ast::ExprVisitor`               | AST expression | `Sema` (type checking), `Sema::ConstEval` (template arguments), `Subst::ExprCopy` (instantiation) |
| `ast::StmtVisitor`               | AST statement | `Sema`                                           |
| `TExprVisitor`                   | TIR expression | `Gen` (C text), constant-initializer check     |
| `TStmtVisitor`, `VarInitVisitor` | TIR statement, initializer | `Gen`                               |

## Examples

| File               | Shows                                                                  |
|--------------------|------------------------------------------------------------------------|
| `point.cpp`        | class, `const` methods, operators, `operator<<`, default arguments      |
| `shapes.cpp`       | abstract class, `virtual`/`override`, multi-level inheritance, `static` |
| `lifetime.cpp`     | order of constructors/destructors, copies, temporaries, `return`        |
| `account.cpp`      | encapsulation, `friend`, overloading, references, static methods        |
| `stack.cpp`        | array field, `operator[]`, `operator+=` with `*this`, copy and assignment |
| `tour.cpp`         | aggregates, free operators, `auto`, `do-while`, NRVO-free return        |
| `templates.cpp`    | function/class templates, deduction, `Feld<T, N>`, `Liste<Paar<…>>`     |
| `macros.cpp`       | `#include` of own headers (`include/`), macros with `#`/`##`, `#if`     |
| `specialization.cpp` | explicit and partial specializations, `Fak<N>`/`Fib<N>`, type traits |
| `variadic.cpp`     | parameter packs, recursive `drucke`, fold expressions, `Tupel<Ts...>`, value packs |
| `member_templates.cpp` | method and constructor templates, definition with two headers, `obj.template f<N>()` |
| `nested.cpp`       | `Bank::Konto` with access to `Bank`, `Liste<T>::Knoten`/`Iterator`, three levels |
| `semantic_errors.cpp` | intentionally faulty: six semantic errors in one pass, follow-up errors suppressed (output in `semantic_errors.errors`) |
| `syntax_errors.cpp` | intentionally faulty: six syntax errors, the parser continues after each (output in `syntax_errors.errors`) |
| `preprocessor_errors.cpp` | intentionally faulty: 13 errors in directives, macro calls and literals (output in `preprocessor_errors.errors`) |

## Tests

```bash
cmake --build build && ctest --test-dir build --output-on-failure
```

A small test framework of its own (`tests/test.hpp`), no external dependencies:

- `unit_tests`: lexer, preprocessor (macros, hide sets, conditions), parser (precedence,
  declaration vs. expression, templates), types, code generation
- `error_tests`: error messages and their positions
- `integration_tests`: all examples against `*.expected` **and against g++**
  (`-std=c++17 -fno-elide-constructors`) as well as targeted semantic tests, e.g. order
  of construction and destruction, virtual calls in constructors, slicing, temporary
  objects, assignment, `continue` with objects in the loop body, templates (inheritance,
  deduction, object arrays), specializations with objects, compile-time constants,
  variadic templates (overloading, partial ordering, objects in packs), member templates
  (inheritance, hiding, constructor templates)
  and `#include` with `-I`/`-D`

Individual tests can be selected by part of their name, e.g. `./build/integration_tests slicing`.

In the tests the generated C code is compiled with `-Wall -Wextra -Werror`. It compiles
with GCC and Clang without warnings. cpp2c itself builds with g++ and clang++ under
`-Wall -Wextra -Wpedantic` without warnings.
