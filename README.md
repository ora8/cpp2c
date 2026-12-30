# cpp2c

[![CI](https://github.com/ora8/cpp2c/actions/workflows/ci.yml/badge.svg)](https://github.com/ora8/cpp2c/actions/workflows/ci.yml)

A compiler **written in C++23** that translates a **subset of C++ to C11**.
The focus is on **classes** and **templates**, plus a complete
**preprocessor**. It shows concretely what a C++ compiler does behind the scenes:
- classes become `struct`s and methods become functions with a `this` pointer,
- virtual methods become vtables,
- constructors and destructors are called at exactly the right moments,
- every template instance becomes a class or function of its own (`Stack<int>` → `struct _Z5StackIiE`),
- every function gets the name g++ gives its symbol (`_ZN5StackIiE4pushERKi`, see
  [Names in C](#names-in-c)).

No external dependencies, only a C++23 compiler (GCC 14 or Clang 19 or newer, with
libstdc++ 14 or newer for `<print>`) and CMake.

cpp2c itself uses C++23 where it makes the code simpler: "deducing this" for the
visitors and for const/non-const accessors, `std::expected` for the command line,
`std::print`/`std::format` for output and error messages, `std::ranges::contains`
and the other range algorithms, and `std::to_underlying`.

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
| `--max-memory <MiB>` | memory limit of the translation (default: 4096; `0` = none)       |
| `-I <dir>`    | search path for `#include` (repeatable, also `-Idir`)                    |
| `--embed-dir=<dir>` | search path for `#embed` (repeatable), as with g++                 |
| `-fcontract-evaluation-semantic=<s>` | C++26 contracts: `enforce` (default), `observe`, `quick_enforce` or `ignore`, as with g++ |
| `-D NAME[=V]` | define a macro (also `-DNAME=V`)                                         |
| `-E`          | run only the preprocessor and print the result                           |

A program of several source files becomes one C file:

```bash
./build/cpp2c main.cpp shape.cpp util.cpp -o prog.c
./build/cpp2c examples/two_files/main.cpp examples/two_files/stats.cpp --run
```

Each `.cpp` file is preprocessed on its own, with its own macros and include guards, as with
a C++ compiler. A header that several files include is translated only once. Names with internal
linkage stay private to their file: `static` functions and variables, `const` globals and anonymous
namespaces. Two files can each have their own `static int counter;` (in C they become
`_tu1_counter` and `_tu2_counter`). What the linker would reject, cpp2c rejects too: a function
defined in two files, or one that is declared but defined nowhere. A header must give the same
code in every file that includes it; a header whose content depends on macros that differ
between files is not supported.

Preprocess only, e.g. to understand macros:

```bash
./build/cpp2c -E examples/macros.cpp
```

## Example

```cpp
class Animal {
public:
    virtual ~Animal() {}
    virtual const char* sound() const = 0;
};

class Dog : public Animal {
public:
    const char* sound() const override { return "Woof"; }
};

int main() {
    Animal* t = new Dog();
    std::cout << t->sound() << std::endl;
    delete t;
}
```

becomes (abridged):

```c
struct _Z6Animal {                     /* Animal */
    struct _ZTV6Animal *_vptr;
};

struct _ZTV6Animal {                   /* the vtable of Animal (`_ZTV`, as in g++) */
    char *(*sound)(struct _Z6Animal *);
    void (*_dtor)(struct _Z6Animal *);
};

struct _Z3Dog {
    struct _Z6Animal _base;            /* base class as the first field */
};

static struct _ZTV3Dog _ZTV3Dog = {
    .sound = _ZNK3Dog5soundEv,         /* Dog::sound() const */
    ._dtor = _ZN3DogD1Ev,              /* Dog::~Dog() */
};

static char *_ZNK3Dog5soundEv(struct _Z6Animal *_self) {
    struct _Z3Dog *this = (struct _Z3Dog *)_self;
    return "Woof";
}

static void _ZN3DogC1Ev(struct _Z3Dog *this) {                 /* Dog::Dog() */
    _ZN6AnimalC1Ev(&this->_base);                              /* first the base */
    this->_base._vptr = (struct _ZTV6Animal *)&_ZTV3Dog;       /* then its own vtable */
}

int main(void) {
    struct _Z3Dog *_n1 = cpp_new(sizeof(struct _Z3Dog));
    memset(_n1, 0, sizeof((*_n1)));
    _ZN3DogC1Ev(_n1);
    struct _Z6Animal *t = ((struct _Z6Animal *)_n1);
    fprintf(stdout, "%s", t->_vptr->sound(t));                /* virtual call */
    ...
    _d2->_vptr->_dtor(_d2);                                    /* virtual destructor */
    free(_d2);
}
```

## Preprocessor

Like in a real compiler, the preprocessor works on tokens, before the parser:

- `#include "file"` searches relative to the including file, then in the `-I` paths;
  `#include <file>` searches in the `-I` paths. Known standard headers (`<iostream>`,
  `<cmath>`, `<cctype>`, …) are skipped, the library is built in. `<string>`, `<vector>`, `<charconv>`,
  `<inplace_vector>`, `<meta>`, `<new>`,
  `<initializer_list>`, `<sstream>`, `<format>`, `<print>`, `<functional>`, `<iostream>`,
  `<istream>`, `<optional>`, `<memory>`, `<exception>`, `<stdexcept>`, `<utility>`, `<any>`,
  `<algorithm>`, `<iterator>`, `<numeric>`, `<random>`, `<array>`, `<atomic>`, `<barrier>`, `<bitset>`, `<chrono>`, `<condition_variable>`, `<cstddef>`, `<deque>`, `<expected>`, `<flat_map>`, `<flat_set>`, `<future>`, `<generator>`, `<latch>`, `<limits>`,
  `<list>`, `<map>`, `<mdspan>`, `<mutex>`, `<set>`, `<shared_mutex>`, `<unordered_map>`, `<unordered_set>`, `<queue>`, `<ranges>` (only `std::views::iota`, `std::views::filter`, `std::views::transform`, `std::views::take`, `std::views::drop`, `std::views::reverse`, `std::views::enumerate`, `std::views::zip`, `std::views::zip_transform`, `std::views::chunk`, `std::views::slide`, `std::views::join`, `std::views::split`, `std::views::stride`, `std::views::adjacent<N>`, `std::views::pairwise`, `std::views::adjacent_transform<N>`, `std::views::pairwise_transform`, `std::views::cartesian_product`, `std::views::chunk_by`, `std::views::as_rvalue`, `std::views::as_const`, `std::views::elements<N>`, `std::views::keys`, `std::views::values`, `std::views::common`, `std::views::take_while`, `std::views::drop_while`, `std::views::counted`, `std::views::istream<T>`, `std::views::repeat`, `std::views::concat` (C++26), `std::views::cache_latest` (C++26), `std::views::as_input` (C++26), `std::ranges::less` and the other `std::ranges::` comparisons, and `std::ranges::elements_of`), `<ratio>`, `<semaphore>`,
  `<stack>`, `<span>`, `<stop_token>`, `<string_view>`, `<syncstream>`, `<thread>`, `<tuple>` and `<variant>` come from cpp2c's
  own library (see below). Other standard headers
  (`<regex>`, `<filesystem>`, …) are reported as not supported.
- `#pragma once` and classic include guards
- `#define` / `#undef` for object-like and function-like macros, with `#` (stringizing), `##`
  (pasting) and `__VA_ARGS__`. Recursion is prevented with "hide sets" as in the standard
  (`#define x x + 1` expands exactly once).
- `#if`, `#elif`, `#else`, `#endif`, `#ifdef`, `#ifndef`, `defined(X)`; expressions with all
  operators of the C language (without side effects), unknown names become 0
- `#embed "file"` (**C++26**) gives the bytes of a file as a list of numbers, for an
  initializer (`const unsigned char logo[] = { ⏎ #embed "logo.png" ⏎ };`). It searches next
  to the including file, then in the `--embed-dir` folders (as g++, not in the `-I` paths);
  parameters `limit(n)`, `prefix(…)`, `suffix(…)`, `if_empty(…)` (also `__limit__` …).
  `__has_embed("file")` is 0 (not found), 1 or 2 (empty), `__has_include("file")` 0 or 1.
- `#error`, `#warning`, `#pragma once`; other pragmas and `#line` are ignored
- predefined: `__cplusplus` (201703L), `__FILE__`, `__LINE__`, `__cpp2c__`
- line continuation with `\` at the end of a line
- raw string literals `R"(...)"` and `R"delim(...)delim"` (also over several lines, without
  escapes and line continuation)

Errors in included files are reported with the file name and line of the header file.

## Templates

As in C++, templates are translated by **instantiation**. For every new combination of
arguments the syntax tree of the template is copied, with the parameters substituted.
The result is an ordinary class or function.

```cpp
template <typename T, int N = 4>
class Array {
public:
    void add(const T& x) { if (n_ < N) data_[n_++] = x; }
    T sum() const;
private:
    T data_[N];
    int n_ = 0;
};

template <typename T, int N>
T Array<T, N>::sum() const { T s = T(); for (int i = 0; i < n_; i++) s = s + data_[i]; return s; }

template <typename T>
T largest(T a, T b) { return a > b ? a : b; }

Array<double, 8> f;         // → struct _Z5ArrayIdLi8EE
largest(3, 7);              // → _Z7largestIiET_S0_S0_ (T deduced from the arguments)
largest<double>(1, 2.5);    // explicit: → _Z7largestIdET_S0_S0_
```

- class and function templates with type parameters (`typename`/`class`) and integral
  non-type parameters (`int N`, also of the type of an earlier parameter:
  `template <typename T, T V>`), each also with default values
- deduction of template arguments from the call arguments, also through `T*`, `const T&`,
  references to arrays (`template <typename T, size_t N> size_t len(T (&)[N])`) and template
  IDs (`template <typename T, int N> int length(const Array<T, N>&)`)
- `const` types as template arguments (`Ref<const int>`): `T*` and `T&` then point to `const`;
  `T&` deduces `T = const X` from a `const` lvalue; of two otherwise equal templates `f(const T&)`
  is preferred to `f(T&)` with such a `T`, as partial ordering does in C++
- forwarding references: `template <typename T> void f(T&& x)` deduces `T = X&` from an lvalue
  (`const X&` from a `const` one) and `T = X` from an rvalue, so the parameter is `X&` or `X&&`
  (reference collapsing), also for packs (`Args&&... args`) and member templates; with
  `std::forward<T>(x)` an argument keeps its value category (perfect forwarding). For an lvalue,
  `f(T&)` and `f(const T&)` are preferred to `f(T&&)`, as partial ordering does in C++; in a
  constructor of a class template, `T&&` of the class's `T` is no forwarding reference (C++17
  class template argument deduction)
- explicit arguments (`largest<double>(…)`), nested (`List<Pair<int, int>>`;
  `>>` is split correctly)
- methods, constructors and static fields outside the class:
  `template <typename T> void Stack<T>::push(const T& x) { … }`
- templates as base classes (`class B : public Base<T>`, `: Base<T>(x)`), virtual
  methods in templates, `friend` operators in class templates, operator templates
  (`template <typename A, typename B> ostream& operator<<(ostream&, const Pair<A, B>&)`)
- When two candidates match equally well, an ordinary function wins over a template.
- As in C++, methods of a template class are **only translated when they are
  used**. So `Stack<Text>` works even if an unused method would not compile for `Text`.
- Errors inside an instance name it: `… (in the instantiation of `largest<Fraction>`)`

### Specializations

```cpp
template <int N> struct Factorial { static const long value = N * Factorial<N - 1>::value; };
template <>      struct Factorial<0> { static const long value = 1; };          // explicit

template <typename T> struct IsPointer     { static const bool value = false; };
template <typename T> struct IsPointer<T*> { static const bool value = true; };   // partial

template <typename T> const char* type_name() { return "unknown"; }
template <> const char* type_name<int>() { return "int"; }                  // function

template <> void Crate<double>::describe() const { ... }                    // one method only
```

- **explicit specializations** of class templates (`template <> class K<int> { … };`).
  As in C++, their methods are defined outside the class *without* `template <>`
  (`void K<int>::f() { … }`).
- **partial specializations** of class templates, with patterns such as `K<T*>`, `K<T, T>`,
  `K<T, int>`, `K<T, 0>`, `K<Box<T>>`, `K<const T>`. If several match, the most specialized one wins,
  as in C++ (partial ordering). If two are equally specialized, an error is reported.
- **explicit specializations of function templates**, with arguments (`f<int>(…)`) or
  deduced (`template <> void print(const bool& b)`). As in C++, overload resolution
  picks the primary template; the specialization only supplies the body.
- **specialization of individual methods** (`template <> void K<double>::f() { … }`); the rest
  of the class comes from the primary template.
- **compile-time constants**: `static const` integers with an initializer (also
  recursively via other instances) and global `const int` may appear in template arguments
  and array lengths, e.g. `Array<int, Factorial<4>::value>` or `int buffer[BASE * 2];`.
  This makes classic template metaprogramming work. Endless recursion is detected.
- As in C++, specializations must come before their first use.
- A template argument `const T` stays `const`: a field or local variable of type `T` with
  `T = const int` cannot be changed (nor the key of a map entry `pair<const K, V>`).
- **class template argument deduction** (C++17): `std::pair p(1, 2.5);`, `std::vector v{1, 2, 3};`,
  `std::array a{1, 2, 3};`, `std::span s(v);`, `auto u = std::unexpected(err);`, `new Box(3)`,
  `Point pt{1.5, 2.5};` (an aggregate, C++20). As in C++ the copy (`std::vector w{v};` is a copy of
  `v`), then the **deduction guides** (`template <typename T> Box(T*) -> Box<T*>;`, also with
  `requires`), then for
  `{...}` an `initializer_list` constructor, then the constructors of the primary template are
  tried; the arguments must all convert. Constructor templates are no implicit guides.

### Variadic templates

```cpp
void print() { cout << endl; }

template <typename T, typename... Rest>
void print(const T& first, const Rest&... rest) {
    cout << first << (sizeof...(rest) > 0 ? ", " : "");
    print(rest...);
}

template <typename... Ts>
auto sum(Ts... values) { return (values + ... + 0); }          // fold expression

template <typename T, typename... Rest>                         // tuple through recursion
struct Tuple<T, Rest...> : public Tuple<Rest...> {
    T head;
    Tuple(T k, Rest... r) : Tuple<Rest...>(r...), head(k) {}
};
```

Every instance gets its parameters individually: `print(1, 2.5, "x")` becomes the C function
`_Z5printIiJdPKcEEvRKT_DpRKT0_(int *first, double *rest__0, char **rest__1)`
(`print<int, double, const char*>`: the pack `Rest` is `J…E`, the parameters stay as written,
`const T&` and `const Rest&...`).

- type and value packs (`typename... Ts`, `int... Ns`) for function and class templates,
  function parameter packs (`Ts... args`, `const Ts&... args`)
- pack expansion with arbitrary patterns in argument lists, initializer lists,
  template arguments, base classes and constructor initializer lists:
  `f(args...)`, `f(g(args)...)`, `int a[] = {args...};`, `Tuple<Rest...>`
- `sizeof...(Ts)` or `sizeof...(args)`, also as a constant (`static const int n = sizeof...(Ts);`)
- pack indexing (**C++26**): `ts...[0]`, `ts...[sizeof...(Ts) - 1]` (also assignable, `ts...[0] = 1`)
  and `Ts...[1]` as a type, also in alias templates (`template <typename... Ts> using Second =
  Ts...[1];`); the index is a constant made of numbers, template parameters, `sizeof...` and
  `+ - * / %`, and an index out of range is an error
- fold expressions of all four forms: `(args + ...)`, `(... && args)`, `(args + ... + 0)`,
  `(std::cout << ... << args)`, also with comma: `((std::cout << args << " "), ...)`.
  Empty folds with `&&`, `||` and `,` yield `true`, `false` or nothing, respectively.
- deduction of packs from the call arguments and through template IDs
  (`int length(const List<Ts...>&)`), explicit pack arguments `f<int, double, char>(…)`
- partial specialization with packs (`Tuple<T, Rest...>`, `Kind<int, R...>`) including
  partial ordering, `Tuple<>` as an explicit specialization, forward declaration
  `template <typename... Ts> struct Tuple;`
- When two candidates match equally well, a template without a pack takes precedence over a variadic one.
- return type `auto` (C++14): it is deduced from the first `return` statement, also for
  ordinary functions.

### Member templates

```cpp
class Log {
public:
    template <typename T> void write(const T& value) { ... }
    void write(bool b) { ... }                     // ordinary method takes precedence
    template <typename T> static T twice(T x) { return x + x; }
};

template <typename T>
class Box {
public:
    template <typename U> Box(const Box<U>& other);  // converting constructor
    template <typename U> Box<U> convert() const;
};

template <typename T>
template <typename U>                                 // two headers: class and method
Box<U> Box<T>::convert() const { return Box<U>(static_cast<U>(value_)); }

p.write(42);  p.write<int>('A');  Log::twice<double>(1.25);  z.template advance<10>();
```

- method templates in ordinary classes and in class templates, also `static`, `const`,
  variadic, with return type `auto` and as operators (`template <typename U> bool operator==(const Box<U>&)`)
- constructor templates; as in C++ they suppress the implicit default constructor
- calls with deduction, with explicit arguments (`obj.f<int>(…)`, `K::f<int>(…)`, `f<T>(…)`
  in the class body, even before the declaration of `f`) and with `obj.template f<T>()`
- definition outside the class: `template <typename U> void K::f(U)`, or with two headers
  for class templates, also for constructors (`template <typename T> template <typename U> K<T>::K(const K<U>&)`)
- inheritance and name hiding as for ordinary methods; member templates must not be
  `virtual`. Every instance is only translated when it is used
  (`_ZNK3BoxIdE7convertIiEES_IT_Ev` for `Box<double>::convert<int>`).

### Concepts, `requires` and `decltype`

```cpp
#include <concepts>

template <typename T>
concept Number = std::integral<T> || std::floating_point<T>;

template <typename T>
concept Container = requires(const T& c) {
    typename T::value_type;
    { c.size() } -> std::convertible_to<size_t>;
};

template <Number T> T twice(T x) { return x + x; }          // type constraint
template <typename T> requires Container<T> size_t count(const T& c) { return c.size(); }
void show(const Number auto& x) { std::cout << x; }        // abbreviated template

template <typename T> std::string kind(T) { return "something"; }
template <std::integral T> std::string kind(T) { return "integral"; }
template <std::signed_integral T> std::string kind(T) { return "signed"; }  // most constrained wins

template <std::integral... Ts> int sum(Ts... xs) { return (0 + ... + xs); }  // each one integral

auto twice = [](std::integral auto x) { return x * 2; };                    // lambdas, too
auto len = []<class T>(const T& c) requires requires { c.size(); } { return c.size(); };

template <typename A, typename B>
auto add(A a, B b) -> decltype(a + b) { return a + b; }
```

Constraints are checked when template arguments are deduced: a function template whose
constraints are not satisfied is no candidate, a class template reports an error. Of equally
good overloads, the one whose constraints subsume the others' is chosen (concepts are expanded
into their parts for this, as in C++). A requires expression checks its requirements
(`expr;`, `typename T::name;`, `{ expr } -> Concept;`, `requires constraint;`) without
generating code; `Concept<T>` and `requires { ... }` are also `bool` constants, e.g. in
`if constexpr`. `<concepts>` has `same_as`, `derived_from`, `convertible_to`, `integral`,
`signed_integral`, `unsigned_integral`, `floating_point`, `default_initializable`,
`equality_comparable`, `totally_ordered`, `invocable` and `predicate`.

`decltype(x)` gives the declared type of a variable (a reference stays one), `decltype((x))`
and `decltype(expr)` the type of the expression (`T&` for an lvalue); in expressions also
`decltype(s)::max()`, `decltype(x)(7)` and `decltype(v){1, 2}`. `typename T::name` names
a nested class or a member type (`using value_type = T;`) of a template argument;
`typename K<T>::type` also one that `K` declares later (recursive templates). As in C++, a
partial specialization `K<T*>` also matches `K<const int*>` (with `T = const int`). Member types
of base classes are found too (`Derived::value_type`, `typename T::mapped_type`).

A constrained pack (`template <Concept... Ts>`, `Concept auto... xs`) requires the concept for
each element. A trailing `requires` may use the function's parameters. Lambdas take
constraints like function templates (`[]<Concept T>`, `Concept auto`, `requires`).

`decltype(auto)` as the return type or for a variable deduces the type as `decltype` of the
returned expression or the initializer: a reference for `return v[0];`, `return get_ref();` and
`return (x);`, a value for `return x + 1;`. `std::declval<T>()` (`<utility>`, `<type_traits>`)
is a `T&&` in unevaluated operands (`decltype(std::declval<A>().f())`).

Not supported: `decltype(auto)` returning an rvalue reference (`return std::move(x);`),
`std::declval` in alias templates (`template <typename T> using R = decltype(std::declval<T>().f());`;
in a class template it works), constraints on non-template members of class templates
(`void f() requires C<T>` is accepted there, but not checked).

### `<type_traits>`, variable templates and `std::boolalpha`

```cpp
#include <iostream>
#include <type_traits>

template <typename T, std::enable_if_t<std::is_integral_v<T>, int> = 0>
const char* kind(T) { return "int-like"; }
template <typename T, std::enable_if_t<!std::is_integral_v<T>, int> = 0>
const char* kind(T) { return "not int"; }

int main() {
    std::cout << std::boolalpha << std::is_same_v<std::remove_cvref_t<const int&>, int> << " "
              << kind(1) << " " << kind(2.5) << "\n";  // true int-like not int
}
```

`<type_traits>` has `bool_constant`, `true_type`, `false_type`, the value traits `is_same`,
`is_base_of`, `is_convertible`, `is_void`, `is_null_pointer`, `is_integral`, `is_floating_point`,
`is_arithmetic`, `is_fundamental`, `is_scalar`, `is_object`, `is_signed`, `is_unsigned`,
`is_array`, `is_pointer`, `is_reference`, `is_lvalue_reference`, `is_rvalue_reference`,
`is_class`, `is_enum`, `is_polymorphic`, `is_abstract`, `is_trivially_copyable`,
`is_default_constructible`, `is_copy_constructible` and `is_nothrow_move_constructible` (as in
g++: `noexcept` on a constructor counts, an implicit one is `noexcept` if its members' are) (each with
`::value` and `_v`) and the type traits `remove_reference`, `remove_cv`, `remove_const`,
`remove_volatile`, `remove_cvref`, `remove_pointer`, `remove_extent`, `add_pointer`,
`add_lvalue_reference`, `add_rvalue_reference`, `add_const`, `decay`, `conditional`,
`enable_if`, `make_signed`, `make_unsigned`, `underlying_type` and `common_type` (each with
`::type` and `_t`). A function template whose signature cannot be formed for the deduced
arguments (`enable_if` with a false condition) is dropped from the overloads (SFINAE).

Variable templates must be constants with an initializer
(`template <typename T> constexpr bool is_small = sizeof(T) <= 4;`). One of a class type is a
global object per instantiation (`template <int N> const Scale times{N};`, then
`times<3>(14)` calls its `operator()`; as `std::views::adjacent<3>`). Alias templates may take
value parameters, default arguments and a parameter pack as their last parameter
(`template <typename... Ts> using Row = std::tuple<int, Ts...>;`). `{}` as the argument of a
deduced parameter does not deduce it (as in C++): `template <typename C = Less> void f(C c = {})`
called as `f({})` takes `Less`. `std::boolalpha` and `std::noboolalpha` switch how
`bool` values are written to a stream (`std::cout`, `std::cerr`, string streams); see
"Formatting of streams" for the other manipulators.

Not supported: `is_const`, `is_volatile`, `void_t`, `integral_constant` with a dependent value
type, specializations of variable templates.

### `static_assert`

```cpp
template <typename T, int N>
struct Buffer {
    static_assert(N > 0, "a buffer needs room");
    static_assert(std::is_arithmetic_v<T>);
    T data[N];
};
```

`static_assert(condition, "message")` (the message may be left out; C++26 also allows a
message the program makes, which cpp2c takes when it is made from a string literal:
`std::string_view("…")`, `"…"sv`) is allowed in namespaces,
classes and functions. It is checked once all declarations are known. In a class template or
a function template it is checked for each instance, and the error names it
(`... (in the instantiation of Buffer<int, 0>)`); in a discarded `if constexpr` branch it is
not checked. The condition is a constant expression that converts to `bool`: literals (also
floating point numbers), `sizeof`, enumerators, constant variables, static constants of
classes, template arguments, traits, concepts, `alignof` and calls of functions (below). It
generates no C code.

```cpp
constexpr double pi = 3.14159265358979;
constexpr double square(double x) { return x * x; }

static_assert(pi > 3.14 && square(1.5) == 2.25);
static_assert(0.1f + 0.2f == 0.3f, "float arithmetic is done in float");
static_assert(0.1 + 0.2 != 0.3, "but not in double");
```

Floating point constants are computed as at run time: `float` with the precision of `float`,
`double` with that of `double`, and conversions as with casts (`constexpr int n = 7.9;` is 7).
`%`, bit operations, `switch` and array lengths need integers. Integers are computed with
64 bits, `unsigned long` and `unsigned long long` as unsigned (`static_cast<size_t>(-1) > 0`).
An overflow of a floating point constant is an error, as with g++; infinity and NaN come from
GCC's `__builtin_huge_val()`, `__builtin_nan("")` (and their `f` versions), which are
constants. A `constexpr double` global
whose value comes from a function call becomes a literal in C (`static double r = 1.414213562373095;`).
Unlike g++, cpp2c also accepts a plain `const double` in constant expressions.

### Function calls at compile time and `alignof`

```cpp
constexpr int fib(int n) {
    int a = 0, b = 1;
    for (int i = 0; i < n; ++i) {
        int t = a + b;
        a = b;
        b = t;
    }
    return a;
}

static_assert(fib(10) == 55);
int table[fib(7)];                                  // int table[13]; in C
static_assert(alignof(double) == 8);
```

Where a constant is needed (`static_assert`, array lengths, template arguments, `case` labels,
constant variables, global initializers), cpp2c runs called functions at compile time: their
body is interpreted, with recursion, loops, `if`, `switch`, local variables and calls of other
functions, also of function templates, static methods and methods that do not use the object
(`static_assert(a.size() == 3)` for a `std::array`). Overloads are chosen as at run time.
Parameters, local variables and the result must be numbers: integers (also `bool`, `char` and
enums) or floating point numbers.
An endless loop or recursion ends with an error. The function is translated as usual, too,
so it can still be called at run time.

`alignof(T)` gives the alignment of a type, as `sizeof(T)` its size.

### Contracts (**C++26**)

```cpp
int isqrt(const int x) pre(x >= 0) post(r: r * r <= x && (r + 1) * (r + 1) > x) { … }

struct Account {
    int balance = 0;
    void withdraw(int amount) pre(amount > 0) pre(amount <= balance) post(balance >= 0);
};
…
contract_assert(a.balance == 7);
```

- `pre(cond)` is checked when the function is entered (a constructor: before its members are
  initialized), `post(cond)` and `post(r: cond)` at each `return` and at the end of the body,
  after the result is made (`r` names it) and the locals are gone; `contract_assert(cond);` where
  it stands. Also on declarations (`void deposit(int amount) pre(amount > 0);` and the
  definition elsewhere), constructors, methods and templates.
- as in C++, a parameter by value used in a postcondition must be `const`
- a violation prints the same message as g++ (`-fcontracts`) on standard error and ends the
  program with `abort()`:

  ```text
  contract violation in function void Account::withdraw(int) at account.cpp:4: amount <= balance
  [assertion_kind: pre, semantic: enforce, mode: predicate_false, terminating: yes]
  terminate called without an active exception
  ```
- `-fcontract-evaluation-semantic=observe` reports and continues, `quick_enforce` only aborts,
  `ignore` does not check (the conditions are still checked by the compiler). In the C code
  it is the macro `CPP_CONTRACT_SEMANTIC` (1 observe, 2 enforce, 3 quick_enforce).
- in a function run at compile time, a false `contract_assert` is an error

Not supported: contracts of lambdas and destructors, `post(r: …)` of functions with a deduced
return type (`auto`), and violation handlers of your own (`handle_contract_violation`).

### Static reflection (**C++26**, `<meta>`)

```cpp
enum class Level { low, medium = 10, high };

template <typename E>
std::string to_string(E value) {
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^E)))
        if (value == [:e:]) return std::string(std::meta::identifier_of(e));
    return "<unnamed>";
}

template <typename T>
void print(const T& obj) {
    constexpr auto ctx = std::meta::access_context::unchecked();
    template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx)))
        std::cout << std::meta::identifier_of(m) << ": " << obj.[:m:] << "\n";
}
```

- `^^x` reflects a type (`^^int`, `^^const char*`, `^^T`), a namespace, a global or local
  variable, a function, an enumerator or a member (`^^Person::age`, `^^Shape::area`)
- splices: `[: r :]` is the variable, function, enumerator or static member that `r` reflects
  (`[:^^shop::twice:](21)`, `value == [:e:]`), `obj.[: m :]` / `p->[: m :]` a member of an
  object (also a method: `s.[:area:]()`), `typename [: r :]` a type (`using B = typename [: type_of(b) :];`)
- expansion statements `template for`: the body once for each element of a list of
  reflections, a brace list (`template for (constexpr int k : {1, 2, 3})`, each element may have
  its own type), a tuple, a C array or an aggregate (`template for (auto v : point)`);
  `break` and `continue` work as in a loop
- `std::meta`: `identifier_of`, `has_identifier`, `display_string_of`, `type_of`, `parent_of`,
  `dealias`, `remove_cvref`/`remove_const`/`remove_reference`/`remove_pointer`,
  `members_of`, `nonstatic_data_members_of`, `static_data_members_of`, `bases_of`,
  `enumerators_of`, `access_context::current()`/`unprivileged()`/`unchecked()`, `size_of`,
  `alignment_of`, `offset_of(m).bytes`, the predicates `is_type`, `is_namespace`,
  `is_variable`, `is_function`, `is_enumerator`, `is_nonstatic_data_member`,
  `is_static_member`, `is_base`, `is_class_member`, `is_public`/`is_protected`/`is_private`,
  `is_const`, `is_class_type`, `is_union_type`, `is_enum_type`, `is_scoped_enum_type`,
  `is_pointer_type`, `is_reference_type`, `is_arithmetic_type`, `is_integral_type`,
  `is_floating_point_type`, `is_same_type`; `==`/`!=` of reflections; and
  `std::define_static_array`
- functions of your own that take or return reflections (`consteval std::meta::info
  member_named(std::meta::info type, std::string_view name)`) are run at compile time, also with
  a range-based `for` over `members_of(…)`; they are not translated to C

A reflection exists only while cpp2c translates the program: wherever the program uses one, the
result is put into the C code as a constant (`identifier_of(m)` becomes the string literal,
`is_public(m)` 0 or 1). Differences from g++: `members_of` lists the data members, then the
static members, then the methods (not in declaration order, and without the implicitly
declared ones); `display_string_of` of a library type is cpp2c's name (`std::string`, not
`std::__cxx11::basic_string<char>`); sizes and offsets are those of cpp2c's library classes.
Not supported: splicing templates (`[: r :]<int>`), `substitute`, `reflect_constant`,
`extract`, `define_aggregate`, annotations, reflections of function parameters and template
arguments, reflections as template arguments, and expansion statements over structured
binding packs.

### `alignas`

```cpp
struct alignas(64) Bucket {   // a cache line of its own
    double sum;
    int count;
};

struct Packet {
    char kind;
    alignas(8) int id;
};

alignas(32) char buffer[16];
```

`alignas(N)` or `alignas(T)` (as `alignas(alignof(T))`) is allowed for classes, fields, global,
local and static variables, also in templates (`alignas(A) T value;`). The alignment must be a
power of 2, and `N` a constant (also a call of a function run at compile time). Several
`alignas` add up to the strictest one; an alignment weaker than the type's own is ignored, as
g++ does, and `alignas(0)` too. In C this becomes `_Alignas(N)`; for a class it goes on the
first member, so the C struct has the same size and alignment as the C++ class.

## Standard library: strings, string views, vectors, string streams, `std::format` and `std::print`

```cpp
#include <string>
#include <vector>

std::vector<std::string> names = {"Ada", "Grace"};
names.push_back("Linus");
for (const auto& n : names) std::cout << n << " has " << n.size() << " letters\n";
std::string s = "Hello, " + names[0] + "!";

std::istringstream in("12 3.5 word");
int n; double d; std::string w;
in >> n >> d >> w;
std::println("{:>5}|{:.2f}|{:#x}|{}", w, d, n, std::format("{1}{0}", "b", "a"));
```

None of this is built into the compiler. It is ordinary C++ in the files `lib/string`,
`lib/vector`, `lib/initializer_list`, `lib/sstream`, `lib/format` and `lib/print`, written in the subset
that cpp2c understands. CMake embeds them into the program, and `#include <vector>`
hands that text to the preprocessor like any header. So the library is translated
like user code: `vector<int>` becomes `struct _ZSt6vectorIiE` with functions such as
`_ZNSt6vectorIiE9push_backERKi` (`std::vector<int>::push_back(const int&)`), and only the
methods that are used.

- `string`: construction from `const char*`, from a literal with the suffix `s` (`"abc"s`, with
  `using namespace std::literals;` or `std::string_literals`; it may contain `\0`), from characters in braces (`std::string{a, b}`,
  as in C++ not `string(n, c)`), from two iterators (`std::string(first, last)`,
  also of a `list<char>` or a part of `views::split`), copy, `+`, `+=`, `==`/`!=`/`<`/…, also with
  `const char*`, `size`/`length`/`empty`, `[]`, `c_str`, `push_back`/`pop_back`, `substr`,
  `find` (character or string, `string::npos`), `compare`, `reserve`/`resize`/`clear`,
  `erase(pos, n)` and `erase` of iterators, `begin`/`end`, `<<` on `std::cout`, `to_string` for all integer and floating point types
  (`"%f"` as in C++). A `string` is 24 bytes: an anonymous
  union of `char small_[24]` and `{heap_, size_, cap_}`. Strings of up to 23 characters live in
  the object itself, without `malloc` ("small string optimization"; libstdc++ keeps only 15,
  in 32 bytes). The last byte holds `23 - length`, which is the terminating `'\0'` of a full
  small string; the top bit of `cap_` (the same byte on x86-64) marks a heap string. Longer
  strings grow geometrically on the heap, so `capacity()` differs from g++.
- `string_view` (`<string_view>`): a pointer and a length as in libstdc++, from a `string`, a
  `const char*`, a pointer and a length, or two pointers. `[]`, `at` and `substr` (both throw
  `out_of_range` with libstdc++'s messages), `front`/`back`, `data`, `size`/`length`/`empty`,
  iterators (pointers), `remove_prefix`/`remove_suffix`, `copy`, `swap`, `compare`,
  `starts_with`/`ends_with`/`contains`, `find`/`rfind`, `find_first_of`/`find_last_of`/
  `find_first_not_of`/`find_last_not_of`, `string_view::npos`, `==`/`!=`/`<`/… (also with a
  `string` or `const char*` on either side), `<<`, `std::format`, and `hash` (the same value as
  for the equal `string`, so `unordered_map<string_view, int>` works). `std::string(sv)` is
  explicit, as in C++; `s += sv` and `s.append(sv)` append a view, and `s + sv` / `sv + s`
  make a new `string` (**C++26**). `"abc"sv` is a
  `string_view` (`std::string_view_literals`). Your own `operator""_x(const char*, size_t)`
  works for string literals as well.
- `vector<T>`: `vector()`, `vector(n)`, `vector(n, value)`, brace lists (`{1, 2, 3}`),
  `vector(first, last)` (iterators of another container or of a view), copy and move (also
  assignment, and `= {…}`), `assign(n, value)`/`assign({…})`, `push_back`/`emplace_back`/
  `pop_back`, `[]`, `front`/`back`, `data`, `size`/`empty`/`capacity`,
  `reserve`/`resize`/`clear`/`shrink_to_fit`, `begin`/`end` (pointers), `insert`/`emplace`/`erase`
  at a position, `erase(first, last)`, `swap`, `==`/`!=`/`<`. As in libstdc++, elements are
  constructed in place only where there are elements, so `T` needs no default constructor and
  no assignment operator unless a function that uses them is called (`vector<Named>` with only
  `Named(const char*)` works, so does `vector<unique_ptr<T>>`). The capacity grows as in
  libstdc++ (1, 2, 4, …), and constructions, copies, moves and destructions happen in the same
  order as with g++: when the storage grows, the elements are moved if their move constructor
  is `noexcept` (or implicit, and its members' are), and copied otherwise.
- `initializer_list<T>`: for a brace list the compiler puts the elements into a hidden array
  that lives until the end of the full expression, as in C++
- `ostringstream`, `istringstream`, `stringstream`: `<<` (everything that works on `std::cout`,
  including own `operator<<`), `>>` for integers, `double`, `char` and `string`,
  `getline(stream, line)`, `str()`/`str(s)`, `good`/`fail`/`eof`/`clear`, `if (in >> x)` and
  `while (getline(in, line))`; a string stream can be passed where `std::ostream&` is expected.
  In C a stream is a POSIX `open_memstream`/`FILE *`. String streams cannot be copied (`= delete`).
- Formatting of streams (`std::cout`, `std::cerr`, string streams), with libstdc++'s output:
  the manipulators `std::dec`/`hex`/`oct`, `fixed`/`scientific`/`hexfloat`/`defaultfloat`,
  `left`/`right`/`internal`, `boolalpha`, `showpos`, `showbase`, `uppercase` and `showpoint`
  (each with its `no…`), and from `<iomanip>` `std::setw(n)`, `std::setfill(c)`,
  `std::setprecision(n)` and `std::setbase(b)`; the methods `os.precision()`/`precision(n)`,
  `width()`/`width(n)`, `fill()`/`fill(c)`, `flush()` and `put(c)`. The width applies to the next
  output only (numbers, characters, strings, `bool`), as in C++; a negative number in hexadecimal
  is that of its unsigned type (`-1` → `ffffffff`), and pointers print as `0x…` (null as `0`).
  ```cpp
  std::cout << std::left << std::setw(8) << name << std::right << std::fixed << std::setprecision(2)
            << std::setw(7) << price << "  0x" << std::hex << std::setw(4) << std::setfill('0') << id;
  ```
  The manipulators are built into the compiler; a program that uses none of them prints with
  `printf` directly, the others through the `cpp_io_*` functions, which keep each stream's format
  (in a small list keyed by the `FILE *`). Not supported: `setf`/`unsetf`/`flags` and
  `std::ios_base` flags, `setiosflags`, `std::ends`, formatting on input streams (`cin >> std::hex`).
- `std::format(fmt, args...)`, `std::print`/`std::println` (also with `std::cout`/`std::cerr` or
  `stdout`/`stderr` as first argument, and `println()`): `{}`, `{0}`, `{{`/`}}` and the format
  specification `[[fill]align][sign][#][0][width][.precision][type]` with the types
  `d x X o b B c s e E f F g G`, `?` (strings and characters quoted and escaped: `"a\tb"`,
  `'\''`) and `p` (pointers, `0x…`). Width and precision can come from arguments (`{:{}}`,
  `{:.{}f}`, `{1:{0}}`). Without a type, `double` is written as by `std::format`: the shortest
  form that reads back exactly.
- As in C++23 ranges, pairs and tuples are formatted too: `[1, 2, 3]` (also arrays and
  lists), sets `{1, 2}`, maps `{"k": 1}`, `(1, "a")`, nested ones, strings and characters in
  them quoted. The range spec is `[[fill]align][width][n|m][:element spec]` (`n` without
  brackets, `m` pairs as `k: v`, `{::#x}` for each element).
- Other types are formatted with their `operator<<` (real C++ needs a `std::formatter`
  specialization for that). The format string is checked at run time, not at compile time:
  an error ends the program with a message. Not supported: `nullptr` as an argument (cast it
  to `const void*`), locales (`L`). `stdout`/`stderr` are the streams of `std::cout` and
  `std::cerr`, so `print(stderr, …)` is tied to `cout` (with g++ only `std::cerr` is).

Differences to the real library: iterators of a vector are plain pointers, and `at` is missing.

The library needed a few language features, which user code can use as well:

- `new T[n]`, `new T[n]()` and `delete[] p`: objects are constructed in order and destroyed in
  reverse order. As in C++, the element count is stored in front of the array ("array cookie").
- range-based `for` over arrays and classes with `begin()`/`end()`:
  `for (const auto& x : v)`, `for (int& x : a)`; a temporary range lives as long as the loop.
  Also over a brace list, `for (const char* w : {"a", "b"})`: as in C++, the elements must
  have one type and are constant copies that live until the end of the loop
- `auto&` and `const auto&`, also as return types (`auto& data() { return items_; }`: a
  reference to the object of the first `return`; `auto&` of a temporary is an error)
- `size_t` (as `unsigned long`)
- implicit conversion through a constructor (`f("text")` for `f(const string&)`), also from
  another class (`const_iterator(const iterator&)`, as in `cit = list.begin();`), unless the
  constructor is `explicit`
- overloading on `const`: `T& operator[](size_t)` next to `const T& operator[](size_t) const`
- `= delete` for functions, function templates, constructors and methods, also with a reason
  (**C++26** `= delete("use g(double)")`, which the error message repeats); implicit copy
  constructors and assignment operators are deleted when those of a base class or field are
- reference fields (`int& r;`, `const std::string& name;`, `std::ostream& out;`): stored as
  pointers, bound in the constructor's initializer list or by an aggregate initializer; such a
  class has no implicit default constructor and no implicit assignment
- anonymous unions in classes (`union { char small_[16]; Large large_; };`) of numbers,
  pointers, arrays and simple structs; they become C11 anonymous unions
- `operator()`: objects can be called like functions, also in templates (`f(x)` with `F f`)
- `explicit operator bool()`, used in conditions, with `!`, `&&` and `||`
- operators `>>`, unnamed parameters

## Containers: `<array>`, `<deque>`, `<flat_map>`, `<flat_set>`, `<list>`, `<map>`, `<set>`, `<unordered_map>`, `<unordered_set>`, `<queue>`, `<stack>`, `<span>` and `<utility>`

```cpp
std::map<std::string, int> ages{{"Ann", 31}, {"Bob", 27}};
ages["Cid"] = 45;
for (const auto& [name, age] : ages) std::cout << name << " " << age << "\n";

std::unordered_map<std::string, int> count;
for (const auto& w : words) ++count[w];         // same order of the elements as with g++

std::set<int, std::greater<int>> s{3, 1, 4, 1, 5};
auto [it, inserted] = s.insert(9);

std::unordered_set<std::string> seen;
if (!seen.insert(name).second) std::cout << "again: " << name << "\n";
```

- `pair<T1, T2>` (`first`, `second`, comparisons), `make_pair`, `swap`, `get<0>`/`get<1>`,
  `tuple_size` and `tuple_element` in `<utility>`
- `deque<T>`: blocks of 512 bytes as in libstdc++, so references to elements stay valid when
  elements are added at either end. `deque(n)`, `deque(n, value)`, brace lists, copy and move,
  `[]`, `at` (throws `out_of_range` with libstdc++'s message), `front`/`back`,
  `push_back`/`push_front`, `emplace_back`/`emplace_front`/`emplace`, `pop_back`/`pop_front`,
  `insert`/`erase` (also ranges; the shorter side moves), `clear`, `resize`, `swap`, random
  access iterators (`it + n`, `it - it`, `it[n]`, `<`), `==`/`!=`/`<`. As with `vector`, a block
  holds constructed objects, so `T` needs a default constructor and an assignment operator.
- `span<T, Extent>`: a view as in libstdc++ (pointer and length; `Extent` defaults to
  `dynamic_extent`). From a pointer and a length, two pointers, a C array, or any container
  with `data()` and `size()` (`vector`, `array`, `string`, another `span`); `span<const T>`
  views elements read-only, and a `span<T>` converts to it. Functions taking a `span` accept
  these arguments directly (`sum(v)`, `sum(raw_array)`). `[]`, `front`/`back`, `data`,
  `size`/`size_bytes`/`empty`, iterators (pointers; `cbegin`/`cend`, `rbegin`/`rend`,
  `crbegin`/`crend`), `first`/`last`/`subspan` (also `first<N>()`/`last<N>()`/
  `subspan<Offset, Count>()` with a fixed extent where it is known), the member types
  (`element_type`, `const_reference`, `reverse_iterator`, …), `std::as_bytes` and
  `std::as_writable_bytes` (spans of `std::byte`, not for `span<const T>`). A span of fixed
  extent also stores its length, so its `sizeof` is 16 bytes (8 with g++).
- `<cstddef>`: `std::byte` (`to_integer<I>`, `| & ^ ~ << >>` and the compound assignments),
  `ptrdiff_t`, `nullptr_t` (no `max_align_t`)
- `<mdspan>` (C++23): `mdspan<T, Extents, Layout, Accessor>`, a multidimensional view of
  contiguous elements: `m[i, j]` (also with an `array` or `span` of indices), `extent`,
  `size`, `empty`, `rank`, `rank_dynamic`, `static_extent`, `stride`, `data_handle`,
  `mapping`, `is_unique`/`is_exhaustive`/`is_strided`, conversion to `mdspan<const T, …>`,
  deduction (`std::mdspan m(p, 3, 4);` has `dextents<size_t, 2>`). `extents<I, E...>` with
  `dynamic_extent` (`dextents<I, R>`, from all or only the dynamic extents), the layouts
  `layout_right` (default, rows contiguous), `layout_left` and `layout_stride` (a
  `layout_stride::mapping` from extents and strides, e.g. a transposed view), `default_accessor`.
  As in libstdc++, without bounds checks. Not: `submdspan` (C++26), own accessors with another
  data handle than `T*`; `extents` also stores the static extents, so its `sizeof` is larger.
- `array<T, N>`: an aggregate around `T elems_[N]` as in libstdc++, without heap memory and
  copied element by element. Brace lists with or without inner braces (`array<int, 3> a{1, 2, 3}`,
  `array<Point, 2> p{{{1, 2}, {3, 4}}}`; missing elements are value-initialized), `[]`, `at`
  (throws `out_of_range` with libstdc++'s message), `front`/`back`, `data`, `size`/`empty`/
  `max_size`, iterators (pointers), `fill`, `swap`, `get<I>(a)` (checked at compile time),
  structured bindings (`auto [x, y, z] = a;`) and `==`/`!=`/`<`.
- container adaptors: `stack<T, Container>` (default `deque`; `push`, `emplace`, `pop`, `top`),
  `queue<T, Container>` (default `deque`; `push`, `emplace`, `pop`, `front`, `back`) and
  `priority_queue<T, Container, Compare>` (default `vector` and `less`; also from a comparator
  and a container). All with `size`, `empty`, `swap` and the protected member `c`; `stack` and
  `queue` compare with `==`/`!=`/`<`. `priority_queue` uses libstdc++'s heap algorithms, so
  elements of equal priority come out in the same order as with g++.
- `list<T>`: a doubly linked list as in libstdc++. `list(n)`, `list(n, value)`, brace lists,
  copy and move, `push_back`/`push_front`, `emplace_back`/`emplace_front`/`emplace`,
  `pop_back`/`pop_front`, `front`/`back`, `insert` and `erase` at an iterator (also ranges),
  `clear`, `resize`, `swap`, `splice` (a whole list, one element, a range), `remove`/`remove_if`,
  `unique`, `reverse`, `merge` and a stable `sort` (with or without comparator; these only relink
  nodes, so iterators stay valid), bidirectional iterators, `==`/`!=`/`<`. `emplace` builds the
  element and moves it into its node (g++ builds it in the node).
- `map<K, V, Compare>` and `set<T, Compare>`: sorted by `Compare` (default `less`).
  Brace lists, copy and move, `[]` and `at` (map), `insert` (returns `pair<iterator, bool>`),
  `emplace`, `try_emplace`/`insert_or_assign` (map), `erase` of a key or at an iterator
  (returns the next one), `find`, `count`, `contains`, `lower_bound`/`upper_bound`,
  `begin`/`end`, `cbegin`/`cend`, iterators with `++`/`--` (also `--end()`), `size`, `empty`,
  `clear`, `==`/`!=`, `equal_range`. The elements of a map are `pair<const K, V>`.
- `multimap<K, V, Compare>` and `multiset<T, Compare>`: any number of equal keys, kept in the
  order of their insertion (as in C++). `insert` and `emplace` always insert and return the
  iterator to the new element, `count` and `erase` of a key handle all equal elements,
  `find` gives the first one; no `[]`/`at`.
- `flat_map<K, V, Compare>` and `flat_multimap` (C++23, `<flat_map>`): the keys and the values
  in two sorted `vector`s (`keys()`, `values()`), binary search for lookups. The functions of
  `map` (`[]`, `at`, `insert`, `emplace`, `try_emplace`, `insert_or_assign`, `erase`, `find`,
  `count`, `contains`, `lower_bound`/`upper_bound`, `equal_range`, …) and `extract()` (the
  containers), `replace`, `std::erase_if`, construction from two containers (sorted; of equal
  keys the first stays), `std::sorted_unique`. Random-access iterators (also reverse) whose
  `*it` is a pair of references (`it->second = 5`, `auto [k, v] = *it`), as
  `pair<const K&, V&>` in C++; a `std::pair<K, V>` can be made from it. Only `vector` as the
  containers; iterators are invalidated by insertions and erasures, as in C++.
- `flat_set<K, Compare>` and `flat_multiset` (C++23, `<flat_set>`): the elements in one sorted
  `vector`, with the functions of `set` and `extract()`, `replace`, `std::erase_if`,
  `std::sorted_unique`/`std::sorted_equivalent` and construction from a container (sorted; of
  equal elements the first stays). The iterators are pointers to `const K`.
- `std::views::iota(a, b)` (`<ranges>`): the values `a, a + 1, …` up to `b` (excluded),
  `std::views::iota(a)` without end; `std::ranges::iota_view<W, Bound>` with random-access
  iterators, `size`, `empty`, `front`, `back` and `[]`. As in C++ formatted by `std::print`
  as `[1, 2, 3]`. `std::views::indices(n)` (**C++26**) is `0, 1, …, n - 1` of the type of `n`
  (`for (auto i : std::views::indices(v.size()))`).
- `std::ranges::size(r)` (`r.size()`, or the distance from `begin` to `end`) and
  `std::ranges::distance(r)` / `std::ranges::distance(first, last)`
- `std::views::filter(pred)` (`<ranges>`): `v | std::views::filter(pred)` or
  `std::views::filter(v, pred)` iterates the elements with `pred(x)`; also chained
  (`… | filter(a) | filter(b)`) and over `views::iota` and generators. As in C++ a variable is
  referred to (`for (int& x : v | filter(p)) x = 0;` changes `v`), a temporary is moved into
  the view (`std::ranges::owning_view`).
- `std::views::transform(f)` (`<ranges>`): `v | std::views::transform(f)` or
  `std::views::transform(v, f)` iterates `f(x)` of the elements, computed when `*it` is read;
  combined with `filter` in both orders, over containers, `views::iota` and generators, and
  printed by `std::print` (`[1, 1.5, 3]`).
- `std::views::take(n)` (`<ranges>`): `v | std::views::take(n)` or `std::views::take(v, n)`
  iterates the first `n` elements (fewer if there are fewer), also of ranges without end
  (`std::views::iota(1) | filter(p) | transform(f) | take(4)`, generators); `size()` and
  `empty()`. A negative `n` is undefined behavior in C++; cpp2c takes no element.
- `std::views::drop(n)` (`<ranges>`): `v | std::views::drop(n)` or `std::views::drop(v, n)`
  iterates the elements after the first `n` (none if there are fewer), also of ranges without
  end and chained (`iota(1, 9) | drop(page * 3) | take(3)`); `size()` and `empty()`.
- `std::views::reverse` (`<ranges>`): `v | std::views::reverse` or `std::views::reverse(v)`
  iterates from the last element to the first; over containers, strings, `views::iota(a, b)`
  and the other views, also before or after them (`iota(1) | take(4) | reverse`). As in C++
  the range needs iterators with `--` (not a generator).
- `std::views::enumerate` (`<ranges>`, C++23): `v | std::views::enumerate` or
  `std::views::enumerate(v)` iterates `std::tuple<long, T&>` of the index and the element:
  `for (auto [i, x] : v | std::views::enumerate) x = i;` changes `v`; over all ranges and
  views, also generators; `std::print` gives `[(0, 5), (1, 2)]`.
- `std::views::zip(a, b)`, `std::views::zip(a, b, c)` (`<ranges>`, C++23): the elements of
  2 or 3 ranges side by side as `std::tuple<T1&, T2&, ...>`, as long as the shortest:
  `for (auto [x, s] : std::views::zip(nums, names)) x = 0;` changes `nums`. A variable (also
  a `const` one) is referred to, a temporary (`std::views::iota(0)`, a generator) kept; also
  with the other views (`zip(a, b) | reverse`, `zip(a, b) | enumerate`).
- `std::views::chunk(n)` (`<ranges>`, C++23): `v | std::views::chunk(n)` or
  `std::views::chunk(v, n)` iterates chunks of `n` elements (the last one shorter), each a
  range of the elements themselves (`for (int& x : ch) x = 0;` changes `v`) with `size()`,
  `empty()`, `front()` and `[]`; `std::print` gives `[[1, 2, 3], [4, 5]]`. Not of a generator
  (an input range, whose chunks C++ reads only once): a compile error.
- `std::views::slide(n)` (`<ranges>`, C++23): `v | std::views::slide(n)` or
  `std::views::slide(v, n)` iterates the windows of `n` consecutive elements (`[1, 2, 3]`,
  `[2, 3, 4]`, ...; none if there are fewer), each a range of the elements themselves as for
  `chunk` (moving averages, neighbours `w[1] - w[0]`); also endless and with the other views.
  As in C++ not of a generator.
- `std::views::join` (`<ranges>`): `v | std::views::join` or `std::views::join(v)` iterates
  the elements of the inner ranges one after the other (`vector<vector<int>>` → `int&`,
  `vector<string>` → `char`; writes go to the inner ranges). An inner range that is a value
  (of `transform` or `chunk`) is kept in the view while it is read, as in libstdc++; also of
  generators.
- `std::views::split(pattern)` (`<ranges>`): `s | std::views::split(' ')` or
  `std::views::split(s, pattern)` iterates the parts between the matches of the pattern, an
  element (`' '`, `0`) or a range (`std::string_view(", ")`, a string, a vector). Each part is a
  range of the elements themselves (`std::string(part.begin(), part.end())`,
  `std::string_view(part.begin(), part.end())`); as in C++ empty parts count (`",a,"` gives
  3 parts), an empty pattern splits after each element. Not of a generator.
- `std::views::stride(n)` (`<ranges>`, C++23): `v | std::views::stride(n)` or
  `std::views::stride(v, n)` iterates every `n`-th element from the first (`x0, xn, x2n, ...`,
  the elements themselves); also endless, of generators, and with `reverse` (from the last
  element it reaches, as in C++); `size()`, `empty()`, `stride()`.
- `std::views::adjacent<N>` and `std::views::pairwise` (= `adjacent<2>`) (`<ranges>`, C++23):
  `v | std::views::pairwise` or `std::views::adjacent<3>(v)` iterates the windows of `N`
  consecutive elements as `std::tuple<T&, T&, ...>` (`for (auto [a, b] : v | pairwise)`,
  `b - a`; `a = b` changes `v`); none if there are fewer; also with the other views. Not of a
  generator, nor `adjacent<0>`.
- `std::views::adjacent_transform<N>(f)` and `std::views::pairwise_transform(f)` (`<ranges>`,
  C++23): `f(x0, ..., x(N-1))`, `f(x1, ..., xN)`, ... of the windows
  (`v | pairwise_transform([](int a, int b) { return b - a; })`, also twice for second
  differences); also `std::views::adjacent_transform<2>(v, f)`.
- `std::views::cartesian_product(a, b)`, `std::views::cartesian_product(a, b, c)` (`<ranges>`,
  C++23): all combinations as `std::tuple<T1&, T2&, ...>`, the last range changing fastest
  (as nested loops); none if a range is empty. As `zip`, a variable is referred to, a
  temporary kept; a generator only as the first range (the others are read again).
- `std::views::chunk_by(pred)` (`<ranges>`, C++23): the elements in chunks, a new one wherever
  `pred(a, b)` is false for neighbours `a, b` (`chunk_by(std::ranges::less_equal{})`: the
  ascending runs; `chunk_by(std::equal_to<char>())`: runs of equal characters); each chunk
  is a range with `size()`, `front()` and `[]`, its elements can be changed. Not of a
  generator. Also `std::ranges::equal_to`, `not_equal_to`, `less`, `greater`, `less_equal`
  and `greater_equal` (`<functional>`, `<ranges>`).
- `std::views::as_rvalue` (`<ranges>`, C++23): the elements as rvalues `T&&`, so that they are
  moved (`for (std::string s : v | std::views::as_rvalue)` moves the strings out of `v`;
  `unique_ptr`s can be moved out of a list); copied from a `const` range; also
  `std::views::as_rvalue(v)` and with the other views and generators.
- `std::views::as_const` (`<ranges>`, C++23): the elements as `const T&` (`const T&&` after
  `as_rvalue`; values stay values), so that they cannot be changed through the view (a
  compile error); also `std::views::as_const(v)` and with the other views and generators.
  Unlike g++, `as_const(v)` of a vector is always an `as_const_view` (g++ gives
  `ref_view<const vector<T>>`), which only shows in its type name.
- `std::views::elements<N>`, `std::views::keys` and `std::views::values` (`<ranges>`, C++20):
  element `N` (`0`, `1`) of each tuple, pair or map entry (`for (int& age : ages |
  std::views::values)` changes the map; the keys of a map are `const`); also
  `std::views::keys(m)`, `std::views::elements<2>(rows)` and after `zip` (references into
  the ranges) and `enumerate`.
- `std::views::common` (`<ranges>`, C++20): `begin()` and `end()` of the same type, for code
  that takes two iterators (`auto r = ... | std::views::common; std::vector<int> v(r.begin(),
  r.end());`, also `std::string`); also `std::views::common(r)`. Not of a generator (as in
  C++, whose iterators cannot be copied).
- `std::views::take_while(pred)` (`<ranges>`, C++20): the first elements while `pred` is true
  for them (also of an endless `iota` or generator, which it ends); they can be changed
  through it; also `std::views::take_while(v, pred)`. As in C++ without `size()`.
- `std::views::drop_while(pred)` (`<ranges>`, C++20): the elements from the first one for
  which `pred` is false (`line | drop_while(is_space)`: without leading spaces; twice with
  `reverse` for both ends); also of a generator and of an endless `iota`, and
  `std::views::drop_while(v, pred)`. As in C++ without `size()`.
- `std::views::counted(it, n)` (`<ranges>`, C++20): the `n` elements from the iterator `it`
  (`counted(v.begin() + 1, 3)`, `counted(arr, 2)`, also of a list, deque or string), with
  `size()`, `empty()`, `front()` and `[]`; the elements can be changed; also with `reverse`
  and the other views. g++ gives a `span` or a `subrange` (only its type name differs).
- `std::views::istream<T>(in)` and `std::ranges::istream_view<T>` (`<ranges>` with `<istream>`,
  `<iostream>` or `<sstream>`, C++20): the values that `in >> x` reads, until a read fails
  (the end of the input, or no `T` there): `for (int x : std::views::istream<int>(std::cin))`;
  also of an `istringstream` and with `take`, `filter`, `transform`, `enumerate`, ... Read
  once, as a generator: not for `chunk`, `slide`, ...
- `std::views::repeat(value)` and `std::views::repeat(value, n)` (`<ranges>`, C++23): the value
  endlessly (`repeat('-') | take(10)`, `zip(names, repeat(greeting))`) or `n` times, as
  `const T&`; `repeat(value, n)` has `size()`, `[]` and `front()` (an endless one no `size()`,
  as in C++); also with `join`, `reverse` and the other views.
- `std::views::cache_latest` (`<ranges>`, **C++26**, an extension beyond C++23; tested against
  `g++ -std=c++26`): each element computed only once however often it is read
  (`v | transform(f) | cache_latest | filter(pred)` calls `f` once per element, not twice for
  the kept ones); `*it` is `T&` (to the cached value, or into the range), as in libstdc++.
  Read once, as a generator (not for `chunk`, ...); the computed values must be
  default-constructible.
- `std::views::as_input` (`<ranges>`, **C++26**, an extension beyond C++23; tested against
  `g++ -std=c++26`, GCC 16): the same elements (references into the range), but as an input range
  that other views read only once; `size()` and `empty()` as for the range.
- `std::views::zip_transform(f, a, b)` (`<ranges>`, C++23; also with one or three ranges):
  `f(a[i], b[i])` as long as the shortest range (`zip_transform(std::plus<int>(), a, b)`);
  `f` may return a reference into the ranges (`-> int&`), also in `adjacent_transform`. As
  `zip`, a variable is referred to, a temporary kept; also of generators and endless `iota`.
- `std::views::concat(a, b)`, `std::views::concat(a, b, c)` (`<ranges>`, **C++26**, an extension
  beyond C++23; tested against `g++ -std=c++26`): the elements of `a`, then of `b`, ...; the
  element type is that of `cond ? x : y` (`int&` of two `vector<int>`, which can be changed;
  `int` with an `iota`); also with `reverse` and the other views. As `zip`, a variable is
  referred to, a temporary kept; a generator only as the first range; the end is a sentinel
  (for `std::string(v.begin(), v.end())`: `concat(a, b) | std::views::common`). Other views
  are not supported yet.
- `unordered_map<K, V, Hash, Eq>`: the same functions as `map` without `lower_bound`,
  `upper_bound` and `--`, plus `bucket_count`, `bucket`, `load_factor`, `reserve` and `rehash`.
  `Hash` defaults to `std::hash<K>`, which exists for integers, characters, `bool`, enums,
  pointers, `float`, `double` and `std::string`; an own key type needs its own hash class.
- `unordered_set<T, Hash, Eq>`: like `set` without `lower_bound`, `upper_bound` and `--`, plus
  the bucket functions of `unordered_map`
- `unordered_multimap<K, V, Hash, Eq>` and `unordered_multiset<T, Hash, Eq>`: any number of
  equal keys, which follow each other when iterating; `insert`/`emplace` return the iterator
  to the new element, `count`, `equal_range` and `erase` of a key cover all equal elements
- structured bindings `auto [a, b] = x;`, `auto& [k, v] = *it;`, `for (const auto& [k, v] : m)`,
  `if (auto [it, ok] = m.insert(…); ok)`, `constexpr auto [w, h] = Point{3, 5};` (**C++26**; not
  usable in constant expressions), as the condition of `if`, `while` and `switch` (**C++26**
  `if (auto [code, text] = check(v))`: the object converted to `bool`), with attributes
  (`[[maybe_unused]] auto [a, b] = …;`, `auto [a [[maybe_unused]], b] = …;`),
  for classes without a base class (each name refers to one member, in declaration order);
  for "tuple-like" classes (a specialization `tuple_size<E>` with `value`, as `std::tuple` or
  one's own) each name is `get<i>(x)` instead, as in C++ (a copy when `get` returns a value)
- a brace list as the right side of `=` (`p = {3, 4};`, `x = {5};`) and as a subscript
  (`m[{1, 2}]`)
- nested brace lists: `{{"a", 1}, {"b", 2}}` initializes elements, also in `vector`

Differences to the real library: `map` and `set` are treaps instead of red-black trees (a
randomly balanced search tree with a fixed sequence of priorities, so every run is the same);
as in C++, iterators stay valid when other elements are inserted or erased.
`unordered_map` and `unordered_set` share one hash table that mirrors libstdc++: the same hash values, the same prime bucket counts and growth (more
elements than buckets), one linked list with new keys at the front of their bucket. So a
program prints the elements in the same order as when compiled with g++ (up to about four
billion buckets). The maximum load factor is always 1. `emplace` of a map takes a key and a
value. The multi containers place an equal key where libstdc++ does: before the elements
with that key, or, for `std::string` keys in a table of up to 20 elements, after the first of
them (libstdc++ searches such small tables element by element). Not provided: reverse
iterators, `extract`/`merge` and heterogeneous lookup.

## Algorithms: `<algorithm>`, `<numeric>` and `<iterator>`

The algorithms are ordinary function templates in `lib/algorithm`, `lib/numeric` and
`lib/iterator`. They work on pointers (`vector`, `string`, arrays) and on the iterators of the
other containers and of the views, with lambdas or function objects as predicates and
comparators:

```cpp
std::vector<Person> people = load();
std::sort(people.begin(), people.end(), [](const Person& a, const Person& b) { return a.age < b.age; });
auto it = std::find_if(people.begin(), people.end(), [](const Person& p) { return p.age >= 18; });
words.erase(std::remove(words.begin(), words.end(), ""), words.end());
int total = std::accumulate(v.begin(), v.end(), 0);
std::ranges::sort(v);
```

- `<algorithm>`: `all_of`/`any_of`/`none_of`, `for_each(_n)`, `count(_if)`, `find`,
  `find_if(_not)`, `find_first_of`, `find_end`, `adjacent_find`, `mismatch`, `equal`, `search`,
  `search_n`, `lexicographical_compare`, `is_permutation`; `copy(_if/_n/_backward)`,
  `move(_backward)`, `fill(_n)`, `transform` (one or two ranges), `generate(_n)`,
  `remove(_if)`, `remove_copy(_if)`, `replace(_if)`, `replace_copy(_if)`, `swap_ranges`,
  `reverse(_copy)`, `rotate(_copy)`, `unique(_copy)`; `partition`, `stable_partition`,
  `partition_copy`, `partition_point`, `is_partitioned`; `sort`, `stable_sort`,
  `partial_sort(_copy)`, `nth_element`, `is_sorted(_until)`; `lower_bound`, `upper_bound`,
  `equal_range`, `binary_search`; `merge`, `inplace_merge`, `includes`, `set_union`,
  `set_intersection`, `set_difference`, `set_symmetric_difference`; `make_heap`, `push_heap`,
  `pop_heap`, `sort_heap`, `is_heap(_until)`; `min`, `max`, `minmax` (also of a brace list:
  `std::max({a, b, c})`), `min_element`, `max_element`, `minmax_element`, `clamp`;
  `next_permutation`, `prev_permutation`; `shuffle` and `sample` with a generator of
  `<random>`. Each also with its own comparator or predicate.
- `std::ranges::` versions for a whole range (also a view): `sort`, `stable_sort`, `find`,
  `find_if(_not)`, `count(_if)`, `contains` (C++23), `all_of`/`any_of`/`none_of`,
  `for_each`, `copy(_if)`, `transform`, `fill`, `reverse`, `equal`, `is_sorted`,
  `min`/`max`, `min_element`/`max_element`, `lower_bound`/`upper_bound`, `binary_search`,
  `next_permutation`, `shuffle`, `sample`, `iota` and `fold_left` (C++23).
- Projections (C++20): the algorithm compares or tests `std::invoke(proj, x)` instead of each
  element, a pointer to a data member, a method or any callable: `std::ranges::sort(people, {},
  &Person::age)`, `std::ranges::find(people, "Bo", &Person::name)`,
  `std::ranges::max_element(v, {}, &P::score)`, `std::ranges::count_if(v, std::identity{},
  &Task::done)`; `{}` is `ranges::less`. With `sort`, `stable_sort`, `is_sorted`, `find`,
  `find_if(_not)`, `count(_if)`, `contains`, `all_of`/`any_of`/`none_of`, `for_each`, `copy_if`,
  `transform`, `min`/`max`, `min_element`/`max_element`, `lower_bound`/`upper_bound` and
  `binary_search`.
- `<numeric>`: `accumulate`, `reduce`, `transform_reduce`, `inner_product`, `partial_sum`,
  `inclusive_scan`, `exclusive_scan`, `adjacent_difference`, `iota`, `gcd`, `lcm`, `midpoint`,
  and the saturation arithmetic of **C++26**: `add_sat`, `sub_sat`, `mul_sat`, `div_sat` and
  `saturate_cast<R>` for the signed and unsigned integer types (`std::add_sat(INT_MAX, 1)` is
  `INT_MAX`, `std::saturate_cast<unsigned char>(300)` is 255), also in constant expressions.
- `<iterator>`: `distance`, `advance`, `next`, `prev`, `iter_swap`, `back_inserter`,
  `front_inserter`, `inserter`, `ostream_iterator` (`std::copy(v.begin(), v.end(),
  std::ostream_iterator<int>(std::cout, " "))`), and `std::begin`/`end`/`cbegin`/`cend`/`size`/`ssize`/
  `empty`/`data` of containers and arrays.
- C++20 `std::erase(v, x)` and `std::erase_if(v, pred)` for `vector` and `string`.

Where the result depends on the algorithm, cpp2c uses libstdc++'s: `sort` is its introsort
(the same median-of-three pivot and insertion sort below 16 elements), so equal elements end up
in the same order as with g++; so do `nth_element`, `partial_sort` and the heap functions.
`remove` and `unique` leave the same elements behind the new end, and `reduce` and
`transform_reduce` add four elements at a time, so floating-point sums print the same.
`stable_sort`, `stable_partition` and `inplace_merge` sort in place without a buffer
(merging with `rotate`); their result is the same as in C++, as it is fully specified.
`minmax` returns copies, not references.

## Random numbers: `<random>`

```cpp
std::mt19937 gen(42);
std::uniform_int_distribution<int> die(1, 6);
std::normal_distribution<double> height(170.0, 10.0);
int roll = die(gen);
double h = height(gen);
std::shuffle(deck.begin(), deck.end(), gen);
std::mt19937 seeded(std::random_device{}());
```

- Engines: `std::mt19937`, `std::mt19937_64`, `std::minstd_rand`, `std::minstd_rand0`,
  `std::default_random_engine` (as in libstdc++ `minstd_rand0`), and the templates
  `mersenne_twister_engine` and `linear_congruential_engine`; with `seed(…)`, `discard(n)`,
  `min()`, `max()` and `==`. `std::seed_seq` seeds an engine from several values.
- `std::random_device` reads `/dev/urandom`.
- Distributions: `uniform_int_distribution`, `uniform_real_distribution`,
  `bernoulli_distribution`, `normal_distribution`, `exponential_distribution`,
  `discrete_distribution`, and `std::generate_canonical`.
- `std::shuffle`, `std::sample` and their `std::ranges::` versions (`<algorithm>`).

Engines, seeding, distributions, `shuffle` and `sample` follow libstdc++ (GCC 16) step by
step: which values a distribution asks the engine for and how it turns them into the result
(Lemire's method for integers, `generate_canonical` of C++26, the polar method of
`normal_distribution` with its saved second value). So a program with a fixed seed prints
the same numbers as with g++. The 128-bit product that libstdc++ uses for 64-bit engines is
computed in two halves.

Not supported: the other engines and adaptors (`ranlux24`, `knuth_b`,
`subtract_with_carry_engine`, `discard_block_engine`, …), the other distributions
(`binomial_distribution`, `poisson_distribution`, `gamma_distribution`, …),
`param()` of the distributions other than `uniform_int_distribution` and
`uniform_real_distribution`, and reading or writing engines and distributions with `<<`/`>>`.

## Lambdas and `<functional>`

```cpp
int total = 0;
std::vector<int> v = {1, 2, 3};
each(v, [&](int x) { total += x; });          // template <typename F> void each(..., F f)
auto adder = [n = 10](auto x) { return x + n; };
std::function<int(int)> fib = [&fib](int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); };
std::function<int(int, int)> op = std::plus<int>();
```

A lambda becomes a closure class, as in C++: each capture is a field, the body is its
`operator()` (`const` unless the lambda is `mutable`), and the lambda expression creates an
object of that class:

```c
struct _ZZ4mainEUliE_ { int *total; };        /* [&] captured `total` by reference */
static void _ZZ4mainENKUliE_clEi(struct _ZZ4mainEUliE_ *this, int x) { (*this->total) += x; }
```

- captures by value (`[x]`), by reference (`[&x]`), init captures (`[n = 0]`), `[=]` and `[&]`
  (they capture exactly the variables the body uses), `[this]` (members of the enclosing class
  are found through it; private members are accessible)
- `mutable`, a trailing return type (`-> int`), otherwise the return type is deduced
- generic lambdas: `auto` parameters (also `const auto&` and `auto...`) and
  `[]<typename T>(T x)` make `operator()` a member template
- lambdas in templates, nested lambdas, lambdas returned from functions (`auto`)
- `std::function<R(Args...)>`: from lambdas and function objects, copy and assignment, `if (f)`;
  calling an empty one ends the program like `std::bad_function_call`. It is ordinary C++ in
  `lib/functional`: type erasure with a virtual base class `__callable<R, Args...>`.
- `std::move_only_function<R(Args...)>` (C++23): keeps its target by move, so it can hold a
  lambda that owns a `unique_ptr` (`[p = std::move(ptr)] { … }`); it cannot be copied.
  `std::copyable_function<R(Args...)>` (**C++26**): like `std::function` (copy, move,
  `= nullptr`, `if (f)`). `std::function_ref<R(Args...)>` (**C++26**): owns nothing, refers to a
  function, lambda or function object that must outlive it (a parameter type for callbacks:
  `int apply_all(const std::vector<int>& v, std::function_ref<int(int)> f)`); a function object
  is called itself, not a copy. Not supported: `const`, `noexcept` and reference qualifiers in
  their signatures
- `std::plus`, `minus`, `multiplies`, `divides`, `modulus`, `negate`, `equal_to`, `not_equal_to`,
  `less`, `greater`, `less_equal`, `greater_equal` (also as `std::plus<>`), `logical_and`/`or`/`not`
- `std::invoke(f, args...)` of functions, function objects, lambdas and pointers to members:
  `std::invoke(&Person::older, ann, 2)` calls the method, also through a pointer to the object,
  and `std::invoke(&Person::age, ann)` is the member itself (a reference, so `= 5` assigns);
  `std::invoke_r<R>` (C++23), `std::invoke_result_t<F, Args...>`, `std::mem_fn(&Person::name)`
  (a function object that calls or reads the member of its argument) and `std::identity` (C++20)
- `std::ref(x)`, `std::cref(x)` (`reference_wrapper<T>`: `get()`, calling it)

The language features underneath can be used directly as well: `operator()` for any class,
function types such as `int(int, double)` as template arguments (also in partial
specializations: `template <typename R, typename... A> class K<R(A...)>`), reference fields, and
conversion through a constructor template (a lambda is passed where a `std::function` is expected).

Not supported in lambdas: capturing `*this`, arrays or parameter packs.

### Function pointers

```cpp
using BinaryOp = int (*)(int, int);
struct Command { const char* name; BinaryOp op; };
Command commands[] = {{"add", add}, {"mul", &mul}, {"max", [](int a, int b) { return a > b ? a : b; }}};
for (const auto& c : commands) std::cout << c.name << ' ' << c.op(6, 3) << '\n';
std::sort(people.begin(), people.end(), by_age);
```

- Declarations as in C: `int (*f)(int)`, arrays of them (`void (*table[4])()`), pointers to
  them, fields, parameters, globals, `using F = int (*)(int);`, `using Fn = int(int);` with
  `Fn*`, and `typedef int (*F)(int);`. A function that returns a function pointer needs an alias
  for its return type (`F pick(char c)`).
- A function's name, `&f` and a static method (`Point::make`, `&Point::make`) are pointers.
  Calls: `f(x)`, `(*f)(x)`, `table[i](x)`, `obj.callback(x)`. Comparison with `==`/`!=` and with
  `nullptr`, `if (f)`, `!f`; `std::cout << f` prints `1`, as in C++.
- An overloaded function is chosen by the type the pointer needs: `double (*h)(double) = half;`.
  Without one (`auto p = half;`) it is an error.
- A lambda without captures converts to a function pointer, also a generic lambda for the
  parameters of the pointer and `+[](int x) { … }`. As in g++, the pointer is to the closure's
  static member `_FUN`, which calls `operator()`.
- Templates deduce from them: `F` in `call(F f)` becomes `int (*)(int)`, and `R (*f)(A)` or
  `R (*f)(Args...)` deduce the result and the parameters. Library algorithms and
  `std::function` accept them.

In C a function pointer has the C signature of the function: objects and references become
pointers and an object result comes through `_ret`, as for the definition. `int (*f)(int)`
stays `int (*f)(int)`; a `std::string (*)(const std::string&)` is
`void (*)(struct _ZSt6string *, struct _ZSt6string *)`.

### Pointers to members

```cpp
int sum_of(const std::vector<Person>& people, int Person::*field) {
    int s = 0;
    for (const auto& p : people) s += p.*field;
    return s;
}
sum_of(people, &Person::age);
int (Person::*getter)() const = &Person::get_age;
std::cout << (people[0].*getter)() << (pp->*getter)() << '\n';
```

- Pointers to data members (`int S::*pm = &S::x;`) and to methods
  (`int (S::*pf)(int) const = &S::get;`), also of class template instances
  (`int Box<int>::*`), nested classes and template parameters (`T C::*`), as variables, fields,
  parameters, globals, array and container elements, and `using Getter = int (Person::*)() const;`.
- `obj.*pm` and `p->*pm` are the member itself (an lvalue, `const` through a `const` object);
  `(obj.*pf)(args)` and `(p->*pf)(args)` call the method. A virtual method is called through the
  object's vtable, as in C++.
- An overloaded method is chosen by the type of the pointer, also by `const`:
  `int (Counter::*cv)() const = &Counter::value;`.
- Comparison with `==`/`!=` and with `nullptr`, `if (pm)`, `!pm`, `c ? &S::x : &S::y`, and
  `int Base::*` → `int Derived::*`. Zero initialization (`int S::*pm{};`, a global without
  initializer) makes a null pointer.
- Templates deduce from them: `template <class C, class T> T get(const C& c, T C::*pm)` and
  `R (C::*pf)() const` deduce the class and the member's type; the instances are named as in g++
  (`_Z3getI6SquaredET0_RKT_MS2_S1_`).

In C a pointer to a data member is the member's offset plus 1 (`intptr_t`, so that null is 0;
g++ uses the offset and -1); `p.*pm` is `*(int *)((char *)&p + (pm - 1))`. A pointer to a
method is a C function pointer with the object first, `int (*)(struct _Z6Person *)`; for a
virtual method it points to a small method `__mptr_<name>` that makes the virtual call.

## Move semantics, `<memory>`, `<optional>` and exceptions

```cpp
std::unique_ptr<Shape> s = std::make_unique<Circle>(2.0);
std::vector<std::unique_ptr<Shape>> shapes;
shapes.push_back(std::move(s));                  // unique_ptr can only be moved
std::shared_ptr<std::string> a = std::make_shared<std::string>("shared");
std::weak_ptr<std::string> w = a;

std::optional<int> parse_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    return std::nullopt;
}

try {
    std::cout << parse_digit('x').value();       // throws std::bad_optional_access
} catch (const std::exception& e) {
    std::cout << e.what() << "\n";
}
```

**Move semantics**
- rvalue references `T&&` (parameters, local variables, return types), reference collapsing;
  `std::move` and `std::forward<T>(x)`; a call returning `T&&` is an xvalue (it may be moved
  from), `decltype(r)` of `T&& r` is `T&&`
- forwarding references `T&&` in templates (see [Templates](#templates)): `make_unique`,
  `make_shared`, `emplace_back`/`emplace_front`/`emplace` and `optional::emplace` forward their
  arguments, so they take move-only objects (`make_unique<Node>(1, std::move(next))`) and
  references for constructor parameters `T&`, and pass rvalues on to `T&&`
- move constructors and move assignment operators, user-defined or implicit (member-wise,
  also for aggregates); a user-declared move member deletes the implicit copy members, as in C++
- overload resolution prefers `T&&` for temporaries and `std::move(x)`, `const T&` for lvalues;
  a class without a move constructor is copied, and so is `std::move(x)` of a `const` object
- `return local;` moves (or copies) the local object, like `g++ -fno-elide-constructors`

**Library** (C++ in `lib/`, like the rest of the library)
- `<memory>`: `unique_ptr` (move only; `get`, `release`, `reset`, `*`, `->`, `if (p)`,
  comparison with `nullptr`), `shared_ptr` (`use_count`, `reset`, copies share one counter
  block) and `weak_ptr` (`lock`, `expired`), `make_unique`/`make_shared`; a pointer to a derived
  class converts to one to its base class
- `<optional>`: `optional<T>` with the value inside the object (an anonymous union, placement
  `new` and an explicit destructor call `value_.~T()`), `nullopt`, `has_value`, `value`,
  `value_or`, `*`, `->`, `emplace`, `reset`, comparisons, `make_optional`; as in **C++26** an
  `optional` is a range of zero or one element (`for (int x : opt)`, `begin`/`end`)
- `<inplace_vector>` (**C++26**): `inplace_vector<T, N>` keeps up to `N` elements inside the
  object, without allocating; as in libstdc++ objects exist only where there are elements, and
  constructions, copies, moves and destructions happen in the same order. `push_back`,
  `emplace_back`, `insert` and `resize` beyond `N` throw `std::bad_alloc`; `try_push_back` /
  `try_emplace_back` return a null pointer instead, `unchecked_push_back` does not check; `at`
  throws `std::out_of_range` with libstdc++'s message. Also `[]`, `front`, `back`, `data`,
  iterators, `pop_back`, `clear`, `emplace`, `erase`, `assign`, `swap`, `==`/`<`, and
  `std::erase`/`std::erase_if`. `capacity()` and `max_size()` are `N`
- `<new>`: `std::bad_alloc` (placement `new` is built in)
- `<any>`: `any` with type erasure through a virtual class: it owns a heap object
  `__any_holder<T>` that holds the value and copies itself; `any_cast<T>` checks the type with
  `dynamic_cast`. Construction and assignment from any copyable value (an array is stored as a
  pointer, as in C++), `has_value`, `reset`, `swap`, `emplace<T>`, `make_any<T>`,
  `any_cast<T>(a)` (also `T&` and `const T&`; `bad_any_cast` with libstdc++'s message) and
  `any_cast<T>(&a)` (`nullptr` for another type), `type()` (`typeid(void)` if empty). No
  small-object optimization (every value is on the heap).
- `<tuple>`: `tuple<Ts...>` as a recursive struct `{ T0 head; __tstore<T1, …> tail; }`,
  construction from values (converted to the element types), from a `pair` and from another
  tuple, `make_tuple`, `tie` (a tuple of references; `std::ignore` drops a value),
  `std::tie(a, b) = f();` (also from a `pair`), `get<I>`/`get<T>`, `apply`, `tuple_cat`,
  `tuple_size_v`, `tuple_element_t`, `swap`, lexicographic comparisons (also between
  different element types), and structured bindings `auto [x, y] = t;`
- `<variant>`: `variant<Ts...>` with the value inside the object, as a recursive union
  `{ T0 head; __vstore<T1, …> tail; }` (the size of the largest alternative plus the index).
  Construction and assignment from a value choose the alternative as C++20 does: the same type,
  else the first one it converts to without narrowing (`variant<int, string> v = 2.5;` is an
  error, `bool` only from a `bool`). `index`, `emplace<I>`/`emplace<T>`, `swap`,
  `holds_alternative`, `get<I>`/`get<T>` (`bad_variant_access` with libstdc++'s messages),
  `get_if`, `visit` with one, two or three variants (a lambda, also a generic one with
  `if constexpr`, or a class with overloaded `operator()`, as the `overloaded` pattern
  `overloaded{[](int) {…}, [](const std::string&) {…}}`), `monostate`, comparisons, `variant_size_v`,
  `variant_alternative_t`, `variant_npos`. As in libstdc++, `emplace` of a trivially copyable
  alternative builds a temporary first; for other types a constructor that throws leaves the
  variant `valueless_by_exception()`.
- `<bitset>`: `bitset<N>` with the bits in `unsigned long` words, as in libstdc++.
  Construction from a number and from a string or `const char*` (with position, length and
  the characters for 0 and 1), `& | ^ ~ << >>` and their assignments, `==`, `set`, `reset`,
  `flip`, `test`, `[]` (a `reference` that can be assigned and flipped), `count`, `size`,
  `any`, `none`, `all`, `to_ulong`, `to_ullong`, `to_string`, `std::cout << b` and
  `hash<bitset<N>>` (libstdc++'s values). The checks throw `out_of_range`, `invalid_argument`
  and `overflow_error` with libstdc++'s messages. No `std::cin >> b`.
- `<limits>`: `numeric_limits<T>` for `bool`, the character and integer types, `float` and
  `double` (also `const T`), with all members and the values of GCC on x86-64: `min`, `max`,
  `lowest`, `epsilon`, `infinity`, `quiet_NaN`, `signaling_NaN`, `denorm_min`, `digits`,
  `digits10`, `is_signed`, `is_integer`, … (usable in `static_assert` and template arguments);
  for other types `is_specialized` is false. No `long double`.
- `<ratio>`: `ratio<N, D>` (reduced `num`/`den`), `ratio_add`, `ratio_subtract`,
  `ratio_multiply`, `ratio_divide`, the comparisons (`ratio_less`, `ratio_equal_v`, …) and
  `milli`, `micro`, `nano`, `kilo`, … (`intmax_t` is `long`)
- `<chrono>`: `duration<Rep, Period>` with `nanoseconds` … `hours`, `days`, `weeks`, `months`,
  `years`; conversions without truncation implicitly, `duration_cast`, `floor`, `ceil`,
  `round`, `abs`; arithmetic and comparisons between different units (their common type, as
  in C++), `count`, `zero`/`min`/`max`, `std::cout << d` (`1500ms`, `[60]s`, as libstdc++),
  the literals `h`, `min`, `s`, `ms`, `us`, `ns` (`std::chrono_literals`; floating point
  literals give `duration<double, …>`), `time_point<Clock, Duration>`, `time_point_cast`,
  `system_clock` and `steady_clock` (`now()`, nanoseconds from `clock_gettime`),
  `high_resolution_clock`, `sys_time`/`sys_seconds`/`sys_days`. No calendar (`year_month_day`),
  no time zones, no `std::format` of durations, no `to_time_t`.
- `<thread>`: `std::thread` (a POSIX thread) from a function, lambda or function object and its
  arguments (moved into the thread, as in C++, so also `std::promise` or a `packaged_task`; by
  reference with `std::ref`), `join`, `detach`, `joinable`, `get_id`,
  move, `swap`, `hardware_concurrency`; `std::this_thread::get_id`, `yield`, `sleep_for`,
  `sleep_until`. As in C++, a joinable thread that is destroyed, and an exception that leaves the
  thread's function, end the program (`terminate called …`); `join` of a thread that is not
  joinable throws `std::system_error`. The run time of exceptions is per thread (`_Thread_local`).
  The generated C uses `<pthread.h>` (glibc ≥ 2.34 needs no `-pthread`, older ones do).
- `<syncstream>`: `osyncstream` (C++20) collects its output and writes it to the wrapped stream
  in one piece on `emit()` and when it is destroyed (under a mutex, so the lines of several
  threads do not interleave); `std::flush`/`std::endl` only request the flush, after
  `std::emit_on_flush` they emit (`noemit_on_flush`), `std::flush_emit`. Not `get_wrapped`
  (cpp2c has no `streambuf`), not movable
- `std::jthread` (C++20, in `<thread>`): as `std::thread`, but its destructor requests the stop
  and joins; a function whose first parameter is a `std::stop_token` gets the jthread's token
  (`get_stop_source`, `get_stop_token`, `request_stop`). `<stop_token>`: `stop_source`
  (`request_stop`, `stop_requested`, `stop_possible`, `get_token`, copies share the request,
  `nostopstate`), `stop_token` (`stop_requested`, `stop_possible`), `stop_callback` (runs its
  function when the stop is requested, or at once if it was already)
- `<mutex>`: `mutex`, `recursive_mutex` (`lock`, `try_lock`, `unlock`), `lock_guard`,
  `unique_lock` (`defer_lock`, `try_to_lock`, `adopt_lock`, `unlock`/`lock` again, move,
  `owns_lock`), `scoped_lock` with one or two mutexes, `std::lock(a, b)` (without deadlock),
  `once_flag` and `call_once`
- `<shared_mutex>`: `shared_mutex` (a POSIX read-write lock: `lock`/`try_lock`/`unlock` exclusive,
  `lock_shared`/`try_lock_shared`/`unlock_shared`), `shared_timed_mutex` (also `try_lock_for`,
  `try_lock_until` and their `_shared` forms), `shared_lock` (as `unique_lock`, but shared;
  `std::shared_lock lock(m);` deduces the mutex type); exclusively with `unique_lock`,
  `lock_guard` or `scoped_lock`
- `<semaphore>`: `counting_semaphore<LeastMaxValue>` and `binary_semaphore` (`acquire`,
  `try_acquire`, `try_acquire_for`, `try_acquire_until`, `release(n)`, `max`): a mutex and a
  condition variable
- `<latch>`: `latch` (`count_down`, `wait`, `try_wait`, `arrive_and_wait`, `max`)
- `<barrier>`: `barrier` with an optional completion function (`std::barrier b(n, f);`), which
  the last thread of each phase runs before all go on: `arrive_and_wait`, `arrive` (an
  `arrival_token`) and `wait(std::move(token))`, `arrive_and_drop`, `max`. Both are a mutex
  and a condition variable.
- `<condition_variable>`: `condition_variable` with `unique_lock<mutex>`: `wait` (also with a
  predicate), `wait_for`, `wait_until` (`cv_status`), `notify_one`, `notify_all`; it waits on the
  monotonic clock, as libstdc++. `condition_variable_any` works with any lock (`shared_lock` or
  `unique_lock` of a `shared_mutex`, a `recursive_mutex`, …), with the same functions, and also
  waits with a `std::stop_token` (C++20: `wait(lock, token, pred)`, `wait_for`, `wait_until`
  return `pred()` once the stop is requested); as libstdc++, through an internal mutex
- `<atomic>`: `atomic<T>` for numbers, `bool`, enums and pointers (`atomic_int`, …): `load`,
  `store`, `exchange`, `compare_exchange_weak`/`strong`, `fetch_add`/`sub` (also for floating
  point, C++20, and pointers in elements), `fetch_and`/`or`/`xor`, `++`, `--`, `+=`, …, the
  conversion to `T` (`int x = counter;`, `std::cout << counter`), `memory_order` (also
  `memory_order_relaxed`, …), `is_lock_free`, `is_always_lock_free`, `wait` (by yielding);
  `atomic_flag` (`test_and_set`, `clear`, `test`), `atomic_thread_fence`, `atomic_signal_fence`,
  `atomic_load`, `atomic_fetch_add`, …. In C these are GCC's `__atomic_…` builtins (gcc, clang).
  `atomic_ref<T>` (C++20) does the same operations on an ordinary object
  (`std::atomic_ref<long>(s.hits)++`); its copies refer to the same object,
  `required_alignment`
- `<future>`: `promise<T>` (`get_future`, `set_value`, `set_exception`), `future<T>` (`get`,
  which throws the exception of the other thread again, `valid`, `wait`, `wait_for`,
  `wait_until` with `future_status`, `share`), `shared_future<T>` (copies, `get` as `const T&`),
  `packaged_task<R(Args...)>` (`get_future`, call, `reset`), `async(f, args...)` and
  `async(launch::async / launch::deferred, …)`, also for `void`; `future_error` with
  libstdc++'s texts ("Broken promise" if a promise is destroyed without a value, "Future
  already retrieved", "Promise already satisfied", "No associated state") and `code()`.
  The future of `async` joins its thread in `get`, `wait` and its destructor, as in C++.
  Not supported: `future<T&>`, `set_value_at_thread_exit`, `launch` policies beyond these.
- `shared_ptr` counts its owners atomically (copies may be used in different threads)
- `thread_local` for global and local variables (numbers, pointers, arrays of numbers) with a
  constant initializer: C11 `_Thread_local`
- `<expected>` (C++23): `expected<T, E>` with the value or the error inside the object (an
  anonymous union), `expected<void, E>`, `unexpected<E>` (deduced: `return
  std::unexpected(Error::NotFound);`), `unexpect`, `has_value`, `operator bool`, `*`, `->`,
  `value` (throws `bad_expected_access<E>` with libstdc++'s message), `error`, `value_or`,
  `error_or`, `emplace`, `swap`, comparisons and the monadic `and_then`, `or_else`, `transform`,
  `transform_error`
- `<iostream>`: `std::cin` with `>>` and `getline` (read line by line from stdin, so
  `getline` after `>>` reads the rest of the line, as in C++), `std::clog`; `std::istream&`
  parameters accept `std::cin` and string streams
- `<exception>`, `<stdexcept>`: `exception`, `bad_alloc`, `logic_error`, `domain_error`,
  `invalid_argument`, `length_error`, `out_of_range`, `runtime_error`, `range_error`,
  `overflow_error`, `underflow_error`, each with `what()`

**Exceptions**
- `throw x;` (any number, pointer or object), `throw;` in a handler, `try` with several
  `catch` clauses (by value, by reference, by base class) and `catch (...)`
- objects are destroyed on the way to the handler: locals, temporaries, the bases and members
  that a throwing constructor had already built; the memory of a `new` whose constructor throws
  is freed
- an exception that is not caught ends the program with the message of g++
  (`terminate called after throwing an instance of 'std::out_of_range'` / `what():  ...`)

In C, exceptions use `setjmp`/`longjmp`. Every `try` block is a `setjmp`; `throw` copies the
value to the heap and jumps to the innermost `try`, whose handlers compare type descriptors
(`struct cpp_type`, linked to the base class). Objects with a destructor register themselves
in a cleanup stack while they exist, and the jump destroys everything registered since that
`try`. The variables of a function with `try` become `volatile`, as C requires for values
changed before a `longjmp`. Programs without `throw` and `try` get none of this.

**Other language features from this work**
- global arrays of numbers with an initializer: `const int primes[] = {2, 3, 5};` (the length
  from the list), `double w[3] = {0.5};` (the rest is 0), `const char greeting[] = "hello";`;
  their values must be constants
- global objects of class type and global arrays of them (`const Command table[] = {{"add",
  add}, …};`, the length from the list), and static fields that are objects or arrays of objects
  (`static Registry instance;` with `Registry Registry::instance;`, `static inline Point
  center{5, 5};`, also in class templates), constructed before `main` (in the order of
  definition) and destroyed after it, in reverse order, also on `return` from `main`; one with `operator()` is called like a
  function, also from a namespace (`ns::shout("hi")`, as `std::views::reverse(v)`); global
  objects of the library (`std::cin`) exist only if they are used
- placement `new (address) T(...)` and explicit destructor calls `x.~T()`
- overloaded unary `*` and `->` (`operator->` is applied repeatedly, as in C++)
- `noexcept` is accepted; a function that throws anyway is not terminated. On constructors
  it decides `std::is_nothrow_move_constructible`, and so whether a growing `vector` moves or
  copies its elements, as in g++. `override` on destructors
- `std::exception_ptr`, `std::current_exception()`, `std::rethrow_exception(p)` (the same
  object again, also in another thread) and `std::make_exception_ptr(e)`: the exception's
  record of the run time counts its owners (atomically)

Not supported: exception specifications other than `noexcept`, function-`try` blocks,
`throw` inside an expression (only as a statement), `std::terminate`
handlers, `std::nested_exception`;
`unique_ptr<T[]>`, custom deleters and `enable_shared_from_this`.

## Coroutines: `std::generator` (`<generator>`)

A function (also a method or a lambda with `-> std::generator<T>`) that contains `co_yield`
is a coroutine. Its body runs only while the generator is iterated, each time up to the next
`co_yield`:

```cpp
std::generator<long> fib() {
    long a = 0, b = 1;
    while (true) {
        co_yield a;
        long t = a + b;
        a = b;
        b = t;
    }
}

for (long f : fib()) {
    if (f > 100) break;
    std::cout << f << ' ';
}
```

As in C++ the coroutine is stackless. Its parameters (class parameters copied), variables
and the current value live in a frame on the heap, and the body becomes a function that
continues at the last resume point:

```c
struct fib_frame {
    struct cpp_co co;
    long a;
    long b;
    long t;
    long _value;
};

static bool fib_resume(struct cpp_co *_co) {
    struct fib_frame *_f = (struct fib_frame *)_co;
    switch (_co->state) {
    case 1: goto _co1;
    default: break;
    }
    _f->a = 0;
    _f->b = 1;
    while (true) {
        _f->_value = _f->a;
        _co->state = 1;
        return true;
    _co1:;
        _f->t = (_f->a + _f->b);
        _f->a = _f->b;
        _f->b = _f->t;
    }
    return false;
}
```

`co_return;` ends the body early. Generators can call generators (also recursively);
`co_yield std::ranges::elements_of(g);` yields all values of the generator `g` (a temporary,
a variable or `std::move(g)`) or of `std::views::iota(…)`, translated as
`for (auto&& x : g) co_yield x;`. As in C++ other ranges are rejected there: their elements
are lvalues, a `std::generator<T>` yields rvalues.
Exceptions from the body reach the loop that iterates. The generator is move-only; when it is
destroyed before the end (`break`), the objects of the suspended body are destroyed, newest
first, as in C++. Not supported: `co_await`, `co_yield` inside `try` blocks and handlers and
`std::generator<T&>`; the iterator's `*it` is a `T&` (in C++
`T&&`). Coroutines of constructors, destructors and virtual methods of derived classes are
reported as errors.

## Namespaces and static local variables

```cpp
namespace geo {
struct Point { int x, y; };
int dot(const Point& a, const Point& b) { return a.x * b.x + a.y * b.y; }
namespace detail { int scale = 2; }
}  // namespace geo

namespace g = geo;
std::vector<Case>& registry() {
    static std::vector<Case> cases;              // created on the first call
    return cases;
}
int main() {
    using namespace geo;
    registry().push_back({"dot", run_dot});      // `{...}` argument, function as a callback
    return dot({1, 2}, {3, 4}) * g::detail::scale;
}
```

**Namespaces**
- `namespace a { ... }`, nested namespaces, `namespace a::b { ... }`, reopening a namespace,
  unnamed namespaces (their names belong to the enclosing namespace), `inline namespace`
  (its names also belong to the enclosing namespace) and aliases (`namespace g = a::b;`)
- qualified names `a::b::f`, `::f`, out-of-class definitions (`int a::f() { ... }`,
  `a::K::K() { ... }`, `int a::K::count = 0;`)
- lookup as in C++: from the innermost namespace outwards, also from methods of classes in a
  namespace and from lambdas; `using namespace a;` and `using a::name;` at namespace scope and in
  blocks (in a block they apply to the whole enclosing namespace)
- classes, class and function templates, functions and global variables (also objects) in
  namespaces. In C, `a::b::f` becomes `a_b_f`. Operators declared in a namespace are global (they
  are found by their argument types anyway).

**Static local variables**
- `static T x = init;` in functions, methods, function templates (one per instance) and lambdas
  (they use it without capturing it, as in C++)
- C file-scope storage named after the function (`registry__cases`). A number with a literal
  initializer is initialized as in C; anything else on the first pass through the declaration,
  guarded by a flag (`registry__cases_done`)
- objects are destroyed at the end of `main`, in reverse order of construction and before the
  global objects, as in g++

**Also new:** `{...}` as a function argument initializes the parameter
(`v.push_back({1, "a"})`, `sum({1, 2, 3})` for a `const std::vector<int>&`), and `static` on free
functions is accepted (it changes nothing in a single translation unit). `tests/test.hpp`, the
test framework of cpp2c itself, is translated unchanged.

## Nested classes

```cpp
class Bank {
public:
    class Account {                          // public: Bank::Account
    public:
        void show() const;
    private:
        long balance_;
    };
    static const char* currency();
private:
    struct Auditor;                          // private, only forward-declared
};
void Bank::Account::show() const { cout << balance_ << " " << currency(); }

template <typename T> class List {
    struct Node { T value; Node* next; };   // private
public:
    class Iterator { Node* k_; /* … */ };
};
for (typename List<T>::Iterator it = l.begin(); it.valid(); it.advance()) …
```

- `class`/`struct` in classes and class templates, nested arbitrarily deep (`Outer::Middle::Inner`)
- forward declaration in the class body, definition later in the body or outside
  (`class Bank::Account { … };`), methods and static members outside
  (`void Bank::Account::show() const`)
- access rights: nested classes see private members of the enclosing class;
  a private nested class may only be used inside its class
- inside the body, simple names of the enclosing classes are visible: types (`Node`), static
  methods and static fields (`currency()`, `count`)
- expressions `Bank::Account(…)`, `new Bank::Account(…)`, `Bank::Account::static_method()`
- for class templates the nested classes belong to the instance: `List<int>::Iterator`
  becomes `struct _ZN4ListIiE8IteratorE`; its methods are likewise only translated when needed.
  `typename` in front of `List<T>::Iterator` is allowed
- methods of nested classes of a class template must be defined in the class body

### Local classes

```cpp
std::unique_ptr<Shape> make(int kind) {
    struct Circle : Shape {                  // make(int)::Circle → struct _ZZ4makeiE6Circle
        std::string name() const override { return "circle"; }
    };
    return std::make_unique<Circle>();
}
int main() {
    struct Point { int x, y; bool operator<(const Point& o) const { return x < o.x; } };
    std::vector<Point> pts = {{3, 1}, {1, 2}};
    std::sort(pts.begin(), pts.end());
}
```

- classes, structs and unions in functions, methods, constructors, destructors and lambdas,
  with everything a class can have (methods, constructors, destructors, virtual methods and
  base classes, operators, static methods), also as elements of containers, as keys of a `map`
  and as function objects (`std::function<int(int)> f = Add{k};`)
- a local class may have its own local classes in its methods
- names as in g++: the class and its methods are local to the function
  (`_ZZ4mainE5Point`, `_ZZ4mainEN5PointC1Eii`); `typeid(p).name()` is `Z4mainE5Point`, and
  error messages call it `main()::Point`
- not supported: local classes in templates (function templates, methods of class
  templates, generic lambdas), two local classes of the same name in different blocks of one
  function, and names of the enclosing function's static local variables in the methods (C++
  allows those; its automatic variables are not visible in either)

## What cpp2c understands about classes

**Basics**
- `class` and `struct` with `public`/`protected`/`private`, access checks, `friend` functions
  and classes
- fields with initializers (`int x = 0;`) and fields of class type
- methods in the class body or outside (`double Circle::perimeter() const { ... }`)
- `const` methods with `const`-correctness checks
- `static` fields (`int Shape::count = 0;`) and `static` methods
- `this`, implicit `this->field`, name hiding by derived classes

**Construction and destruction (RAII)**
- constructors (overloadable, default arguments) with initializer lists; initialization in
  declaration order, as C++ requires; `explicit` constructors are not used for `T x = v;`
- default arguments are evaluated in the scope of the function (`size_t n = npos` sees the
  static members of its class, not the local variables of the caller); `Style s = {}` makes a
  value-initialized object
- destructors: in reverse order at the end of a block, on `return`, `break` and `continue`;
  fields and base classes after the destructor body
- temporary objects, destroyed at the end of the full expression;
  lifetime extension for `const T& r = f();`
- copy constructor and assignment operator: user-defined or implicit (member-wise)
- implicit default constructors and `= default`
- aggregates: `Vector v{1, 2};`, `Vector w = {3, 4};`; members that are arrays or aggregates take
  their own `{...}` or, without inner braces, the next values (`Line l{1, 2, 3, 4};`); as in
  C++17 an aggregate may have base classes, initialized first (`Tagged t{{1, 2}, "t"};`), and
  class template arguments are deduced from them as well (`overloaded{f, g}` without a guide)
- arrays of objects (`Point p[3];`, `Point q[2] = {Point(1, 2)};`, also as fields):
  elements are constructed, copied and assigned in order and destroyed in reverse
- `new`/`delete`

- user-defined literals: `operator""_km(unsigned long long)` and `operator""_km(long double)`
  (there `double`), used as `5_km` and `2.5_km`; also `std::chrono`'s `10ms`, `2h`, `1.5s`

**Inheritance and polymorphism**
- single and multiple inheritance (`public`), arbitrarily deep: `class Button : public Drawable,
  public Clickable`, also from a pack (`struct overloaded : Ts...`); bases are constructed in
  declaration order and destroyed in reverse
- `virtual`, `override`, `final`, pure virtual methods (`= 0`), abstract classes; a method
  overrides the virtual methods of all its bases
- virtual destructors, `delete` through a pointer to any base (also one not at the start)
- correct behavior of virtual calls in constructors and destructors
- qualified base calls `Base::method()`, `obj.Base::x`, `p->Base::f()` (not virtual)
- a member found in more than one base is ambiguous (an error, as in C++); `using Base::f;`
  makes the methods `f` of a base overloads in the class (`using Ts::operator()...;`), `using
  Base::Base;` inherits the constructors (one per number of arguments with default arguments)
- conversion derived → base for pointers and references, `static_cast` back, `dynamic_cast`
  down and across (`dynamic_cast<Shape*>(named)`); slicing when passed by value
- `typeid` (`<typeinfo>`): `typeid(T)` and `typeid(x)` give a `std::type_info` with the name g++
  gives the type (`name()` is `i`, `PKc`, `3Dog`, `N3zoo4CageI3DogEE`); `==`, `!=`, `before`
  and `hash_code` as in libstdc++. Of an lvalue of a polymorphic class `typeid` gives the
  dynamic type: every vtable then points to the `type_info` of its class, and `typeid(*p)` with
  a null `p` throws `std::bad_typeid`. Any other operand is not evaluated.
  `std::type_index` (`<typeindex>`) makes it a key of `map` and `unordered_map`

**Operators and overloading**
- overloading of free functions, methods and constructors by parameter types (ranking:
  exact, promotion, conversion, conversion through a constructor; ambiguities are detected),
  and of methods on `const`
- operator overloading as a method or free function: `+ - * / % == != < <= > >= ! ~ & | ^ =
  += -= *= /= %= &= |= ^= <<= >>= [] () << >> ++ -- ->` (`operator[]` also with several
  parameters, C++23: `g[i, j]`), also
  `ostream& operator<<(ostream&, const T&)`, operators of enums (`Flags operator|(Flags, Flags)`,
  `operator~`), and `operator bool` (without `explicit` it also
  converts implicitly: `bool b = bits[0];`, `bits[0] + 1`, `std::cout << bits[0]`); prefix `++x` calls `operator++()`, postfix `x++` calls `operator++(int)`,
  conversion operators `operator T()` to a number, enum or pointer (`operator double()`,
  `operator const char*()`, `operator T()` in a class template, also `explicit` for
  `static_cast`, `(int)x` and `int(x)`): used for initialization, arguments, built-in operators (`counter + 1`, `-x`),
  conditions and `std::cout << x`; one per class apart from `operator bool`
  so classes can be iterators (also in range-based `for`)

**Other**
- references `T&`/`const T&` as parameters, local variables and return values
- `int`, `long`, `unsigned`, `char`, `bool`, `double`, …, pointers, arrays of numbers and pointers
- `if`, `while`, `do … while`, `for`, range-based `for`, `break`, `continue`, `?:` (also with
  objects; of two lvalues of the same type an lvalue, `(c ? a : b) = 0`; `c ? char : char` is a
  `char`; a value that converts to the class of the other side becomes such an object,
  `ok ? name : "none"` is a `string`; of a derived and a base class the base), `auto`, `auto&`, `static_cast`, C casts
- attributes: `[[nodiscard]]`, `[[nodiscard("reason")]]`, `[[deprecated]]`, `[[fallthrough]]`,
  `[[likely]]`/`[[unlikely]]`, `[[assume(expr)]]` and the like are accepted and have no effect
  (cpp2c gives no warnings); `[[maybe_unused]]` on a variable, a loop variable or a structured
  binding keeps the C compiler from warning that it is unused
- the placeholder `_` (**C++26**): several variables, structured bindings, fields
  (`char _; char _;`) and lambda init-captures (`[_ = std::lock_guard(m)]`) named `_` in one block,
  class or lambda; each is its own object (destroyed in reverse order), a `_` variable is never
  reported as unused, and naming `_` when there is more than one is an error ("reference to `_`
  is ambiguous"), as in C++
- the comma operator: `for (size_t i = 0, j = n - 1; i < j; ++i, --j)`, `while (read(x), x > 0)`,
  `int v = (f(), 10);`; evaluated left to right, the value (and lvalue) of the last operand,
  temporaries until the end of the full expression, also in `&&`/`||`/`?:` operands and
  `constexpr` functions. Overloading `operator,` is not supported
- `std::cout`/`std::cerr`/`std::clog` with `<<`, `std::endl`, `std::flush` and manipulators
  (`os << tab` with your own `std::ostream& tab(std::ostream&)`; as in C++ `std::cerr` is tied to
  `std::cout`: what `cout` holds appears before the output to `cerr`), `std::cin` (see above), `printf`, `snprintf`, some functions from
  `<cmath>`/`<cstdlib>`
- `<cctype>`: `std::isalpha`, `isdigit`, `isalnum`, `isspace`, `isblank`, `isupper`, `islower`,
  `ispunct`, `isprint`, `isgraph`, `iscntrl`, `isxdigit`, `toupper` and `tolower` (also without
  `std::`, and as a function pointer: `std::transform(…, ::toupper)`)
- `<charconv>`: `std::to_chars` and `std::from_chars` for integers (with a base 2–36) and for
  `double`/`float` (with `std::chars_format` and a precision), `std::errc` and the result
  structs. The output is libstdc++'s: without a format the shortest text that reads back as the
  same value, in fixed or scientific notation, whichever is shorter (`1e+16`, `0.0001`,
  `123456`); `from_chars` takes no spaces, no `+` and no `0x`, leaves the value unchanged on an
  error and reports `invalid_argument` or `result_out_of_range` as in C++. `long double` is not
  supported
- an enum with a fixed underlying type (`enum class E`, `enum E : unsigned char`) from an
  integer in braces (C++17: `E e{3};`, `std::byte b{0x3c};`)
- enums in namespaces, classes, functions and class templates (`Box<int>::State::Full`), and
  declared before their values (`enum class Level : int;`). cpp2c declares the enums of a
  function in the enclosing namespace or class, so two functions cannot have enums of the same
  name; an enum of a class template is the same in all instances (`Box<int>::State` is
  `Box<double>::State`), so its values cannot depend on the template's parameters
- `nullptr` for a deduced parameter (`T = std::nullptr_t`: `make_unique<Node>(1, nullptr)`,
  `emplace_back(nullptr)`), and variables of type `std::nullptr_t`
- `using namespace std;` and `std::` are accepted

## How things are translated

| C++                           | C                                                              |
|-------------------------------|----------------------------------------------------------------|
| `class K : public B { ... }`  | `struct _Z1K { struct _Z1B _base; ... }`                       |
| `class K : A, B { ... }`      | `struct _Z1K { struct _Z1A _base; struct _Z1B _base1; ... }` (the first polymorphic base first, as in g++) |
| `B* b = &k;` (`B` at an offset) | `cpp_adjust(&k, offsetof(struct _Z1K, _base1))`: null stays null |
| virtual method of a further base | its own vtable in the class (`_ZTV1K_1`), entries that move `this` (thunks); every vtable has `_top`, the offset of its part in the object (for `delete` and `dynamic_cast`) |
| method `K::f(int)`            | `_ZN1K1fEi(struct _Z1K *this, int)`; `f(double)`: `_ZN1K1fEd`  |
| virtual method                | entry in the vtable `struct _ZTV1K`; call `obj->_vptr->f(obj, ...)` |
| constructor/destructor        | `_ZN1KC1E...(...)`, `_ZN1KD1Ev(...)`                           |
| `T&` / `const T&`             | `T *`                                                          |
| class as a value parameter    | the caller creates a copy and passes its address               |
| class as a return value       | extra parameter `_ret`, the object is constructed there        |
| `std::cout << x`              | `fprintf(stdout, "%d", x)`                                     |
| `new K(1)` / `delete p`       | `cpp_new(sizeof(struct _Z1K))` + `_ZN1KC1Ei` / destructor + `free` |
| `int (*f)(int) = twice;`      | `int (*f)(int) = _Z5twicei;`, of a lambda: `_ZZ4mainENUliE_4_FUNEi` |
| `int S::*pm = &S::x;`         | `intptr_t pm = ((intptr_t)offsetof(struct _Z1S, x) + 1);` |
| `int (S::*pf)() const = &S::get;` | `int (*pf)(struct _Z1S *) = _ZNK1S3getEv;` |
| `typeid(int)` / `typeid(*p)`  | the object `_ZTIi = {"i"}` / `(*cpp_typeid__Z1K(p))`, from `p->_vptr->_ti` |
| `Stack<int>`                 | its own struct `struct _Z5StackIiE` with its own methods      |
| `largest<double>(…)`        | its own function `_Z7largestIdET_S0_S0_`                     |

### Names in C

Functions, methods, constructors, destructors, operators, template instances, lambdas, static
fields, variables in namespaces and static local variables get the names g++ gives their
symbols (Itanium C++ ABI mangling, `src/sema_mangle.cpp`), so `c++filt` shows the C++ name:

```text
$ c++filt _ZNK3BoxIdE7convertIiEES_IT_Ev _ZZ4mainENKUliE_clEi _ZN2ns1P5countE
Box<int> Box<double>::convert<int>() const
main::{lambda(int)#1}::operator()(int) const
ns::P::count
```

- with g++'s back references (`S_`, `S0_`, …) and, in function templates, parameters as written
  with the template's parameters (`T_`, `RKT_`, `DpT_` for a pack); lambdas are local to their
  function and numbered as in g++ (`_ZZ4mainEUliE_`), so are local classes (`_ZZ4mainE5Point`)
- vtables are `_ZTV…`, the `std::type_info` objects of `typeid` `_ZTI…` (the records that
  match exceptions to `catch` clauses `cpp_exc_…`); constructors and destructors are the
  complete-object ones (`C1`, `D1`); static locals `_ZZ<function>E<name>`
- a struct tag is `_Z` and the mangled type (`struct _Z5CacheIiE`; `c++filt` shows `Cache<int>`),
  g++ has no symbol for it
- `main`, functions declared in `extern "C"` and variables of the global namespace keep their
  names
- library classes are mangled as in `std` (`St6vector`); where cpp2c's library differs from
  libstdc++ (no allocator parameter, no `__cxx11`), their names differ too: `St6vectorIiE`
  instead of `St6vectorIiSaIiEE`

Copies are handled as in C++17: temporary values are constructed directly at the target
(`K k = K(1);`, `return K(1);`). cpp2c does not perform the *optional* elision of named
return values (NRVO). So `return local;` calls the copy constructor, like
`g++ -fno-elide-constructors`.

## Error messages

```text
error: `Account::balance_` is private
 --> private.cpp:9:6
  |
9 |     k.balance_ = 1000;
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
 --> point.cpp:7:31
...
error: `)` expected, found `{`
  --> point.cpp:23:32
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

## Untrusted input

cpp2c may be given source files it cannot trust. Whatever they contain, the translation ends
with a C file or an error message: it does not crash, run forever or take the machine's memory.
The limits are in `src/safety.hpp`:

| Attack                                                   | Defense                                                    |
|----------------------------------------------------------|------------------------------------------------------------|
| deep nesting: `((((…))))`, `{{{{…}}}}`, `- - - x`, `a + a + … + a`, `#if ((…` | at most 2000 levels (error "nested too deeply"); the compiler runs on a thread with a 1 GiB stack, and the recursive functions stop with an error before it is used up |
| `int*****…`                                              | at most 256 levels of pointers                             |
| endless templates: `f<T>` calling `f<T*>`, `W<T>` using `W<W<T>>`, growing packs | at most 900 nested instantiations (as g++'s `-ftemplate-depth`), at most one million functions |
| macro bombs: `#define A1 A0 A0` … `A40`                   | at most 4 million macro expansions and 4 million tokens; expansions share their hide sets |
| huge files, `/dev/zero`, pipes as input or `#include`     | regular files of at most 64 MiB only                       |
| `INT64_MIN / -1`, `INT64_MAX + 1` in `static_assert` or `#if` | computed with wrap-around, without undefined behavior in the compiler |
| `int a[1ull << 62];`                                     | error "the array is too large"                             |
| anything else that needs much memory                     | `cpp2c` limits its address space (`--max-memory`, default 4 GiB) and reports "out of memory" |

`--run` compiles in a new directory made by `mkdtemp` (random name, only accessible to the user),
so no one else can prepare it beforehand; the C compiler and the program run without the memory
limit. The generated C code escapes every string and character literal and renames identifiers
that are C keywords, so a source file cannot smuggle C code past the translation.

Not limited: the C compiler and the translated program itself, and the time of constant
evaluation (already: an endless loop at compile time is an error after a fixed number of
steps). The compiler is checked with mutated example programs under AddressSanitizer and
UndefinedBehaviorSanitizer.

## Limitations

Not supported: the standard library apart from `<string>`, `<vector>`, `<initializer_list>`,
`<sstream>`, `<format>`, `<print>`, `<functional>`, `<iostream>`, `<istream>`, `<optional>`,
`<memory>`, `<exception>`, `<stdexcept>`, `<concepts>`, `<type_traits>`, `<utility>`, `<algorithm>`, `<iterator>`,
`<numeric>`, `<random>` (no other engines or distributions than listed there), `<array>`,
`<atomic>`, `<barrier>`, `<bitset>`, `<chrono>`, `<condition_variable>`, `<cstddef>`, `<deque>`, `<expected>`, `<flat_map>`, `<flat_set>`, `<future>`, `<generator>`, `<latch>`, `<limits>`,
`<list>`, `<map>`, `<mdspan>`, `<mutex>`, `<set>`, `<shared_mutex>`, `<unordered_map>`, `<unordered_set>`, `<queue>`, `<ranges>` (only `views::iota`, `views::filter`, `views::transform`, `views::take`, `views::drop`, `views::reverse`, `views::enumerate`, `views::zip`, `views::zip_transform`, `views::chunk`, `views::slide`, `views::join`, `views::split`, `views::stride`, `views::adjacent<N>`, `views::pairwise`, `views::adjacent_transform<N>`, `views::pairwise_transform`, `views::cartesian_product`, `views::chunk_by`, `views::as_rvalue`, `views::as_const`, `views::elements<N>`, `views::keys`, `views::values`, `views::common`, `views::take_while`, `views::drop_while`, `views::counted`, `views::istream<T>`, `views::repeat`, `views::concat` (C++26), `views::cache_latest` (C++26), `views::as_input` (C++26), `ranges::less` etc. and `elements_of`), `<ratio>`, `<semaphore>`, `<stack>`, `<span>`,
`<stop_token>`, `<string_view>`, `<syncstream>`, `<thread>`, `<tuple>` and `<variant>` (no views, …),
`std::istream_iterator`, the parallel algorithms (execution policies), `std::invoke` with
`std::reference_wrapper` or a smart pointer as the object, the calendar and time zones of `<chrono>`,
`thread_local` objects (classes) and `thread_local` with an initializer that is not constant,
conversion of `std::reference_wrapper` to `T&` (use `get()`; thread arguments are unwrapped),
`std::atomic<T>` and `atomic_ref<T>` for classes, `wait`/`notify` of atomics other than by spinning,
static local objects are not initialized thread-safely,
`long double` (only as the parameter of a literal operator, where it is `double`),
`forward_as_tuple`, deduction from constructor templates (`std::tuple t;` for `tuple<>`),
`visit` with more than three variants, `using` of a field of a base, inherited constructor
templates, a pointer to a method of a base that is not at the start converted to one of the
derived class,
`auto C::*` parameters of generic lambdas, methods with `&`/`&&` qualifiers (also as pointers to
members), pointers to members of anonymous unions, a function returning a function pointer
declared without an alias (`int (*pick(char))(int)`), typedefs of function types
(`typedef int Fn(int);`; `using Fn = int(int);` works), overloaded static methods as values,
methods of partial specializations outside the class, forward declarations of
specializations, several packs in one function template, an overloaded `operator,`,
structured binding packs (C++26 `auto [x, ...rest] = t;`), `static` structured bindings,
the parts of reflection listed under "Static reflection",
global arrays of pointers with an initializer, the parts of contracts listed under "Contracts",
structured bindings of arrays, a range-based `for` with an init statement,
member class templates (`layout_right::mapping` of `<mdspan>` is
replaced by the compiler), specializations of member templates,
methods of nested classes of a class template outside the class,
virtual inheritance (a base shared by several paths),
the limits of exceptions and move semantics listed above,
several conversion operators in one class (apart from `operator bool`), conversion operators to
classes and references, pointers to arrays (references to arrays
are supported), structured bindings of
arrays, tuples
and derived classes, methods run at compile time that use the object,
`alignas` with a pack, floating point template parameters.

cpp2c drops the qualifiers `std::` and `::` from names. So that `std::swap(a, b)` works in a class
with a method `swap(other)`, a call inside a class that no method of that name accepts goes to
the free functions of that name (C++ would report the hidden name for an unqualified call).

The order in which function arguments are evaluated is unspecified in C++.
cpp2c works from left to right, g++ often from right to left. With arguments that have
side effects the output may therefore differ.

## Structure

| File                      | Purpose                                                              |
|---------------------------|----------------------------------------------------------------------|
| `src/safety.*`            | limits against hostile input, big-stack thread, wrap-around arithmetic |
| `src/lexer.*`             | tokens with start-of-line/whitespace flags, literals, line continuation |
| `src/preprocessor.*`      | `#include`, macros, conditional compilation, `SourceManager`         |
| `src/parser.*`            | recursive descent; knows class/template names to recognize declarations |
| `src/ast.hpp`             | syntax tree                                                          |
| `src/sema.hpp`            | shared data structures of the semantic analysis                      |
| `src/sema.cpp`            | classes, inheritance, vtable layout, implicit members                |
| `src/sema_mangle.cpp`     | C names as g++ mangles them (Itanium C++ ABI)                        |
| `src/sema_expr.cpp`       | name resolution, conversions, overload resolution, operators         |
| `src/sema_stmt.cpp`       | statements, constructor prologue, destructor epilogue, references    |
| `src/sema_lambda.cpp`     | lambdas: captures, closure classes                                   |
| `src/sema_template.cpp`   | instantiation (copy with substitution, pack expansion, folds), deduction, specializations and partial ordering, constants |
| `src/tir.hpp`             | typed intermediate representation (C++ concepts already resolved)    |
| `src/visitor.hpp`         | visitors over AST and TIR nodes (static dispatch on the node kind)   |
| `src/codegen.*`           | C output: structs, vtables, object lifetimes                         |
| `src/types.*`             | types and arithmetic conversions (LP64)                              |
| `src/arena.hpp`           | arena allocator for AST and TIR nodes                                |
| `src/compiler.*`          | interface `cpp2c::compile()`                                         |
| `src/std_headers.hpp`     | `builtin_header()`: the embedded headers from `lib/` (`std_headers.cpp` is generated by CMake) |
| `lib/`                    | the standard library of cpp2c in C++: `string`, `vector`, `algorithm`, `numeric`, `iterator`, `initializer_list`, `sstream`, `format`, `print`, `functional`, `iostream`, `istream`, `optional`, `memory`, `exception`, `stdexcept`, the containers, `ranges` and the rest |
| `src/main.cpp`            | command-line program                                                 |

Errors are thrown as `cpp2c::CompileError` (with position) and printed by the main
program. The nodes of both trees (AST and TIR) live in an arena (`src/arena.hpp`) that is
freed as a whole; TIR nodes are immutable and may be shared.

The passes walk these trees with visitors (`src/visitor.hpp`). Nodes are not a class
hierarchy but one struct per family with a kind field, so the visitors use static
dispatch instead of a virtual `accept()`. The derived visitor is found with C++23
"deducing this" (`this auto&& self`) instead of CRTP, so a visitor is simply
`struct Printer : ast::ExprVisitor<std::string>`. `visit_expr()`, `visit_stmt()`, `visit_texpr()`,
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
| `templates.cpp`    | function/class templates, deduction, `Array<T, N>`, `List<Pair<…>>`     |
| `macros.cpp`       | `#include` of own headers (`include/`), macros with `#`/`##`, `#if`     |
| `specialization.cpp` | explicit and partial specializations, `Factorial<N>`/`Fib<N>`, type traits |
| `variadic.cpp`     | parameter packs, recursive `print`, fold expressions, `Tuple<Ts...>`, value packs |
| `member_templates.cpp` | method and constructor templates, definition with two headers, `obj.template f<N>()` |
| `containers.cpp`   | `std::string` and `std::vector` from cpp2c's own library, brace lists, range-based `for` |
| `word_count.cpp`   | `std::unordered_map`, `std::unordered_multimap`, `std::unordered_set`, `std::map`, `std::multimap`, `std::set`, structured bindings |
| `concepts.cpp`     | own concepts, `requires` expressions, overloads by subsumption, constrained classes, lambdas and packs |
| `text.cpp`         | `std::ostringstream`/`std::istringstream`, `std::format`, `std::print`/`std::println` |
| `lambdas.cpp`      | captures, `[=]`/`[&]`/`[this]`, `mutable`, generic lambdas, lambdas in templates |
| `functional.cpp`   | `std::function` (callbacks, recursion, copies), `std::plus<>`, `std::invoke` |
| `nested.cpp`       | `Bank::Account` with access to `Bank`, `List<T>::Node`/`Iterator`, three levels |
| `moves.cpp`        | rvalue references, `std::move`, move constructor and assignment, implicit moves |
| `ownership.cpp`    | `std::unique_ptr`, `std::shared_ptr`, `std::weak_ptr`, a linked list of `unique_ptr` |
| `optional.cpp`     | `std::optional`, `std::nullopt`, `value_or`, `emplace`, `std::bad_optional_access` |
| `exceptions.cpp`   | `throw`/`try`/`catch`, unwinding with destructors, `throw;`, `<stdexcept>`, a small test runner |
| `namespaces.cpp`   | namespaces, aliases, `using`, a static local registry, functions as callbacks, `{...}` arguments |
| `two_files/`       | a program of two files (`main.cpp`, `stats.cpp`, shared `stats.hpp`) that both print with `std::cout`; `constexpr` functions, `static_assert`, `alignof`, `alignas`, file-private names |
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
  (`-std=c++23 -fno-elide-constructors`; `-std=c++26` for the C++26 extension
  `views::concat`) as well as targeted semantic tests, e.g. order
  of construction and destruction, virtual calls in constructors, slicing, temporary
  objects, assignment, `continue` with objects in the loop body, templates (inheritance,
  deduction, object arrays), specializations with objects, compile-time constants,
  variadic templates (overloading, partial ordering, objects in packs), member templates
  (inheritance, hiding, constructor templates), global objects, exceptions (in constructors,
  order of handlers, rethrow, uncaught), namespaces, static locals, `tests/test.hpp` itself
  and `#include` with `-I`/`-D`

Individual tests can be selected by part of their name, e.g. `./build/integration_tests slicing`.

In the tests the generated C code is compiled with `-Wall -Wextra -Werror`. It compiles
with GCC and Clang without warnings. cpp2c itself builds with g++ and clang++ under
`-Wall -Wextra -Wpedantic` without warnings.
