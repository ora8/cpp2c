// Integration tests: translate C++ with cpp2c, then with the C compiler
// (warnings are errors), run the program and compare the output
// with `*.expected` or with the result of g++.

#include <sys/wait.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "compiler.hpp"
#include "test.hpp"

namespace fs = std::filesystem;

namespace {

struct RunResult {
    int code;
    std::string out;
};

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

void write_file(const fs::path& p, const std::string& text) {
    std::ofstream f(p, std::ios::binary);
    f << text;
}

std::string quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) out += (c == '\'') ? std::string("'\\''") : std::string(1, c);
    return out + "'";
}

/// Runs a shell command and returns the exit code and standard output.
RunResult run(const std::string& cmd) {
    RunResult r{1, ""};
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return r;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) r.out.append(buf, n);
    int status = pclose(p);
    r.code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    return r;
}

fs::path work_dir(const std::string& name) {
    static std::atomic<int> counter{0};
    fs::path d = fs::path(CPP2C_WORK_DIR) / (name + "-" + std::to_string(counter++));
    fs::create_directories(d);
    return d;
}

std::string cc() {
    const char* c = std::getenv("CC");
    return c ? c : "cc";
}

/// cpp2c + C compiler; returns the output of the program.
std::string stdout_of(const std::string& name, const std::string& src, const cpp2c::CompileOptions& opts = {}) {
    std::string c_code;
    try {
        c_code = cpp2c::compile(src, opts);
    } catch (const cpp2c::CompileError& e) {
        throw test::Failure{"  cpp2c reports for " + name + ":\n" + e.render(src, name)};
    }
    fs::path d = work_dir(name);
    write_file(d / "prog.c", c_code);
    RunResult build = run(quote(cc()) + " -std=c11 -Wall -Wextra -Wno-unused-parameter -Werror -o " +
                          quote((d / "prog").string()) + " " + quote((d / "prog.c").string()) + " -lm 2>&1");
    if (build.code != 0) throw test::Failure{"  C compiler reports for " + name + ":\n" + build.out};
    RunResult r = run(quote((d / "prog").string()));
    if (r.code != 0) throw test::Failure{"  " + name + " exited with code " + std::to_string(r.code)};
    return r.out;
}

bool have_gpp() { return run("g++ --version >/dev/null 2>&1").code == 0; }

/// Does g++ know a library feature (`__cpp_lib_…` of `header` with `-std=std`)? For tests of
/// features that only newer versions have.
bool gpp_has(const std::string& std, const std::string& header, const std::string& macro) {
    if (!have_gpp()) return false;
    fs::path d = work_dir("gpp-has-" + macro);
    write_file(d / "probe.cpp", "#include " + header + "\n#ifndef " + macro + "\n#error missing\n#endif\n");
    return run("g++ -std=" + std + " -fsyntax-only " + quote((d / "probe.cpp").string()) + " >/dev/null 2>&1").code ==
           0;
}

/// The same program with g++ (without optional copy elision, like cpp2c).
/// `elide`: with g++'s copy elision (its `std::generator` crashes without it);
/// `std`: the C++ standard (`"c++26"` for cpp2c's extensions from C++26, e.g. `views::concat`)
std::string gpp_stdout(const std::string& name, const std::string& src, const std::string& include_dir = "",
                       bool elide = false, const std::string& std = "c++23") {
    fs::path d = work_dir("gpp-" + name);
    write_file(d / "prog.cpp", src);
    std::string inc = include_dir.empty() ? "" : " -I " + quote(include_dir);
    RunResult build =
        run("g++ -std=" + std + " " + (elide ? "" : "-fno-elide-constructors ") + "-w" + inc + " -o " +
            quote((d / "prog").string()) + " " + quote((d / "prog.cpp").string()) + " 2>&1");
    if (build.code != 0) throw test::Failure{"  g++ rejects " + name + ":\n" + build.out};
    return run(quote((d / "prog").string())).out;
}

/// Checks that cpp2c and g++ produce the same output; returns it.
/// `dir`: folder of the source file (for `#include "..."`).
std::string like_gpp(const std::string& name, const std::string& src, const std::string& dir = "",
                     bool elide = false, const std::string& std = "c++23") {
    cpp2c::CompileOptions opts;
    if (!dir.empty()) {
        opts.file_name = (fs::path(dir) / (name + ".cpp")).string();
        opts.include_dirs.push_back(dir);
    }
    std::string got = stdout_of(name, src, opts);
    if (have_gpp()) {
        std::string want = gpp_stdout(name, src, dir, elide, std);
        if (got != want) {
            throw test::Failure{"  output of " + name + " differs from g++\n  cpp2c:\n" + got + "\n  g++:\n" + want};
        }
    }
    return got;
}

/// A program of several files (`.cpp` files and headers): cpp2c and g++ must print the same.
std::string like_gpp_files(const std::string& name,
                           const std::vector<std::pair<std::string, std::string>>& files) {
    fs::path d = work_dir("files-" + name);
    std::vector<cpp2c::SourceFile> srcs;
    std::string cpps;
    for (const auto& [file, text] : files) {
        write_file(d / file, text);
        if (!file.ends_with(".cpp")) continue;
        srcs.push_back({(d / file).string(), text});
        cpps += " " + quote((d / file).string());
    }
    std::string c_code;
    try {
        c_code = cpp2c::compile(srcs, {});
    } catch (const cpp2c::CompileError& e) {
        throw test::Failure{"  cpp2c reports for " + name + ":\n" + e.render(srcs[0].text, srcs[0].name)};
    }
    write_file(d / "prog.c", c_code);
    RunResult build = run(quote(cc()) + " -std=c11 -Wall -Wextra -Wno-unused-parameter -Werror -o " +
                          quote((d / "prog").string()) + " " + quote((d / "prog.c").string()) + " -lm 2>&1");
    if (build.code != 0) throw test::Failure{"  C compiler reports for " + name + ":\n" + build.out};
    RunResult r = run(quote((d / "prog").string()));
    if (r.code != 0) throw test::Failure{"  " + name + " exited with code " + std::to_string(r.code)};
    if (have_gpp()) {
        RunResult gb = run("g++ -std=c++23 -fno-elide-constructors -w -o " + quote((d / "gpp").string()) +
                           cpps + " 2>&1");
        if (gb.code != 0) throw test::Failure{"  g++ rejects " + name + ":\n" + gb.out};
        std::string want = run(quote((d / "gpp").string())).out;
        if (r.out != want)
            throw test::Failure{"  output of " + name + " differs from g++\n  cpp2c:\n" + r.out +
                                "\n  g++:\n" + want};
    }
    return r.out;
}

std::vector<fs::path> examples() {
    std::vector<fs::path> v;
    for (const auto& e : fs::directory_iterator(fs::path(CPP2C_SOURCE_DIR) / "examples"))
        if (e.path().extension() == ".cpp") v.push_back(e.path());
    std::sort(v.begin(), v.end());
    return v;
}

}  // namespace

// ----- Example programs --------------------------------------------------------

/// Examples with a `.errors` file are intentionally faulty: it contains the
/// expected error output (with the bare file name in the `-->` lines).
bool intentionally_faulty(const fs::path& f) {
    fs::path p = f;
    return fs::exists(p.replace_extension(".errors"));
}

TEST(examples_with_errors) {
    int count = 0;
    for (const auto& f : examples()) {
        if (!intentionally_faulty(f)) continue;
        ++count;
        std::string src = read_file(f);
        cpp2c::CompileOptions opts;
        opts.file_name = f.string();
        std::string got;
        try {
            cpp2c::compile(src, opts);
        } catch (const cpp2c::CompileError& e) {
            got = e.render(src, f.filename().string());
        }
        fs::path exp_path = f;
        exp_path.replace_extension(".errors");
        if (got.empty()) throw test::Failure{"  " + f.string() + " should have failed"};
        if (got != read_file(exp_path)) {
            throw test::Failure{"  error output of " + f.string() + " differs from " + exp_path.string() + ":\n" + got};
        }
    }
    CHECK(count > 0);
}

TEST(examples_as_expected) {
    auto files = examples();
    CHECK(!files.empty());
    for (const auto& f : files) {
        if (intentionally_faulty(f)) continue;
        std::string name = f.stem().string();
        cpp2c::CompileOptions opts;
        opts.file_name = f.string();
        std::string got = stdout_of(name, read_file(f), opts);
        fs::path exp_path = f;
        exp_path.replace_extension(".expected");
        CHECK(fs::exists(exp_path));
        if (got != read_file(exp_path)) throw test::Failure{"  output of " + name + " differs from " + exp_path.string()};
    }
}

TEST(examples_like_gpp) {
    for (const auto& f : examples())
        if (!intentionally_faulty(f)) like_gpp(f.stem().string(), read_file(f), f.parent_path().string());
}

/// A folder in `examples` (other than `include`) is a program of several files: its output
/// must match g++ and `output.expected`.
TEST(examples_of_several_files) {
    int count = 0;
    for (const auto& d : fs::directory_iterator(fs::path(CPP2C_SOURCE_DIR) / "examples")) {
        if (!d.is_directory() || d.path().filename() == "include") continue;
        ++count;
        std::vector<std::pair<std::string, std::string>> files;
        for (const auto& f : fs::directory_iterator(d.path())) {
            std::string ext = f.path().extension().string();
            if (ext == ".cpp" || ext == ".hpp" || ext == ".h")
                files.emplace_back(f.path().filename().string(), read_file(f.path()));
        }
        std::sort(files.begin(), files.end());
        std::string got = like_gpp_files(d.path().filename().string(), files);
        if (got != read_file(d.path() / "output.expected"))
            throw test::Failure{"  output of " + d.path().string() + " differs from output.expected:\n" +
                                got};
    }
    CHECK(count > 0);
}

// ----- Class semantics -----------------------------------------------------------

TEST(order_of_construction_and_destruction) {
    CHECK_EQ(like_gpp("order", R"(#include <iostream>
        struct T { const char* n; T(const char* x) : n(x) { std::cout << "+" << n; } ~T() { std::cout << "-" << n; } };
        struct M { T a; T b; M() : b("b"), a("a") {} };   // declaration order counts
        struct B { T t; B() : t("B") {} ~B() { std::cout << "~B"; } };
        struct D : public B { T u; D() : u("D") {} ~D() { std::cout << "~D"; } };
        int main() { { M m; } std::cout << "|"; { D d; } std::cout << "\n"; })"),
             std::string("+a+b-b-a|+B+D~D-D~B-B\n"));
}

TEST(virtual_calls_in_constructor_and_destructor) {
    like_gpp("virtual_ctor", R"(#include <iostream>
        struct B { B() { who(); } virtual ~B() { who(); } virtual void who() { std::cout << "B "; } };
        struct D : public B { D() { who(); } ~D() { who(); } void who() override { std::cout << "D "; } };
        int main() { B* p = new D(); p->who(); delete p; std::cout << "\n"; })");
}

TEST(overriding_over_several_levels_and_base_call) {
    CHECK_EQ(like_gpp("levels", R"(#include <iostream>
        class A { public: virtual int f() const { return 1; } int g() const { return f() * 10; } };
        class B : public A { public: int f() const override { return 2; } };
        class C : public B { public: int f() const override { return B::f() + 100; } };
        int show(const A& a) { return a.g(); }
        int main() { C c; B b; A a; std::cout << show(a) << " " << show(b) << " " << show(c) << "\n"; })"),
             std::string("10 20 1020\n"));
}

TEST(array_new_and_delete) {
    like_gpp("array_new", R"(#include <iostream>
        struct P {
            int id;
            P() { id = counter++; std::cout << "P" << id << " "; }
            ~P() { std::cout << "~P" << id << " "; }
            static int counter;
        };
        int P::counter = 0;
        int main() {
            int n = 3;
            int* a = new int[n]();
            for (int i = 0; i < n; ++i) a[i] += i * 10;
            std::cout << a[0] + a[1] + a[2] << "\n";
            delete[] a;
            P* ps = new P[3];
            std::cout << ps[2].id << "\n";
            delete[] ps;
            P* none = nullptr;
            delete[] none;
            std::cout << "\n";
        })");
}

TEST(range_based_for) {
    like_gpp("range_for", R"(#include <iostream>
        struct Noisy {
            int v[3];
            Noisy() { v[0] = 1; v[1] = 2; v[2] = 3; std::cout << "make "; }
            ~Noisy() { std::cout << "gone "; }
            const int* begin() const { return v; }
            const int* end() const { return v + 3; }
        };
        Noisy make() { return Noisy(); }
        int main() {
            int a[] = {4, 5, 6};
            for (int& x : a) x = x * 2;
            for (auto x : a) std::cout << x << " ";
            for (const auto& x : make()) {      // the temporary lives as long as the loop
                if (x == 2) continue;
                std::cout << x << " ";
            }
            std::cout << "\n";
        })");
}

TEST(converting_constructors_and_explicit) {
    like_gpp("converting", R"(#include <iostream>
        struct Meters {
            double v;
            Meters(double x) : v(x) {}
        };
        struct Count {
            int n;
            explicit Count(int x) : n(x) {}
        };
        double twice(const Meters& m) { return 2 * m.v; }
        double add(Meters a, Meters b) { return a.v + b.v; }
        int count(Count c) { return c.n; }
        int count(long x) { return (int)x + 100; }   // `explicit`: not via Count(int)
        int main() {
            std::cout << twice(1.5) << " " << add(1, 2.5) << " " << count(3) << " " << count(Count(3)) << "\n";
        })");
}

TEST(overloading_on_const) {
    like_gpp("const_overload", R"(#include <iostream>
        class Box {
        public:
            int& get() { std::cout << "mutable "; return v_; }
            const int& get() const { std::cout << "const "; return v_; }
        private:
            int v_ = 1;
        };
        int main() {
            Box b;
            const Box& c = b;
            b.get() = 5;
            std::cout << c.get() << "\n";
        })");
}

TEST(raw_string_literals) {
    like_gpp("raw_strings", R"xx(#include <iostream>
        int main() {
            const char* a = R"(no \n escape, "quotes")";
            std::cout << a << "\n" << R"d(line 1
line 2 )" still)d" << "\n" << R"()" << "|\n";
        })xx");
}

TEST(slicing_and_copies) {
    like_gpp("slicing", R"(#include <iostream>
        struct B { int x = 1; virtual int who() const { return x; } };
        struct D : public B { int y = 2; int who() const override { return x + y * 10; } };
        int by_value(B b) { return b.who(); }
        int by_ref(const B& b) { return b.who(); }
        int main() { D d; B b = d; std::cout << by_value(d) << " " << by_ref(d) << " " << b.who() << "\n"; })");
}

TEST(temporary_objects_and_return) {
    like_gpp("temporary", R"(#include <iostream>
        struct T {
            int v;
            T(int x) : v(x) { std::cout << "+" << v; }
            T(const T& o) : v(o.v) { std::cout << "c" << v; }
            ~T() { std::cout << "-" << v; }
            T plus(const T& o) const { return T(v + o.v); }
        };
        T make(int x) { return T(x); }
        T named(int x) { T t(x); return t; }
        int main() {
            T a = make(1);
            std::cout << "|";
            T b = named(2);
            std::cout << "|" << a.plus(b).v << "|";
            const T& r = make(7);
            std::cout << r.v << "|\n";
        })");
}

TEST(assignment_with_and_without_own_operator) {
    like_gpp("assignment", R"(#include <iostream>
        struct I { int n = 0; I& operator=(const I& o) { n = o.n + 1; std::cout << "="; return *this; } };
        struct H { I i; int k = 5; };
        int main() { H a, b; b.k = 9; a = b; a = b = a; std::cout << a.i.n << " " << a.k << "\n"; })");
}

TEST(nested_objects_as_fields) {
    like_gpp("fields", R"(#include <iostream>
        class Engine { public: Engine(int hp) : hp_(hp) {} int hp() const { return hp_; } private: int hp_; };
        class Car {
        public:
            Car(const char* n, int hp) : name_(n), engine_(hp) {}
            void show() const { std::cout << name_ << " with " << engine_.hp() << " hp\n"; }
        private:
            const char* name_;
            Engine engine_;
        };
        int main() { Car a("Beetle", 34); a.show(); Car b = a; b.show(); })");
}

TEST(delete_through_base_pointer_without_virtual_destructor) {
    CHECK_EQ(like_gpp("nonvirtual", R"(#include <iostream>
        struct B { ~B() { std::cout << "~B\n"; } };
        struct D : public B { int x; };
        int main() { D* d = new D(); B* b = d; delete b; })"),
             std::string("~B\n"));
}

TEST(loops_with_objects_and_continue) {
    like_gpp("loops", R"(#include <iostream>
        struct T { int v; T(int x) : v(x) {} ~T() { std::cout << "~" << v << " "; } };
        int main() {
            for (int i = 0; i < 4; i++) { T t(i); if (i == 1) continue; if (i == 3) break; std::cout << "body" << i << " "; }
            int n = 0;
            while (T(n).v < 2) { n++; }
            std::cout << "\n";
        })");
}

// ----- Templates -----------------------------------------------------------------

TEST(template_inheritance_virtual_and_lazy) {
    like_gpp("template_mix", R"(#include <iostream>
        using namespace std;
        template <typename T> class Base {
        public:
            Base(T w) : value_(w) { cout << "Base(" << w << ") "; }
            virtual ~Base() { cout << "~Base "; }
            virtual T twice() const { return value_ + value_; }
            T value() const { return value_; }
        protected:
            T value_;
        };
        template <typename T> class Derived : public Base<T> {
        public:
            Derived(T w, T z) : Base<T>(w), extra_(z) {}
            ~Derived() { cout << "~Derived "; }
            T twice() const override { return Base<T>::twice() + extra_; }
        private:
            T extra_;
        };
        class Counter : public Base<int> { public: Counter() : Base<int>(100) {} int twice() const override { return -1; } };
        template <typename T> class Stack {
        public:
            Stack();
            ~Stack();
            void push(const T& x);
            T pop();
            bool empty() const { return n_ == 0; }
            void numbers_only() { data_[0] = data_[0] * 2; }
        private:
            T data_[8];
            int n_;
        };
        template <typename T> Stack<T>::Stack() : n_(0) {}
        template <typename T> Stack<T>::~Stack() { cout << "[~Stack " << n_ << "] "; }
        template <typename T> void Stack<T>::push(const T& x) { data_[n_++] = x; }
        template <typename T> T Stack<T>::pop() { return data_[--n_]; }
        struct Text { const char* s; Text(const char* x = "") : s(x) {} };
        template <typename T> T sum(Stack<T>& s) { T x = T(); while (!s.empty()) x = x + s.pop(); return x; }
        int main() {
            Base<int>* b = new Derived<int>(3, 4);
            cout << b->twice() << " " << b->value() << endl;
            delete b;
            Counter z;
            Base<int>& r = z;
            cout << r.twice() << endl;
            Stack<int> s;
            for (int i = 1; i <= 4; i++) s.push(i * i);
            s.numbers_only();
            cout << sum(s) << endl;
            Stack<Text> t;          // numbers_only() is never translated here
            t.push(Text("a"));
            cout << t.pop().s << endl;
        })");
}

TEST(template_deduction_and_overloading) {
    CHECK_EQ(like_gpp("deduction", R"(#include <iostream>
        template <typename T, int N> struct Array { T d[N]; };
        template <typename T, int N> int length(const Array<T, N>& f) { return N; }
        template <typename T> T power(T b, int e) { return e == 0 ? T(1) : b * power(b, e - 1); }
        template <typename T> void show(const T& x) { std::cout << "general:" << x << " "; }
        void show(int x) { std::cout << "int:" << x << " "; }
        template <typename T> T largest(T a, T b) { return a > b ? a : b; }
        int main() {
            Array<double, 7> f;
            std::cout << length(f) << " " << power(2, 10) << " " << power(1.5, 2) << " ";
            show(3); show(2.5); show('c'); show<int>(4);
            std::cout << largest<double>(1, 2.5) << "\n";
        })"),
             std::string("7 1024 2.25 int:3 general:2.5 general:c general:4 2.5\n"));
}

TEST(template_object_arrays_and_copies) {
    like_gpp("object_arrays", R"(#include <iostream>
        struct T {
            int v;
            T(int x = 0) : v(x) { std::cout << "+" << v; }
            T(const T& o) : v(o.v) { std::cout << "c" << v; }
            T& operator=(const T& o) { v = o.v; std::cout << "=" << v; return *this; }
            ~T() { std::cout << "-" << v; }
        };
        template <typename E, int N> struct Box { E e[N]; };
        int main() {
            { T a[3] = {T(1), T(2)}; std::cout << "|"; }
            std::cout << "\n";
            { Box<T, 2> b; b.e[0].v = 7; Box<T, 2> c = b; std::cout << "|"; c = b; std::cout << "|"; }
            std::cout << "\n";
            T x(4), y(5);
            T& g = x.v > y.v ? x : y;
            std::cout << g.v << "\n";
        })");
}

TEST(specializations_with_objects) {
    like_gpp("spec_objects", R"(#include <iostream>
        using namespace std;
        struct Trace { const char* n; Trace(const char* x) : n(x) { cout << "+" << n << " "; } ~Trace() { cout << "-" << n << " "; } };
        template <typename T> class Holder {
        public:
            Holder(T w) : s_("general"), w_(w) {}
            void show() const { cout << "value " << w_ << endl; }
        private:
            Trace s_;
            T w_;
        };
        template <typename T> class Holder<T*> {   // for pointers: show the target
        public:
            Holder(T* p) : s_("pointer"), p_(p) {}
            void show() const { cout << "points to " << *p_ << endl; }
        private:
            Trace s_;
            T* p_;
        };
        template <> class Holder<const char*> {
        public:
            Holder(const char* t) : t_(t) {}
            ~Holder();
            void show() const { cout << "Text " << t_ << endl; }
        private:
            const char* t_;
        };
        Holder<const char*>::~Holder() { cout << "~Text "; }
        template <typename T> struct Counter { static int n; void count_up() { n++; } };
        template <typename T> int Counter<T>::n = 0;
        template <> void Counter<double>::count_up() { n += 10; }
        int main() {
            int x = 7;
            {
                Holder<int> a(3);
                Holder<int*> b(&x);
                Holder<const char*> c("hello");
                a.show(); b.show(); c.show();
            }
            cout << endl;
            Counter<int> zi; Counter<double> zd;
            zi.count_up(); zi.count_up(); zd.count_up();
            cout << Counter<int>::n << " " << Counter<double>::n << endl;
        })");
}

TEST(compile_time_constants) {
    CHECK_EQ(like_gpp("constants", R"(#include <iostream>
        template <int N> struct PowerOfTwo { static const int value = 2 * PowerOfTwo<N - 1>::value; };
        template <> struct PowerOfTwo<0> { static const int value = 1; };
        template <int A, int B> struct Max { static const int value = A > B ? A : B; };
        template <typename T, int N> struct Array { T d[N]; int size() const { return N; } };
        const int BASE = 3;
        int main() {
            Array<int, PowerOfTwo<4>::value> f;
            Array<char, Max<BASE, 2 * BASE>::value + 1> g;
            int buffer[BASE * 2];
            buffer[5] = PowerOfTwo<10>::value;
            std::cout << f.size() << " " << g.size() << " " << buffer[5] << "\n";
        })"),
             std::string("16 7 1024\n"));
}

TEST(variadic_overloading_ordering_and_objects) {
    like_gpp("variadic2", R"(#include <iostream>
using namespace std;

struct Trace {
    int v;
    Trace(int x) : v(x) { cout << "+" << v << " "; }
    Trace(const Trace& o) : v(o.v) { cout << "c" << v << " "; }
    ~Trace() { cout << "-" << v << " "; }
};
ostream& operator<<(ostream& os, const Trace& s) { return os << "S" << s.v; }

template <typename T> void f(T x) { cout << "one "; }
template <typename T, typename... R> void f(T x, R... r) { cout << "many(" << sizeof...(R) << ") "; }

template <typename... Ts> struct List {};
template <typename... Ts> int length(const List<Ts...>& l) { return sizeof...(Ts); }

template <typename... Ts> struct Kind { static const char* name() { return "general"; } };
template <typename T, typename... R> struct Kind<T, R...> { static const char* name() { return "<T, R...>"; } };
template <typename... R> struct Kind<int, R...> { static const char* name() { return "<int, R...>"; } };
template <> struct Kind<> { static const char* name() { return "<>"; } };

template <typename... Ts> void show_all(const Ts&... xs) { ((cout << xs << " "), ...); cout << "| "; }
template <typename... Ts> bool any_of(Ts... xs) { return (xs || ...); }
template <typename... Ts> int product(Ts... xs) { return (1 * ... * xs); }

void act(int x) { cout << "act" << x << " "; }
template <typename... Ts> void for_each_arg(Ts... xs) { (act(xs), ...); }

template <typename T, typename... Ts> T first(T x, Ts... rest) { return x; }

int main() {
    f(1); f(1, 2); f(1, 'a', 2.5); cout << endl;
    cout << length(List<int, char, double>()) << " " << length(List<>()) << endl;
    cout << Kind<double, int>::name() << " " << Kind<int, double>::name() << " " << Kind<int>::name() << " " << Kind<>::name() << endl;
    {
        Trace a(1), b(2);
        show_all(a, b, 3);
        cout << endl;
    }
    cout << endl;
    cout << any_of() << any_of(false, true) << " " << product() << " " << product(2, 3, 4) << endl;
    for_each_arg(1, 2, 3); cout << endl;
    cout << first<int, double, char>(7, 1.5, 'c') << " " << first(Trace(9)) << endl;
}
)");
}

TEST(member_templates_inheritance_and_constructors) {
    like_gpp("member_templates2", R"(#include <iostream>
using namespace std;

struct Base {
    template <typename T> void show(T x) const { cout << "Base:" << x << " "; }
    template <typename T> T doubled(T x) const { return helper<T>(x) * 2; }
    template <typename T> T helper(T x) const { return x; }
};

struct Derived : public Base {
    void test() const { show(1); this->show('c'); cout << doubled(2.5) << " "; }
};

struct Hiding : public Base {
    void show(int x) const { cout << "Hiding:" << x << " "; }   // hides the Base template
};

class Value {
public:
    template <typename T> Value(T x);
    int get() const { return v_; }
private:
    int v_;
};
template <typename T> Value::Value(T x) : v_(static_cast<int>(x) * 10) {}

template <typename T>
class Wrapper {
public:
    Wrapper(T x) : x_(x) {}
    template <typename U> Wrapper(const Wrapper<U>& h);
    T get() const { return x_; }
    template <typename U> void set(U u) { x_ = static_cast<T>(u); }
private:
    T x_;
};
template <typename T>
template <typename U>
Wrapper<T>::Wrapper(const Wrapper<U>& h) : x_(static_cast<T>(h.get()) + 1) {}

struct Trace {
    int v;
    Trace(int x) : v(x) { cout << "+" << v << " "; }
    Trace(const Trace& o) : v(o.v) { cout << "c" << v << " "; }
    ~Trace() { cout << "-" << v << " "; }
    template <typename T> Trace(T a, T b) : v(static_cast<int>(a + b)) { cout << "T" << v << " "; }
};

int main() {
    Derived a;
    a.test();
    a.show(7);
    cout << endl;
    Hiding v;
    v.show(3);
    v.show(2.5);
    cout << endl;
    Value w1(4), w2(2.7);
    cout << w1.get() << " " << w2.get() << endl;
    Wrapper<double> hd(1.5);
    Wrapper<int> hi(hd);
    hi.set(9.9);
    cout << hi.get() << " " << Wrapper<double>(hi).get() << endl;
    {
        Trace s1(1.5, 2.5);
        Trace s2(3, 4);
        Trace s3 = s2;
    }
    cout << endl;
}
)");
}

// ----- Preprocessor ---------------------------------------------------------------

TEST(preprocessor_include_paths) {
    fs::path d = work_dir("include");
    fs::create_directories(d / "lib");
    write_file(d / "lib" / "math_utils.h", "#pragma once\n#define DOUBLE(x) (2 * (x))\ninline int three() { return 3; }\n");
    write_file(d / "main_header.h", "#ifndef MAIN_HEADER_H\n#define MAIN_HEADER_H\n#include <math_utils.h>\nint four() { return DOUBLE(2); }\n#endif\n");
    std::string src = "#include <iostream>\n#include \"main_header.h\"\n#include \"main_header.h\"\n#include <math_utils.h>\n"
                      "int main() { std::cout << three() + four() << \" \" << DOUBLE(1 + 1) << std::endl; }\n";
    write_file(d / "prog.cpp", src);
    cpp2c::CompileOptions o;
    o.file_name = (d / "prog.cpp").string();
    o.include_dirs.push_back((d / "lib").string());
    CHECK_EQ(stdout_of("include", src, o), std::string("7 4\n"));
    o.defines.emplace_back("EXTRA", "40");
    CHECK_EQ(stdout_of("define", "#include <iostream>\nint main() { std::cout << EXTRA + 2 << std::endl; }", o),
             std::string("42\n"));
}

TEST(nested_classes_defined_outside) {
    like_gpp("nested2", R"(#include <iostream>
using namespace std;
class A {
public:
    class B;
    struct Base {
        virtual int f() const { return 1; }
        virtual ~Base() {}
    };
    struct Derived : Base {
        int f() const override { return 2 + secret(); }
    };
    static int counter;
    static int get() { return counter; }
    A() : x_(7) {}
    int read(const B& b) const;
private:
    int x_;
    static int secret() { return 40; }
};
class A::B {
public:
    B(int v) : v_(v) { ++counter; }
    int sum(const A& a) const { return a.x_ + v_ + get(); }
    static B make(int v) { return B(v * 2); }
    int v_;
};
int A::counter = 0;
int A::read(const B& b) const { return b.v_ + x_; }
int main() {
    A a;
    A::B b(3);
    A::B c = A::B::make(5);
    A::B* p = new A::B(1);
    cout << b.sum(a) << " " << c.v_ << " " << a.read(*p) << " " << A::get() << endl;
    delete p;
    A::Derived d;
    const A::Base& r = d;
    cout << r.f() << endl;
    A::B tmp = A::B(9);
    cout << tmp.v_ << endl;
    return 0;
}
)");
}

TEST(deleted_copies_and_operator_bool) {
    like_gpp("deleted_bool", R"(#include <iostream>
        class Handle {
        public:
            explicit Handle(int id) : id_(id) {}
            Handle(const Handle&) = delete;
            Handle& operator=(const Handle&) = delete;
            explicit operator bool() const { return id_ > 0; }
            int id() const { return id_; }
        private:
            int id_;
        };
        class Owner : public Handle {
        public:
            Owner() : Handle(3) {}
        };
        void use(const Handle& h) { std::cout << (h ? "valid " : "invalid ") << h.id() << "\n"; }
        int main() {
            Handle a(5), b(0);
            Owner o;
            use(a);
            use(b);
            use(o);
            if (a && !b) std::cout << "a only\n";
            int n = 0;
            while (Handle(n - 2)) ++n;
            std::cout << n << "\n";
        })");
}

TEST(call_operator_and_reference_fields) {
    like_gpp("call_operator", R"__(#include <iostream>
#include <string>
struct Counter {
    int n = 0;
    int operator()(int step) { n += step; return n; }
    int operator()() const { return n; }
};
struct Adder {
    int base;
    int operator()(int x) const { return base + x; }
};
template <typename F>
int apply_twice(F f, int x) { return f(f(x)); }
struct Ref {
    int& target;
    const std::string& label;
    std::ostream& out;
    void bump() { ++target; out << label << " " << target << "\n"; }
};
class Holder {
public:
    Holder(int& r) : r_(r), add_{10} {}
    int run() { r_ += add_(1); return r_; }
private:
    int& r_;
    Adder add_;
};
struct Wrap { Adder a; };
void nothing() {}
void forward() { return nothing(); }
int main() {
    Counter c;
    c(2);
    c(3);
    std::cout << c() << "\n";
    Adder add{5};
    std::cout << add(1) << " " << apply_twice(add, 1) << " " << Adder{7}(1) << "\n";
    int v = 1;
    std::string name = "v";
    Ref r{v, name, std::cout};
    r.bump();
    r.bump();
    Ref r2 = r;
    r2.bump();
    std::cout << v << "\n";
    Holder h(v);
    std::cout << h.run() << " " << v << "\n";
    Wrap w{Adder{3}};
    std::cout << w.a(4) << "\n";
    forward();
}
)__");
}

TEST(small_strings_up_to_23_characters) {
    const char* src = R"(#include <iostream>
        #include <string>
        int main() {
            std::string s;
            for (int i = 0; i < 26; ++i) {
                s.push_back((char)('a' + i));
                std::cout << s.size() << ":" << s << "\n";
            }
            std::string t(23, 'x');
            std::string u = t + "y";
            std::string w = t;
            w.pop_back();
            w.resize(23, 'z');
            std::cout << t << " " << u.size() << " " << u.substr(1, 23) << " " << w << "\n";
        })";
    like_gpp("small_strings", src);
    // cpp2c's own capacities (libstdc++ keeps only 15 characters inside the object)
    std::string caps = stdout_of("small_string_capacity", R"(#include <iostream>
        #include <string>
        int main() {
            std::string a(23, 'a'), b(24, 'b'), e;
            std::cout << e.capacity() << " " << a.capacity() << " " << b.capacity() << "\n";
            a.push_back('!');
            std::cout << a.capacity() << " " << a.size() << "\n";
        })");
    CHECK_EQ(caps, std::string("23 23 24\n46 24\n"));
}

TEST(anonymous_unions) {
    like_gpp("unions", R"(#include <iostream>
        struct Pair { int lo, hi; };
        class Value {
        public:
            Value(long n) : is_pair_(false), n_(n) {}
            Value(int lo, int hi) : is_pair_(true), p_(Pair{lo, hi}) {}
            long sum() const { return is_pair_ ? p_.lo + p_.hi : n_; }
            void set(long n) { is_pair_ = false; n_ = n; }
        private:
            bool is_pair_;
            union {
                long n_;
                Pair p_;
                char raw_[8];
            };
        };
        int main() {
            Value a(40), b(1, 2);
            Value c = b;
            std::cout << a.sum() << " " << b.sum() << " " << c.sum() << "\n";
            c.set(7);
            b = c;
            std::cout << b.sum() << "\n";
        })");
}

TEST(mutable_lambda_without_parameter_list) {
    like_gpp("mutable_lambda", R"(#include <iostream>
        int main() {
            auto count = [n = 10] mutable { return n++; };
            count();
            std::cout << count() << "\n";
        })");
}

TEST(format_and_print) {
    like_gpp("format_print", R"(#include <format>
        #include <print>
        #include <string>
        int main() {
            std::string s = std::format("{1}{0}|{2:>6.1f}|{3:<4}|{4:^7}|{2}", "b", "a", 2.25, 'c', true);
            std::println("{} {}", s, s.size());
            std::print("{:#06x} {:o} {:e} {:G}\n", 255, 64, 1234.5, 1e-7);
            std::println("{:.0f} {:.1f} {} {} {}", 2.5, 0.05, 1e16, 123456789.0, -0.0);
            std::println("{:5}|{:<5}|{:+.2f}|{:x>4}", 42, -1, 3.14159, 7u);
        })");
}

TEST(format_user_types_through_ostream) {
    // cpp2c formats other types with their `operator<<` (std::format would need a `std::formatter`)
    std::string out = stdout_of("format_user_type", R"(#include <iostream>
        #include <format>
        struct P { int x, y; };
        std::ostream& operator<<(std::ostream& os, const P& p) { return os << p.x << ":" << p.y; }
        int main() { std::cout << std::format("[{}] [{:>6}]", P{1, 2}, P{3, 4}) << "\n"; })");
    CHECK_EQ(out, std::string("[1:2] [   3:4]\n"));
}

TEST(global_objects_constructed_before_main_and_destroyed_after) {
    like_gpp("global_objects", R"(#include <iostream>
        #include <string>
        struct Noisy {
            std::string name;
            Noisy(const char* n) : name(n) { std::cout << "ctor " << name << "\n"; }
            ~Noisy() { std::cout << "dtor " << name << "\n"; }
        };
        Noisy first("first");
        Noisy unused("unused");
        Noisy second("second");
        std::string greeting = "hello";
        int main() {
            std::cout << "main " << first.name << " " << greeting << "\n";
            if (greeting.size() > 3) return 0;   // the global objects are destroyed here as well
            std::cout << "not reached\n";
        })");
}

TEST(istream_parameters) {
    like_gpp("istream_param", R"(#include <iostream>
        #include <sstream>
        #include <string>
        int sum_all(std::istream& in) { int total = 0, x; while (in >> x) total += x; return total; }
        int main() {
            std::istringstream a("1 2 3 4"), b("10 x 20");
            std::string word;
            std::cout << sum_all(a) << " " << sum_all(b) << "\n";
            b.clear();
            b >> word;
            std::cout << word << "\n";
        })");
}

TEST(exceptions_in_constructors_and_new) {
    like_gpp("ctor_exceptions", R"(#include <iostream>
        #include <string>
        struct T {
            std::string n;
            T(const char* x) : n(x) { std::cout << "+" << n << " "; }
            ~T() { std::cout << "-" << n << " "; }
        };
        struct Fails { T a; T b; Fails(bool f) : a("a"), b("b") { T local("local"); if (f) throw 1; } };
        struct Derived : T { T m; Derived() : T("base"), m("m") { throw 2; } };
        T make(bool f) { T t("make"); if (f) throw 3; return t; }
        int main() {
            try { Fails x(true); } catch (int i) { std::cout << "caught " << i << "\n"; }
            try { Derived d; } catch (int i) { std::cout << "caught " << i << "\n"; }
            try { Fails* p = new Fails(true); delete p; } catch (int i) { std::cout << "caught " << i << "\n"; }
            try { T t = make(true); } catch (int i) { std::cout << "caught " << i << "\n"; }
            Fails ok(false);
            std::cout << "\n";
        })");
}

TEST(exceptions_catch_order_rethrow_and_values) {
    like_gpp("catch_order", R"(#include <iostream>
        #include <stdexcept>
        #include <string>
        struct Base { virtual ~Base() {} virtual const char* what() const { return "base"; } };
        struct Derived : Base { const char* what() const override { return "derived"; } };
        void f(int k) {
            if (k == 0) throw Derived();
            if (k == 1) throw std::string("text");
            if (k == 2) throw "literal";
            if (k == 3) throw std::length_error("too long");
            throw k;
        }
        int main() {
            for (int k = 0; k < 5; ++k) {
                try {
                    try {
                        f(k);
                    } catch (const Base& b) {
                        std::cout << "Base& " << b.what() << "\n";
                    } catch (std::string s) {
                        s += "!";
                        std::cout << "string " << s << "\n";
                        throw;
                    } catch (const char* p) {
                        std::cout << "char* " << p << "\n";
                    } catch (const std::logic_error& e) {
                        std::cout << "logic_error " << e.what() << "\n";
                    }
                } catch (const std::string& s) {
                    std::cout << "again " << s << "\n";
                } catch (...) {
                    std::cout << "something\n";
                }
            }
        })");
}

TEST(uncaught_exception_terminates_like_gpp) {
    std::string src = R"(#include <cstdio>
        #include <stdexcept>
        struct T { ~T() { std::puts("never destroyed"); } };
        int main() { T t; throw std::out_of_range("index 7"); })";
    fs::path d = work_dir("uncaught");
    write_file(d / "prog.c", cpp2c::compile(src));
    RunResult build = run(quote(cc()) + " -std=c11 -Wall -Wextra -Werror -o " + quote((d / "prog").string()) +
                          " " + quote((d / "prog.c").string()) + " -lm 2>&1");
    CHECK_EQ(build.out, std::string(""));
    RunResult r = run("(" + quote((d / "prog").string()) + ") 2>&1");
    CHECK(r.code != 0);  // abort
    CHECK_EQ(r.out, std::string("terminate called after throwing an instance of 'std::out_of_range'\n"
                                "  what():  index 7\n"));
}

TEST(namespaces_nested_aliases_and_using) {
    like_gpp("namespaces", R"cpp(#include <iostream>
#include <string>
#include <vector>

                                 namespace geo {
                                 const double scale = 2.0;
                                 int created = 0;

                                 struct Point {
                                     double x, y;
                                     Point(double x, double y) : x(x), y(y) { ++created; }
                                     double norm2() const { return x * x + y * y; }
                                 };

                                 double dot(const Point& a, const Point& b) {
                                     return a.x * b.x + a.y * b.y;
                                 }
                                 Point scaled(const Point& p) {
                                     return Point(p.x * scale, p.y * scale);
                                 }

                                 std::ostream& operator<<(std::ostream& os, const Point& p) {
                                     return os << "(" << p.x << ", " << p.y << ")";
                                 }

                                 template <typename T>
                                 T twice(T v) {
                                     return v + v;
                                 }

                                 template <typename T>
                                 class Box {
                                 public:
                                     explicit Box(T v) : v_(v) {}
                                     T get() const { return twice(v_); }

                                 private:
                                     T v_;
                                 };

                                 namespace detail {
                                 int helper(int x) {
                                     return x * 10;
                                 }
                                 }  // namespace detail

                                 int use_helper(int x) {
                                     return detail::helper(x) + 1;
                                 }
                                 }  // namespace geo

                                 namespace util::text {
                                 std::string shout(const std::string& s) {
                                     return s + "!";
                                 }
                                 }  // namespace util::text

                                 namespace geo {
                                 int more() {
                                     return use_helper(2) + created;
                                 }
                                 }  // namespace geo

                                 int helper(int x) {
                                     return x;
                                 }  // a different one

                                 namespace g = geo;

                                 int main() {
                                     geo::Point p(1, 2);
                                     geo::Point q = geo::scaled(p);
                                     std::cout << p << " " << q << " " << geo::dot(p, q) << " " << q.norm2() << "\n";
                                     std::cout << geo::twice(21) << " " << geo::Box<int>(4).get() << " "
                                               << geo::Box<std::string>("ab").get() << "\n";
                                     std::cout << geo::use_helper(3) << " " << helper(3) << " "
                                               << geo::detail::helper(1) << " " << g::more() << "\n";
                                     std::cout << util::text::shout("hi") << " " << geo::created << " " << g::scale << "\n";
                                     {
                                         using namespace geo;
                                         Point r(3, 4);
                                         std::cout << r.norm2() << " " << dot(r, r) << "\n";
                                     }
                                     using util::text::shout;
                                     std::cout << shout("done") << "\n";
                                 })cpp");
}

TEST(namespaces_out_of_line_members_inheritance_and_exceptions) {
    like_gpp("namespaces_members", R"cpp(#include <iostream>
#include <string>
#include <functional>
#include <stdexcept>

                                         namespace zoo {
                                         class Animal {
                                         public:
                                             explicit Animal(const std::string& n);
                                             virtual ~Animal() {}
                                             virtual std::string sound() const = 0;
                                             std::string name() const;
                                             static int count;
                                             struct Tag {
                                                 int id;
                                                 std::string label() const;
                                             };

                                         private:
                                             std::string name_;
                                         };

                                         std::string describe(const Animal& a);
                                         int answer();

                                         template <typename T>
                                         class Pair {
                                         public:
                                             Pair(T a, T b);
                                             T sum() const;

                                         private:
                                             T a_, b_;
                                         };
                                         }  // namespace zoo

                                         int zoo::Animal::count = 0;
                                         zoo::Animal::Animal(const std::string& n) : name_(n) {
                                             ++count;
                                         }
                                         std::string zoo::Animal::name() const {
                                             return name_;
                                         }
                                         std::string zoo::Animal::Tag::label() const {
                                             return "tag" + std::to_string(id);
                                         }
                                         int zoo::answer() {
                                             return 42;
                                         }

                                         namespace zoo {
                                         std::string describe(const Animal& a) {
                                             return a.name() + " says " + a.sound();
                                         }
                                         template <typename T>
                                         Pair<T>::Pair(T a, T b) : a_(a), b_(b) {}
                                         template <typename T>
                                         T Pair<T>::sum() const {
                                             return a_ + b_;
                                         }
                                         }  // namespace zoo

                                         namespace farm {
                                         class Cow : public zoo::Animal {
                                         public:
                                             Cow() : zoo::Animal("cow") {}
                                             std::string sound() const override { return "moo"; }
                                         };

                                         struct Error {
                                             int code;
                                         };

                                         using zoo::describe;

                                         int apply(const std::function<int(int)>& f) {
                                             return f(zoo::answer());
                                         }

                                         int run() {
                                             int base = 1;
                                             return apply([&](int x) { return x + base + zoo::Animal::count; });
                                         }

                                         Cow global_cow;
                                         }  // namespace farm

                                         using namespace farm;

                                         int main() {
                                             Cow c;
                                             std::cout << describe(c) << " " << zoo::Animal::count << "\n";
                                             zoo::Animal::Tag t{7};
                                             std::cout << t.label() << " " << zoo::Pair<int>(3, 4).sum() << " " << run() << "\n";
                                             std::cout << global_cow.name() << "\n";
                                             try {
                                                 throw farm::Error{5};
                                             } catch (const Error& e) {
                                                 std::cout << "caught " << e.code << "\n";
                                             }
                                             zoo::Animal* p = new Cow();
                                             std::cout << p->sound() << "\n";
                                             delete p;
                                         })cpp");
}

TEST(static_local_variables) {
    like_gpp("static_locals", R"cpp(#include <iostream>
#include <string>
#include <vector>

                                    struct Noisy {
                                        std::string name;
                                        Noisy(const char* n) : name(n) { std::cout << "ctor " << name << "\n"; }
                                        ~Noisy() { std::cout << "dtor " << name << "\n"; }
                                    };

                                    Noisy global("global");

                                    int counter() {
                                        static int n = 0;
                                        return ++n;
                                    }

                                    int fib_calls() {
                                        static int calls = counter() * 100;  // not a constant: initialized on
                                                                             // the first call
                                        return ++calls;
                                    }

                                    std::vector<std::string>& registry() {
                                        static std::vector<std::string> names;
                                        return names;
                                    }

                                    const Noisy& lazy(bool use) {
                                        if (!use) {
                                            static Noisy never("never");
                                            return never;
                                        }
                                        static Noisy once("once");
                                        return once;
                                    }

                                    template <typename T>
                                    int per_type() {
                                        static int k = 0;
                                        return ++k;
                                    }

                                    struct Widget {
                                        static Widget& instance() {
                                            static Widget w;
                                            return w;
                                        }
                                        int hits = 0;
                                    };

                                    int main() {
                                        std::cout << "main\n";
                                        counter();
                                        counter();
                                        std::cout << counter() << " " << fib_calls() << " " << fib_calls() << "\n";
                                        registry().push_back("a");
                                        registry().push_back("b");
                                        std::cout << registry().size() << "\n";
                                        std::cout << lazy(true).name << " " << lazy(true).name << "\n";
                                        std::cout << per_type<int>() << per_type<int>() << per_type<double>() << "\n";
                                        Widget::instance().hits++;
                                        Widget::instance().hits++;
                                        std::cout << Widget::instance().hits << "\n";
                                        static Noisy in_main("in_main");
                                        static const char* text = "text";
                                        static double table[3] = {1.5, 2.5, 3.5};
                                        std::cout << text << " " << table[1] << "\n";
                                        auto f = [] {
                                            static int calls = 0;
                                            return ++calls;
                                        };
                                        f();
                                        std::cout << f() << "\n";
                                        std::cout << "end\n";
                                    })cpp");
    like_gpp("static_locals_in_lambdas", R"cpp(#include <iostream>
                                               int f() {
                                                   static int n = 0;
                                                   auto a = [] { return ++n; };
                                                   auto b = [=] { return ++n; };
                                                   a();
                                                   b();
                                                   return n;
                                               }
                                               int main() {
                                                   std::cout << f() << f() << "\n";
                                               })cpp");
}

TEST(function_names_as_values_and_brace_arguments) {
    like_gpp("function_values", R"cpp(#include <functional>
#include <iostream>
#include <string>
                                      namespace util {
                                      int twice(int x) {
                                          return 2 * x;
                                      }
                                      std::string greet(const std::string& n) {
                                          return "hi " + n;
                                      }
                                      }  // namespace util
                                      void hello() {
                                          std::cout << "hello\n";
                                      }
                                      template <typename F>
                                      int apply(F f, int x) {
                                          return f(x);
                                      }
                                      int main() {
                                          std::function<int(int)> f = util::twice;
                                          std::function<std::string(const std::string&)> g = util::greet;
                                          std::function<void()> h = hello;
                                          h();
                                          std::cout << f(4) << " " << g("bob") << " " << apply(util::twice, 5) << "\n";
                                          std::function<void()> empty;
                                          try {
                                              empty();
                                          } catch (const std::bad_function_call& e) {
                                              std::cout << e.what() << "\n";
                                          }
                                      })cpp");
    like_gpp("brace_arguments", R"cpp(#include <iostream>
#include <string>
#include <vector>
                                      struct P {
                                          int x;
                                          std::string s;
                                      };
                                      struct Q {
                                          Q(int a, int b) : v(a * 10 + b) {}
                                          int v;
                                      };
                                      int sum(const std::vector<int>& v) {
                                          int s = 0;
                                          for (int x : v) s += x;
                                          return s;
                                      }
                                      int q(Q x) {
                                          return x.v;
                                      }
                                      int one(int x) {
                                          return x;
                                      }
                                      std::string both(const P& p, Q z) {
                                          return p.s + std::to_string(p.x + z.v);
                                      }
                                      int main() {
                                          std::vector<P> ps;
                                          ps.push_back({1, "one"});
                                          ps.push_back({2, "two"});
                                          std::cout << ps.size() << " " << ps[1].s << " " << sum({1, 2, 3, 4})
                                                    << " " << q({3, 4}) << " " << one({7}) << "\n";
                                          std::cout << both({5, "x"}, {1, 2}) << "\n";
                                      })cpp");
}

TEST(switch_and_goto) {
    like_gpp("switch_and_goto", R"cpp(#include <iostream>
#include <string>

                                      struct Noisy {
                                          int id;
                                          Noisy(int i) : id(i) { std::cout << "make " << id << "\n"; }
                                          ~Noisy() { std::cout << "drop " << id << "\n"; }
                                      };

                                      const char* name(int d) {
                                          switch (d) {
                                              case 0: return "zero";
                                              case 1:
                                              case 2: return "small";
                                              case 10 + 5: return "fifteen";
                                              default: return "other";
                                          }
                                      }

                                      int classify(char c) {
                                          int r = 0;
                                          switch (c) {
                                              case 'a': r = 1; break;
                                              case 'b': {
                                                  Noisy n(2);
                                                  r = 2;
                                                  break;
                                              }
                                              case 'c': r = 3;  // falls through
                                              case 'd': r += 10; break;
                                          }
                                          return r;
                                      }

                                      int main() {
                                          constexpr int K = 2;
                                          int vals[] = {0, 1, 2, 15, 7};
                                          for (int i : vals) std::cout << name(i) << "\n";
                                          std::cout << classify('a') << classify('b') << classify('c') << classify('d') << classify('z') << "\n";
                                          for (int i = 0; i < 5; ++i) {
                                              switch (i % 3) {
                                                  case K: continue;
                                                  case 0: std::cout << "zero "; break;
                                                  default: std::cout << "one ";
                                              }
                                              std::cout << i << "\n";
                                          }
                                          switch (int v = 3 * K; v) {
                                              case 6: std::cout << "six\n"; break;
                                          }
                                          // goto out of nested loops, with objects to destroy
                                          for (int i = 0; i < 3; ++i) {
                                              Noisy a(i);
                                              for (int j = 0; j < 3; ++j) {
                                                  Noisy b(10 + j);
                                                  if (i == 1 && j == 1) goto done;
                                              }
                                          }
                                      done:
                                          std::cout << "done\n";
                                          int n = 0;
                                      again: {
                                          Noisy t(100 + n);
                                          ++n;
                                          if (n < 3) goto again;
                                      }
                                          std::string s = "x";
                                          switch (s.size()) {
                                              case 1: std::cout << "one char\n"; break;
                                          }
                                          return 0;
                                      }
    )cpp");
}

TEST(keywords) {
    like_gpp("keywords", R"cpp(#include <iostream>

                               extern "C" {
                               int add_c(int a, int b) {
                                   return a + b;
                               }
                               }
                               extern "C" int twice(int x);
                               int twice(int x) {
                                   return 2 * x;
                               }

                               extern int counter;
                               int counter = 3;
                               constexpr int N = 4;
                               volatile int flag = 0;

                               class Base {
                               public:
                                   virtual ~Base() = default;
                                   virtual int id() const { return 1; }
                                   virtual int other() const { return 10; }
                               };

                               class Mid : public Base {
                               public:
                                   int id() const override final { return 2; }
                               };

                               class Leaf final : public Mid {
                               public:
                                   int other() const override { return 30; }
                               };

                               class Cache {
                               public:
                                   int get() const {
                                       ++hits;
                                       return value;
                                   }
                                   int hits_so_far() const { return hits; }

                               private:
                                   int value = 7;
                                   mutable int hits = 0;
                               };

                               constexpr int square(int x) {
                                   return x * x;
                               }

                               int main() {
                                   register int r = 5;
                                   constexpr int M = N + 2;
                                   int arr[M] = {};
                                   volatile int v = 3;
                                   v = v + 1;
                                   extern int counter;
                                   std::cout << add_c(1, 2) << " " << twice(4) << " " << counter << " " << r << " " << v << "\n";
                                   std::cout << arr[0] << " " << square(5) << " " << flag << "\n";
                                   Leaf l;
                                   const Base& b = l;
                                   std::cout << b.id() << " " << b.other() << "\n";
                                   const Cache c;
                                   c.get();
                                   c.get();
                                   std::cout << c.hits_so_far() << "\n";
                                   if constexpr (N > 3) {
                                       std::cout << "big\n";
                                   } else {
                                       std::cout << "small\n";
                                   }
                                   return 0;
                               }
    )cpp");
}

TEST(casts) {
    like_gpp("casts", R"cpp(#include <iostream>
#include <typeinfo>

                            class Shape {
                            public:
                                virtual ~Shape() {}
                                virtual const char* name() const { return "shape"; }
                            };
                            class Circle : public Shape {
                            public:
                                const char* name() const override { return "circle"; }
                                int r = 3;
                            };
                            class Square : public Shape {
                            public:
                                int side = 4;
                            };
                            class BigCircle : public Circle {};

                            void show(Shape* s) {
                                if (Circle* c = dynamic_cast<Circle*>(s))
                                    std::cout << "circle r=" << c->r << "\n";
                                else if (auto* q = dynamic_cast<Square*>(s))
                                    std::cout << "square side=" << q->side << "\n";
                                else
                                    std::cout << "unknown\n";
                            }

                            int main() {
                                Circle c;
                                Square q;
                                BigCircle bc;
                                Shape s;
                                show(&c);
                                show(&q);
                                show(&bc);
                                show(&s);
                                show(nullptr);
                                const int k = 5;
                                int* pk = const_cast<int*>(&k);
                                std::cout << *pk << "\n";
                                int x = 0x01020304;
                                unsigned char* bytes = reinterpret_cast<unsigned char*>(&x);
                                std::cout << int(bytes[0]) << "\n";
                                long addr = reinterpret_cast<long>(&x);
                                int* back = reinterpret_cast<int*>(addr);
                                std::cout << *back << "\n";
                                Shape& sr = bc;
                                Circle& cr = dynamic_cast<Circle&>(sr);
                                std::cout << cr.r << "\n";
                                const Shape& csr = c;
                                std::cout << dynamic_cast<const Circle&>(csr).name() << "\n";
                                Circle& down = static_cast<Circle&>(sr);
                                std::cout << down.name() << "\n";
                                try {
                                    Square& bad = dynamic_cast<Square&>(sr);
                                    std::cout << bad.side << "\n";
                                } catch (const std::bad_cast& e) {
                                    std::cout << "caught " << e.what() << "\n";
                                }
                                int y = 7;
                                const int& cy = y;
                                const_cast<int&>(cy) = 9;
                                std::cout << y << "\n";
                                return 0;
                            }
    )cpp");
}

TEST(unions_and_mutable) {
    like_gpp("unions_and_mutable", R"cpp(#include <iostream>
                                         struct A {
                                             mutable int x = 0;
                                             void f() const { x = x + 1; }
                                         };
                                         union U {
                                             int i;
                                             float f;
                                         };
                                         int main() {
                                             const A a;
                                             a.f();
                                             a.f();
                                             U u;
                                             u.i = 5;
                                             std::cout << a.x << " " << u.i << "\n";
                                             U w = {7};
                                             std::cout << w.i << "\n";
                                         }
    )cpp");
}

TEST(aliases_and_sizeof) {
    like_gpp("aliases_and_sizeof", R"cpp(#include <iostream>
                                         typedef unsigned long ulong;
                                         using IntPtr = int*;
                                         struct P {
                                             int x;
                                             double y;
                                         };
                                         typedef P Point;
                                         template <typename T>
                                         struct Box {
                                             T v;
                                         };
                                         template <typename T>
                                         using B = Box<T>;
                                         int main() {
                                             ulong n = 5;
                                             int a = 3;
                                             IntPtr p = &a;
                                             Point q{1, 2.5};
                                             B<int> b{7};
                                             int arr[4];
                                             std::cout << n << " " << *p << " " << q.y << " " << b.v << " "
                                                       << sizeof(arr) / sizeof(arr[0]) << " " << sizeof(P)
                                                       << " " << sizeof(int) << "\n";
                                         }
    )cpp");
}

TEST(enums) {
    like_gpp("enums", R"cpp(#include <iostream>

                            enum Color { Red, Green = 5, Blue };
                            enum class Dir : unsigned char { Up = 1, Down, Left = 10, Right };
                            enum Big { Small = 1, Huge = 3000000000 };

                            namespace gfx {
                            enum class Mode { Fill, Line };
                            enum Layer { Back, Front };
                            }  // namespace gfx

                            class Shape {
                            public:
                                enum Kind { Circle, Square };
                                enum class Size { S = 1, M, L };
                                Shape(Kind k) : kind(k) {}
                                Kind kind;
                                Size size = Size::M;
                                const char* name() const { return kind == Circle ? "circle" : "square"; }
                                bool big() const { return size == Size::L; }
                            };

                            const char* dir_name(Dir d) {
                                switch (d) {
                                    case Dir::Up: return "up";
                                    case Dir::Down: return "down";
                                    case Dir::Left: return "left";
                                    default: return "right";
                                }
                            }

                            std::ostream& operator<<(std::ostream& os, gfx::Mode m) {
                                return os << (m == gfx::Mode::Fill ? "fill" : "line");
                            }

                            void f(int) {
                                std::cout << "f(int)\n";
                            }
                            void f(Color) {
                                std::cout << "f(Color)\n";
                            }
                            void g(long) {
                                std::cout << "g(long)\n";
                            }

                            template <typename T>
                            T twice(T x) {
                                return x;
                            }

                            int arr[Blue];

                            int main() {
                                Color c = Blue;
                                std::cout << Red << " " << Green << " " << c << " " << c + 1 << " " << (c > Green) << "\n";
                                Dir d = Dir::Down;
                                std::cout << dir_name(d) << " " << dir_name(Dir::Right) << " " << static_cast<int>(d) << "\n";
                                std::cout << sizeof(Dir) << " " << sizeof(Color) << " " << sizeof(Big) << " " << Huge << "\n";
                                Shape s(Shape::Square);
                                std::cout << s.name() << " " << Shape::Circle << " " << s.big() << " "
                                          << static_cast<int>(Shape::Size::L) << "\n";
                                std::cout << gfx::Mode::Line << " " << gfx::Front << "\n";
                                f(Red);
                                f(1);
                                g(Red);
                                Color e = static_cast<Color>(1);
                                std::cout << e << " " << (e == Red) << " " << sizeof(arr) / sizeof(arr[0]) << "\n";
                                std::cout << twice(Green) << "\n";
                                int x = Blue;
                                x += Green;
                                std::cout << x << "\n";
                                switch (c) {
                                    case Red: std::cout << "red\n"; break;
                                    case Blue: std::cout << "blue\n"; break;
                                    default: break;
                                }
                                Dir dirs[] = {Dir::Up, Dir::Left};
                                for (Dir v : dirs) std::cout << dir_name(v) << "\n";
                                return 0;
                            }
    )cpp");
}

TEST(enum_operators_and_templates) {
    like_gpp("enum_operators_and_templates", R"cpp(#include <iostream>
#include <vector>
                                                   enum Flags { None = 0, Read = 1, Write = 2, Exec = 4 };
                                                   inline Flags operator|(Flags a, Flags b) {
                                                       return static_cast<Flags>(static_cast<int>(a) | static_cast<int>(b));
                                                   }
                                                   enum class Level { Low, High };
                                                   struct Item {
                                                       const char* name;
                                                       Level level;
                                                   };
                                                   namespace net {
                                                   enum Proto { Tcp = 6, Udp = 17 };
                                                   }
                                                   using namespace net;
                                                   int pick(Level l = Level::High) {
                                                       return l == Level::High ? 2 : 1;
                                                   }
                                                   template <Level L>
                                                   int level_value() {
                                                       return L == Level::Low ? 10 : 20;
                                                   }
                                                   int main() {
                                                       Flags f = Read | Write;
                                                       std::cout << f << " " << (f & Write) << " " << ((f & Exec) != 0) << "\n";
                                                       Item it{"x", Level::Low};
                                                       std::cout << it.name << " " << (it.level == Level::Low)
                                                                 << " " << pick() << " " << pick(Level::Low)
                                                                 << "\n";
                                                       std::cout << Tcp << " " << net::Udp << "\n";
                                                       std::vector<Level> v;
                                                       v.push_back(Level::High);
                                                       v.push_back(Level::Low);
                                                       for (Level l : v) std::cout << static_cast<int>(l);
                                                       std::cout << "\n" << level_value<Level::Low>() << " " << level_value<Level::High>() << "\n";
                                                       Level l2 = v[0];
                                                       l2 = Level::Low;
                                                       std::cout << (l2 < Level::High) << "\n";
                                                   }
    )cpp");
}

TEST(own_test_framework_header) {
    // tests/test.hpp: namespaces, a static local registry, functions registered as callbacks
    std::string out = like_gpp("uses_test_hpp", R"(#include "test.hpp"
        int add(int a, int b) { return a + b; }
        TEST(addition) { CHECK(add(1, 2) == 3); CHECK_EQ(add(2, 2), 4); }
        TEST(strings) { std::string s = "ab"; CHECK_EQ(s + "c", std::string("abc")); }
        TEST_MAIN)",
                               std::string(CPP2C_SOURCE_DIR) + "/tests");
    CHECK_EQ(out, std::string("ok     addition\nok     strings\n\n2 of 2 tests passed\n"));
}

TEST_MAIN

// ----- decltype, concepts and requires ---------------------------------------------

TEST(decltype_types) {
    like_gpp("decltype", R"cpp(#include <iostream>
#include <string>
#include <vector>

                               template <typename A, typename B>
                               auto add(A a, B b) -> decltype(a + b) {
                                   return a + b;
                               }

                               struct P {
                                   int x;
                                   double y;
                               };

                               int main() {
                                   int i = 3;
                                   int& r = i;
                                   decltype(i) j = 4;
                                   decltype(r) k = i;  // int&
                                   k = 10;
                                   decltype((j)) m = j;  // int&
                                   m = 7;
                                   std::cout << i << " " << j << "\n";
                                   auto s = add(1, 2.5);
                                   std::cout << s << " " << sizeof(decltype(add(1, 2))) << "\n";
                                   std::vector<decltype(i)> v{1, 2, 3};
                                   P p{1, 2.5};
                                   decltype(p.y) d = p.y * 2;
                                   std::cout << v.size() << " " << d << "\n";
                                   std::string str = "hi";
                                   decltype(str) t = str + "!";
                                   std::cout << t << "\n";
                                   return 0;
                               }
    )cpp");
}

TEST(concepts) {
    like_gpp("concepts", R"cpp(#include <concepts>
#include <iostream>
#include <string>
#include <vector>

                               template <typename T>
                               concept Number = std::integral<T> || std::floating_point<T>;

                               template <typename T>
                               concept HasSize = requires(const T& t) {
                                   { t.size() } -> std::convertible_to<size_t>;
                               };

                               template <typename T>
                               concept Printable = requires(std::ostream& os, const T& t) { os << t; };

                               template <Number T>
                               T twice(T x) {
                                   return x + x;
                               }

                               template <typename T>
                                   requires HasSize<T>
                               size_t count(const T& c) {
                                   return c.size();
                               }

                               // overloads chosen by their constraints
                               template <typename T>
                               std::string kind(const T&) {
                                   return "something";
                               }
                               template <std::integral T>
                               std::string kind(const T&) {
                                   return "integral";
                               }
                               template <std::signed_integral T>
                               std::string kind(const T&) {
                                   return "signed integral";
                               }
                               template <std::floating_point T>
                               std::string kind(const T&) {
                                   return "floating point";
                               }

                               // abbreviated function templates
                               void show(const Printable auto& x) {
                                   std::cout << "[" << x << "]\n";
                               }
                               auto sum(Number auto a, Number auto b) {
                                   return a + b;
                               }

                               template <typename T>
                               void describe(const T& x) {
                                   if constexpr (HasSize<T>)
                                       std::cout << "size " << x.size() << "\n";
                                   else
                                       std::cout << "no size\n";
                               }

                               template <typename T>
                               T clamp_to(T v, T lo, T hi)
                                   requires std::totally_ordered<T>
                               {
                                   return v < lo ? lo : (hi < v ? hi : v);
                               }

                               template <Number T>
                               class Acc {
                               public:
                                   void add(T v) { total_ += v; }
                                   T total() const { return total_; }

                               private:
                                   T total_{};
                               };

                               struct Point {
                                   int x, y;
                               };

                               int main() {
                                   std::cout << twice(21) << " " << twice(1.25) << "\n";
                                   std::vector<int> v{1, 2, 3};
                                   std::string s = "hello";
                                   std::cout << count(v) << " " << count(s) << "\n";
                                   std::cout << kind(1u) << ", " << kind(-1) << ", " << kind(2.0) << ", " << kind(s) << "\n";
                                   show(42);
                                   show(std::string("text"));
                                   std::cout << sum(1, 2.5) << "\n";
                                   describe(v);
                                   describe(Point{1, 2});
                                   std::cout << clamp_to(15, 0, 10) << " " << clamp_to(-3, 0, 10) << "\n";
                                   Acc<double> a;
                                   a.add(1.5);
                                   a.add(2);
                                   std::cout << a.total() << "\n";
                                   std::cout << Number<int> << " " << Number<std::string> << " "
                                             << HasSize<Point> << " " << std::same_as<int, int> << " "
                                             << std::derived_from<int, int> << "\n";
                                   constexpr bool ok = requires { twice(1); };
                                   std::cout << ok << "\n";
                                   return 0;
                               }
    )cpp");
}

TEST(concepts_members_and_packs) {
    like_gpp("concepts2", R"cpp(#include <concepts>
#include <iostream>
#include <string>

                                template <typename F>
                                    requires std::invocable<F, int>
                                int apply(F f, int x) {
                                    return f(x);
                                }

                                template <typename F, typename... Args>
                                    requires std::invocable<F, Args...>
                                void call(F f, Args... args) {
                                    f(args...);
                                }

                                class Box {
                                public:
                                    template <std::integral T>
                                    explicit Box(T v) : s_("int " + std::to_string(v)) {}
                                    template <std::floating_point T>
                                    explicit Box(T v) : s_("double") {
                                        (void)v;
                                    }

                                    template <typename T>
                                        requires std::convertible_to<T, std::string>
                                    void set(const T& t) {
                                        s_ = t;
                                    }

                                    template <std::integral T>
                                    void set(T v) {
                                        s_ = "n=" + std::to_string(v);
                                    }

                                    const std::string& str() const { return s_; }

                                private:
                                    std::string s_;
                                };

                                template <typename T>
                                struct Wrapper {
                                    T v;
                                    template <typename U>
                                        requires std::same_as<T, U>
                                    bool same(const U& u) const {
                                        return v == u;
                                    }
                                };

                                template <typename T>
                                concept Shape = requires(const T& s) {
                                    { s.area() } -> std::floating_point;
                                    s.name();
                                };

                                struct Sq {
                                    double a;
                                    double area() const { return a * a; }
                                    std::string name() const { return "square"; }
                                };

                                void print(const Shape auto& s) {
                                    std::cout << s.name() << " " << s.area() << "\n";
                                }

                                int main() {
                                    std::cout << apply([](int v) { return v * 3; }, 5) << "\n";
                                    call([](int a, double b) { std::cout << a + b << "\n"; }, 1, 2.5);
                                    Box b1(7), b2(2.5);
                                    std::cout << b1.str() << " " << b2.str() << "\n";
                                    b1.set("text");
                                    std::cout << b1.str() << "\n";
                                    b1.set(5);
                                    std::cout << b1.str() << "\n";
                                    Wrapper<int> w{3};
                                    std::cout << w.same(3) << w.same(4) << "\n";
                                    print(Sq{2});
                                    std::cout << Shape<Sq> << Shape<int> << "\n";
                                    return 0;
                                }
    )cpp");
}

TEST(constrained_packs_and_lambdas) {
    like_gpp(
        "concepts4",
        R"cpp(#include <concepts>
#include <iostream>
#include <string>

              // constrained parameter packs
              template <std::integral... Ts>
              int sum_ints(Ts... xs) {
                  return (0 + ... + xs);
              }

              template <typename... Ts>
              std::string sum_ints(Ts...) {
                  return "not all integral";
              }

              template <std::convertible_to<double>... Ts>
              double avg(Ts... xs) {
                  return (0.0 + ... + xs) / sizeof...(xs);
              }

              void print_all(const std::integral auto&... xs) {
                  ((std::cout << xs << ' '), ...);
                  std::cout << "\n";
              }

              template <typename T>
              concept Small = sizeof(T) <= 4;

              template <typename... Ts>
                  requires(Small<Ts> && ...)
              int count_small(Ts...) {
                  return sizeof...(Ts);
              }

              int main() {
                  std::cout << sum_ints(1, 2, 3) << " " << sum_ints(1, 2.5) << " " << sum_ints() << "\n";
                  std::cout << avg(1, 2.5f, 3L) << "\n";
                  print_all(1, 2L, 'c');
                  std::cout << count_small(1, 'a', 2.5f) << "\n";

                  // constraints in lambdas
                  auto twice = [](std::integral auto x) { return x * 2; };
                  auto len = []<class T>(const T& c)
                      requires requires { c.size(); }
                  { return c.size(); };
                  auto pick = []<std::floating_point T>(T a, T b) { return a < b ? a : b; };
                  auto kind = [](auto x) {
                      if constexpr (std::integral<decltype(x)>)
                          return "integral";
                      else
                          return "other";
                  };
                  auto all = [](std::integral auto... xs) { return (0 + ... + xs); };
                  auto head = []<class T>(T x)
                      requires Small<T>
                  { return x; };
                  std::cout << twice(21) << " " << len(std::string("hello")) << " " << pick(2.5, 1.5) << "\n";
                  std::cout << kind(1) << " " << kind(std::string("s")) << " " << all(1, 2, 3) << " " << head(7) << "\n";
                  std::cout
                      << std::invocable<
                             decltype(twice),
                             int> << std::invocable<decltype(twice), double> << std::invocable<decltype(pick), int, int> << std::invocable<decltype(pick), float, float> << "\n";
                  return 0;
              }
        )cpp");
}

TEST(concepts_member_types) {
    like_gpp("concepts3", R"cpp(#include <concepts>
#include <iostream>

                                template <typename T>
                                concept Container = requires(T c) {
                                    typename T::value_type;
                                    { c.size() } -> std::convertible_to<int>;
                                };

                                template <typename T>
                                class Bag {
                                public:
                                    using value_type = T;
                                    struct Node {
                                        T v;
                                    };
                                    int size() const { return 2; }
                                    T first() const { return T{}; }
                                };

                                struct Plain {
                                    using value_type = double;
                                    int size() const { return 1; }
                                };

                                template <Container C>
                                typename C::value_type zero(const C&) {
                                    return typename C::value_type{};
                                }

                                template <typename T>
                                typename T::Node make(int v) {
                                    return typename T::Node{v};
                                }

                                int main() {
                                    std::cout << Container<Bag<int>> << Container<Plain> << Container<int> << "\n";
                                    Bag<int> b;
                                    std::cout << zero(b) << " " << zero(Plain{}) + 0.5 << "\n";
                                    std::cout << make<Bag<int>>(5).v << "\n";
                                    return 0;
                                }
    )cpp");
}

// ----- Several source files ------------------------------------------------------

// Headers included by several files are translated once; `static` names, `const` globals
// and anonymous namespaces of different files do not collide.
TEST(type_traits) {
    like_gpp("type_traits",
             R"cpp(#include <iostream>
#include <string>
#include <type_traits>
#include <vector>

                   struct Base {
                       virtual ~Base() = default;
                       virtual void f() = 0;
                   };
                   struct Derived : Base {
                       void f() override {}
                   };
                   enum class Color : unsigned char { Red, Green };

                   template <typename T>
                   std::string describe() {
                       if constexpr (std::is_integral_v<T>)
                           return "integral";
                       else if constexpr (std::is_floating_point<T>::value)
                           return "floating";
                       else if constexpr (std::is_pointer_v<T>)
                           return "pointer";
                       else if constexpr (std::is_class_v<T>)
                           return "class";
                       else
                           return "other";
                   }

                   // SFINAE with enable_if
                   template <typename T, std::enable_if_t<std::is_integral_v<T>, int> = 0>
                   std::string kind(T) {
                       return "int-like";
                   }
                   template <typename T, std::enable_if_t<!std::is_integral_v<T>, int> = 0>
                   std::string kind(T) {
                       return "not int";
                   }

                   template <typename T>
                   std::enable_if_t<std::is_arithmetic_v<T>, T> doubled(T x) {
                       return x * 2;
                   }

                   template <typename T>
                   void show_size(const T& x) {
                       using V = std::remove_cvref_t<T>;
                       std::cout << sizeof(V) << " " << std::is_same_v<V, int> << "\n";
                       (void)x;
                   }

                   int main() {
                       std::cout << std::boolalpha;
                       std::cout << std::is_same_v<int, int> << " " << std::is_same<int, long>::value << "\n";
                       std::cout << describe<int>() << " " << describe<double>() << " " << describe<char*>()
                                 << " " << describe<std::string>() << " " << describe<void>() << "\n";
                       std::cout << std::is_base_of_v<Base, Derived> << " "
                                 << std::is_base_of_v<Derived, Base> << " "
                                 << std::is_polymorphic_v<Base> << " " << std::is_abstract_v<Base> << " "
                                 << std::is_abstract_v<Derived> << "\n";
                       std::cout << std::is_convertible_v<int, double> << " "
                                 << std::is_convertible_v<std::string, int> << " "
                                 << std::is_convertible_v<Derived*, Base*> << "\n";
                       std::cout << std::is_same_v<std::remove_reference_t<int&>, int> << " "
                                 << std::is_same_v<std::add_pointer_t<int>, int*> << " "
                                 << std::is_same_v<std::decay_t<int[3]>, int*> << " "
                                 << std::is_same_v<std::make_unsigned_t<int>, unsigned> << " "
                                 << std::is_same_v<std::underlying_type_t<Color>, unsigned char> << " "
                                 << std::is_same_v<std::common_type_t<int, double>, double> << " "
                                 << std::is_same_v<std::conditional_t<true, int, double>, int> << " "
                                 << std::is_same_v<std::conditional_t<(sizeof(int) > 8), int, double>,
                                                   double> << "\n";
                       std::cout
                           << std::
                                  is_signed_v<
                                      int> << std::is_unsigned_v<unsigned> << std::is_enum_v<Color> << std::is_reference_v<int&> << std::is_lvalue_reference_v<int&&> << std::is_rvalue_reference_v<int&&> << std::is_void_v<void> << std::is_array_v<int[2]> << std::is_default_constructible_v<std::string> << "\n";
                       std::cout << kind(3) << " " << kind(2.5) << " " << doubled(21) << " " << doubled(1.5) << "\n";
                       typename std::remove_reference<int&>::type n = 5;
                       std::cout << n << " " << std::true_type::value << " " << std::bool_constant<(1 > 2)>::value << "\n";
                       show_size(42);
                       std::vector<std::decay_t<const int&>> v{1, 2};
                       std::cout << v.size() << " " << std::noboolalpha << std::is_same_v<int, int> << "\n";
                       return 0;
                   }
             )cpp");
}

TEST(boolalpha) {
    like_gpp("boolalpha", R"cpp(#include <iostream>
#include <sstream>
#include <string>

                                int main() {
                                    bool t = true, f = false;
                                    std::cout << t << f << "\n";
                                    std::cout << std::boolalpha << t << " " << f << " " << (1 < 2) << "\n";
                                    std::cout << std::noboolalpha << t << "\n" << std::boolalpha;
                                    std::ostringstream os;
                                    os << std::boolalpha << (2 > 3) << ' ' << !f;
                                    std::cout << os.str() << "\n";
                                    os.str("");
                                    os << t;
                                    std::cout << os.str() << " " << 42 << " " << 'c' << "\n";
                                    {
                                        std::ostringstream other;
                                        other << t;
                                        std::cout << other.str() << "\n";
                                    }
                                    return 0;
                                }
    )cpp");
}

TEST(traits_in_lambdas) {
    like_gpp("traits_lambda", R"cpp(#include <concepts>
#include <iostream>
#include <string>
#include <type_traits>
                                    int main() {
                                        auto kind = [](const auto& x) {
                                            if constexpr (std::integral<std::remove_cvref_t<decltype(x)>>)
                                                return "integral";
                                            else
                                                return "other";
                                        };
                                        std::cout << std::boolalpha << kind(1) << " "
                                                  << kind(std::string("s")) << " "
                                                  << std::is_same_v<decltype(kind(1)), const char*> << "\n";
                                    }
    )cpp");
}

TEST(static_assert) {
    like_gpp("static_assert", R"cpp(#include <cstdint>
#include <iostream>
#include <type_traits>

                                    static_assert(sizeof(int) == 4, "int has 32 bits");
                                    static_assert(std::is_integral_v<long>);

                                    namespace geo {
                                    constexpr int dims = 3;
                                    static_assert(dims > 1 && dims < 4, "two or three dimensions");
                                    }  // namespace geo

                                    static_assert(sizeof(long long) == 8);

                                    struct Point {
                                        int x, y;
                                        static constexpr int size = 2;
                                        static_assert(size == 2, "a point has two coordinates");
                                    };
                                    static_assert(sizeof(Point) == 2 * sizeof(int));

                                    template <typename T, int N>
                                    struct Buffer {
                                        static_assert(N > 0, "a buffer needs room");
                                        static_assert(std::is_arithmetic_v<T>, "numbers only");
                                        T data[N];
                                        int size() const { return N; }
                                    };

                                    template <typename T>
                                    T half(T x) {
                                        static_assert(std::is_floating_point_v<T>,
                                                      "half needs a floating "
                                                      "point type");
                                        return x / 2;
                                    }

                                    int main() {
                                        static_assert(geo::dims == 3);
                                        int local = 7;
                                        static_assert(sizeof(local) == sizeof(int), "locals have a size");
                                        Buffer<double, 4> b{};
                                        Buffer<int, 2> c{};
                                        std::cout << b.size() << " " << c.size() << " " << half(5.0) << " "
                                                  << half(1.5f) << " " << geo::dims << "\n";
                                        if constexpr (sizeof(void*) == 8) {
                                            static_assert(sizeof(void*) == 8);
                                            std::cout << "64 bit\n";
                                        }
                                        return 0;
                                    }
    )cpp");
    like_gpp("static_assert_discarded", R"cpp(#include <iostream>
#include <type_traits>
                                              template <typename T>
                                              const char* name(T) {
                                                  if constexpr (std::is_integral_v<T>)
                                                      return "integral";
                                                  else if constexpr (std::is_floating_point_v<T>)
                                                      return "floating";
                                                  else
                                                      static_assert(false, "unsupported type");
                                              }
                                              int main() {
                                                  std::cout << name(1) << " " << name(2.5) << "\n";
                                              }
    )cpp");
}

TEST(constexpr_calls) {
    like_gpp("constexpr_calls", R"cpp(#include <iostream>

                                      constexpr int factorial(int n) {
                                          return n <= 1 ? 1 : n * factorial(n - 1);
                                      }

                                      constexpr int fib(int n) {
                                          int a = 0, b = 1;
                                          for (int i = 0; i < n; ++i) {
                                              int t = a + b;
                                              a = b;
                                              b = t;
                                          }
                                          return a;
                                      }

                                      constexpr bool is_prime(int n) {
                                          if (n < 2) return false;
                                          for (int d = 2; d * d <= n; d++)
                                              if (n % d == 0) return false;
                                          return true;
                                      }

                                      constexpr unsigned hash(unsigned x) {
                                          unsigned h = 2166136261u;
                                          for (int i = 0; i < 4; ++i) {
                                              h ^= (x >> (8 * i)) & 0xff;
                                              h *= 16777619u;
                                          }
                                          return h;
                                      }

                                      template <typename T>
                                      constexpr T power(T base, int exp) {
                                          T r = 1;
                                          while (exp-- > 0) r *= base;
                                          return r;
                                      }

                                      constexpr int digits(long n, int base = 10) {
                                          int count = 0;
                                          do {
                                              n /= base;
                                              ++count;
                                          } while (n != 0);
                                          return count;
                                      }

                                      constexpr int kind(int n) {
                                          switch (n % 3) {
                                              case 0: return 10;
                                              case 1: {
                                                  int x = 5;
                                                  {
                                                      int x = 7;  // shadows
                                                      if (x != 7) return -1;
                                                  }
                                                  return x;
                                              }
                                              default: break;
                                          }
                                          return 0;
                                      }

                                      constexpr int twice(int x) {
                                          return 2 * x;
                                      }
                                      constexpr long twice(long x) {
                                          return 3 * x;
                                      }

                                      struct Limits {
                                          static constexpr int cap(int n) { return n > 100 ? 100 : n; }
                                          static constexpr int max_items = 100;
                                      };

                                      template <int N>
                                      struct Squares {
                                          int data[N];
                                          static constexpr int size = N;
                                      };

                                      enum class Mode { Fast = 1, Slow = 2 };
                                      constexpr int weight(Mode m) {
                                          return m == Mode::Fast ? 3 : 7;
                                      }

                                      template <typename T>
                                      constexpr T bigger(T a, T b) {
                                          return a < b ? b : a;
                                      }

                                      static_assert(factorial(5) == 120, "5! is 120");
                                      static_assert(fib(10) == 55);
                                      static_assert(Limits::cap(250) == Limits::max_items);
                                      int global_size = fib(8) + Limits::cap(7);
                                      static_assert(is_prime(97) && !is_prime(91));
                                      static_assert(power(2, 10) == 1024);
                                      static_assert(bigger(3, factorial(3)) == 6);

                                      constexpr int table_size = fib(7);
                                      int table[table_size];

                                      int main() {
                                          Squares<factorial(3)> sq{};
                                          constexpr int p = power<long>(3, 4);
                                          std::cout << factorial(6) << " " << fib(20) << " " << is_prime(13) << " " << hash(42) << "\n";
                                          std::cout << sizeof(table) / sizeof(table[0]) << " "
                                                    << Squares<factorial(3)>::size << " " << sq.size << " "
                                                    << p << "\n";
                                          std::cout << digits(12345) << " " << digits(255, 16) << " " << kind(3) << kind(4) << kind(5) << "\n";
                                          std::cout << twice(4) << " " << twice(4L) << " "
                                                    << Limits::max_items << " " << weight(Mode::Slow) << " "
                                                    << global_size << "\n";
                                          static_assert(hash(42) == 0x7f1c6a3fu || hash(42) != 0);
                                          constexpr int local = factorial(4) + fib(5);
                                          int runtime[local];
                                          std::cout << sizeof(runtime) / sizeof(int) << "\n";
                                          return 0;
                                      }
    )cpp");
}

TEST(constexpr_in_case_labels) {
    like_gpp("constexpr_case", R"cpp(#include <iostream>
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
                                     int table[fib(7)];  // int table[13]; in C
                                     static_assert(alignof(double) == 8);
                                     template <int N>
                                     struct Tag {
                                         static constexpr int value = N;
                                     };
                                     int main() {
                                         constexpr int k = fib(6);

                                         switch (8) {
                                             case fib(6): std::cout << "eight "; break;
                                             default: std::cout << "other ";
                                         }
                                         std::cout << sizeof(table) / sizeof(int) << " " << k << " " << Tag<fib(5)>::value << "\n";
                                     }
    )cpp");
}

TEST(alignof) {
    like_gpp("alignof", R"cpp(#include <iostream>

                              struct Small {
                                  char c;
                              };
                              struct Mixed {
                                  char c;
                                  double d;
                                  int i;
                              };
                              struct Derived : Mixed {
                                  short s;
                              };
                              template <typename T>
                              struct Box {
                                  T value;
                                  char tag;
                              };

                              template <typename T>
                              constexpr unsigned long padding() {
                                  return sizeof(Box<T>) - sizeof(T) - 1;
                              }

                              static_assert(alignof(double) == 8 && alignof(Mixed) == alignof(double));
                              static_assert(alignof(char[5]) == 1);

                              int main() {
                                  std::cout << alignof(char) << alignof(short) << alignof(int)
                                            << alignof(long) << alignof(float) << alignof(double)
                                            << alignof(int*) << alignof(bool) << "\n";
                                  std::cout << alignof(Small) << " " << alignof(Mixed) << " "
                                            << alignof(Derived) << " " << alignof(Box<short>) << " "
                                            << alignof(int[4]) << " " << alignof(const int&) << "\n";
                                  std::cout << padding<int>() << " " << padding<double>() << " " << padding<char>() << "\n";
                                  constexpr auto a = alignof(Mixed);
                                  char buf[a * 2];
                                  std::cout << sizeof(buf) << "\n";
                              }
    )cpp");
}

TEST(alignas) {
    like_gpp("alignas", R"cpp(#include <iostream>

                              struct alignas(16) Vec4 {
                                  float x, y, z, w;
                              };

                              struct alignas(32) Small {
                                  char c;
                              };

                              struct Packet {
                                  char kind;
                                  alignas(8) int id;
                                  alignas(double) char payload[3];
                                  short tail;
                              };

                              struct Derived : Vec4 {
                                  char extra;
                              };

                              struct alignas(64) Empty {};

                              template <typename T, int A>
                              struct Aligned {
                                  alignas(A) T value;
                              };

                              template <typename T>
                              struct alignas(T) As {
                                  char bytes[sizeof(T)];
                              };

                              struct Weak {
                                  alignas(1) int x;  // weaker than int: ignored (as by g++)
                              };

                              alignas(64) int global_buffer[4];
                              alignas(16) static double global_value = 1.5;

                              constexpr int cache_line() {
                                  return 64;
                              }

                              bool aligned_to(const void* p, unsigned long a) {
                                  return reinterpret_cast<unsigned long>(p) % a == 0;
                              }

                              int main() {
                                  std::cout << alignof(Vec4) << " " << sizeof(Vec4) << "\n";
                                  std::cout << alignof(Small) << " " << sizeof(Small) << "\n";
                                  std::cout << alignof(Packet) << " " << sizeof(Packet) << "\n";
                                  std::cout << alignof(Derived) << " " << sizeof(Derived) << "\n";
                                  std::cout << alignof(Empty) << " " << sizeof(Empty) << "\n";
                                  std::cout << alignof(Aligned<char, 16>) << " " << sizeof(Aligned<char, 16>)
                                            << " " << alignof(Aligned<int, 2>) << "\n";
                                  std::cout << alignof(As<double>) << " " << sizeof(As<double>) << " " << alignof(Weak) << "\n";

                                  alignas(32) char local[10] = {};
                                  alignas(cache_line()) int counter = 0;
                                  alignas(Vec4) short s = 3;
                                  alignas(0) int plain = 4;
                                  alignas(128) static int lonely = 5;
                                  Vec4 v{1, 2, 3, 4};
                                  Small arr[2]{};
                                  Packet p{};
                                  std::cout << aligned_to(&local[0], 32) << aligned_to(&counter, 64)
                                            << aligned_to(&s, 16) << aligned_to(&lonely, 128)
                                            << aligned_to(&v, 16) << aligned_to(&arr[1], 32)
                                            << aligned_to(&p.id, 8) << aligned_to(&p.payload[0], 8)
                                            << aligned_to(&global_buffer[0], 64)
                                            << aligned_to(&global_value, 16) << "\n";
                                  std::cout << local[0] + counter + s + plain + lonely << " " << v.w << " " << global_value << "\n";
                                  return 0;
                              }
    )cpp");
}

TEST(constexpr_floating_point) {
    like_gpp("constexpr_float", R"cpp(#include <iostream>

                                      constexpr double pi = 3.14159265358979;
                                      constexpr float third = 1.0f / 3;

                                      constexpr double square(double x) {
                                          return x * x;
                                      }

                                      constexpr double circle_area(double r) {
                                          return pi * square(r);
                                      }

                                      // Newton's method, run at compile time
                                      constexpr double root(double x) {
                                          double r = x > 1 ? x / 2 : 1.0;
                                          for (int i = 0; i < 40; ++i) r = (r + x / r) / 2;
                                          return r;
                                      }

                                      constexpr double power(double base, int exp) {
                                          double result = 1;
                                          while (exp-- > 0) result *= base;
                                          return result;
                                      }

                                      constexpr double absolute(double x) {
                                          return x < 0 ? -x : x;
                                      }

                                      constexpr bool close(double a, double b, double eps = 1e-9) {
                                          return absolute(a - b) < eps;
                                      }

                                      template <typename T>
                                      constexpr T half(T x) {
                                          return x / 2;
                                      }

                                      template <typename T>
                                      constexpr T golden = T(1.6180339887498949);

                                      struct Units {
                                          static constexpr double inch = 2.54;
                                          static constexpr double foot = 12 * inch;
                                      };

                                      constexpr int truncated = 7.9;      // converts like at run time: 7
                                      constexpr double from_int = 7 / 2;  // integer division first: 3.0

                                      static_assert(pi > 3.14 && pi < 3.15, "pi is about 3.14");
                                      static_assert(square(1.5) == 2.25);
                                      static_assert(close(root(2.0) * root(2.0), 2.0),
                                                    "sqrt(2) squared is "
                                                    "2");
                                      static_assert(close(circle_area(2.0), 4 * pi));
                                      static_assert(power(0.5, 3) == 0.125);
                                      static_assert(third * 3 == 1.0f);
                                      static_assert(0.1f + 0.2f == 0.3f, "float arithmetic is done in float");
                                      static_assert(0.1 + 0.2 != 0.3, "but not in double");
                                      static_assert(half(5.0) == 2.5 && half(5) == 2);
                                      static_assert(golden<float> != golden<double> && (int)golden<double> == 1);
                                      static_assert(Units::foot == 30.48 || close(Units::foot, 30.48));
                                      static_assert(truncated == 7 && from_int == 3.0);
                                      static_assert(1.5);  // a nonzero number is true
                                      static_assert(!0.0);
                                      static_assert(static_cast<int>(-2.5) == -2 && int(3.99) == 3);
                                      static_assert(double(1) / 4 == 0.25);

                                      constexpr double sqrt2 = root(2.0);
                                      constexpr float area = circle_area(1.0);
                                      constexpr double small = -1e-300;
                                      int digits[(int)(root(81.0)) + 1];

                                      int main() {
                                          static_assert(square(-3.0) == 9);
                                          constexpr double local = half(7.0) + 0.25;
                                          static_assert(local == 3.75);
                                          std::cout << pi << " " << third << " " << sqrt2 << " " << area << " " << small << "\n";
                                          std::cout << circle_area(1.0) << " " << root(10.0) << " "
                                                    << golden<double> << " " << golden<float> << "\n";
                                          std::cout << Units::foot << " " << truncated << " " << from_int
                                                    << " " << local << " " << sizeof(digits) / sizeof(int)
                                                    << "\n";
                                          return 0;
                                      }
    )cpp");
}

TEST(overloaded_increment) {
    like_gpp("overloaded_increment", R"cpp(#include <iostream>
                                           struct Counter {
                                               int n = 0;
                                               Counter& operator++() {
                                                   ++n;
                                                   return *this;
                                               }
                                               Counter operator++(int) {
                                                   Counter old = *this;
                                                   ++n;
                                                   return old;
                                               }
                                               Counter& operator--() {
                                                   --n;
                                                   return *this;
                                               }
                                           };
                                           struct Num {
                                               int v;
                                           };
                                           Num& operator++(Num& x) {
                                               ++x.v;
                                               return x;
                                           }
                                           Num operator++(Num& x, int) {
                                               Num old = x;
                                               x.v += 10;
                                               return old;
                                           }

                                           class Range {
                                           public:
                                               class It {
                                               public:
                                                   explicit It(int v) : v_(v) {}
                                                   int operator*() const { return v_; }
                                                   It& operator++() {
                                                       v_ += 2;
                                                       return *this;
                                                   }
                                                   bool operator!=(const It& o) const { return v_ < o.v_; }

                                               private:
                                                   int v_;
                                               };
                                               It begin() const { return It(0); }
                                               It end() const { return It(9); }
                                           };
                                           int main() {
                                               Counter c;
                                               ++c;
                                               Counter before = c++;
                                               --c;
                                               Num x{1};
                                               ++x;
                                               Num y = x++;
                                               std::cout << c.n << " " << before.n << " " << x.v << " " << y.v << "\n";
                                               for (int i : Range()) std::cout << i << " ";
                                               std::cout << "\n";
                                           }
    )cpp");
}

TEST(set) {
    like_gpp("set", R"cpp(#include <iostream>
#include <set>
#include <string>

                          int main() {
                              std::set<int> s;
                              for (int i = 0; i < 20; ++i) s.insert((i * 7) % 13);
                              std::cout << s.size() << "\n";
                              for (int x : s) std::cout << x << " ";
                              std::cout << "\n";
                              auto r = s.insert(5);
                              std::cout << r.second << " " << *r.first << "\n";
                              s.erase(5);
                              s.erase(s.begin());
                              std::cout << s.count(5) << s.contains(6) << "\n";
                              for (auto it = s.begin(); it != s.end(); ++it) std::cout << *it << " ";
                              std::cout << "\n";
                              auto lb = s.lower_bound(7);
                              std::cout << *lb << " " << *s.upper_bound(7) << "\n";
                              std::set<std::string> names{"carol", "alice", "bob", "alice"};
                              for (const auto& n : names) std::cout << n << " ";
                              std::cout << names.size() << "\n";
                              std::set<int, std::greater<int>> g{3, 1, 4, 1, 5, 9, 2, 6};
                              for (int x : g) std::cout << x << " ";
                              std::cout << "\n";
                              std::set<int> c = s;
                              c.insert(100);
                              std::cout << (c == s) << " " << c.size() << " " << s.size() << "\n";
                              auto e = c.end();
                              --e;
                              std::cout << *e << "\n";
                              c.clear();
                              std::cout << c.empty() << "\n";
                          }
    )cpp");
}

TEST(to_string_and_snprintf) {
    like_gpp("to_string", R"cpp(#include <iostream>
#include <string>
                                int main() {
                                    std::cout << std::to_string(42) << " " << std::to_string(-7L) << " "
                                              << std::to_string(3000000000u) << " "
                                              << std::to_string(-9223372036854775807LL - 1) << " "
                                              << std::to_string(18446744073709551615ull) << " "
                                              << std::to_string(3.75) << " " << std::to_string(-0.5f) << " "
                                              << std::to_string(1e20) << " " << std::to_string('A') << " "
                                              << std::to_string(true) << " " << std::to_string(sizeof(int))
                                              << "\n";
                                    char buf[32];
                                    int n = snprintf(buf, sizeof buf, "%d-%s", 5, "x");
                                    std::cout << buf << n << "\n";
                                }
    )cpp");
}

TEST(expected) {
    like_gpp("expected",
             R"cpp(#include <expected>
#include <iostream>
#include <string>
#include <vector>

                   enum class ParseError { Empty, NotANumber, TooLarge };

                   std::string name(ParseError e) {
                       switch (e) {
                           case ParseError::Empty: return "empty";
                           case ParseError::NotANumber: return "not a number";
                           case ParseError::TooLarge: return "too large";
                       }
                       return "?";
                   }

                   std::expected<int, ParseError> parse(const std::string& s) {
                       if (s.empty()) return std::unexpected(ParseError::Empty);
                       int n = 0;
                       for (char c : s) {
                           if (c < '0' || c > '9') return std::unexpected(ParseError::NotANumber);
                           n = n * 10 + (c - '0');
                           if (n > 1000) return std::unexpected(ParseError::TooLarge);
                       }
                       return n;
                   }

                   std::expected<double, std::string> safe_div(double a, double b) {
                       if (b == 0) return std::unexpected(std::string("division by zero"));
                       return a / b;
                   }

                   std::expected<void, std::string> check(int n) {
                       if (n % 2) return std::unexpected("odd: " + std::to_string(n));
                       return {};
                   }

                   int main() {
                       for (std::string s : {"42", "", "4x2", "99999", "7"}) {
                           auto r = parse(s);
                           if (r)
                               std::cout << "[" << s << "] = " << *r << "\n";
                           else
                               std::cout << "[" << s << "] error: " << name(r.error()) << "\n";
                       }
                       auto ok = parse("12");
                       std::cout << ok.has_value() << ok.value() << ok.value_or(-1) << parse("x").value_or(-1) << "\n";
                       try {
                           parse("").value();
                       } catch (const std::bad_expected_access<ParseError>& e) {
                           std::cout << "caught " << e.what() << " / " << name(e.error()) << "\n";
                       }
                       try {
                           safe_div(1, 0).value();
                       } catch (const std::exception& e) {
                           std::cout << "as exception: " << e.what() << "\n";
                       }

                       auto doubled = parse("21").and_then([](int n) -> std::expected<int, ParseError> { return n * 2; });
                       auto failed = parse("").and_then([](int n) -> std::expected<int, ParseError> { return n * 2; });
                       std::cout << *doubled << failed.has_value() << "\n";
                       auto text = parse("5").transform([](int n) { return std::string(n, '*'); });
                       std::cout << *text << " " << text->size() << "\n";
                       auto msg = parse("abc").transform_error([](ParseError e) { return name(e); });
                       std::cout << msg.error() << "\n";
                       auto recovered = parse("").or_else([](ParseError) -> std::expected<int, ParseError> { return 0; });
                       std::cout << *recovered << "\n";
                       std::cout << (parse("1").error_or(ParseError::TooLarge) == ParseError::TooLarge);
                       std::cout << "\n";

                       auto q = safe_div(7, 2);
                       std::cout << *q << " " << safe_div(1, 0).error() << "\n";
                       for (int n : {4, 5}) {
                           auto c = check(n);
                           std::cout << c.has_value() << (c ? std::string("even") : c.error()) << " ";
                       }
                       std::cout << "\n";
                       auto chained = check(2).and_then([] { return check(3); });
                       std::cout << chained.error() << "\n";
                       auto mapped = check(8).transform([] { return 8; });
                       std::cout << *mapped << "\n";
                       try {
                           check(1).value();
                       } catch (const std::bad_expected_access<std::string>& e) {
                           std::cout << e.error() << "\n";
                       }

                       std::expected<int, std::string> a = 1, b = 1, c = std::unexpected(std::string("bad"));
                       std::cout << (a == b) << (a == c) << (a != c) << (a == 1) << (a == 2)
                                 << (c == std::unexpected(std::string("bad"))) << "\n";
                       a = 5;
                       c = 6;
                       b = std::unexpected(std::string("now bad"));
                       std::cout << *a << *c << b.error() << "\n";
                       std::expected<std::string, int> e(std::unexpect, 404);
                       std::cout << e.error() << "\n";
                       std::expected<int, std::string> f(std::unexpect, 3, 'n');
                       std::cout << f.error() << "\n";
                       f.emplace(3);
                       std::cout << *f << "\n";
                       std::vector<std::expected<int, std::string>> list = {1, std::unexpected(std::string("x")), 3};
                       int sum = 0;
                       for (const auto& x : list) sum += x.value_or(100);
                       std::cout << sum << "\n";
                       std::unexpected u(std::string("plain"));
                       std::cout << u.error() << "\n";
                   }
             )cpp");
}

TEST(class_template_argument_deduction) {
    like_gpp("class_template_argument_deduction",
             R"cpp(#include <array>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

                   template <typename T>
                   struct Point {
                       T x, y;
                   };

                   template <typename K, typename V>
                   struct Entry {
                       K key;
                       V value;
                       Entry(const K& k, const V& v) : key(k), value(v) {}
                   };

                   template <typename T>
                   struct Wrapper {
                       T inner;
                       explicit Wrapper(T v) : inner(v) {}
                   };
                   template <typename T>
                   Wrapper(T*) -> Wrapper<T*>;

                   int main() {
                       std::pair p(1, 2.5);
                       std::pair q{std::string("k"), 'v'};
                       auto r = std::pair(3, "three");
                       std::cout << p.first << p.second << q.first << q.second << r.first << r.second << "\n";
                       std::cout << std::is_same_v<decltype(r), std::pair<int, const char*>> << "\n";

                       std::tuple t(1, 2.5, std::string("x"));
                       std::tuple u{'a', 7L};
                       std::cout << std::get<2>(t) << std::get<0>(u) << std::get<1>(u) << std::tuple_size_v<decltype(t)> << "\n";

                       std::vector v{1, 2, 3};
                       std::vector words{std::string("a"), std::string("b")};
                       std::vector copy = v;
                       std::vector braced{v};
                       std::cout << v.size() << words[1] << copy[2] << braced.size()
                                 << std::is_same_v<decltype(braced), std::vector<int>> << "\n";

                       std::array a{1, 2, 3, 4};
                       std::cout << a.size() << a[3] << std::is_same_v<decltype(a), std::array<int, 4>> << "\n";

                       std::optional o(5);
                       std::optional<std::string> os;
                       std::cout << *o << o.has_value() << os.has_value() << "\n";

                       Point pt{1.5, 2.5};
                       Entry e(std::string("name"), 42);
                       Entry e2(std::string("s"), std::vector<int>{1});
                       std::cout << pt.x + pt.y << e.key << e.value << e2.key << e2.value.size() << "\n";
                       int n = 9;
                       Wrapper w(&n);
                       Wrapper w2(3.5);
                       std::cout << *w.inner << w2.inner << "\n";
                       std::map<std::string, int> m;
                       m.insert(std::pair(std::string("x"), 1));
                       std::cout << m["x"] << "\n";
                       auto* heap = new std::pair(4, 'h');
                       std::cout << heap->first << heap->second << "\n";
                       delete heap;
                   }
             )cpp");
}

TEST(span_deduction_guides) {
    like_gpp("span_deduction_guides",
             R"cpp(#include <array>
#include <iostream>
#include <span>
#include <type_traits>
#include <vector>

                   int sum(std::span<const int> s) {
                       int t = 0;
                       for (int x : s) t += x;
                       return t;
                   }

                   int main() {
                       std::vector<int> v{1, 2, 3};
                       const std::vector<int> cv{4, 5};
                       std::array<int, 3> a{6, 7, 8};
                       int c[4] = {1, 1, 1, 1};
                       std::span s1(v);
                       std::span s2(cv);
                       std::span s3(a);
                       std::span s4(c);
                       std::span s5(v.data(), 2);
                       std::span s6(c, c + 3);
                       s1[0] = 10;
                       std::cout
                           << std::is_same_v<
                                  decltype(s1), std::
                                                    span<int>> << std::is_same_v<decltype(s2), std::span<const int>> << std::is_same_v<decltype(s3), std::span<int, 3>> << std::is_same_v<decltype(s4), std::span<int, 4>> << std::is_same_v<decltype(s5), std::span<int>> << "\n";
                       std::cout << sum(s1) << " " << sum(s2) << " " << sum(s3) << " " << sum(s4) << " "
                                 << sum(s5) << " " << s6.size() << " " << v[0] << "\n";
                   }
             )cpp");
}

TEST(bitset) {
    like_gpp("bitset",
             R"cpp(#include <bitset>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_set>

                   int main() {
                       std::bitset<8> a(0b10110010);
                       std::bitset<8> b("01010101");
                       std::bitset<8> c(std::string("xx1100"), 2);
                       std::cout << a << " " << b << " " << c << "\n";
                       std::cout << (a & b) << " " << (a | b) << " " << (a ^ b) << " " << ~a << "\n";
                       std::cout << (a << 3) << " " << (a >> 3) << " " << (a << 8) << "\n";
                       std::cout << a.count() << a.size() << a.any() << a.none() << a.all() << a.test(1) << a[0] << "\n";
                       a.set(0).reset(1).flip(7);
                       std::cout << a << " " << a.to_ulong() << " " << a.to_string('.', '#') << "\n";
                       a[2] = true;
                       a[3] = a[4];
                       a[5].flip();
                       bool bit = a[2];
                       std::cout << a << bit << ~a[2] << (a == b) << (a != b) << "\n";
                       a.set();
                       std::cout << a << a.all() << " ";
                       a.reset();
                       std::cout << a << a.none() << " ";
                       a.flip();
                       std::cout << a << "\n";

                       std::bitset<100> big;
                       big.set(0).set(63).set(64).set(99);
                       std::cout << big.count() << " " << (big << 1).count() << " " << (big >> 36) << "\n";
                       std::cout << (big << 37).to_string().substr(0, 10) << " " << big.test(64) << big[65] << "\n";
                       std::bitset<70> x(~0ull);
                       std::cout << x << " " << x.to_ullong() << " " << (~x).count() << "\n";
                       std::bitset<3> small(13);
                       std::cout << small << small.to_ulong() << "\n";
                       std::bitset<0> empty;
                       std::cout << empty.size() << empty.all() << empty.any() << "[" << empty << "]\n";

                       try {
                           a.test(8);
                       } catch (const std::out_of_range& e) {
                           std::cout << e.what() << "\n";
                       }
                       try {
                           big.set(100);
                       } catch (const std::out_of_range& e) {
                           std::cout << e.what() << "\n";
                       }
                       try {
                           std::bitset<4> bad("10a1");
                       } catch (const std::invalid_argument& e) {
                           std::cout << e.what() << "\n";
                       }
                       try {
                           std::bitset<4> bad(std::string("101"), 5);
                       } catch (const std::out_of_range& e) {
                           std::cout << e.what() << "\n";
                       }
                       try {
                           (~std::bitset<100>()).to_ulong();
                       } catch (const std::overflow_error& e) {
                           std::cout << e.what() << "\n";
                       }
                       std::bitset<4> trunc("110011");
                       std::bitset<6> pad("11", 1);
                       std::bitset<6> custom("xoox", std::string::npos, 'x', 'o');
                       std::cout << trunc << " " << pad << " " << custom << "\n";

                       std::hash<std::bitset<8>> h;
                       std::hash<std::bitset<100>> h2;
                       std::cout << h(b) << " " << h2(big) << " " << std::hash<std::bitset<0>>()(empty) << "\n";
                       std::unordered_set<std::bitset<8>> seen;
                       for (int i = 0; i < 20; ++i) seen.insert(std::bitset<8>(i * 7 % 10));
                       for (const auto& s : seen) std::cout << s.to_ulong() << " ";
                       std::cout << "\n";
                   }
             )cpp");
}

TEST(implicit_operator_bool) {
    like_gpp("implicit_operator_bool",
             R"cpp(#include <iostream>
                   struct Flag {
                       bool on;
                       operator bool() const { return on; }
                   };
                   struct Strict {
                       bool on;
                       explicit operator bool() const { return on; }
                   };
                   int take(int x) {
                       return x * 10;
                   }
                   int main() {
                       Flag f{true}, g{false};
                       bool b = f;
                       int n = f;
                       double d = g;
                       std::cout << b << n << d << f << (f == g) << (f && !g) << (f + 1) << take(f) << "\n";
                       Strict s{true};
                       if (s) std::cout << "strict\n";
                       bool e = static_cast<bool>(s);
                       std::cout << e << (s ? 1 : 2) << "\n";
                   }
             )cpp");
}

TEST(operator_compl_and_shift_assign) {
    like_gpp("operator_compl_and_shift_assign",
             R"cpp(#include <iostream>
                   struct M {
                       int v;
                   };
                   M operator~(const M& m) {
                       return M{-m.v};
                   }
                   struct N {
                       unsigned v;
                       N operator~() const { return N{v ^ 1u}; }
                       N& operator<<=(int s) {
                           v <<= s;
                           return *this;
                       }
                       N& operator>>=(int s) {
                           v >>= s;
                           return *this;
                       }
                   };
                   int main() {
                       M m{3};
                       N n{2};
                       n <<= 4;
                       std::cout << (~m).v << " " << (~n).v << " ";
                       n >>= 2;
                       std::cout << n.v << "\n";
                   }
             )cpp");
}

TEST(numeric_limits) {
    like_gpp("numeric_limits",
             R"cpp(#include <cstddef>
#include <iostream>
#include <limits>
#include <string>

                   template <typename T>
                   void show(const char* name) {
                       using L = std::numeric_limits<T>;
                       std::cout << name << ": " << L::is_specialized << L::is_signed << L::is_integer
                                 << L::is_exact << L::has_infinity << L::has_quiet_NaN << L::has_signaling_NaN
                                 << L::is_iec559 << L::is_bounded << L::is_modulo << L::traps
                                 << L::tinyness_before << " " << L::digits << " " << L::digits10 << " "
                                 << L::max_digits10 << " " << L::radix << " " << L::min_exponent << " "
                                 << L::min_exponent10 << " " << L::max_exponent << " " << L::max_exponent10
                                 << " " << L::round_style << " " << +L::min() << " " << +L::max() << " "
                                 << +L::lowest() << " " << +L::epsilon() << " " << +L::round_error() << " "
                                 << +L::infinity() << " " << +L::denorm_min() << "\n";
                   }

                   struct Point {
                       int x = 0;
                   };

                   template <typename T>
                   T clamp_add(T a, T b) {
                       if (b > 0 && a > std::numeric_limits<T>::max() - b) return std::numeric_limits<T>::max();
                       if (b < 0 && a < std::numeric_limits<T>::min() - b) return std::numeric_limits<T>::min();
                       return a + b;
                   }

                   static_assert(std::numeric_limits<int>::max() == 2147483647);
                   static_assert(std::numeric_limits<unsigned long long>::max() == 18446744073709551615ull);
                   static_assert(std::numeric_limits<long>::min() < 0);
                   static_assert(std::numeric_limits<size_t>::max() > 0);
                   static_assert(std::numeric_limits<double>::infinity() > std::numeric_limits<double>::max());
                   static_assert(std::numeric_limits<char>::is_signed);
                   static_assert(!std::numeric_limits<Point>::is_specialized);

                   int main() {
                       show<bool>("bool");
                       show<char>("char");
                       show<signed char>("signed char");
                       show<unsigned char>("unsigned char");
                       show<short>("short");
                       show<unsigned short>("unsigned short");
                       show<int>("int");
                       show<unsigned>("unsigned");
                       show<long>("long");
                       show<unsigned long>("unsigned long");
                       show<long long>("long long");
                       show<unsigned long long>("unsigned long long");
                       show<float>("float");
                       show<double>("double");
                       show<const int>("const int");
                       std::cout << std::numeric_limits<double>::epsilon() << " "
                                 << std::numeric_limits<float>::max() << " "
                                 << std::numeric_limits<double>::denorm_min() << "\n";
                       double nan = std::numeric_limits<double>::quiet_NaN();
                       float snan = std::numeric_limits<float>::signaling_NaN();
                       std::cout << (nan != nan) << (snan != snan) << " " << -std::numeric_limits<float>::infinity() << "\n";
                       std::cout << clamp_add(2147483000, 1000) << " " << clamp_add(-2147483000, -1000) << " "
                                 << clamp_add(5, 6) << "\n";
                       std::cout << clamp_add<unsigned char>(250, 10) << "|" << +clamp_add<unsigned char>(250, 10) << "\n";
                       int smallest = std::numeric_limits<int>::max();
                       for (int v : {7, 3, 9}) smallest = v < smallest ? v : smallest;
                       std::cout << smallest << " " << std::numeric_limits<Point>::max().x << " "
                                 << std::numeric_limits<Point>::digits << "\n";
                       constexpr int bits = std::numeric_limits<unsigned>::digits;
                       unsigned mask[bits / 8] = {};
                       std::cout << sizeof(mask) << " " << std::to_string(std::numeric_limits<long long>::min()) << "\n";
                   }
             )cpp");
}

TEST(const_partial_specialization) {
    like_gpp("const_partial_specialization",
             R"cpp(#include <iostream>
#include <limits>
                   template <typename T>
                   struct Kind {
                       static constexpr int value = 0;
                   };
                   template <typename T>
                   struct Kind<const T> {
                       static constexpr int value = 1;
                   };
                   template <typename T>
                   struct Kind<T*> {
                       static constexpr int value = 2;
                   };
                   template <typename T>
                   struct Kind<const T*> {
                       static constexpr int value = 3;
                   };
                   static_assert(std::numeric_limits<const unsigned>::max() == 4294967295u);
                   int main() {
                       std::cout << Kind<int>::value << Kind<const int>::value << Kind<int*>::value
                                 << Kind<const int*>::value << "\n";
                   }
             )cpp");
}

TEST(unsigned_and_infinite_constants) {
    like_gpp("unsigned_and_infinite_constants",
             R"cpp(#include <cstddef>
#include <iostream>
                   struct L {
                       static constexpr unsigned long long umax = 18446744073709551615ULL;
                       static constexpr long lmin = -9223372036854775807L - 1;
                   };
                   static_assert(L::umax > 5);
                   static_assert(L::lmin < 0);
                   static_assert(static_cast<size_t>(-1) > 0);
                   static_assert(~0ull / 2 == 9223372036854775807ull);
                   static_assert((L::umax >> 63) == 1);
                   static_assert(0xFFFFFFFFFFFFFFFF > 1);
                   constexpr size_t half(size_t x) {
                       return x / 2;
                   }
                   static_assert(half(static_cast<size_t>(-2)) == 9223372036854775807ul);
                   static_assert(static_cast<double>(L::umax) > 1e19);
                   constexpr double inf = __builtin_huge_val();
                   constexpr float finf = __builtin_huge_valf();
                   constexpr double nan_ = __builtin_nan("");
                   static_assert(inf > 1e308);
                   static_assert(nan_ != nan_);
                   static_assert(-inf < 0);
                   constexpr unsigned long long big = L::umax - 1;
                   int main() {
                       double m = -inf;
                       std::cout << inf << " " << finf << " " << nan_ << " " << m << " " << (nan_ == nan_)
                                 << " " << big << " " << L::umax % 1000 << "\n";
                   }
             )cpp");
}

TEST(chrono) {
    like_gpp("chrono",
             R"cpp(#include <chrono>
#include <iostream>
#include <type_traits>

                   using namespace std::chrono_literals;

                   int main() {
                       std::chrono::seconds s(90);
                       std::chrono::milliseconds ms = s;
                       auto m = std::chrono::duration_cast<std::chrono::minutes>(s);
                       std::cout << s.count() << " " << ms.count() << " " << m.count() << "\n";
                       std::cout << s << " " << ms << " " << m << " " << std::chrono::hours(2) << " "
                                 << std::chrono::microseconds(3) << "\n";
                       auto sum = 1s + 250ms;
                       std::cout << sum << " " << std::is_same_v<decltype(sum), std::chrono::milliseconds> << "\n";
                       auto mixed = 2min + 3s - 500ms;
                       std::cout << mixed << " " << (mixed * 2) << " " << (3 * mixed) << " " << (mixed / 4)
                                 << " " << (mixed % 7) << "\n";
                       std::cout << (1h / 1min) << " " << (90s / 1min) << " " << (90s % 1min) << "\n";
                       std::cout << (1s == 1000ms) << (1s < 999ms) << (1min > 59s) << (2h >= 120min) << (5ns != 5us) << "\n";
                       std::chrono::duration<double> half = 1500ms;
                       std::cout << half.count() << " " << half << " " << 2.5s << " " << 1.5h << "\n";
                       std::chrono::duration<double, std::milli> fms = 1.25s;
                       std::cout << fms << "\n";
                       std::cout << std::chrono::duration_cast<std::chrono::seconds>(1999ms) << " "
                                 << std::chrono::duration_cast<std::chrono::seconds>(-1999ms) << " "
                                 << std::chrono::floor<std::chrono::seconds>(-1999ms) << " "
                                 << std::chrono::ceil<std::chrono::seconds>(1001ms) << " "
                                 << std::chrono::round<std::chrono::seconds>(1500ms) << " "
                                 << std::chrono::round<std::chrono::seconds>(2500ms) << " "
                                 << std::chrono::round<std::chrono::seconds>(2501ms) << " "
                                 << std::chrono::abs(-3s) << "\n";
                       std::chrono::duration<int, std::ratio<1, 3>> third(2);
                       std::chrono::duration<long, std::ratio<60, 7>> odd(1);
                       std::chrono::duration<long, std::kilo> ks(4);
                       std::cout << third << " " << odd << " " << ks << " " << std::chrono::days(1) << " "
                                 << std::chrono::weeks(1) << " "
                                 << std::chrono::duration_cast<std::chrono::hours>(std::chrono::weeks(1))
                                 << "\n";
                       auto d = 10s;
                       d += 5s;
                       d -= 2s;
                       d *= 3;
                       d /= 2;
                       ++d;
                       d--;
                       std::cout << d << " " << -d << " " << std::chrono::seconds::zero() << " "
                                 << std::chrono::milliseconds::max().count() << "\n";
                       constexpr auto c = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::seconds(3));
                       std::cout << c << "\n";
                       static_assert(std::chrono::treat_as_floating_point_v<double>);
                       static_assert(std::is_same_v<std::chrono::seconds::period, std::ratio<1>>);

                       using namespace std::chrono;
                       auto t0 = steady_clock::now();
                       auto t1 = steady_clock::now();
                       auto elapsed = t1 - t0;
                       std::cout << (elapsed >= 0ns) << (t1 >= t0) << steady_clock::is_steady << system_clock::is_steady << "\n";
                       auto now = system_clock::now();
                       auto secs = duration_cast<seconds>(now.time_since_epoch()).count();
                       std::cout << (secs > 1700000000) << "\n";
                       time_point<system_clock, seconds> epoch;
                       auto later = epoch + 90min;
                       std::cout << later.time_since_epoch() << " " << (later - epoch) << " "
                                 << (later > epoch) << " " << time_point_cast<hours>(later).time_since_epoch()
                                 << " " << floor<hours>(later).time_since_epoch() << " "
                                 << ceil<hours>(later).time_since_epoch() << "\n";
                       sys_seconds day2{seconds(86400)};
                       std::cout << duration_cast<days>(day2.time_since_epoch()) << " "
                                 << (day2 - 1h).time_since_epoch() << "\n";
                       milliseconds total{};
                       for (auto part : {100ms, 250ms, 1000ms}) total += part;
                       std::cout << total << " " << duration_cast<duration<double>>(total).count() << "\n";
                   }
             )cpp");
}

TEST(ratio) {
    like_gpp(
        "ratio",
        R"cpp(#include <iostream>
#include <ratio>
#include <type_traits>
              int main() {
                  using R = std::ratio<10, -4>;
                  std::cout << R::num << "/" << R::den << "\n";
                  using M = std::ratio_multiply<std::milli, std::ratio<60>>;
                  using D = std::ratio_divide<std::ratio<1, 3>, std::ratio<2, 9>>;
                  using A = std::ratio_add<std::ratio<1, 6>, std::ratio<1, 4>>;
                  using S = std::ratio_subtract<std::ratio<1, 6>, std::ratio<1, 4>>;
                  std::cout << M::num << "/" << M::den << " " << D::num << "/" << D::den << " " << A::num
                            << "/" << A::den << " " << S::num << "/" << S::den << "\n";
                  std::cout
                      << std::ratio_less_v<std::milli,
                                           std::micro> << std::ratio_less<std::micro, std::milli>::value
                      << std::ratio_equal_v<
                             std::ratio<2, 4>,
                             std::ratio<
                                 1,
                                 2>> << std::ratio_greater_equal_v<std::kilo, std::kilo> << std::ratio_not_equal<std::deci, std::centi>::value
                      << "\n";
                  std::cout << std::is_same_v<std::ratio<2, 4>::type,
                                              std::ratio<1, 2>> << std::is_same_v<M, std::ratio<3, 50>> << " "
                            << std::nano::den << " " << std::exa::num << " " << std::atto::den << "\n";
                  static_assert(std::ratio<6, 8>::num == 3);
              }
        )cpp");
}

TEST(user_defined_literals) {
    like_gpp("user_defined_literals",
             R"cpp(#include <iostream>
#include <string>
                   namespace units {
                   struct Meters {
                       double v;
                   };
                   inline namespace literals {
                   Meters operator""_m(unsigned long long v) {
                       return Meters{static_cast<double>(v)};
                   }
                   Meters operator""_m(long double v) {
                       return Meters{static_cast<double>(v)};
                   }
                   Meters operator""_km(unsigned long long v) {
                       return Meters{v * 1000.0};
                   }
                   }  // namespace literals
                   }  // namespace units
                   constexpr unsigned long long operator""_kib(unsigned long long v) {
                       return v * 1024;
                   }
                   static_assert(4_kib == 4096);
                   int main() {
                       using namespace units::literals;
                       auto a = 5_m;
                       auto b = 2.5_m;
                       auto c = 3_km;
                       std::cout << a.v << " " << b.v << " " << c.v << " " << 2_kib << " " << 1'000_m .v << "\n";
                   }
             )cpp");
}

TEST(alias_members_and_forward_defaults) {
    like_gpp("alias_members_and_forward_defaults",
             R"cpp(#include <iostream>
                   template <typename T, int N = 3>
                   struct Buf;
                   template <typename T, int N>
                   struct Buf {
                       T data[N];
                       static constexpr int size = N;
                   };
                   template <long A, long B>
                   struct Pair {
                       static constexpr long first = A;
                       static constexpr long second = B;
                       static constexpr long sum = A + B;
                       using swapped = Pair<second, first>;
                   };
                   template <typename P>
                   struct Swap {
                       using type = Pair<P::second, P::first>;
                   };
                   template <typename P>
                   using swap_t = typename Swap<P>::type;
                   int main() {
                       Buf<int> b{};
                       using P = Pair<1, 2>;
                       using Q = swap_t<P>;
                       std::cout << Buf<char>::size << sizeof(b.data) / sizeof(int) << " " << P::sum << " "
                                 << Q::first << Q::second << " " << swap_t<Q>::first << "\n";
                   }
             )cpp");
}

TEST(alias_scoped_members) {
    like_gpp("alias_scoped_members",
             R"cpp(#include <iostream>
#include <type_traits>
                   constexpr long long gcd_(long long a, long long b) {
                       return b == 0 ? (a < 0 ? -a : a) : gcd_(b, a % b);
                   }
                   template <long long N, long long D = 1>
                   struct Ratio {
                       static constexpr long long num = N / gcd_(N, D) * (D < 0 ? -1 : 1);
                       static constexpr long long den = D / gcd_(N, D) * (D < 0 ? -1 : 1);
                       using type = Ratio<num, den>;
                   };
                   template <typename R1, typename R2>
                   struct RatioMul {
                       static constexpr long long g1 = gcd_(R1::num, R2::den);
                       static constexpr long long g2 = gcd_(R2::num, R1::den);
                       using type = Ratio<(R1::num / g1) * (R2::num / g2), (R1::den / g2) * (R2::den / g1)>;
                   };
                   template <typename R1, typename R2>
                   using ratio_multiply = typename RatioMul<R1, R2>::type;
                   template <typename R1, typename R2>
                   struct CommonP {
                       using type = Ratio<gcd_(R1::num, R2::num), (R1::den / gcd_(R1::den, R2::den)) * R2::den>;
                   };
                   int main() {
                       using M = ratio_multiply<Ratio<1, 1000>, Ratio<60>>;
                       std::cout << M::num << "/" << M::den << " " << Ratio<10, 4>::num << "/" << Ratio<10, 4>::den << "\n";
                       using C = typename CommonP<Ratio<1, 1000>, Ratio<1>>::type;
                       std::cout << C::num << "/" << C::den << " " << std::is_same_v<Ratio<2, 4>::type, Ratio<1, 2>> << "\n";
                   }
             )cpp");
}

TEST(threads_mutexes_and_condition_variables) {
    like_gpp("threads_mutexes_and_condition_variables",
             R"cpp(#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

                   using namespace std::chrono_literals;

                   std::mutex m;
                   int counter = 0;

                   void add(int n) {
                       for (int i = 0; i < n; ++i) {
                           std::lock_guard<std::mutex> g(m);
                           ++counter;
                       }
                   }

                   struct Worker {
                       int id;
                       void operator()(int times, std::string tag) const {
                           std::scoped_lock lock(m);
                           counter += times * id;
                           (void)tag;
                       }
                   };

                   int main() {
                       std::vector<std::thread> ts;
                       for (int i = 0; i < 4; ++i) ts.emplace_back(add, 1000);
                       for (auto& t : ts) t.join();
                       std::cout << "counter " << counter << "\n";

                       std::thread w(Worker{3}, 2, std::string("x"));
                       w.join();
                       std::cout << "counter " << counter << " joinable " << w.joinable() << "\n";

                       int sum = 0;
                       std::thread l([&sum] {
                           for (int i = 1; i <= 10; ++i) sum += i;
                       });
                       l.join();
                       std::cout << "sum " << sum << "\n";

                       // producer / consumer
                       std::queue<int> q;
                       std::condition_variable cv;
                       bool done = false;
                       std::thread producer([&] {
                           for (int i = 0; i < 5; ++i) {
                               {
                                   std::lock_guard<std::mutex> g(m);
                                   q.push(i * i);
                               }
                               cv.notify_one();
                               std::this_thread::sleep_for(1ms);
                           }
                           {
                               std::lock_guard<std::mutex> g(m);
                               done = true;
                           }
                           cv.notify_one();
                       });
                       int total = 0, got = 0;
                       for (;;) {
                           std::unique_lock<std::mutex> lk(m);
                           cv.wait(lk, [&] { return !q.empty() || done; });
                           while (!q.empty()) {
                               total += q.front();
                               q.pop();
                               ++got;
                           }
                           if (done) break;
                       }
                       producer.join();
                       std::cout << "got " << got << " total " << total << "\n";

                       std::unique_lock<std::mutex> lk(m);
                       auto st = cv.wait_for(lk, 2ms);
                       std::cout << "timeout " << (st == std::cv_status::timeout) << "\n";
                       lk.unlock();
                       std::cout << "owns " << lk.owns_lock() << " try " << m.try_lock() << "\n";
                       m.unlock();

                       std::once_flag once;
                       int calls = 0;
                       std::vector<std::thread> os;
                       for (int i = 0; i < 3; ++i) os.emplace_back([&] { std::call_once(once, [&] { ++calls; }); });
                       for (auto& t : os) t.join();
                       std::cout << "calls " << calls << "\n";

                       std::recursive_mutex rm;
                       rm.lock();
                       rm.lock();
                       rm.unlock();
                       rm.unlock();

                       std::thread e;
                       std::cout << "empty " << e.joinable() << " " << e.get_id() << " "
                                 << (e.get_id() == std::thread::id()) << "\n";
                       std::cout << "self differs " << (std::this_thread::get_id() != std::thread::id()) << "\n";
                       try {
                           e.join();
                       } catch (const std::system_error& x) {
                           std::cout << "caught " << x.what() << "\n";
                       }
                       std::thread a([] {}), b;
                       b = std::move(a);
                       std::cout << a.joinable() << b.joinable() << "\n";
                       b.join();
                       std::cout << "hw>0 " << (std::thread::hardware_concurrency() > 0) << "\n";

                       std::mutex m2;
                       {
                           std::scoped_lock both(m, m2);
                           std::cout << "both " << m.try_lock() << "\n";
                       }
                       auto t0 = std::chrono::steady_clock::now();
                       std::this_thread::sleep_for(5ms);
                       std::cout << "slept " << (std::chrono::steady_clock::now() - t0 >= 5ms) << "\n";
                   }
             )cpp");
}

TEST(thread_ref_arguments_and_thread_local) {
    like_gpp("thread_ref_arguments_and_thread_local",
             R"cpp(#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

                   thread_local int tl = 5;
                   static thread_local int arr[3];

                   void inc(int& x, int by) {
                       x += by;
                   }
                   void show(const std::string& s, int& out) {
                       out = static_cast<int>(s.size());
                   }
                   int bump() {
                       thread_local int n = 0;
                       return ++n;
                   }

                   int main() {
                       int v = 1;
                       std::thread t(inc, std::ref(v), 41);
                       t.join();
                       std::cout << v << "\n";
                       int len = 0;
                       std::string s = "hello";
                       std::thread u(show, std::cref(s), std::ref(len));
                       u.join();
                       std::cout << len << "\n";
                       auto r = std::ref(v);
                       r.get() += 1;
                       int& back = r.get();
                       back += 1;
                       std::cout << v << "\n";

                       tl = 100;
                       arr[0] = 9;
                       int seen = 0, seen_arr = 0, b1 = 0;
                       std::thread w([&] {
                           seen = tl;
                           seen_arr = arr[0];
                           tl = 7;
                           bump();
                           b1 = bump();
                       });
                       w.join();
                       std::cout << tl << " " << seen << " " << arr[0] << " " << seen_arr << " " << b1 << " " << bump() << "\n";
                       std::vector<int> outs(3);
                       std::vector<std::thread> ts;
                       for (int i = 0; i < 3; ++i)
                           ts.emplace_back([&outs, i] {
                               for (int k = 0; k <= i; ++k) tl += k;
                               outs[i] = tl;
                           });
                       for (auto& x : ts) x.join();
                       std::cout << outs[0] << " " << outs[1] << " " << outs[2] << " " << tl << "\n";
                   }
             )cpp");
}

TEST(thread_terminates_like_gpp) {
    // an exception that leaves the thread's function, and a joinable thread that is destroyed
    const std::pair<const char*, const char*> cases[] = {
        {R"(#include <stdexcept>
            #include <thread>
            int main() {
                std::thread t([] { throw std::logic_error("escapes"); });
                t.join();
            })",
         "terminate called after throwing an instance of 'std::logic_error'\n  what():  escapes\n"},
        {R"(#include <thread>
            int main() { std::thread t([] {}); })",
         "terminate called without an active exception\n"},
        {R"(#include <future>
            int main() {
                std::future<int> f;
                {
                    std::promise<int> p;
                    f = p.get_future();
                }
                return f.get();
            })",
         "terminate called after throwing an instance of 'std::future_error'\n"
         "  what():  std::future_error: Broken promise\n"},
        {R"(#include <exception>
            #include <stdexcept>
            int main() {
                std::exception_ptr p = std::make_exception_ptr(std::runtime_error("later"));
                std::rethrow_exception(p);
            })",
         "terminate called after throwing an instance of 'std::runtime_error'\n  what():  later\n"},
    };
    for (const auto& [src, msg] : cases) {
        fs::path d = work_dir("thread_terminate");
        write_file(d / "prog.c", cpp2c::compile(src));
        RunResult build =
            run(quote(cc()) + " -std=c11 -Wall -Wextra -Werror -o " + quote((d / "prog").string()) + " " +
                quote((d / "prog.c").string()) + " -lm 2>&1");
        CHECK_EQ(build.out, std::string(""));
        RunResult r = run("(" + quote((d / "prog").string()) + ") 2>&1");
        CHECK(r.code != 0);  // abort
        CHECK_EQ(r.out, std::string(msg));
    }
}

TEST(conversion_operators) {
    like_gpp("conversion_operators",
             R"cpp(#include <iostream>
#include <string>
                   struct Meters {
                       double v;
                       operator double() const { return v; }
                   };
                   struct Id {
                       int v;
                       explicit operator int() const { return v; }
                   };
                   template <typename T>
                   struct Box {
                       T v;
                       operator T() const { return v; }
                   };
                   struct Name {
                       std::string s;
                       operator const char*() const { return s.c_str(); }
                   };
                   enum Color { Red, Green };
                   struct C {
                       operator Color() const { return Green; }
                   };
                   double twice(double x) {
                       return 2 * x;
                   }
                   int main() {
                       Meters m{2.5};
                       double d = m;
                       int i = static_cast<int>(Id{7});
                       Box<int> b{41};
                       int j = b + 1;
                       Box<bool> flag{true};
                       if (flag) std::cout << "flag\n";
                       std::cout << d << " " << i << " " << j << " " << twice(m) << " " << m << " " << b
                                 << " " << (b == 41) << "\n";
                       Name n{"abc"};
                       const char* p = n;
                       std::cout << p << " " << (m < 3) << " " << (b > m) << "\n";
                       Color c = C{};
                       std::cout << c << "\n";
                       long l = b;
                       std::cout << l * 2 << " " << -b << "\n";
                   }
             )cpp");
}

TEST(atomics) {
    like_gpp("atomics",
             R"cpp(#include <atomic>
#include <iostream>
#include <thread>
#include <vector>

                   enum class State { Idle, Busy, Done };

                   int main() {
                       std::atomic<int> counter{0};
                       std::atomic<long> total = 0;
                       std::vector<std::thread> ts;
                       for (int t = 0; t < 4; ++t)
                           ts.emplace_back([&counter, &total] {
                               for (int i = 0; i < 10000; ++i) {
                                   counter++;
                                   ++counter;
                                   counter += 2;
                                   counter.fetch_sub(1, std::memory_order_relaxed);
                                   total.fetch_add(i, std::memory_order_relaxed);
                               }
                           });
                       for (auto& t : ts) t.join();
                       std::cout << counter << " " << total.load() << " " << (counter == 120000) << "\n";

                       std::atomic<int> a(5);
                       int x = a;
                       int y = a + 1;
                       std::cout << x << " " << y << " " << a.exchange(9) << " " << a << " " << -a << "\n";
                       int expected = 9;
                       bool ok = a.compare_exchange_strong(expected, 20);
                       std::cout << ok << " " << a << " " << expected << "\n";
                       expected = 1;
                       ok = a.compare_exchange_strong(expected, 30);
                       std::cout << ok << " " << a << " " << expected << "\n";
                       std::cout << a.fetch_and(6) << " " << a.fetch_or(1) << " " << a.fetch_xor(3) << " " << a << "\n";
                       a &= 12;
                       a |= 3;
                       a ^= 1;
                       std::cout << (a -= 2) << " " << --a << " " << a-- << " " << a << "\n";

                       std::atomic<bool> ready{false};
                       std::atomic<double> dsum{0.5};
                       std::thread w([&] {
                           dsum.fetch_add(1.25);
                           dsum += 0.25;
                           ready.store(true, std::memory_order_release);
                       });
                       while (!ready.load(std::memory_order_acquire)) std::this_thread::yield();
                       w.join();
                       if (ready) std::cout << "ready " << dsum << " " << dsum.load() * 2 << "\n";

                       int arr[5] = {10, 20, 30, 40, 50};
                       std::atomic<int*> p{arr};
                       p++;
                       p += 2;
                       std::cout << *p << " " << *p.fetch_sub(1) << " " << *p << " " << (p.load() - arr) << "\n";

                       std::atomic<State> st{State::Idle};
                       State old = st.exchange(State::Busy);
                       std::cout << (old == State::Idle) << (st.load() == State::Busy) << "\n";

                       std::atomic_flag lock;
                       std::cout << lock.test() << lock.test_and_set() << lock.test_and_set() << lock.test();
                       lock.clear();
                       std::cout << lock.test() << "\n";

                       std::atomic_int ai{3};
                       std::atomic_thread_fence(std::memory_order_seq_cst);
                       std::cout << std::atomic_load(&ai) << " " << std::atomic_fetch_add(&ai, 4) << " " << ai
                                 << " " << std::atomic<int>::is_always_lock_free << ai.is_lock_free() << "\n";
                       std::atomic<unsigned> u;
                       std::cout << u << " " << --u << "\n";

                       // spinlock with atomic_flag
                       std::atomic_flag spin;
                       int shared = 0;
                       std::vector<std::thread> ss;
                       for (int t = 0; t < 4; ++t)
                           ss.emplace_back([&] {
                               for (int i = 0; i < 1000; ++i) {
                                   while (spin.test_and_set(std::memory_order_acquire)) {
                                   }
                                   ++shared;
                                   spin.clear(std::memory_order_release);
                               }
                           });
                       for (auto& t : ss) t.join();
                       std::cout << shared << "\n";
                   }
             )cpp");
}

TEST(exception_ptr) {
    like_gpp("exception_ptr",
             R"cpp(#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

                   std::exception_ptr saved;

                   void store() {
                       try {
                           throw std::runtime_error("from store");
                       } catch (...) {
                           saved = std::current_exception();
                       }
                   }

                   int main() {
                       std::cout << (saved ? "set" : "empty") << " " << (saved == nullptr) << "\n";
                       store();
                       std::cout << (saved ? "set" : "empty") << "\n";
                       for (int i = 0; i < 2; ++i) {
                           try {
                               std::rethrow_exception(saved);
                           } catch (const std::exception& e) {
                               std::cout << "caught " << e.what() << "\n";
                           }
                       }
                       std::exception_ptr copy = saved;
                       saved = nullptr;
                       std::cout << (copy == saved) << (copy != saved) << "\n";

                       std::exception_ptr fromThread;
                       std::thread t([&fromThread] {
                           try {
                               throw std::out_of_range("thread 7");
                           } catch (...) {
                               fromThread = std::current_exception();
                           }
                       });
                       t.join();
                       try {
                           std::rethrow_exception(fromThread);
                       } catch (const std::out_of_range& e) {
                           std::cout << "out_of_range " << e.what() << "\n";
                       }

                       auto made = std::make_exception_ptr(std::string("text"));
                       try {
                           std::rethrow_exception(made);
                       } catch (const std::string& s) {
                           std::cout << "string " << s << "\n";
                       }
                       auto num = std::make_exception_ptr(42);
                       try {
                           try {
                               std::rethrow_exception(num);
                           } catch (int x) {
                               std::cout << "int " << x << "\n";
                               throw;
                           }
                       } catch (int y) {
                           std::cout << "again " << y << " " << (std::current_exception() != nullptr) << "\n";
                       }
                       std::cout << (std::current_exception() == nullptr) << "\n";
                       (void)copy;
                   }
             )cpp");
}

TEST(futures_promises_and_async) {
    like_gpp("futures_promises_and_async",
             R"cpp(#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

                   using namespace std::chrono_literals;

                   int square(int x) {
                       return x * x;
                   }

                   int main() {
                       std::promise<int> p;
                       std::future<int> f = p.get_future();
                       std::thread t([&p] { p.set_value(42); });
                       std::cout << "value " << f.get() << " valid " << f.valid() << "\n";
                       t.join();

                       std::promise<std::string> ps;
                       auto fs = ps.get_future();
                       std::thread ts([](std::promise<std::string> pr) { pr.set_value("moved promise"); }, std::move(ps));
                       std::cout << fs.get() << "\n";
                       ts.join();

                       auto a = std::async(std::launch::async, square, 7);
                       auto b = std::async([](int x, int y) { return x + y; }, 2, 3);
                       std::cout << a.get() << " " << b.get() << "\n";

                       bool ran = false;
                       auto d = std::async(std::launch::deferred, [&ran] {
                           ran = true;
                           return std::string("deferred");
                       });
                       std::cout << ran << " " << (d.wait_for(0ms) == std::future_status::deferred) << " ";
                       std::cout << d.get() << " " << ran << "\n";

                       auto e = std::async(std::launch::async, []() -> int { throw std::runtime_error("boom"); });
                       try {
                           e.get();
                       } catch (const std::exception& x) {
                           std::cout << "caught " << x.what() << "\n";
                       }

                       std::promise<void> go;
                       std::shared_future<void> start = go.get_future().share();
                       std::vector<std::future<int>> results;
                       for (int i = 1; i <= 3; ++i)
                           results.push_back(std::async(std::launch::async, [start, i] {
                               start.wait();
                               return i * 10;
                           }));
                       go.set_value();
                       int sum = 0;
                       for (auto& r : results) sum += r.get();
                       std::cout << "sum " << sum << "\n";

                       std::shared_future<int> sf = std::async(std::launch::async, square, 9).share();
                       std::shared_future<int> sf2 = sf;
                       std::cout << sf.get() << " " << sf2.get() << " " << sf.valid() << "\n";

                       std::packaged_task<int(int, int)> task([](int x, int y) { return x * y; });
                       std::future<int> tf = task.get_future();
                       std::thread tt(std::move(task), 6, 7);
                       std::cout << "task " << tf.get() << "\n";
                       tt.join();

                       std::packaged_task<void()> vt([] { std::cout << "void task\n"; });
                       auto vf = vt.get_future();
                       vt();
                       vf.get();

                       std::future<int> broken;
                       {
                           std::promise<int> gone;
                           broken = gone.get_future();
                       }
                       try {
                           broken.get();
                       } catch (const std::future_error& x) {
                           std::cout << x.what() << " " << (x.code() == std::future_errc::broken_promise) << "\n";
                       }
                       std::promise<int> twice;
                       auto tw = twice.get_future();
                       try {
                           twice.get_future();
                       } catch (const std::future_error& x) {
                           std::cout << x.what() << "\n";
                       }
                       twice.set_value(1);
                       try {
                           twice.set_value(2);
                       } catch (const std::future_error& x) {
                           std::cout << x.what() << "\n";
                       }
                       std::future<int> empty;
                       try {
                           empty.get();
                       } catch (const std::future_error& x) {
                           std::cout << x.what() << " " << empty.valid() << "\n";
                       }
                       std::promise<int> pe;
                       auto fe = pe.get_future();
                       pe.set_exception(std::make_exception_ptr(std::out_of_range("index")));
                       try {
                           fe.get();
                       } catch (const std::out_of_range& x) {
                           std::cout << "out_of_range " << x.what() << "\n";
                       }

                       std::promise<int> slow;
                       auto sl = slow.get_future();
                       std::cout << (sl.wait_for(1ms) == std::future_status::timeout) << " ";
                       slow.set_value(5);
                       std::cout << (sl.wait_for(1ms) == std::future_status::ready) << " "
                                 << (sl.wait_until(std::chrono::steady_clock::now() + 1ms) ==
                                     std::future_status::ready)
                                 << " " << sl.get() << "\n";
                   }
             )cpp");
}

TEST(shared_mutex_and_shared_lock) {
    like_gpp("shared_mutex_and_shared_lock",
             R"cpp(#include <chrono>
#include <iostream>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

                   using namespace std::chrono_literals;

                   class Registry {
                   public:
                       void put(const std::string& k, int v) {
                           std::unique_lock lock(m_);
                           data_[k] = v;
                       }
                       int get(const std::string& k) const {
                           std::shared_lock lock(m_);
                           auto it = data_.find(k);
                           return it == data_.end() ? -1 : it->second;
                       }

                   private:
                       mutable std::shared_mutex m_;
                       std::map<std::string, int> data_;
                   };

                   int main() {
                       Registry r;
                       std::vector<std::thread> ts;
                       for (int w = 0; w < 2; ++w)
                           ts.emplace_back([&r, w] {
                               for (int i = 0; i < 200; ++i) r.put("k" + std::to_string(w), i);
                           });
                       long seen = 0;
                       std::mutex seen_m;
                       for (int rd = 0; rd < 4; ++rd)
                           ts.emplace_back([&] {
                               long local = 0;
                               for (int i = 0; i < 200; ++i) local += r.get("k0") >= -1;
                               std::lock_guard g(seen_m);
                               seen += local;
                           });
                       for (auto& t : ts) t.join();
                       std::cout << r.get("k0") << " " << r.get("k1") << " " << r.get("none") << " " << seen << "\n";

                       std::shared_mutex sm;
                       sm.lock_shared();
                       std::cout << sm.try_lock_shared() << " " << sm.try_lock() << "\n";
                       sm.unlock_shared();
                       sm.unlock_shared();
                       std::cout << sm.try_lock() << " " << sm.try_lock_shared() << "\n";
                       sm.unlock();

                       std::shared_lock<std::shared_mutex> l1(sm);
                       std::shared_lock<std::shared_mutex> l2(sm, std::try_to_lock);
                       std::cout << l1.owns_lock() << l2.owns_lock() << " " << (l1.mutex() == &sm) << "\n";
                       l2.unlock();
                       std::shared_lock<std::shared_mutex> l3(std::move(l1));
                       std::cout << l1.owns_lock() << l3.owns_lock() << static_cast<bool>(l3) << "\n";
                       l3.unlock();
                       std::shared_lock<std::shared_mutex> l4(sm, std::defer_lock);
                       std::cout << l4.owns_lock();
                       l4.lock();
                       std::cout << l4.owns_lock() << "\n";
                       try {
                           l4.lock();
                       } catch (const std::system_error& e) {
                           std::cout << "error " << e.what() << "\n";
                       }
                       l4.unlock();

                       std::shared_timed_mutex tm;
                       tm.lock();
                       bool got = true;
                       std::thread other([&] { got = tm.try_lock_shared_for(5ms); });
                       other.join();
                       std::cout << "timed " << got << " ";
                       tm.unlock();
                       std::thread other2([&] {
                           got = tm.try_lock_for(5ms);
                           if (got) tm.unlock();
                       });
                       other2.join();
                       std::cout << got << " " << tm.try_lock_until(std::chrono::steady_clock::now() + 1ms) << "\n";
                       tm.unlock();
                   }
             )cpp");
}

TEST(latch_and_barrier) {
    like_gpp("latch_and_barrier",
             R"cpp(#include <barrier>
#include <iostream>
#include <latch>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

                   int main() {
                       const int n = 4;
                       std::latch ready(n);
                       std::latch go(1);
                       std::vector<int> slots(n, 0);
                       std::vector<std::thread> ts;
                       for (int i = 0; i < n; ++i)
                           ts.emplace_back([&, i] {
                               slots[i] = i + 1;
                               ready.count_down();
                               go.wait();
                               slots[i] *= 10;
                           });
                       ready.wait();
                       int sum = 0;
                       for (int s : slots) sum += s;
                       std::cout << "before " << sum << " " << ready.try_wait() << go.try_wait() << "\n";
                       go.count_down();
                       for (auto& t : ts) t.join();
                       sum = 0;
                       for (int s : slots) sum += s;
                       std::cout << "after " << sum << " " << go.try_wait() << "\n";

                       std::latch meet(3);
                       std::thread a([&] { meet.arrive_and_wait(); });
                       std::thread b([&] { meet.arrive_and_wait(2); });
                       a.join();
                       b.join();
                       std::cout << "met " << meet.try_wait() << " " << (std::latch::max() > 0) << "\n";

                       int phases = 0;
                       std::vector<int> data(n, 0);
                       std::barrier sync(n, [&]() noexcept {
                           ++phases;
                           int total = 0;
                           for (int d : data) total += d;
                           std::cout << "phase " << phases << " total " << total << "\n";
                       });
                       std::vector<std::thread> ws;
                       for (int i = 0; i < n; ++i)
                           ws.emplace_back([&, i] {
                               for (int round = 1; round <= 3; ++round) {
                                   data[i] = round * (i + 1);
                                   sync.arrive_and_wait();
                               }
                           });
                       for (auto& w : ws) w.join();
                       std::cout << "phases " << phases << "\n";

                       std::barrier plain(2);
                       std::thread p([&] {
                           auto tok = plain.arrive();
                           plain.wait(std::move(tok));
                       });
                       plain.arrive_and_wait();
                       p.join();

                       int done = 0;
                       std::barrier dropping(3, [&]() noexcept { ++done; });
                       std::thread q([&] { dropping.arrive_and_drop(); });
                       std::thread r([&] {
                           dropping.arrive_and_wait();
                           dropping.arrive_and_wait();
                       });
                       dropping.arrive_and_wait();
                       dropping.arrive_and_wait();
                       q.join();
                       r.join();
                       std::cout << "dropped " << done << "\n";
                   }
             )cpp");
}

TEST(semaphores) {
    like_gpp("semaphores",
             R"cpp(#include <atomic>
#include <chrono>
#include <iostream>
#include <semaphore>
#include <thread>
#include <vector>

                   using namespace std::chrono_literals;

                   int main() {
                       // at most 2 workers at the same time
                       std::counting_semaphore<2> slots(2);
                       std::atomic<int> inside{0}, most{0};
                       std::vector<std::thread> ts;
                       for (int i = 0; i < 6; ++i)
                           ts.emplace_back([&] {
                               slots.acquire();
                               int now = ++inside;
                               int seen = most.load();
                               while (now > seen && !most.compare_exchange_weak(seen, now)) {
                               }
                               std::this_thread::sleep_for(1ms);
                               --inside;
                               slots.release();
                           });
                       for (auto& t : ts) t.join();
                       std::cout << "most " << most << " max " << decltype(slots)::max() << "\n";

                       // ping-pong with two binary semaphores
                       std::binary_semaphore ping(0), pong(0);
                       std::vector<int> order;
                       std::thread other([&] {
                           for (int i = 0; i < 3; ++i) {
                               ping.acquire();
                               order.push_back(2 * i + 1);
                               pong.release();
                           }
                       });
                       for (int i = 0; i < 3; ++i) {
                           order.push_back(2 * i);
                           ping.release();
                           pong.acquire();
                       }
                       other.join();
                       for (int x : order) std::cout << x;
                       std::cout << "\n";

                       std::counting_semaphore<10> s(1);
                       std::cout << s.try_acquire() << s.try_acquire() << " ";
                       std::cout << s.try_acquire_for(2ms) << " ";
                       s.release(3);
                       std::cout << s.try_acquire()
                                 << s.try_acquire_until(std::chrono::steady_clock::now() + 1ms)
                                 << s.try_acquire() << s.try_acquire() << "\n";
                       std::counting_semaphore<> big(0);
                       std::cout << (big.max() > 1000000) << " " << (std::binary_semaphore::max() == 1) << "\n";
                   }
             )cpp");
}

TEST(decltype_in_expressions) {
    like_gpp("decltype_in_expressions",
             R"cpp(#include <iostream>
#include <vector>
                   namespace util {
                   struct K {
                       static int max() { return 3; }
                       static constexpr int size = 7;
                   };
                   }  // namespace util
                   int main() {
                       util::K k;
                       double d = 2.5;
                       std::vector<int> v{1, 2};
                       auto i = decltype(v.size())(9);
                       auto w = decltype(v){4, 5, 6};
                       std::cout << decltype(k)::max() << " " << decltype(k)::size << " "
                                 << decltype(d)(7) / 2 << " " << i << " " << w.size() << " "
                                 << ::util::K::max() << "\n";
                   }
             )cpp");
}

TEST(jthread_and_stop_tokens) {
    like_gpp("jthread_and_stop_tokens",
             R"cpp(#include <atomic>
#include <chrono>
#include <iostream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

                   using namespace std::chrono_literals;

                   void count_until_stopped(std::stop_token st, std::atomic<int>* n) {
                       while (!st.stop_requested()) {
                           ++*n;
                           std::this_thread::sleep_for(100us);
                       }
                   }

                   int main() {
                       std::atomic<int> ticks{0};
                       {
                           std::jthread worker(count_until_stopped, &ticks);
                           while (ticks < 5) std::this_thread::yield();
                           std::cout << "joinable " << worker.joinable() << " possible "
                                     << worker.get_stop_token().stop_possible() << "\n";
                       }  // the destructor requests the stop and joins
                       std::cout << "stopped after " << (ticks >= 5) << "\n";

                       int result = 0;
                       {
                           std::jthread plain([&result](int a, int b) { result = a + b; }, 20, 22);
                       }
                       std::cout << "plain " << result << "\n";

                       std::jthread lam([](std::stop_token st) {
                           while (!st.stop_requested()) std::this_thread::sleep_for(100us);
                       });
                       std::cout << "request " << lam.request_stop() << lam.request_stop() << "\n";
                       lam.join();
                       std::cout << "joined " << lam.joinable() << "\n";

                       std::stop_source src;
                       std::stop_token tok = src.get_token();
                       std::vector<std::string> log;
                       {
                           std::stop_callback cb(tok, [&log] { log.push_back("callback"); });
                           std::cout << tok.stop_requested() << tok.stop_possible() << src.stop_possible() << " ";
                           src.request_stop();
                           std::cout << tok.stop_requested() << src.stop_requested() << " ";
                       }
                       std::stop_callback late(tok, [&log] { log.push_back("late, at once"); });
                       for (const auto& s : log) std::cout << s << "; ";
                       std::cout << "\n";

                       std::stop_token none;
                       std::stop_source nostate(std::nostopstate);
                       std::cout << none.stop_possible() << nostate.stop_possible() << nostate.request_stop()
                                 << " " << (src.get_token() == tok) << (none == std::stop_token()) << "\n";
                       std::stop_token orphan;
                       {
                           std::stop_source tmp;
                           orphan = tmp.get_token();
                           std::cout << orphan.stop_possible();
                       }
                       std::cout << orphan.stop_possible() << "\n";

                       std::jthread empty;
                       std::cout << empty.joinable() << empty.get_stop_source().stop_possible() << " "
                                 << (std::jthread::hardware_concurrency() > 0) << "\n";
                       std::jthread a([](std::stop_token st) {
                           while (!st.stop_requested()) std::this_thread::yield();
                       });
                       std::jthread b = std::move(a);
                       std::cout << a.joinable() << b.joinable() << "\n";
                       std::stop_source shared = b.get_stop_source();
                       shared.request_stop();
                       b.join();
                       std::cout << "done " << b.get_stop_token().stop_requested() << "\n";
                   }
             )cpp");
}

TEST(condition_variable_any) {
    like_gpp("condition_variable_any",
             R"cpp(#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <queue>
#include <shared_mutex>
#include <thread>
#include <vector>

                   using namespace std::chrono_literals;

                   int main() {
                       // with a shared_mutex: the writer locks exclusively, the readers wait shared
                       std::shared_mutex sm;
                       std::condition_variable_any cv;
                       int version = 0;
                       std::vector<int> seen(3, -1);
                       std::vector<std::thread> readers;
                       for (int i = 0; i < 3; ++i)
                           readers.emplace_back([&, i] {
                               std::shared_lock lk(sm);
                               cv.wait(lk, [&] { return version == 2; });
                               seen[i] = version;
                           });
                       for (int v = 1; v <= 2; ++v) {
                           {
                               std::unique_lock lk(sm);
                               version = v;
                           }
                           cv.notify_all();
                       }
                       for (auto& t : readers) t.join();
                       std::cout << seen[0] << seen[1] << seen[2] << "\n";

                       // with a recursive_mutex held twice? (one level) and a timeout
                       std::recursive_mutex rm;
                       std::unique_lock<std::recursive_mutex> rl(rm);
                       auto st = cv.wait_for(rl, 2ms);
                       std::cout << "timeout " << (st == std::cv_status::timeout) << " owns " << rl.owns_lock() << "\n";
                       bool ok = cv.wait_for(rl, 1ms, [] { return false; });
                       std::cout << "pred " << ok << " "
                                 << cv.wait_until(rl, std::chrono::steady_clock::now() + 1ms,
                                                  [] { return true; })
                                 << "\n";
                       rl.unlock();

                       // a queue whose consumer stops on request (jthread + stop_token)
                       std::mutex m;
                       std::condition_variable_any qcv;
                       std::queue<int> q;
                       int consumed = 0;
                       {
                           std::jthread consumer([&](std::stop_token stop) {
                               std::unique_lock lk(m);
                               while (true) {
                                   if (!qcv.wait(lk, stop, [&] { return !q.empty(); }))
                                       break;  // stop requested, queue empty
                                   consumed += q.front();
                                   q.pop();
                               }
                           });
                           for (int i = 1; i <= 4; ++i) {
                               {
                                   std::lock_guard g(m);
                                   q.push(i);
                               }
                               qcv.notify_one();
                               std::this_thread::sleep_for(200us);
                           }
                           while (true) {
                               std::lock_guard g(m);
                               if (q.empty()) break;
                           }
                       }  // requests the stop: the consumer's wait returns false
                       std::cout << "consumed " << consumed << "\n";

                       std::stop_source src;
                       src.request_stop();
                       std::unique_lock lk(m);
                       std::cout << "stopped " << qcv.wait(lk, src.get_token(), [] { return false; }) << " "
                                 << qcv.wait_for(lk, src.get_token(), 1s, [] { return true; }) << "\n";
                       std::stop_source live;
                       auto t0 = std::chrono::steady_clock::now();
                       bool r = qcv.wait_for(lk, live.get_token(), 3ms, [] { return false; });
                       std::cout << "waited " << r << " " << (std::chrono::steady_clock::now() - t0 >= 3ms) << "\n";
                   }
             )cpp");
}

TEST(atomic_ref) {
    like_gpp("atomic_ref",
             R"cpp(#include <atomic>
#include <iostream>
#include <thread>
#include <vector>

                   struct Stats {
                       long hits = 0;
                       double total = 0;
                       unsigned flags = 0;
                   };

                   enum class Mode { off, on };

                   int main() {
                       Stats s;
                       std::vector<std::thread> ts;
                       for (int t = 0; t < 4; ++t)
                           ts.emplace_back([&s, t] {
                               std::atomic_ref<long> hits(s.hits);
                               std::atomic_ref<double> total(s.total);
                               std::atomic_ref<unsigned> flags(s.flags);
                               for (int i = 0; i < 1000; ++i) {
                                   ++hits;
                                   total.fetch_add(0.5);
                               }
                               flags |= 1u << t;
                           });
                       for (auto& t : ts) t.join();
                       std::cout << s.hits << " " << s.total << " " << s.flags << "\n";

                       int x = 5;
                       std::atomic_ref<int> r(x);
                       std::atomic_ref<int> r2 = r;  // copies refer to the same object
                       r2 = 7;
                       std::cout << x << " " << r.load() << " " << int(r) << " " << r.exchange(9) << " " << x << "\n";
                       int expected = 1;
                       std::cout << r.compare_exchange_strong(expected, 2) << " " << expected << " ";
                       std::cout << r.compare_exchange_weak(expected, 3, std::memory_order_acq_rel,
                                                            std::memory_order_acquire)
                                 << " " << x << "\n";
                       std::cout << (r += 10) << " " << (r -= 3) << " " << r++ << " " << --r << " "
                                 << (r &= 6) << " " << (r ^= 3) << " " << r.fetch_or(8) << " " << x << "\n";
                       std::cout << std::atomic_ref<int>::is_always_lock_free << r.is_lock_free() << " "
                                 << std::atomic_ref<int>::required_alignment
                                 << std::atomic_ref<double>::required_alignment << " " << sizeof(r) << "\n";

                       int arr[4] = {10, 20, 30, 40};
                       int* p = arr;
                       std::atomic_ref<int*> pr(p);
                       pr += 2;
                       std::cout << *p << " " << *pr.fetch_sub(1) << " " << *p << "\n";

                       Mode m = Mode::off;
                       std::atomic_ref<Mode> mr(m);
                       mr.store(Mode::on, std::memory_order_release);
                       bool b = false;
                       std::atomic_ref<bool> br(b);
                       std::cout << (m == Mode::on) << br.exchange(true) << b << "\n";

                       int flag = 0;
                       std::thread waker([&flag] {
                           std::atomic_ref<int>(flag).store(1);
                           std::atomic_ref<int>(flag).notify_one();
                       });
                       std::atomic_ref<int>(flag).wait(0);
                       waker.join();
                       std::cout << "woken " << flag << "\n";
                       const std::atomic_ref<int> cr(x);
                       cr.store(100);
                       std::cout << cr.fetch_add(1) << " " << x << "\n";
                   }
             )cpp");
}

TEST(functional_cast_with_conversion_operator) {
    like_gpp("functional_cast_with_conversion_operator",
             R"cpp(#include <iostream>
#include <optional>
                   struct W {
                       int v;
                       operator int() const { return v; }
                   };
                   struct E {
                       explicit operator double() const { return 2.5; }
                   };
                   int main() {
                       W w{3};
                       std::optional<int> o = 4, none;
                       std::cout << static_cast<int>(w) << (int)w << int(w) << long(w) << " " << double(E{})
                                 << " " << bool(o) << bool(none) << "\n";
                   }
             )cpp");
}

TEST(osyncstream) {
    like_gpp("osyncstream",
             R"cpp(#include <iostream>
#include <sstream>
#include <string>
#include <syncstream>
#include <thread>
#include <vector>

                   int main() {
                       // whole lines from 4 threads: each line comes out in one piece
                       std::ostringstream out;
                       {
                           std::vector<std::thread> ts;
                           for (int t = 0; t < 4; ++t)
                               ts.emplace_back([&out, t] {
                                   for (int i = 0; i < 50; ++i) {
                                       std::osyncstream sync(out);
                                       sync << "thread " << t << " line " << i << " "
                                            << std::string(20, char('a' + t)) << '\n';
                                   }
                               });
                           for (auto& t : ts) t.join();
                       }
                       std::istringstream in(out.str());
                       std::string line;
                       int lines = 0, bad = 0;
                       while (std::getline(in, line)) {
                           ++lines;
                           std::istringstream ls(line);
                           std::string word, tail;
                           int t = -1, i = -1;
                           ls >> word >> t >> word >> i >> tail;
                           if (tail != std::string(20, char('a' + t))) ++bad;
                       }
                       std::cout << lines << " lines, " << bad << " broken\n";

                       // nothing is written before emit() or the end
                       std::ostringstream target;
                       {
                           std::osyncstream s(target);
                           s << "one " << 1;
                           std::cout << "[" << target.str() << "] ";
                           s.emit();
                           std::cout << "[" << target.str() << "] ";
                           s << " two" << std::endl;  // endl only requests the flush
                           std::cout << "[" << target.str() << "] ";
                           s << std::emit_on_flush << "three" << std::flush;
                           std::cout << "[" << target.str() << "] ";
                           s << std::noemit_on_flush << "four\n" << std::flush;
                           std::cout << "[" << target.str() << "] ";
                           s << "five\n" << std::flush_emit;
                           std::cout << "[" << target.str() << "] ";
                           s << "six\n";
                           std::cout << "\n";
                       }
                       std::cout << "[" << target.str() << "]\n";

                       std::osyncstream(std::cout) << "temporary " << 42 << std::endl;
                       std::cout << "plain" << std::flush_emit << std::endl;
                   }
             )cpp");
}

TEST(stream_manipulators_and_flush) {
    like_gpp("stream_manipulators_and_flush",
             R"cpp(#include <iostream>
#include <sstream>

                   std::ostream& tab(std::ostream& os) {
                       return os << "\t";
                   }
                   std::ostream& stars(std::ostream& os) {
                       for (int i = 0; i < 3; ++i) os << '*';
                       return os;
                   }

                   int main() {
                       std::cout << "a" << tab << "b" << std::flush << stars << "\n";
                       std::ostringstream ss;
                       ss << stars << 1 << tab << 2 << std::flush;
                       std::cout << ss.str() << std::endl;
                       std::cerr << "err" << std::flush << tab << "x\n";
                   }
             )cpp");
}

TEST(span_reverse_bytes_and_fixed_subspans) {
    like_gpp("span_reverse_bytes_and_fixed_subspans",
             R"cpp(#include <array>
#include <cstddef>
#include <iostream>
#include <span>
#include <string>
#include <vector>

                   void show(std::span<const int> s) {
                       for (int x : s) std::cout << x << ' ';
                       std::cout << "| ";
                   }

                   int main() {
                       std::vector<int> v{1, 2, 3, 4, 5, 6};
                       std::span<int> s(v);
                       auto mid = s.subspan<1, 3>();
                       show(mid);
                       auto tail = s.subspan<4>();
                       show(tail);
                       std::cout << decltype(mid)::extent << " " << (decltype(tail)::extent == std::dynamic_extent) << "\n";

                       for (auto it = s.rbegin(); it != s.rend(); ++it) std::cout << *it;
                       std::cout << " " << *s.cbegin() << " " << s.cend() - s.cbegin() << "\n";

                       int arr[4] = {0x01020304, 5, 6, 7};
                       std::span<int, 4> fixed(arr);
                       std::span<int> dyn = fixed;
                       std::span<const int, 4> cfixed = fixed;
                       std::cout << dyn.size() << " " << cfixed.back() << " " << sizeof(std::span<int>) << "\n";
                       auto bytes = std::as_bytes(fixed);
                       std::cout << bytes.size() << " " << decltype(bytes)::extent << " "
                                 << std::to_integer<int>(bytes[0]) << "\n";
                       auto wb = std::as_writable_bytes(std::span(arr, 1));
                       wb[0] = std::byte{0xff};
                       std::cout << (arr[0] & 0xff) << "\n";

                       std::span<int>::value_type a = 1;
                       std::span<const int>::element_type b = 2;
                       std::span<int>::reference r = v[0];
                       std::span<int>::const_reference cr = v[1];
                       std::span<int>::pointer p = v.data();
                       std::span<int>::size_type n = s.size();
                       std::span<int>::difference_type d = -1;
                       std::cout << a << b << r << cr << *p << n << d << "\n";

                       show(v);
                       std::cout << s.first<2>()[1] << " " << s.last(2)[0] << "\n";
                       std::string str = "hello";
                       std::span<char> cs(str);
                       cs[0] = 'J';
                       std::span<const char, 5> cc(str.data(), 5);
                       std::cout << str << " " << cc.size_bytes() << " " << std::span<int, 0>().empty() << "\n";
                       std::array<int, 3> ar{7, 8, 9};
                       std::span sa(ar);
                       std::cout << decltype(sa)::extent << " " << sa.subspan(1).front() << " " << sa.last<1>()[0] << "\n";
                   }
             )cpp");
}

TEST(const_deduced_from_pointers_and_arrays) {
    like_gpp("const_deduced_from_pointers_and_arrays",
             R"cpp(#include <iostream>
#include <span>
#include <vector>

                   template <typename T>
                   struct Box {
                       T* p;
                       Box(T* q) : p(q) {}
                   };
                   template <typename T>
                   Box(T*) -> Box<T>;

                   template <typename T>
                   void kind(T*) {
                       std::cout << "ptr ";
                   }
                   template <typename T, unsigned long N>
                   unsigned long len(T (&)[N]) {
                       return N;
                   }

                   int main() {
                       const int a[2] = {1, 2};
                       int b[3] = {4, 5, 6};
                       const int* p = a;
                       Box bx(p);
                       Box by(b + 1);
                       *by.p = 9;
                       std::cout << *bx.p << " " << b[1] << " " << len(a) << len(b) << "\n";
                       std::span s(a);
                       std::span<const int, 2> s2 = s;
                       std::span t(b);
                       t[0] = 7;
                       std::span u(p, 2);
                       std::cout << s.size() << s2[1] << decltype(s)::extent << " " << b[0] << " " << u.back() << "\n";
                       const std::vector<int> cv{3, 4};
                       std::span w(cv);
                       std::cout << w.front() << "\n";
                       kind(p);
                       kind(b);
                       std::cout << "\n";
                   }
             )cpp");
}

TEST(std_byte) {
    like_gpp("std_byte",
             R"cpp(#include <cstddef>
#include <iostream>

                   int main() {
                       std::byte b{0x3c};
                       std::byte m = std::byte{0x0f};
                       std::cout << std::to_integer<int>(b | m) << " " << std::to_integer<int>(b & m) << " "
                                 << std::to_integer<int>(b ^ m) << " " << std::to_integer<int>(~b) << " "
                                 << std::to_integer<int>(b << 2) << " " << std::to_integer<int>(b >> 3)
                                 << "\n";
                       b |= std::byte{1};
                       b &= std::byte{0xf1};
                       b ^= std::byte{0x80};
                       b <<= 1;
                       b >>= 2;
                       std::cout << std::to_integer<unsigned>(b) << " " << (b == std::byte{0x2c}) << " "
                                 << sizeof(std::byte) << "\n";
                       std::size_t n = 3;
                       std::ptrdiff_t d = -2;
                       std::cout << n + d << "\n";
                   }
             )cpp");
}

TEST(enum_brace_init_and_unary_operators) {
    like_gpp("enum_brace_init_and_unary_operators",
             R"cpp(#include <iostream>
                   enum class Flags : unsigned { none = 0, a = 1, b = 2, c = 4 };
                   Flags operator|(Flags x, Flags y) {
                       return Flags(unsigned(x) | unsigned(y));
                   }
                   Flags operator~(Flags x) {
                       return Flags(~unsigned(x) & 7u);
                   }
                   bool operator!(Flags x) {
                       return x == Flags::none;
                   }
                   enum Color : unsigned char { red, green };
                   int main() {
                       Flags f{3};
                       Flags g = ~f;
                       Color c{1};
                       std::cout << unsigned(g) << " " << !Flags::none << !f << " " << unsigned(f | Flags::c)
                                 << " " << int(c) << " " << -red << ~green << "\n";
                   }
             )cpp");
}

TEST(mdspan) {
    like_gpp("mdspan",
             R"cpp(#include <array>
#include <iostream>
#include <mdspan>
#include <vector>

                   template <typename M>
                   void print(const M& m) {
                       for (typename M::index_type i = 0; i < m.extent(0); ++i) {
                           for (typename M::index_type j = 0; j < m.extent(1); ++j) std::cout << m[i, j] << ' ';
                           std::cout << "/ ";
                       }
                       std::cout << "\n";
                   }

                   int main() {
                       std::vector<int> v(12);
                       for (int i = 0; i < 12; ++i) v[i] = i;

                       std::mdspan m(v.data(), 3, 4);  // dextents<size_t, 2>, layout_right
                       print(m);
                       std::cout << m.rank() << m.rank_dynamic() << " " << m.extent(0) << m.extent(1) << " "
                                 << m.size() << " " << m.stride(0) << m.stride(1) << " "
                                 << (decltype(m)::static_extent(0) == std::dynamic_extent) << "\n";
                       m[1, 2] = 99;
                       std::cout << v[6] << "\n";

                       std::mdspan<int, std::extents<int, 2, 6>> f(v.data());
                       std::cout << f[1, 0] << " " << f.extent(1) << decltype(f)::rank_dynamic()
                                 << decltype(f)::static_extent(1) << "\n";

                       std::mdspan<int, std::dextents<long, 2>, std::layout_left> l(v.data(), 3, 4);
                       std::cout << l[1, 0] << l[0, 1] << " " << l.stride(0) << l.stride(1) << " " << l.is_exhaustive() << "\n";

                       std::array<int, 2> strides{1, 3};
                       std::layout_stride::mapping sm(std::dextents<int, 2>(4, 3), strides);  // transposed
                                                                                              // view
                       std::mdspan t(v.data(), sm);
                       print(t);
                       std::cout << sm.required_span_size() << " " << t.stride(1) << " " << t.is_exhaustive() << "\n";

                       std::mdspan<int, std::extents<std::size_t, std::dynamic_extent, 2>> mixed(v.data(), 5);
                       std::cout << mixed.extent(0) << mixed.extent(1) << " " << mixed[4, 1] << "\n";

                       std::array<std::size_t, 2> idx{2, 3};
                       std::cout << m[idx] << " ";
                       std::mdspan<const int, std::dextents<std::size_t, 2>> cm = m;
                       std::cout << cm[0, 3] << " " << (cm.extents() == m.extents()) << "\n";

                       int cube[24];
                       for (int i = 0; i < 24; ++i) cube[i] = i * 10;
                       std::mdspan c3(cube, 2, 3, 4);
                       std::cout << c3[1, 2, 3] << " " << c3.rank() << "\n";

                       std::extents<int, 3, std::dynamic_extent> e(7);
                       std::extents e2(2, 5);
                       std::cout << e.extent(0) << e.extent(1) << decltype(e)::rank_dynamic() << " "
                                 << e2.extent(1) << decltype(e2)::rank_dynamic() << "\n";
                       std::layout_right::mapping<std::dextents<int, 2>> rm(std::dextents<int, 2>(2, 3));
                       std::cout << rm(1, 2) << rm.required_span_size() << rm.is_unique() << "\n";
                       std::mdspan<int, std::dextents<int, 1>> empty;
                       std::cout << empty.empty() << (empty.data_handle() == nullptr) << "\n";
                   }
             )cpp");
}

TEST(multidimensional_subscript_packs_and_guide_constraints) {
    like_gpp("multidimensional_subscript_packs_and_guide_constraints",
             R"cpp(#include <iostream>
#include <type_traits>

                   // C++23: operator[] with several parameters
                   struct Grid {
                       int v[6];
                       int& operator[](int i, int j) { return v[i * 3 + j]; }
                       int operator[](int i) const { return v[i]; }
                   };

                   // a member type of the template itself, declared later (`typename ...::type`)
                   constexpr unsigned long none = static_cast<unsigned long>(-1);
                   template <unsigned long... E>
                   struct List {
                       static constexpr unsigned long size() { return sizeof...(E); }
                       static constexpr unsigned long misses() { return (0 + ... + (E == none ? 1 : 0)); }
                       // an unqualified static member in the constraint of a member template
                       template <typename... I>
                           requires(sizeof...(I) == size())
                       static unsigned long sum(I... i) {
                           return (0ul + ... + static_cast<unsigned long>(i));
                       }
                   };
                   template <unsigned long R, unsigned long... E>
                   struct Repeat {
                       using type = typename Repeat<R - 1, none, E...>::type;
                   };
                   template <unsigned long... E>
                   struct Repeat<0, E...> {
                       using type = List<E...>;
                   };

                   // a non-type pack deduced from an instance
                   template <unsigned long... E>
                   unsigned long count(const List<E...>&) {
                       return sizeof...(E);
                   }

                   // deduction guides with constraints
                   template <typename T>
                   struct Box {
                       T v;
                       int kind;
                       Box(T x, int k) : v(x), kind(k) {}
                   };
                   template <typename T>
                       requires std::is_integral_v<T>
                   Box(T, int) -> Box<long>;
                   template <typename T>
                       requires(!std::is_integral_v<T>)
                   Box(T, int) -> Box<double>;

                   int main() {
                       Grid g{{1, 2, 3, 4, 5, 6}};
                       g[1, 2] = 60;
                       std::cout << g[1, 2] << " " << g[0, 1] << " " << g[4] << "\n";
                       using R = Repeat<3>::type;
                       std::cout << R::size() << R::misses() << List<1, none, 2>::misses() << " "
                                 << List<1, 2>::sum(3, 4) << " " << count(R()) << "\n";
                       Box a(3, 1);
                       Box b(2.5f, 2);
                       std::cout << sizeof(a.v) << sizeof(b.v) << " " << a.v << " " << b.v << "\n";
                   }
             )cpp");
}

TEST(flat_map) {
    like_gpp("flat_map",
             R"cpp(#include <flat_map>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

                   template <typename M>
                   void show(const M& m) {
                       for (const auto& [k, v] : m) std::cout << k << '=' << v << ' ';
                       std::cout << "(" << m.size() << ")\n";
                   }

                   int main() {
                       std::flat_map<std::string, int> fm{{"pear", 3}, {"apple", 1}, {"fig", 7}, {"apple", 9}};
                       show(fm);
                       fm["kiwi"] = 4;
                       fm["fig"] += 10;
                       auto [it, ok] = fm.insert({"banana", 2});
                       std::cout << it->first << ok << " " << fm.insert({"pear", 0}).second << " " << fm.at("pear") << "\n";
                       fm.try_emplace("cherry", 5);
                       fm.insert_or_assign("apple", 100);
                       fm.emplace("date", 6);
                       show(fm);
                       std::cout << fm.contains("fig") << fm.count("plum") << " "
                                 << (fm.find("plum") == fm.end()) << " " << fm.lower_bound("c")->first << " "
                                 << fm.upper_bound("date")->first << "\n";
                       for (auto [k, v] : fm) v *= 2;  // the values can be changed through the references
                       auto first = fm.begin();
                       first->second = -1;
                       show(fm);
                       std::cout << fm.erase("kiwi") << fm.erase("plum") << " ";
                       auto next = fm.erase(fm.find("cherry"));
                       std::cout << next->first << " " << (fm.end() - fm.begin()) << "\n";
                       try {
                           fm.at("nothing");
                       } catch (const std::out_of_range& e) {
                           std::cout << "out_of_range\n";
                       }

                       for (const auto& k : fm.keys()) std::cout << k << ' ';
                       for (int v : fm.values()) std::cout << v << ' ';
                       std::cout << "\n";
                       for (auto r = fm.rbegin(); r != fm.rend(); ++r) std::cout << (*r).first << ' ';
                       std::cout << "\n";

                       std::vector<int> keys{5, 1, 4, 1, 3};
                       std::vector<double> vals{0.5, 1.5, 4.5, 9.5, 3.5};
                       std::flat_map<int, double> nums(keys, vals);
                       show(nums);
                       std::flat_map<int, double, std::greater<int>> desc{{1, 1.0}, {3, 3.0}, {2, 2.0}};
                       show(desc);
                       std::cout << std::erase_if(nums, [](const auto& e) { return e.second > 3; }) << " ";
                       show(nums);
                       auto c = std::move(nums).extract();
                       std::cout << nums.empty() << c.keys.size() << c.values[1] << "\n";
                       nums.replace(std::move(c.keys), std::move(c.values));
                       std::flat_map<int, double> same(std::sorted_unique, {{1, 1.5}, {3, 3.5}});
                       std::cout << (nums == same) << (nums != same) << " ";
                       auto [lo, hi] = nums.equal_range(3);
                       std::cout << (hi - lo) << " ";
                       std::flat_map<int, double>::const_iterator ci = nums.begin();
                       std::cout << ci->second << " " << nums.begin()[1].second << "\n";
                       std::pair<int, double> copy = *nums.begin();
                       std::cout << copy.first << " " << copy.second << "\n";

                       std::flat_multimap<int, std::string> mm{{2, "b"}, {1, "a"}, {2, "c"}};
                       mm.insert({2, "d"});
                       mm.emplace(0, "z");
                       show(mm);
                       std::cout << mm.count(2) << " " << mm.find(2)->second << " " << mm.erase(2) << " ";
                       show(mm);
                       std::flat_map m2(std::vector<char>{'b', 'a'}, std::vector<int>{2, 1});
                       show(m2);
                       std::flat_map<int, int> a{{1, 1}}, b{{2, 2}, {3, 3}};
                       a.swap(b);
                       std::cout << a.size() << b.size() << " " << a.key_comp()(1, 2) << "\n";
                   }
             )cpp");
}

TEST(brace_list_overloads_const_pointer_difference_unused_catch) {
    like_gpp("brace_list_overloads_const_pointer_difference_unused_catch",
             R"cpp(#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

                   // `Ref<T*>` also matches `const int*` (`T` is `const int`)
                   template <typename It>
                   struct Ref {
                       static constexpr int kind = 0;
                   };
                   template <typename T>
                   struct Ref<T*> {
                       static constexpr int kind = 1;
                       using type = T&;
                   };

                   struct Bag {
                       int n = 0;
                       std::string last;
                       void add(const std::pair<std::string, int>& p) {
                           n += p.second;
                           last = p.first;
                       }
                       void add(std::initializer_list<std::pair<std::string, int>> list) {
                           for (const auto& p : list) add(p);
                       }
                   };

                   int main() {
                       Bag b;
                       b.add({"one", 1});                // one pair: "one" is no pair
                       b.add({{"two", 2}, {"six", 6}});  // a list of pairs
                       std::cout << b.n << " " << b.last << "\n";
                       int a[4] = {1, 2, 3, 4};
                       const int* p = a + 3;
                       int* q = a;
                       std::cout << (p - q) << (q - p) << "\n";
                       try {
                           throw std::runtime_error("x");
                       } catch (const std::exception& e) {
                           std::cout << "caught\n";
                       }
                       int x = 5;
                       Ref<const int*>::type r = x;
                       std::cout << Ref<const int*>::kind << Ref<int*>::kind << Ref<int>::kind << r << "\n";
                   }
             )cpp");
}

TEST(flat_set) {
    like_gpp("flat_set",
             R"cpp(#include <flat_set>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

                   template <typename S>
                   void show(const S& s) {
                       for (const auto& x : s) std::cout << x << ' ';
                       std::cout << "(" << s.size() << ")\n";
                   }

                   int main() {
                       std::flat_set<int> s{5, 1, 4, 1, 3};
                       show(s);
                       auto [it, ok] = s.insert(2);
                       std::cout << *it << ok << " " << s.insert(4).second << " " << *s.emplace(9).first << "\n";
                       s.insert({7, 0, 7});
                       show(s);
                       std::cout << s.contains(3) << s.contains(6) << s.count(7) << " "
                                 << (s.find(6) == s.end()) << " " << *s.lower_bound(6) << " "
                                 << *s.upper_bound(7) << " " << (s.end() - s.begin()) << "\n";
                       std::cout << s.erase(4) << s.erase(42) << " " << *s.erase(s.find(0)) << " ";
                       show(s);
                       for (auto r = s.rbegin(); r != s.rend(); ++r) std::cout << *r << ' ';
                       std::cout << "\n";
                       std::cout << std::erase_if(s, [](int x) { return x % 2 == 0; }) << " ";
                       show(s);

                       std::vector<std::string> words{"pear", "apple", "fig", "apple"};
                       std::flat_set<std::string> ws(words);
                       show(ws);
                       std::flat_set<std::string, std::greater<std::string>> desc(words.begin(), words.end());
                       show(desc);
                       std::flat_set ded{2.5, 1.5};
                       show(ded);
                       std::vector<int> v = std::move(s).extract();
                       std::cout << s.empty() << v.size() << v[0] << " ";
                       s.replace(std::move(v));
                       std::flat_set<int> same(std::sorted_unique, {1, 3, 5, 7, 9});
                       std::cout << (s == same) << (s != same) << " ";
                       auto [lo, hi] = same.equal_range(5);
                       std::cout << (hi - lo) << *lo << " " << same.key_comp()(1, 2) << "\n";

                       std::flat_multiset<int> ms{3, 1, 3, 2};
                       ms.insert(3);
                       ms.emplace(0);
                       show(ms);
                       std::cout << ms.count(3) << " " << (ms.find(3) - ms.begin()) << " " << ms.erase(3) << " ";
                       show(ms);
                       std::flat_set<int> a{1}, b{2, 3};
                       a.swap(b);
                       std::cout << a.size() << b.size() << "\n";
                   }
             )cpp");
}

TEST(print_ranges_tuples_debug_nested_width_pointers) {
    like_gpp("print_ranges_tuples_debug_nested_width_pointers",
             R"cpp(#include <print>
#include <vector>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <list>
#include <string_view>
                   int main() {
                       std::vector<std::string> vs{"a", "b\"c"};
                       std::println("{}|{::>4}|{::?}|{:n}|{:>14}|{:*<16}|", vs, vs, vs, vs, vs, vs);
                       std::vector<char> vc{'x', '\''};
                       std::println("{}|{::}|{:n}", vc, vc, vc);
                       std::map<std::string, int> m{{"k", 1}, {"j", 2}};
                       std::println("{}|{:n}|{:m}", m, m, m);
                       std::set<int> s{2, 1};
                       std::println("{}|{:n}|{::#x}|", s, s, s);
                       std::vector<std::vector<int>> vv{{1, 2}, {}};
                       std::println("{}|{::n}|", vv, vv);
                       std::pair<std::string, char> p{"s", 'c'};
                       std::println("{}|{:n}|{:m}|{:>12}|", p, p, p, p);
                       std::tuple<int, std::string, double> t{1, "t", 2.5};
                       std::tuple<> e;
                       std::println("{}|{:n}|{}|", t, t, e);
                       std::vector<std::pair<int, std::string>> vp{{1, "a"}};
                       std::println("{}|{:m}|", vp, vp);
                       std::list<double> l{1.5, 0.1};
                       std::println("{}", l);
                       std::println("{:?}|{:?}|{:?}|{:?}|{:?}|{:>8?}|", std::string("t\tn\nr\r\\q\"a'"), 'a',
                                    '\'', '"', '\n', "x");
                       std::println("{:?}|{:?}", std::string("\x01\x7f"), '\0');
                       std::string_view sv = "sv";
                       std::vector<std::string_view> vsv{sv};
                       std::println("{:?}|{}|", sv, vsv);
                       std::vector<bool> vb{true, false};
                       std::println("{}", vb);
                       int a[3] = {1, 2, 3};
                       std::println("{}", a);
                       std::print(stdout, "{}-{}\n", 1, 2);
                       std::println(stdout, "{:>{}}", "w", 3);
                       std::println("{}|{:p}|{:>10}|", static_cast<const void*>(nullptr), (void*)nullptr, (const void*)nullptr);
                       std::println("[{:{}}] [{:>{}}] [{:.{}f}] [{:^{}.{}}]", 5, 6, "x", 4, 3.14159, 2, 2.0, 7, 3);
                       std::println("[{1:{0}}] [{2:>{0}.{3}}]", 6, 42, 1.23456, 2);
                   }
             )cpp");
}

TEST(member_types_of_base_classes) {
    like_gpp("member_types_of_base_classes",
             R"cpp(#include <iostream>
                   struct B {
                       using mt = int;
                   };
                   struct D : B {};
                   template <typename T>
                   struct TB {
                       using mt = T;
                   };
                   template <typename T>
                   struct TD : TB<T> {};
                   template <typename T>
                   concept HasMt = requires { typename T::mt; };
                   int main() {
                       D::mt a = 1;
                       TD<int>::mt b = 2;
                       std::cout << HasMt<B> << HasMt<D> << HasMt<TD<int>> << HasMt<int> << a << b << "\n";
                   }
             )cpp");
}

// `std::cerr` is tied to `std::cout`: what `cout` holds appears first (stdout and stderr in
// one pipe, where `cout` is fully buffered)
TEST(cerr_is_tied_to_cout) {
    std::string c_code = cpp2c::compile(R"cpp(#include <iostream>
#include <print>
                                              void note(std::ostream& os, const char* s) {
                                                  os << s;
                                              }
                                              int main() {
                                                  std::cout << "a\n";
                                                  std::cerr << "b\n";
                                                  std::cout << "c\n";
                                                  note(std::cerr, "d\n");
                                                  std::cout << "e\n";
                                                  std::println(std::cerr, "{}", 'f');
                                              }
    )cpp");
    fs::path d = work_dir("cerr_tied");
    write_file(d / "prog.c", c_code);
    RunResult build = run(quote(cc()) + " -std=c11 -w -o " + quote((d / "prog").string()) + " " +
                          quote((d / "prog.c").string()) + " -lm 2>&1");
    CHECK_EQ(build.code, 0);
    CHECK_EQ(run(quote((d / "prog").string()) + " 2>&1").out, std::string("a\nb\nc\nd\ne\nf\n"));
}

TEST(generator_basics) {
    like_gpp("generator_basics",
             R"cpp(#include <generator>
#include <iostream>
#include <string>

                   std::generator<int> count(int from, int n) {
                       for (int i = 0; i < n; ++i) co_yield from + i;
                   }

                   std::generator<long> fib() {
                       long a = 0, b = 1;
                       while (true) {
                           co_yield a;
                           long t = a + b;
                           a = b;
                           b = t;
                       }
                   }

                   int main() {
                       for (int x : count(5, 4)) std::cout << x << ' ';
                       std::cout << '\n';
                       for (long f : fib()) {
                           if (f > 100) break;
                           std::cout << f << ' ';
                       }
                       std::cout << '\n';
                   }
             )cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(generator_objects_destruction_exceptions) {
    like_gpp("generator_objects_destruction_exceptions",
             R"cpp(#include <generator>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

                   struct Noisy {
                       std::string name;
                       explicit Noisy(std::string n) : name(std::move(n)) { std::cout << "+" << name << ' '; }
                       ~Noisy() { std::cout << "-" << name << ' '; }
                   };

                   std::generator<std::string> words(std::vector<std::string> list, std::string suffix) {
                       for (const auto& w : list) co_yield w + suffix;
                   }

                   std::generator<int> guarded(int n) {
                       Noisy outer("outer");
                       for (int i = 0; i < n; ++i) {
                           Noisy inner("in" + std::to_string(i));
                           co_yield i;
                       }
                       if (n > 2) co_return;
                       std::cout << "end ";
                   }

                   std::generator<int> evens(int limit) {
                       for (int x : guarded(limit))
                           if (x % 2 == 0) co_yield x * 10;
                   }

                   std::generator<char> classify(std::string s) {
                       for (char c : s) {
                           switch (c) {
                               case 'a': co_yield 'A'; break;
                               default: co_yield '.';
                           }
                       }
                       int x = 1;
                       {
                           int x = 2;
                           co_yield static_cast<char>('0' + x);
                       }
                       co_yield static_cast<char>('0' + x);
                   }

                   std::generator<int> failing() {
                       co_yield 1;
                       throw std::runtime_error("broken");
                   }

                   int main() {
                       for (const std::string& w : words({"a", "b"}, "!")) std::cout << w << ' ';
                       std::cout << '\n';
                       for (int x : guarded(2)) std::cout << x << ' ';
                       std::cout << '\n';
                       for (int x : guarded(5)) {
                           std::cout << x << ' ';
                           if (x == 1) break;  // the suspended body is destroyed with the generator
                       }
                       std::cout << '\n';
                       for (int x : evens(5)) std::cout << x << ' ';
                       std::cout << '\n';
                       for (char c : classify("xay")) std::cout << c;
                       std::cout << '\n';
                       {
                           auto g = guarded(3);  // never started: nothing to destroy
                       }
                       std::cout << "unused\n";
                       auto g = guarded(3);
                       auto it = g.begin();
                       std::cout << *it << ' ';
                       ++it;
                       std::cout << *it << ' ';
                       auto moved = std::move(g);
                       ++it;
                       std::cout << *it << (it == moved.end()) << ' ';
                       ++it;
                       std::cout << (it == moved.end()) << '\n';
                       try {
                           for (int x : failing()) std::cout << x << ' ';
                       } catch (const std::runtime_error& e) {
                           std::cout << "caught " << e.what() << '\n';
                       }
                   }
             )cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(generator_recursion_try_structs) {
    like_gpp("generator_recursion_try_structs",
             R"cpp(#include <generator>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

                   struct Node {
                       int value;
                       std::unique_ptr<Node> left, right;
                   };

                   std::unique_ptr<Node> leaf(int v) {
                       auto n = std::make_unique<Node>();
                       n->value = v;
                       return n;
                   }

                   // in-order traversal: a generator that iterates generators of itself
                   std::generator<int> inorder(const Node* n) {
                       if (!n) co_return;
                       for (int x : inorder(n->left.get())) co_yield x;
                       co_yield n->value;
                       for (int x : inorder(n->right.get())) co_yield x;
                   }

                   struct Point {
                       int x, y;
                   };

                   std::generator<Point> diagonal(int n) {
                       for (int i = 0; i < n; ++i) {
                           Point p{i, i * i};
                           co_yield p;
                       }
                   }

                   std::generator<int> safe_div(int a, int b) {
                       int r = 0;
                       try {
                           if (b == 0) throw std::invalid_argument("zero");
                           r = a / b;
                       } catch (const std::invalid_argument& e) {
                           std::cout << "[" << e.what() << "] ";
                           r = -1;
                       }
                       co_yield r;
                       co_yield r * 2;
                   }

                   std::generator<const char*> names() {
                       const char* list[] = {"x", "y", "z"};
                       for (const char* s : list) co_yield s;
                   }

                   int main() {
                       Node root{4, nullptr, nullptr};
                       root.left = leaf(2);
                       root.left->left = leaf(1);
                       root.left->right = leaf(3);
                       root.right = leaf(6);
                       root.right->right = leaf(7);
                       for (int v : inorder(&root)) std::cout << v << ' ';
                       std::cout << '\n';
                       for (const Point& p : diagonal(4)) std::cout << '(' << p.x << ',' << p.y << ')';
                       std::cout << '\n';
                       for (int v : safe_div(9, 3)) std::cout << v << ' ';
                       for (int v : safe_div(1, 0)) std::cout << v << ' ';
                       std::cout << '\n';
                       for (auto s : names()) std::cout << s;
                       std::cout << '\n';
                       std::generator<int> g = inorder(&root);
                       int sum = 0;
                       for (auto it = g.begin(); it != g.end(); ++it) sum += *it;
                       std::cout << sum << '\n';
                   }
             )cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(generator_methods_and_lambdas) {
    like_gpp("generator_methods_and_lambdas",
             R"cpp(#include <generator>
#include <iostream>
#include <string>
#include <vector>

                   class Inventory {
                   public:
                       void add(std::string item, int count) {
                           items_.push_back(item);
                           counts_.push_back(count);
                       }
                       std::generator<std::string> in_stock() const {
                           for (size_t i = 0; i < items_.size(); ++i)
                               if (counts_[i] > 0) co_yield items_[i] + "x" + std::to_string(counts_[i]);
                       }
                       static std::generator<int> range(int n) {
                           for (int i = 0; i < n; ++i) co_yield i;
                       }

                   private:
                       std::vector<std::string> items_;
                       std::vector<int> counts_;
                   };

                   int main() {
                       Inventory inv;
                       inv.add("apple", 3);
                       inv.add("pear", 0);
                       inv.add("plum", 7);
                       for (const auto& s : inv.in_stock()) std::cout << s << ' ';
                       std::cout << '\n';
                       for (int i : Inventory::range(3)) std::cout << i;
                       std::cout << '\n';
                       int step = 3;
                       auto multiples = [step](int n) -> std::generator<int> {
                           for (int i = 1; i <= n; ++i) co_yield i* step;
                       };
                       for (int m : multiples(4)) std::cout << m << ' ';
                       std::cout << '\n';
                   }
             )cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(generator_elements_of) {
    like_gpp("generator_elements_of",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <memory>
#include <ranges>
#include <string>
#include <vector>

                   std::generator<int> digits(int n) {
                       for (int i = 0; i < n; ++i) co_yield i;
                   }

                   std::generator<int> concat() {
                       co_yield -1;
                       co_yield std::ranges::elements_of(digits(3));
                       auto more = digits(2);
                       co_yield std::ranges::elements_of(more);  // an lvalue generator
                       auto last = digits(1);
                       co_yield std::ranges::elements_of(std::move(last));
                       co_yield 99;
                   }

                   struct Node {
                       std::string name;
                       std::vector<Node> children;
                   };

                   // all names, depth first
                   std::generator<std::string> walk(const Node& n, std::string prefix) {
                       co_yield prefix + n.name;
                       for (const Node& c : n.children) co_yield std::ranges::elements_of(walk(c, prefix + " "
                                                                                                           " "));
                   }

                   std::generator<long> widen() {
                       co_yield std::ranges::elements_of(digits(2));
                   }

                   std::generator<int> squares(int n) {
                       for (int i : std::views::iota(1, n + 1)) co_yield i* i;
                       co_yield std::ranges::elements_of(std::views::iota(100, 102));
                   }

                   int main() {
                       for (int x : concat()) std::cout << x << ' ';
                       std::cout << '\n';
                       Node tree{"root", {Node{"a", {Node{"a1", {}}, Node{"a2", {}}}}, Node{"b", {}}}};
                       for (const std::string& s : walk(tree, "")) std::cout << s << '\n';
                       for (long l : widen()) std::cout << l;
                       std::cout << '\n';
                       for (int s : squares(4)) std::cout << s << ' ';
                       std::cout << '\n';
                       int count = 0;
                       for (int x : concat()) {
                           if (++count > 3) break;
                           std::cout << x << ' ';
                       }
                       std::cout << '\n';
                   }
             )cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_iota) {
    like_gpp("views_iota",
             R"cpp(#include <iostream>
#include <print>
#include <ranges>
#include <string>
#include <vector>

                   int main() {
                       for (int i : std::views::iota(1, 6)) std::cout << i << ' ';
                       std::cout << '\n';
                       for (long n : std::views::iota(10L)) {
                           if (n > 13) break;
                           std::cout << n << ' ';
                       }
                       std::cout << '\n';
                       for (char c : std::views::iota('a', 'f')) std::cout << c;
                       std::cout << '\n';
                       std::vector<std::string> names{"x", "y", "z"};
                       for (size_t i : std::views::iota(size_t{0}, names.size())) std::cout << i << names[i] << ' ';
                       std::cout << '\n';
                       auto r = std::views::iota(3, 8);
                       std::cout << r.size() << r.empty() << r.front() << r.back() << r[2] << ' '
                                 << (r.end() - r.begin()) << '\n';
                       std::ranges::iota_view<int, int> v(0, 3);
                       std::ranges::iota_view w{5, 7};
                       for (int x : v) std::cout << x;
                       for (int x : w) std::cout << x;
                       std::cout << ' ' << std::views::iota(4, 4).empty() << '\n';
                       auto it = r.begin();
                       it += 2;
                       std::cout << *it << *(it + 1) << it[2] << (it < r.end()) << '\n';
                       std::println("{} {::02}", std::views::iota(1, 4), std::views::iota(7, 10));
                       int sum = 0;
                       for (int i : std::views::iota(0, 101)) sum += i;
                       std::cout << sum << '\n';
                   }
             )cpp");
}

TEST(auto_forwarding_reference_binds_values) {
    like_gpp("auto_forwarding_reference_binds_values",
             R"cpp(#include <iostream>
#include <ranges>

int main() {
    for (auto&& x : std::views::iota(1, 4)) std::cout << x;  // `auto&&` binds the values
    int&& r = 5;
    auto&& q = 6;
    int v = 7;
    auto&& lv = v;  // an lvalue: a reference to `v`
    lv = 8;
    std::cout << ' ' << r << q << v << '\n';
}
)cpp");
}

TEST(forwarding_references) {
    // `T&&` deduces `T = X&` for an lvalue (reference collapsing), `std::forward<T>` keeps the
    // value category; `T&` and `const T&` are more specialized than `T&&` for lvalues
    like_gpp("forwarding_references",
             R"cpp(#include <iostream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

struct Tracer {
    std::string name;
    Tracer(std::string n) : name(n) {}
    Tracer(const Tracer& o) : name(o.name) { std::cout << "copy " << name << "\n"; }
    Tracer(Tracer&& o) : name(std::move(o.name)) { std::cout << "move " << name << "\n"; o.name = "-"; }
};

void sink(const Tracer& t) { std::cout << "sink const& " << t.name << "\n"; }
void sink(Tracer&& t) { std::cout << "sink && " << t.name << "\n"; }
void kind(int&) { std::cout << "int&\n"; }
void kind(const int&) { std::cout << "const int&\n"; }
void kind(int&&) { std::cout << "int&&\n"; }

template <typename T> void relay(T&& x) { sink(std::forward<T>(x)); }
template <typename T> void show(T&& x) { kind(std::forward<T>(x)); std::cout << std::is_lvalue_reference_v<T> << std::is_reference_v<T> << "\n"; }
template <typename... Args> void all(Args&&... args) { (kind(std::forward<Args>(args)), ...); }
template <typename T> T keep(T&& x) { return std::forward<T>(x); }

template <typename T> const char* which(T&) { return "T&"; }
template <typename T> const char* which(T&&) { return "T&&"; }
template <typename T> const char* cw(const T&) { return "const T&"; }
template <typename T> const char* cw(T&&) { return "T&&"; }

template <typename T> struct Holder {
    T value;
    template <typename U> void set(U&& u) { value = std::forward<U>(u); }
};

int main() {
    Tracer a("a");
    relay(a);
    relay(Tracer("tmp"));
    relay(std::move(a));
    int i = 1; const int c = 2;
    show(i); show(c); show(3); show(std::move(i));
    all(i, c, 4);
    int& r = keep(i); r = 7; std::cout << i << "\n";
    std::cout << keep(5) << "\n";
    std::cout << which(i) << " " << which(5) << " " << cw(i) << " " << cw(c) << " " << cw(5) << "\n";
    Holder<std::string> h; std::string s = "lv"; h.set(s); std::cout << h.value << s << "\n"; h.set(std::string("rv")); std::cout << h.value << "\n";
}
)cpp");
}

TEST(perfect_forwarding_in_the_library) {
    // `make_unique`, `make_shared`, `emplace_back`/`emplace_front`, `optional::emplace` forward
    // their arguments: move-only ones, references to constructor parameters `T&`, rvalues to `T&&`
    like_gpp("perfect_forwarding_in_the_library",
             R"cpp(#include <iostream>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct Node {
    int value;
    std::unique_ptr<Node> next;
    Node(int v, std::unique_ptr<Node> n) : value(v), next(std::move(n)) {}
};

struct Counter {
    int& target;
    explicit Counter(int& t) : target(t) {}
    void bump() { ++target; }
};

struct Named {
    std::string name;
    Named() : name("?") {}
    Named(const std::string& n) : name(n) { std::cout << "from const& " << n << "\n"; }
    Named(std::string&& n) : name(std::move(n)) { std::cout << "from && " << name << "\n"; }
};

template <typename F, typename... Args>
auto call(F&& f, Args&&... args) { return std::forward<F>(f)(std::forward<Args>(args)...); }

int main() {
    auto tail = std::make_unique<Node>(2, std::unique_ptr<Node>());
    auto head = std::make_unique<Node>(1, std::move(tail));
    std::cout << head->value << head->next->value << (tail == nullptr) << "\n";

    int hits = 0;
    auto c = std::make_unique<Counter>(hits);
    c->bump(); c->bump();
    auto s = std::make_shared<Counter>(hits);
    s->bump();
    std::cout << hits << "\n";

    std::string word = "lv";
    std::vector<Named> v;
    v.reserve(4);
    v.emplace_back(word);
    v.emplace_back(std::string("rv"));
    std::list<Named> l;
    l.emplace_back(word);
    l.emplace_front(std::string("front"));
    std::optional<Named> o;
    o.emplace(word);
    std::cout << v.size() << l.size() << o->name << word << "\n";

    int x = 1;
    call([](int& r) { r += 10; }, x);
    std::cout << x << " " << call([](int a, int b) { return a * b; }, 6, 7) << "\n";
}
)cpp");
}

TEST(typeid_and_type_info) {
    // `typeid` of types and expressions, with g++'s names; of a polymorphic object its dynamic type
    // (evaluated once, `std::bad_typeid` for null), otherwise not evaluated
    like_gpp("typeid_and_type_info",
             R"cpp(#include <iostream>
#include <string>
#include <typeinfo>
#include <vector>

struct Animal {
    virtual ~Animal() {}
    virtual const char* sound() const = 0;
};
struct Dog : Animal {
    const char* sound() const override { return "Woof"; }
};
struct Puppy : Dog {};
struct Cat : Animal {
    const char* sound() const override { return "Meow"; }
};
struct Plain {
    int x;
};
namespace zoo {
template <typename T> struct Cage { T* inside; };
}

template <typename T> void show(const T& x) {
    std::cout << typeid(T).name() << " " << typeid(x).name() << "\n";
}

int counter = 0;
Animal& next(Animal& a) { ++counter; return a; }

int main() {
    std::cout << typeid(int).name() << " " << typeid(const char*).name() << " " << typeid(double&).name()
              << " " << typeid(const int).name() << " " << typeid(unsigned long).name() << "\n";
    std::cout << typeid(Plain).name() << " " << typeid(zoo::Cage<Dog>).name() << " " << (typeid(std::string) == typeid(std::string)) << "\n";
    Dog d; Puppy p; Cat c;
    std::vector<Animal*> all{&d, &p, &c};
    for (Animal* a : all) std::cout << typeid(*a).name() << " " << (typeid(*a) == typeid(Dog)) << " " << typeid(a).name() << "\n";
    Animal& r = p;
    std::cout << (typeid(r) == typeid(Puppy)) << (typeid(r) != typeid(Dog)) << (typeid(r) == typeid(Animal)) << "\n";
    const std::type_info& ti = typeid(next(r));
    std::cout << ti.name() << " counter " << counter << "\n";
    Plain pl{1};
    std::cout << typeid(pl.x = 5).name() << " " << pl.x << "\n";  // not evaluated
    std::cout << typeid(int).before(typeid(double)) << typeid(Dog).before(typeid(Cat)) << "\n";
    std::cout << typeid(int).hash_code() << " " << typeid(Dog).hash_code() << "\n";
    show(42); show(d); show<Animal>(c);
    Animal* none = nullptr;
    try {
        std::cout << typeid(*none).name() << "\n";
    } catch (const std::bad_typeid& e) {
        std::cout << "caught " << e.what() << "\n";
    }
    try {
        throw Puppy();
    } catch (const Animal& e) {
        std::cout << "thrown " << typeid(e).name() << " " << e.sound() << "\n";
    }
    try {
        throw 7;
    } catch (int v) {
        std::cout << "thrown " << typeid(v).name() << v << "\n";
    }
    auto lam = [](int v) { return v; };
    std::cout << typeid(lam).name() << " " << typeid(int[3]).name() << "\n";
}
)cpp");
}

TEST(type_index_and_any_type) {
    // `std::type_index` as a key of `map` and `unordered_map` (same order and hashes as libstdc++),
    // `std::any::type()`
    like_gpp("type_index_and_any_type",
             R"cpp(#include <any>
#include <iostream>
#include <map>
#include <string>
#include <typeindex>
#include <typeinfo>
#include <unordered_map>

struct Shape {
    virtual ~Shape() {}
};
struct Circle : Shape {};
struct Square : Shape {};

int main() {
    std::any a;
    std::cout << (a.type() == typeid(void)) << " " << a.type().name() << "\n";
    a = 42;
    std::cout << a.type().name() << " " << (a.type() == typeid(int)) << "\n";
    a = std::string("text");
    std::cout << (a.type() == typeid(std::string)) << "\n";
    a = 2.5;
    if (a.type() == typeid(double)) std::cout << "double " << std::any_cast<double>(a) << "\n";

    std::map<std::type_index, std::string> names;
    names[typeid(int)] = "int";
    names[typeid(double)] = "double";
    names[typeid(Circle)] = "circle";
    names[typeid(Square)] = "square";
    for (const auto& [k, v] : names) std::cout << k.name() << "=" << v << " ";
    std::cout << "\n";
    Circle c;
    Shape& s = c;
    std::cout << names[typeid(s)] << " " << names.size() << "\n";

    std::unordered_map<std::type_index, int> counts;
    Square q1, q2;
    Shape* shapes[] = {&c, &q1, &q2};
    for (Shape* p : shapes) ++counts[std::type_index(typeid(*p))];
    std::cout << counts[typeid(Square)] << counts[typeid(Circle)] << " " << counts.size() << "\n";
    std::type_index i1 = typeid(int), i2 = typeid(long);
    std::cout << (i1 < i2) << (i1 != i2) << (i1 == std::type_index(typeid(int))) << " "
              << (i1.hash_code() == typeid(int).hash_code()) << " " << std::hash<std::type_index>()(i2) << "\n";
}
)cpp");
}

TEST(algorithms_as_in_libstdcxx) {
    // <algorithm> and <numeric>: the order of equal elements after `sort`, `nth_element`,
    // `partial_sort` and the heap functions, the tail left by `remove` and `unique`, and the
    // floating-point results of `reduce` as with libstdc++
    like_gpp("algorithms_as_in_libstdcxx", R"cpp(#include <algorithm>
#include <iostream>
#include <iterator>
#include <list>
#include <numeric>
#include <string>
#include <vector>

struct Item {
    int key;
    std::string name;
};

void show(const std::vector<int>& v) {
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
}

int main() {
    // unstable sort of many equal keys: same order as libstdc++
    std::vector<Item> items;
    for (int i = 0; i < 40; ++i) items.push_back({(i * 7) % 5, "n" + std::to_string(i)});
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.key < b.key; });
    for (const Item& it : items) std::cout << it.key << it.name << ' ';
    std::cout << '\n';
    std::vector<Item> st = items;
    std::stable_sort(st.begin(), st.end(), [](const Item& a, const Item& b) { return a.name.size() < b.name.size(); });
    for (const Item& it : st) std::cout << it.name << ' ';
    std::cout << '\n';

    std::vector<int> v;
    for (int i = 0; i < 30; ++i) v.push_back((i * 37 + 11) % 23);
    std::vector<int> w = v;
    std::nth_element(w.begin(), w.begin() + 10, w.end());
    show(w);
    w = v;
    std::partial_sort(w.begin(), w.begin() + 8, w.end(), std::greater<int>());
    show(w);
    w = v;
    std::make_heap(w.begin(), w.end());
    show(w);
    w.push_back(50);
    std::push_heap(w.begin(), w.end());
    std::pop_heap(w.begin(), w.end());
    std::cout << w.back() << ' ' << std::is_heap(w.begin(), w.end() - 1) << '\n';
    std::sort_heap(w.begin(), w.end() - 1);
    show(w);

    // remove and unique leave libstdc++'s tail
    std::vector<std::string> words{"a", "b", "a", "c", "a", "d"};
    auto end = std::remove(words.begin(), words.end(), "a");
    for (const auto& s : words) std::cout << '[' << s << ']';
    std::cout << ' ' << (end - words.begin()) << '\n';
    std::vector<int> u{1, 1, 2, 2, 2, 3, 1, 1};
    auto ue = std::unique(u.begin(), u.end());
    show(u);
    u.erase(ue, u.end());
    show(u);

    // searching
    std::vector<int> s{1, 3, 3, 5, 7, 9};
    std::cout << (std::lower_bound(s.begin(), s.end(), 3) - s.begin()) << (std::upper_bound(s.begin(), s.end(), 3) - s.begin())
              << std::binary_search(s.begin(), s.end(), 7) << std::binary_search(s.begin(), s.end(), 4) << '\n';
    auto [lo, hi] = std::equal_range(s.begin(), s.end(), 3);
    std::cout << (hi - lo) << ' ' << std::count_if(s.begin(), s.end(), [](int x) { return x > 2; }) << ' '
              << std::all_of(s.begin(), s.end(), [](int x) { return x % 2; }) << std::any_of(s.begin(), s.end(), [](int x) { return x > 8; })
              << std::none_of(s.begin(), s.end(), [](int x) { return x < 0; }) << '\n';
    std::vector<int> pat{3, 5};
    std::cout << (std::search(s.begin(), s.end(), pat.begin(), pat.end()) - s.begin()) << ' '
              << (std::adjacent_find(s.begin(), s.end()) - s.begin()) << ' '
              << std::equal(s.begin(), s.begin() + 2, std::vector<int>{1, 3}.begin()) << '\n';

    // copying into other containers
    std::list<int> l;
    std::copy_if(v.begin(), v.end(), std::back_inserter(l), [](int x) { return x % 3 == 0; });
    for (int x : l) std::cout << x << ' ';
    std::cout << '\n';
    std::vector<int> t;
    std::transform(l.begin(), l.end(), std::back_inserter(t), [](int x) { return x * x; });
    show(t);
    std::vector<int> sq(5);
    std::iota(sq.begin(), sq.end(), 1);
    std::rotate(sq.begin(), sq.begin() + 2, sq.end());
    show(sq);
    std::reverse(sq.begin(), sq.end());
    std::fill_n(sq.begin(), 2, 0);
    show(sq);
    std::vector<int> a{1, 3, 5, 7}, b{2, 3, 6, 7, 8}, out;
    std::merge(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(out));
    show(out);
    out.clear();
    std::set_intersection(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(out));
    show(out);
    out.clear();
    std::set_symmetric_difference(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(out));
    show(out);

    // permutations, partition, min/max
    std::string p = "abc";
    do std::cout << p << ' ';
    while (std::next_permutation(p.begin(), p.end()));
    std::cout << '\n';
    std::vector<int> pv{1, 2, 3, 4, 5, 6, 7, 8, 9};
    auto mid = std::partition(pv.begin(), pv.end(), [](int x) { return x % 2 == 0; });
    show(pv);
    std::cout << (mid - pv.begin()) << '\n';
    std::vector<int> spv{1, 2, 3, 4, 5, 6, 7, 8, 9};
    std::stable_partition(spv.begin(), spv.end(), [](int x) { return x % 3 == 0; });
    show(spv);
    auto [mn, mx] = std::minmax_element(v.begin(), v.end());
    std::cout << *mn << ' ' << *mx << ' ' << std::min({4, 2, 8}) << std::max({4, 2, 8}) << ' ' << std::clamp(15, 0, 10)
              << std::clamp(-3, 0, 10) << ' ' << std::min(std::string("pear"), std::string("apple")) << '\n';
    int max = std::max(3, 4);
    std::cout << max << '\n';

    // numeric
    std::vector<double> d{0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1.1};
    std::cout << std::accumulate(d.begin(), d.end(), 0.0) << ' ' << std::reduce(d.begin(), d.end()) << ' '
              << std::transform_reduce(d.begin(), d.end(), d.begin(), 0.0) << ' '
              << std::inner_product(d.begin(), d.end(), d.begin(), 0.0) << '\n';
    std::vector<int> ps(6), ad(6);
    std::vector<int> base{1, 4, 9, 16, 25, 36};
    std::partial_sum(base.begin(), base.end(), ps.begin());
    show(ps);
    std::adjacent_difference(base.begin(), base.end(), ad.begin());
    show(ad);
    std::vector<int> ex(6);
    std::exclusive_scan(base.begin(), base.end(), ex.begin(), 0);
    show(ex);
    std::inclusive_scan(base.begin(), base.end(), ex.begin());
    show(ex);
    std::cout << std::gcd(84, -36) << ' ' << std::lcm(4, 6) << ' ' << std::midpoint(1, 8) << ' ' << std::midpoint(8, 1) << ' '
              << std::midpoint(1.0, 4.0) << '\n';
    std::string joined = std::accumulate(words.begin(), words.begin() + 3, std::string(">"));
    std::cout << joined << '\n';
}
)cpp");
}

TEST(ranges_algorithms_iterators_and_erase) {
    // `std::ranges::` algorithms (also over a view), algorithms over `list`, `set` and `deque`
    // iterators, `<iterator>` (`distance`, `next`, the insert iterators, `std::begin` of
    // arrays), C++20 `std::erase`/`erase_if` and `string::erase`
    like_gpp("ranges_algorithms_iterators_and_erase", R"cpp(#include <algorithm>
#include <deque>
#include <iostream>
#include <iterator>
#include <list>
#include <numeric>
#include <ranges>
#include <set>
#include <string>
#include <vector>

struct Person {
    std::string name;
    int age;
};

int main() {
    // std::ranges:: algorithms on whole containers
    std::vector<int> v{8, 3, 5, 1, 9, 2};
    std::ranges::sort(v);
    for (int x : v) std::cout << x;
    std::cout << ' ' << std::ranges::contains(v, 5) << std::ranges::contains(v, 7) << ' ' << std::ranges::count_if(v, [](int x) { return x > 4; })
              << ' ' << *std::ranges::find(v, 5) << ' ' << std::ranges::min(v) << std::ranges::max(v) << ' '
              << *std::ranges::max_element(v) << ' ' << std::ranges::is_sorted(v) << '\n';
    std::ranges::sort(v, std::greater<int>());
    std::ranges::reverse(v);
    std::cout << std::ranges::binary_search(v, 9) << ' ' << (std::ranges::lower_bound(v, 4) - v.begin()) << ' '
              << std::ranges::fold_left(v, 0, [](int a, int b) { return a * 2 + b; }) << '\n';
    std::vector<int> evens;
    std::ranges::copy_if(v, std::back_inserter(evens), [](int x) { return x % 2 == 0; });
    std::ranges::for_each(evens, [](int x) { std::cout << x << ';'; });
    std::cout << std::ranges::all_of(evens, [](int x) { return x % 2 == 0; }) << '\n';
    // over a view
    auto sq = v | std::views::transform([](int x) { return x * x; });
    std::cout << std::ranges::count_if(sq, [](int x) { return x > 10; }) << ' ' << std::ranges::max(sq) << '\n';
    std::vector<int> ten(10);
    std::ranges::iota(ten, 1);
    std::cout << std::accumulate(ten.begin(), ten.end(), 0) << ' ' << std::reduce(ten.begin(), ten.end()) << '\n';

    // people
    std::vector<Person> people{{"Ann", 31}, {"Bob", 25}, {"Cid", 31}, {"Dee", 19}};
    std::stable_sort(people.begin(), people.end(), [](const Person& a, const Person& b) { return a.age > b.age; });
    for (const auto& p : people) std::cout << p.name << p.age << ' ';
    auto young = std::find_if(people.begin(), people.end(), [](const Person& p) { return p.age < 30; });
    std::cout << young->name << ' ' << std::count_if(people.begin(), people.end(), [](const Person& p) { return p.age == 31; })
              << '\n';

    // non-random-access iterators
    std::list<int> l{4, 1, 3, 1, 5};
    std::cout << std::count(l.begin(), l.end(), 1) << ' ' << std::distance(l.begin(), l.end()) << ' '
              << *std::next(l.begin(), 2) << *std::prev(l.end()) << ' ' << *std::min_element(l.begin(), l.end()) << ' '
              << std::accumulate(l.begin(), l.end(), 100) << ' ' << std::reduce(l.begin(), l.end()) << '\n';
    auto it = l.begin();
    std::advance(it, 3);
    std::cout << *it << ' ' << (std::find(l.begin(), l.end(), 7) == l.end()) << ' ' << std::is_sorted(l.begin(), l.end()) << '\n';
    std::replace(l.begin(), l.end(), 1, 0);
    std::reverse(l.begin(), l.end());
    for (int x : l) std::cout << x;
    std::cout << '\n';
    std::set<int> s{5, 1, 3};
    std::cout << std::accumulate(s.begin(), s.end(), 0) << ' ' << *std::max_element(s.begin(), s.end()) << ' '
              << std::binary_search(s.begin(), s.end(), 3) << '\n';
    std::deque<int> dq{3, 1, 2};
    std::sort(dq.begin(), dq.end());
    std::copy(dq.begin(), dq.end(), std::front_inserter(l));
    for (int x : l) std::cout << x;
    std::cout << '\n';
    std::vector<int> ins{1, 5};
    std::vector<int> mid{2, 3, 4};
    std::copy(mid.begin(), mid.end(), std::inserter(ins, ins.begin() + 1));
    for (int x : ins) std::cout << x;
    std::cout << '\n';

    // arrays and free begin/end/size
    int arr[] = {7, 2, 9, 4};
    std::sort(std::begin(arr), std::end(arr));
    std::cout << arr[0] << arr[3] << ' ' << std::size(arr) << ' ' << std::size(v) << std::empty(v) << ' '
              << *std::find(arr, arr + 4, 9) << '\n';

    // erase / erase_if (C++20), erase-remove with strings
    std::vector<int> e{1, 2, 3, 2, 4, 2};
    std::cout << std::erase(e, 2) << ' ' << std::erase_if(e, [](int x) { return x > 3; }) << ' ' << e.size() << '\n';
    std::string text = "a b  c   d";
    std::erase(text, ' ');
    std::string t2 = "Hello, World!";
    t2.erase(std::remove_if(t2.begin(), t2.end(), [](char c) { return c == 'l' || c == 'o'; }), t2.end());
    std::transform(t2.begin(), t2.end(), t2.begin(), [](char c) { return c == ',' ? ';' : c; });
    std::string t3 = "abcdef";
    t3.erase(1, 2);
    std::cout << text << ' ' << t2 << ' ' << t3 << ' ' << std::string("xyz").erase(1) << '\n';
}
)cpp");
}

TEST(comma_fold_over_class_operators_and_braced_initializer_list) {
    // `(++its, ...)` calls `operator++` of every class iterator; `f({7, 8})` deduces `T` of
    // `initializer_list<T>`
    like_gpp("comma_fold_over_class_operators_and_braced_initializer_list", R"cpp(#include <iostream>
#include <list>
#include <vector>

template <typename... Its>
void step(Its&... its) {
    (++its, ...);  // the class's `operator++` of each, not only of the last
}

template <typename T>
T first_of(std::initializer_list<T> l) {
    return *l.begin();
}

int main() {
    std::list<int> l{1, 2, 3};
    std::vector<int> v{10, 20, 30};
    auto a = l.begin();
    auto b = v.begin();
    int n = 0;
    step(a, b, n);
    step(a, n);
    std::cout << *a << ' ' << *b << ' ' << n << ' ' << first_of({7, 8}) << '\n';
}
)cpp");
}

TEST(function_pointers) {
    // `int (*f)(int)`, `using`/`typedef` aliases, tables of them, globals, parameters, a
    // function that returns one, the overload chosen by the pointer's type, lambdas without
    // captures (also generic ones and `+[]`), deduction of `R (*)(A)`, and with `std::sort`,
    // `std::transform` and `std::function`
    like_gpp("function_pointers", R"cpp(#include <algorithm>
#include <functional>
#include <iostream>
#include <string>
#include <typeinfo>
#include <vector>

int twice(int x) { return 2 * x; }
int square(int x) { return x * x; }
int negate(int x) { return -x; }
int add(int a, int b) { return a + b; }
int sub(int a, int b) { return a - b; }
int mul(int a, int b) { return a * b; }

// overloads: the target type chooses
double half(double x) { return x / 2; }
int half(int x) { return x / 2; }

using UnaryOp = int (*)(int);
typedef int (*BinaryOp)(int, int);

struct Command {
    const char* name;
    BinaryOp op;
};

UnaryOp chosen = twice;  // a global initialized with a function

int apply(UnaryOp f, int v) { return f(v); }
int apply_twice(int (*f)(int), int v) { return f(f(v)); }

UnaryOp pick(char c) {
    switch (c) {
        case 't': return twice;
        case 's': return square;
        default: return nullptr;
    }
}

// a pointer to a function returning a pointer to a function
UnaryOp (*picker)(char) = pick;

template <typename R, typename A>
R call_with(R (*f)(A), A a) {
    return f(a);
}

template <typename F>
int call_generic(F f) {
    return f(10);
}

std::string shout(const std::string& s) { return s + "!"; }
std::string (*decorate)(const std::string&) = shout;

int counter = 0;
int& counter_ref() { return counter; }

struct Person {
    std::string name;
    int age;
};
bool by_age(const Person& a, const Person& b) { return a.age < b.age; }
bool descending(int a, int b) { return a > b; }

int sum_with(const std::vector<int>& v, int (*f)(int)) {
    int s = 0;
    for (int x : v) s += f(x);
    return s;
}

int main() {
    // calls, `&f` and `(*f)(…)`
    int (*f)(int) = twice;
    UnaryOp g = &square;
    std::cout << f(3) << ' ' << (*g)(4) << ' ' << (**g)(5) << ' ' << apply(negate, 7) << ' '
              << apply_twice(square, 3) << '\n';

    // a dispatch table
    const Command commands[] = {{"add", add}, {"sub", sub}, {"mul", &mul}};
    for (const auto& c : commands) std::cout << c.name << '=' << c.op(6, 3) << ' ';
    std::cout << '\n';
    UnaryOp table[] = {twice, square, negate};
    int v = 2;
    for (UnaryOp op : table) v = op(v);
    std::cout << v << ' ' << table[1](9) << '\n';

    // null, comparison, assignment, reassignment of a global
    UnaryOp none = nullptr;
    std::cout << (none == nullptr) << (f == twice) << (f != g) << (pick('t') == twice) << (pick('x') == nullptr)
              << !none << static_cast<bool>(f) << '\n';
    if (UnaryOp p = pick('s')) std::cout << p(12) << '\n';
    std::cout << chosen(5) << ' ';
    chosen = negate;
    std::cout << chosen(5) << ' ' << picker('t')(8) << '\n';

    // overloads chosen by the target type
    double (*hd)(double) = half;
    int (*hi)(int) = &half;
    std::cout << hd(3) << ' ' << hi(3) << '\n';

    // lambdas without captures
    UnaryOp inc = [](int x) { return x + 1; };
    BinaryOp maxi = [](int a, int b) { return a > b ? a : b; };
    bool (*less)(int, int) = [](auto a, auto b) { return a < b; };
    auto plus = +[](int a, int b) { return a + b; };
    std::cout << inc(41) << ' ' << maxi(3, 9) << ' ' << less(1, 2) << less(2, 1) << ' ' << plus(20, 22) << ' '
              << apply(+[](int x) { return x * 10; }, 4) << '\n';

    // templates
    std::cout << call_with(twice, 21) << ' ' << call_with(hd, 7.0) << ' ' << call_generic(square) << ' '
              << call_generic(&negate) << '\n';

    // objects and references through a pointer
    std::cout << decorate("hello") << ' ';
    int& (*cr)() = counter_ref;
    cr() += 5;
    std::cout << counter << '\n';

    // with the library
    std::vector<Person> people{{"Ann", 31}, {"Bob", 25}, {"Cid", 19}};
    std::sort(people.begin(), people.end(), by_age);
    for (const auto& p : people) std::cout << p.name << ' ';
    std::vector<int> nums{4, 1, 3};
    std::sort(nums.begin(), nums.end(), descending);
    std::transform(nums.begin(), nums.end(), nums.begin(), twice);
    for (int x : nums) std::cout << x << ' ';
    std::cout << std::count_if(nums.begin(), nums.end(), +[](int x) { return x > 3; }) << ' '
              << sum_with(nums, square) << '\n';
    std::function<int(int)> fn = square;
    std::function<int(int, int)> fn2 = &add;
    std::cout << fn(6) << ' ' << fn2(1, 2) << '\n';

    // type names, as with g++
    std::cout << typeid(f).name() << ' ' << typeid(BinaryOp).name() << ' '
              << typeid(picker).name() << '\n';
}
)cpp");
}

TEST(function_pointers_in_classes_and_containers) {
    // a static method as a function pointer, `Point (*mk)(int)` in a block, a callback field
    // of a class, and function pointers in `vector` and `map`
    like_gpp("function_pointers_in_classes_and_containers", R"cpp(#include <iostream>
#include <map>
#include <string>
#include <vector>

struct Point {
    int x, y;
    static Point make(int v) { return Point{v, v + 1}; }
};

int twice(int x) { return 2 * x; }
int square(int x) { return x * x; }
int add(int a, int b) { return a + b; }
int sub(int a, int b) { return a - b; }

class Button {
public:
    using Handler = void (*)(const std::string&);
    explicit Button(Handler h) : on_click_(h) {}
    void click() { on_click_("clicked"); }
    void set(Handler h) { on_click_ = h; }

private:
    Handler on_click_;
};

void log(const std::string& s) { std::cout << "log: " << s << '\n'; }

int main() {
    Point (*mk)(int) = Point::make;
    Point (*mk2)(int) = &Point::make;
    Point p = mk(3);
    std::cout << p.x << p.y << ' ' << mk2(5).y << '\n';

    std::vector<int (*)(int)> fs{twice, square};
    fs.push_back([](int x) { return x - 1; });
    for (auto f : fs) std::cout << f(7) << ' ';
    std::cout << '\n';

    std::map<std::string, int (*)(int, int)> ops{{"+", add}, {"-", sub}};
    ops["*"] = [](int a, int b) { return a * b; };
    for (const auto& [name, op] : ops) std::cout << name << op(8, 2) << ' ';
    std::cout << '\n';

    Button b(log);
    b.click();
    b.set([](const std::string& s) { std::cout << "lambda: " << s << '\n'; });
    b.click();
}
)cpp");
}

TEST(arrays_of_objects_from_inner_braces) {
    like_gpp("arrays_of_objects_from_inner_braces", R"cpp(#include <iostream>
#include <string>

struct P {
    int a;
    int b;
};

struct Entry {
    std::string name;
    int value;
};

int main() {
    // an array of objects from inner braces: each element made in place
    P ps[2] = {{1, 2}, {3, 4}};
    P qs[] = {P{5, 6}, {7, 8}};
    Entry es[] = {{"one", 1}, {"two", 2}, {"three"}};
    std::cout << ps[1].a << ps[0].b << ' ' << qs[0].b << qs[1].a << '\n';
    for (const auto& e : es) std::cout << e.name << '=' << e.value << ' ';
    std::cout << '\n';
}
)cpp");
}

TEST(global_arrays_of_objects) {
    // at namespace scope: a dispatch table of function pointers, objects with a constructor and
    // destructor (constructed in order before `main`, destroyed in reverse after it), default
    // and value-initialized elements, and arrays in a namespace with `string` and `vector`
    like_gpp("global_arrays_of_objects", R"cpp(#include <iostream>
#include <string>
#include <vector>

int add(int a, int b) { return a + b; }
int sub(int a, int b) { return a - b; }
int mul(int a, int b) { return a * b; }

struct Command {
    const char* name;
    int (*op)(int, int);
};

// a dispatch table at namespace scope, its length from the list
const Command commands[] = {{"add", add}, {"sub", sub}, {"mul", &mul}, {"max", [](int a, int b) { return a > b ? a : b; }}};

struct Tracer {
    std::string name;
    explicit Tracer(std::string n) : name(std::move(n)) { std::cout << "construct " << name << '\n'; }
    ~Tracer() { std::cout << "destroy " << name << '\n'; }
};

Tracer first("first");
Tracer pair[2] = {Tracer("left"), Tracer("right")};  // constructed in order, destroyed in reverse
Tracer last("last");

struct Point {
    int x = 0;
    int y = 0;
};
Point grid[3];                     // default constructed
Point corners[4] = {{0, 0}, {1, 0}, {1, 1}};  // the last one value-initialized

namespace config {
struct Entry {
    std::string key;
    std::vector<int> values;
};
Entry entries[] = {{"primes", {2, 3, 5, 7}}, {"squares", {1, 4, 9}}, {"empty", {}}};
}  // namespace config

int total() {
    int s = 0;
    for (const auto& e : config::entries)
        for (int v : e.values) s += v;
    return s;
}

int main() {
    std::cout << "main\n";
    for (const auto& c : commands) std::cout << c.name << '=' << c.op(7, 3) << ' ';
    std::cout << '\n' << sizeof(commands) / sizeof(commands[0]) << ' ' << pair[1].name << ' ' << grid[2].x
              << corners[2].y << corners[3].x << '\n';
    for (const auto& e : config::entries) std::cout << e.key << ':' << e.values.size() << ' ';
    std::cout << total() << '\n';
    grid[1].x = 5;
    config::entries[2].values.push_back(42);
    std::cout << grid[1].x << ' ' << config::entries[2].values[0] << '\n';
}
)cpp");
}

TEST(static_fields_of_objects) {
    // static fields that are objects or arrays of objects: a singleton of its own class, `const`
    // and `inline` ones, arrays, a `vector`, and one of a class template; constructed with the
    // global objects in the order of their definitions, destroyed in reverse order
    like_gpp("static_fields_of_objects", R"cpp(#include <iostream>
#include <map>
#include <string>
#include <vector>

struct Tracer {
    std::string name;
    explicit Tracer(std::string n) : name(std::move(n)) { std::cout << "construct " << name << '\n'; }
    ~Tracer() { std::cout << "destroy " << name << '\n'; }
};

Tracer before("global before");

// a singleton: the class's own type as a static field
class Registry {
public:
    static Registry instance;
    void add(const std::string& name, int value) { entries_[name] = value; }
    int get(const std::string& name) const { return entries_.at(name); }
    std::size_t size() const { return entries_.size(); }

private:
    Registry() { std::cout << "registry ready\n"; }
    std::map<std::string, int> entries_;
};
Registry Registry::instance;

struct Point {
    int x = 0;
    int y = 0;
};

struct Shapes {
    static const Point origin;
    static Point corners[4];
    static inline Point center{5, 5};   // defined in the class
    static Tracer tracers[2];
    static std::vector<std::string> names;
};
const Point Shapes::origin{1, 2};
Point Shapes::corners[4] = {{0, 0}, {10, 0}, {10, 10}};
Tracer Shapes::tracers[2] = {Tracer("first static"), Tracer("second static")};
std::vector<std::string> Shapes::names{"square", "circle"};

Tracer after("global after");

template <typename T>
struct Counter {
    static std::vector<T> seen;
    static void add(const T& v) { seen.push_back(v); }
};
template <typename T>
std::vector<T> Counter<T>::seen;

int main() {
    std::cout << "main\n";
    Registry::instance.add("one", 1);
    Registry::instance.add("two", 2);
    std::cout << Registry::instance.size() << Registry::instance.get("two") << '\n';
    std::cout << Shapes::origin.x << Shapes::origin.y << ' ' << Shapes::corners[1].x << Shapes::corners[3].y << ' '
              << Shapes::center.x << ' ' << Shapes::tracers[1].name << ' ' << Shapes::names.size() << '\n';
    Shapes::names.push_back("triangle");
    Shapes::center.y = 7;
    for (const auto& n : Shapes::names) std::cout << n << ' ';
    std::cout << Shapes::center.y << '\n';
    Counter<int>::add(3);
    Counter<int>::add(4);
    Counter<std::string>::add("x");
    std::cout << Counter<int>::seen.size() << Counter<std::string>::seen[0] << '\n';
}
)cpp");
}

TEST(pointers_to_members) {
    // pointers to data members and to methods (also virtual and overloaded ones), null, comparisons,
    // conversion to a derived class, and templates that deduce from them
    like_gpp("pointers_to_members", R"cpp(#include <iostream>
#include <string>
#include <vector>

struct Person {
    std::string name;
    int age = 0;
    int height = 0;
    int get_age() const { return age; }
    int get_height() const { return height; }
    void grow(int cm) { height += cm; }
    std::string greet(const std::string& other) const { return name + " greets " + other; }
};

struct Shape {
    virtual ~Shape() {}
    virtual double area() const { return 0; }
    virtual std::string name() const { return "shape"; }
    int id = 7;
};
struct Square : Shape {
    double side = 3;
    double area() const override { return side * side; }
    std::string name() const override { return "square"; }
};

int sum_of(const std::vector<Person>& people, int Person::*field) {
    int s = 0;
    for (const auto& p : people) s += p.*field;
    return s;
}

template <typename C, typename T>
T get(const C& c, T C::*pm) {
    return c.*pm;
}

template <typename C, typename R>
R call(const C& c, R (C::*pf)() const) {
    return (c.*pf)();
}

struct Counter {
    int n = 0;
    int add(int k) { return n += k; }
    int add(int a, int b) { return n += a + b; }
    int value() const { return n; }
    int value() { return n * 100; }
};

int main() {
    std::vector<Person> people{{"Ann", 30, 170}, {"Bob", 40, 180}};
    int Person::*pm = &Person::age;
    std::cout << people[0].*pm << ' ' << sum_of(people, pm) << ' ' << sum_of(people, &Person::height) << '\n';
    pm = &Person::height;
    Person* pp = &people[1];
    pp->*pm += 5;
    std::cout << people[1].height << ' ' << (pm == &Person::height) << (pm != &Person::age) << '\n';

    int (Person::*getter)() const = &Person::get_age;
    std::cout << (people[0].*getter)() << ' ' << (pp->*getter)() << '\n';
    getter = &Person::get_height;
    std::cout << (people[0].*getter)() << '\n';
    void (Person::*grow)(int) = &Person::grow;
    (people[0].*grow)(4);
    std::cout << people[0].height << ' ' << (people[1].*(&Person::greet))("Ann") << '\n';

    using Getter = int (Person::*)() const;
    Getter table[] = {&Person::get_age, &Person::get_height};
    for (Getter g : table) std::cout << (people[1].*g)() << ' ';
    std::cout << '\n';

    // virtual methods dispatch through the object
    double (Shape::*area)() const = &Shape::area;
    std::string (Shape::*nm)() const = &Shape::name;
    Square sq;
    Shape plain;
    Shape& ref = sq;
    std::cout << (sq.*area)() << ' ' << (ref.*area)() << ' ' << (plain.*area)() << ' ' << (ref.*nm)() << '\n';
    int Shape::*idp = &Shape::id;
    int Square::*sidp = idp;  // base → derived
    std::cout << sq.*sidp << ' ' << get(sq, &Square::side) << ' ' << get(people[0], &Person::name) << '\n';
    std::cout << call(people[1], &Person::get_age) << ' ' << call<Shape, std::string>(sq, &Shape::name) << '\n';

    // null and overloads
    int Person::*none = nullptr;
    void (Person::*nofn)(int) = nullptr;
    std::cout << (none == nullptr) << (pm != nullptr) << !none << (nofn == nullptr) << bool(grow) << '\n';
    int (Counter::*one)(int) = &Counter::add;
    int (Counter::*two)(int, int) = &Counter::add;
    int (Counter::*cv)() const = &Counter::value;
    int (Counter::*mv)() = &Counter::value;
    Counter c;
    (c.*one)(2);
    (c.*two)(3, 4);
    const Counter& cc = c;
    std::cout << (cc.*cv)() << ' ' << (c.*mv)() << '\n';
    std::cout << sizeof(pm) << '\n';
}
)cpp");
}

TEST(pointers_to_members_in_templates_and_algorithms) {
    // of class template instances and nested classes, in `?:`, captured by lambdas for `std::sort`
    // and `std::count_if`, and in arrays
    like_gpp("pointers_to_members_in_templates_and_algorithms", R"cpp(#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

template <typename T>
struct Box {
    T value{};
    T twice() const { return value + value; }
};

struct Outer {
    struct Inner {
        int v = 9;
    };
    Inner in;
};

struct Point {
    int x, y;
};
struct Line {
    Point from, to;
};

struct Employee {
    std::string name;
    int age;
    int salary;
};

template <typename T>
void sort_by(std::vector<Employee>& v, T Employee::*key) {
    std::sort(v.begin(), v.end(), [key](const Employee& a, const Employee& b) { return a.*key < b.*key; });
}

template <typename T>
int count_set(const std::vector<T>& v, bool T::*flag) {
    return static_cast<int>(std::count_if(v.begin(), v.end(), [flag](const T& t) { return t.*flag; }));
}
struct Task {
    bool done;
};

int main() {
    Box<int> b{21};
    int Box<int>::*bv = &Box<int>::value;
    int (Box<int>::*tw)() const = &Box<int>::twice;
    std::cout << b.*bv << ' ' << (b.*tw)() << '\n';

    Outer o;
    int Outer::Inner::*iv = &Outer::Inner::v;
    std::cout << o.in.*iv << '\n';

    Line l{{1, 2}, {3, 4}};
    bool end = true;
    Point Line::*which = end ? &Line::to : &Line::from;
    std::cout << (l.*which).x << (l.*which).y << '\n';
    (l.*which).x = 30;
    std::cout << l.to.x << '\n';

    std::vector<Employee> staff{{"Cy", 50, 3000}, {"Al", 30, 5000}, {"Bo", 40, 4000}};
    sort_by(staff, &Employee::age);
    for (const auto& e : staff) std::cout << e.name << ' ';
    sort_by(staff, &Employee::name);
    for (const auto& e : staff) std::cout << e.name << ' ';
    sort_by(staff, &Employee::salary);
    for (const auto& e : staff) std::cout << e.name << ' ';
    std::cout << '\n';
    std::vector<Task> tasks{{true}, {false}, {true}};
    std::cout << count_set(tasks, &Task::done) << '\n';

    int Employee::*fields[] = {&Employee::age, &Employee::salary};
    for (auto f : fields) {
        auto key = [f](const Employee& e) { return e.*f; };
        std::cout << key(staff[0]) << ' ';
    }
    std::cout << '\n';
}
)cpp");
}

TEST(invoke_mem_fn_and_projections) {
    // `std::invoke` of functions, function objects and pointers to members, `invoke_r`,
    // `invoke_result_t`, `mem_fn`, `identity`, and projections of the `ranges::` algorithms
    // (also changing elements through one, as `invoke` of a data member is a reference)
    like_gpp("invoke_mem_fn_and_projections", R"cpp(#include <algorithm>
#include <functional>
#include <iostream>
#include <string>
#include <type_traits>
#include <vector>

struct Person {
    std::string name;
    int age;
    double score;
    int birth_year() const { return 2025 - age; }
    bool adult() const { return age >= 18; }
    void older(int years) { age += years; }
};

int twice(int x) { return 2 * x; }
struct Adder {
    int k;
    int operator()(int x) const { return x + k; }
};

int main() {
    // std::invoke on everything callable
    Person ann{"Ann", 30, 7.5};
    Person* pa = &ann;
    std::cout << std::invoke(twice, 4) << ' ' << std::invoke(Adder{10}, 5) << ' '
              << std::invoke([](int a, int b) { return a * b; }, 6, 7) << '\n';
    std::cout << std::invoke(&Person::age, ann) << ' ' << std::invoke(&Person::name, pa) << ' '
              << std::invoke(&Person::birth_year, ann) << ' ' << std::invoke(&Person::adult, pa) << '\n';
    std::invoke(&Person::older, ann, 2);
    std::invoke(&Person::older, pa, 1);
    std::cout << ann.age << ' ' << std::invoke_r<double>(twice, 3) / 4 << '\n';
    std::invoke_result_t<decltype(&Person::birth_year), Person&> year = 1999;
    std::invoke_result_t<Adder, int> sum = 3;
    std::cout << year << sum << ' ' << std::is_member_function_pointer_v<decltype(&Person::older)>
              << std::is_member_object_pointer_v<decltype(&Person::age)> << std::is_member_pointer_v<int>
              << '\n';

    // std::mem_fn
    auto get_name = std::mem_fn(&Person::name);
    auto grow = std::mem_fn(&Person::older);
    grow(ann, 10);
    std::cout << get_name(ann) << ' ' << ann.age << '\n';

    std::vector<Person> people{{"Cy", 41, 6.0}, {"Al", 12, 9.5}, {"Bo", 25, 6.0}, {"Di", 17, 8.0}};
    std::vector<std::string> names;
    std::transform(people.begin(), people.end(), std::back_inserter(names), std::mem_fn(&Person::name));
    for (const auto& n : names) std::cout << n << ' ';
    std::cout << std::count_if(people.begin(), people.end(), std::mem_fn(&Person::adult)) << '\n';

    // projections of the ranges algorithms
    std::ranges::sort(people, {}, &Person::age);
    for (const auto& p : people) std::cout << p.name << ' ';
    std::ranges::sort(people, std::ranges::greater{}, &Person::name);
    for (const auto& p : people) std::cout << p.name << ' ';
    std::ranges::stable_sort(people, {}, &Person::score);
    for (const auto& p : people) std::cout << p.name << ' ';
    std::ranges::sort(people, {}, &Person::birth_year);
    for (const auto& p : people) std::cout << p.name << ' ';
    std::cout << '\n';

    auto it = std::ranges::find(people, "Bo", &Person::name);
    std::cout << it->age << ' ' << (std::ranges::find(people, 99, &Person::age) == people.end()) << ' ';
    std::cout << std::ranges::find_if(people, [](int a) { return a > 20; }, &Person::age)->name << ' ';
    std::cout << std::ranges::count(people, 6.0, &Person::score) << ' '
              << std::ranges::count_if(people, std::identity{}, &Person::adult) << ' '
              << std::ranges::contains(people, 17, &Person::age) << ' '
              << std::ranges::all_of(people, [](double s) { return s > 5; }, &Person::score) << ' '
              << std::ranges::any_of(people, [](const std::string& n) { return n == "Al"; }, &Person::name)
              << std::ranges::none_of(people, std::identity{}, &Person::adult) << '\n';
    std::cout << std::ranges::max_element(people, {}, &Person::score)->name << ' '
              << std::ranges::min_element(people, {}, &Person::age)->name << ' '
              << std::ranges::max(people, {}, &Person::age).name << ' '
              << std::ranges::min(people, std::ranges::less{}, [](const Person& p) { return p.name.size() + p.age; }).name
              << ' ' << std::ranges::max(std::vector<int>{3, 9, 2}, std::ranges::greater{}) << '\n';

    std::ranges::sort(people, {}, &Person::age);
    std::cout << std::ranges::is_sorted(people, {}, &Person::age) << std::ranges::is_sorted(people, {}, &Person::name)
              << ' ' << std::ranges::lower_bound(people, 20, {}, &Person::age)->name << ' '
              << std::ranges::upper_bound(people, 25, {}, &Person::age)->name << ' '
              << std::ranges::binary_search(people, 17, {}, &Person::age)
              << std::ranges::binary_search(people, 18, {}, &Person::age) << '\n';

    std::vector<int> ages;
    std::ranges::transform(people, std::back_inserter(ages), [](int a) { return a * 10; }, &Person::age);
    std::vector<Person> adults;
    std::ranges::copy_if(people, std::back_inserter(adults), std::identity{}, &Person::adult);
    std::ranges::for_each(people, [](const std::string& n) { std::cout << n; }, &Person::name);
    std::cout << ' ' << ages[3] << ' ' << adults.size() << '\n';
    std::ranges::for_each(people, [](int& a) { a += 100; }, &Person::age);  // projected to a copy
    std::ranges::for_each(people, [](Person& p) { p.age += 1; });
    std::cout << people[0].age << '\n';
}
)cpp");
}

TEST(brace_default_arguments_and_alias_template_packs) {
    // `= {}` as a default argument, `{}` for a template parameter (its default type), and alias
    // templates with a parameter pack
    like_gpp("brace_default_arguments_and_alias_template_packs", R"cpp(#include <functional>
#include <iostream>
#include <string>
#include <tuple>
#include <vector>

struct Less {
    template <class A, class B>
    bool operator()(const A& a, const B& b) const { return a < b; }
};
struct Plain {
    template <class T>
    const T& operator()(const T& t) const { return t; }
};
struct Style {
    std::string open = "[";
    std::string close = "]";
};

// `= {}` as a default argument, and `{}` for a template parameter (its default type)
template <typename T, typename C = Less, typename P = Plain>
T smallest(const std::vector<T>& v, C comp = {}, P proj = {}) {
    T best = v[0];
    for (const T& x : v)
        if (comp(proj(x), proj(best))) best = x;
    return best;
}
std::string show(int x, Style s = {}) { return s.open + std::to_string(x) + s.close; }

// alias templates with a parameter pack
template <typename... Ts>
using Row = std::tuple<int, Ts...>;
template <typename F, typename... Args>
using Result = std::invoke_result_t<F, Args...>;

int main() {
    std::vector<int> v{4, -7, 2};
    std::cout << smallest(v) << ' ' << smallest(v, {}, [](int x) { return x * x; }) << ' '
              << smallest(v, [](int a, int b) { return a > b; }) << '\n';
    std::cout << show(5) << show(6, {"<", ">"}) << '\n';
    Row<double, char> r{1, 2.5, 'x'};
    Row<> only{7};
    Result<Less, int, double> b = true;
    std::cout << std::get<2>(r) << std::get<0>(only) << std::tuple_size_v<Row<int, int, int>> << b << '\n';
}
)cpp");
}

TEST(multiple_inheritance) {
    like_gpp("multiple_inheritance", R"cpp(#include <iostream>
#include <string>
#include <vector>

struct Named {
    std::string name;
    Named(std::string n) : name(std::move(n)) { std::cout << "Named(" << name << ")\n"; }
    ~Named() { std::cout << "~Named(" << name << ")\n"; }
    void greet() const { std::cout << "I am " << name << "\n"; }
};

struct Counted {
    int count = 0;
    Counted() { std::cout << "Counted()\n"; }
    ~Counted() { std::cout << "~Counted\n"; }
    void bump() { ++count; }
    int value() const { return count; }
};

struct Widget : Named, Counted {
    double size;
    Widget(std::string n, double s) : Named(n), size(s) { std::cout << "Widget\n"; }
    ~Widget() { std::cout << "~Widget\n"; }
};

void show(const Counted& c) { std::cout << "count " << c.value() << "\n"; }
void show_ptr(const Counted* c) { std::cout << "ptr count " << (c ? c->value() : -1) << "\n"; }

struct A { int a = 1; };
struct B { int b = 2; };
struct C : A, B { int c = 3; };
struct D : C { int d = 4; int b = 20; };

int main() {
    {
        Widget w("w1", 2.5);
        w.greet();
        w.bump();
        w.bump();
        show(w);
        Counted* cp = &w;
        cp->bump();
        show_ptr(cp);
        Widget* back = static_cast<Widget*>(cp);
        std::cout << back->name << " " << back->size << "\n";
        Counted* none = nullptr;
        show_ptr(none);
        Widget* wn = nullptr;
        Counted* cn = wn;
        show_ptr(cn);
        Named& nr = w;
        nr.greet();
        Widget copy = w;
        copy.bump();
        std::cout << copy.name << " " << copy.value() << " " << w.value() << "\n";
    }
    D d;
    std::cout << d.a << d.B::b << d.c << d.d << d.b << "\n";
    B* bp = &d;
    std::cout << bp->b << "\n";
    A* ap = &d;
    std::cout << ap->a << "\n";
    C& cr = d;
    B& br = cr;
    br.b = 7;
    std::cout << d.C::b << " " << static_cast<D&>(br).d << "\n";
    std::vector<B*> v{&d, new C};
    for (B* p : v) std::cout << p->b << " ";
    std::cout << "\n";
    delete static_cast<C*>(v[1]);
    std::cout << sizeof(C) << " " << sizeof(D) << "\n";
}
)cpp");
}

TEST(multiple_inheritance_virtual_methods) {
    like_gpp("multiple_inheritance_virtual_methods", R"cpp(#include <iostream>
#include <memory>
#include <string>
#include <vector>

struct Drawable {
    virtual ~Drawable() { std::cout << "~Drawable\n"; }
    virtual void draw() const = 0;
    virtual int layer() const { return 0; }
};

struct Clickable {
    int clicks = 0;
    virtual ~Clickable() { std::cout << "~Clickable\n"; }
    virtual void click() { ++clicks; std::cout << "click " << clicks << "\n"; }
    virtual std::string label() const { return "clickable"; }
};

struct Button : Drawable, Clickable {
    std::string text;
    explicit Button(std::string t) : text(std::move(t)) {}
    ~Button() override { std::cout << "~Button " << text << "\n"; }
    void draw() const override { std::cout << "[" << text << "]\n"; }
    void click() override {
        Clickable::click();
        std::cout << text << " pressed\n";
    }
    std::string label() const override { return "button " + text; }
};

struct IconButton : Button {
    explicit IconButton(std::string t) : Button(std::move(t)) {}
    int layer() const override { return 2; }
    std::string label() const override { return "icon " + Button::label(); }
};

struct Logger {
    virtual void log(const std::string& s) { std::cout << "log: " << s << "\n"; }
    virtual ~Logger() = default;
};

struct Plain { int x = 5; };

struct Service : Plain, Logger {
    void log(const std::string& s) override { std::cout << "service(" << x << "): " << s << "\n"; }
};

void press(Clickable& c) {
    c.click();
    std::cout << c.label() << "\n";
}

int main() {
    Button b("OK");
    b.draw();
    press(b);
    std::cout << b.clicks << "\n";
    IconButton ib("Save");
    press(ib);
    Drawable& d = ib;
    std::cout << d.layer() << "\n";
    d.draw();
    {
        std::vector<std::unique_ptr<Clickable>> cs;
        cs.push_back(std::make_unique<Button>("A"));
        cs.push_back(std::make_unique<IconButton>("B"));
        cs.push_back(std::make_unique<Clickable>());
        for (auto& c : cs) press(*c);
    }
    std::cout << "--\n";
    Clickable* cp = new IconButton("C");
    cp->click();
    delete cp;
    Drawable* dp = new Button("D");
    delete dp;
    Service s;
    Logger& l = s;
    l.log("hello");
    Logger* lp = new Service;
    lp->log("x");
    delete lp;
    std::cout << "end\n";
}
)cpp");
}

TEST(multiple_inheritance_casts_typeid_and_exceptions) {
    like_gpp("multiple_inheritance_casts_typeid_and_exceptions", R"cpp(#include <iostream>
#include <stdexcept>
#include <string>
#include <typeinfo>

struct Shape {
    virtual ~Shape() = default;
    virtual double area() const = 0;
};
struct Named {
    virtual ~Named() = default;
    virtual std::string name() const = 0;
};
struct Square : Shape, Named {
    double s;
    explicit Square(double s) : s(s) {}
    double area() const override { return s * s; }
    std::string name() const override { return "square"; }
};
struct Circle : Shape {
    double r = 1;
    double area() const override { return 3 * r * r; }
};
struct Label : Named {
    std::string name() const override { return "label"; }
};

void describe(Named* n) {
    if (auto* sq = dynamic_cast<Square*>(n)) std::cout << "a square of side " << sq->s << "\n";
    if (auto* sh = dynamic_cast<Shape*>(n))  // cross cast
        std::cout << n->name() << " has area " << sh->area() << "\n";
    else
        std::cout << n->name() << " is no shape\n";
}

struct AppError : std::runtime_error {
    explicit AppError(const std::string& m) : std::runtime_error(m) {}
};
struct Retryable {
    virtual ~Retryable() = default;
    int attempts = 3;
};
struct NetError : AppError, Retryable {
    NetError() : AppError("network down") { attempts = 5; }
};

int main() {
    Square sq(3);
    Label lb;
    describe(&sq);
    describe(&lb);
    Shape* s = &sq;
    Named* n = dynamic_cast<Named*>(s);
    std::cout << (n ? n->name() : std::string("null")) << "\n";
    Circle c;
    Shape* sc = &c;
    std::cout << (dynamic_cast<Named*>(sc) == nullptr) << "\n";
    Named& nr = sq;
    std::cout << typeid(nr).name() << " " << typeid(*s).name() << " " << (typeid(nr) == typeid(Square)) << "\n";
    try {
        Square& back = dynamic_cast<Square&>(nr);
        std::cout << back.area() << "\n";
        dynamic_cast<Square&>(static_cast<Named&>(lb));
    } catch (const std::bad_cast&) {
        std::cout << "bad_cast\n";
    }
    try {
        throw NetError();
    } catch (const Retryable& r) {
        std::cout << "retry " << r.attempts << "\n";
    }
    try {
        throw NetError();
    } catch (const std::exception& e) {
        std::cout << "error: " << e.what() << "\n";
    }
    try {
        throw NetError();
    } catch (const NetError& e) {
        std::cout << e.what() << " " << e.attempts << "\n";
    }
    double (Shape::*area)() const = &Shape::area;
    std::string (Named::*nm)() const = &Named::name;
    std::cout << (sq.*area)() << " " << (sq.*nm)() << "\n";
    std::string (Square::*nm2)() const = &Square::name;
    std::cout << (sq.*nm2)() << "\n";
    int Retryable::*att = &Retryable::attempts;
    NetError ne;
    std::cout << ne.*att << "\n";
}
)cpp");
}

TEST(using_declarations_and_overloaded) {
    like_gpp("using_declarations_and_overloaded", R"cpp(#include <iostream>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

template <class... Ts>
struct overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
overloaded(Ts...) -> overloaded<Ts...>;

struct AppError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Base {
    int x;
    Base(int a, int b = 10) : x(a + b) {}
    explicit Base(const std::string& s) : x(static_cast<int>(s.size())) {}
    void hello() const { std::cout << "Base::hello " << x << "\n"; }
    void hello(int n) const { std::cout << "Base::hello(int) " << n << "\n"; }
};
struct Derived : Base {
    using Base::Base;
    using Base::hello;
    void hello(const std::string& s) const { std::cout << "Derived::hello " << s << "\n"; }
};

int main() {
    std::vector<std::variant<int, double, std::string>> vs{1, 2.5, std::string("hi")};
    for (const auto& v : vs)
        std::visit(overloaded{[](int i) { std::cout << "int " << i << "\n"; },
                              [](double d) { std::cout << "double " << d << "\n"; },
                              [](const std::string& s) { std::cout << "string " << s << "\n"; }},
                   v);
    auto o = overloaded{[](int i) { return i * 2; }, [](const char* s) { return static_cast<int>(std::string(s).size()); }};
    std::cout << o(21) << " " << o("four") << "\n";
    try {
        throw AppError("bad things");
    } catch (const std::exception& e) {
        std::cout << e.what() << "\n";
    }
    Derived d1(5);
    Derived d2(1, 2);
    Derived d3(std::string("abcd"));
    d1.hello();
    d2.hello(7);
    d3.hello(std::string("x"));
    std::cout << d1.x << d2.x << d3.x << "\n";
}
)cpp");
}

TEST(overloaded_without_guide_and_visit_of_several_variants) {
    like_gpp("overloaded_without_guide_and_visit_of_several_variants", R"cpp(#include <iostream>
#include <string>
#include <variant>

template <class... Ts>
struct overloaded : Ts... {
    using Ts::operator()...;
};

struct Pair {
    int a, b;
};
struct Tagged : Pair {
    std::string tag;
};

int main() {
    std::variant<int, std::string> a = 3, b = std::string("x");
    auto f = overloaded{[](int x, int y) { return x + y; },
                        [](int x, const std::string& s) { return x + static_cast<int>(s.size()) * 100; },
                        [](const std::string& s, auto) { return static_cast<int>(s.size()) * 1000; }};
    std::cout << std::visit(f, a, b) << " " << std::visit(f, a, a) << " " << std::visit(f, b, a) << "\n";
    Tagged t{{1, 2}, "t"};
    Tagged u{3, 4, "u"};
    std::cout << t.a << t.b << t.tag << u.a << u.b << u.tag << "\n";
}
)cpp");
}

TEST(move_only_vector_resize_and_conditional_with_conversion) {
    like_gpp("move_only_vector_resize_and_conditional_with_conversion", R"cpp(#include <deque>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct Node {
    std::string name;
    explicit Node(std::string n) : name(std::move(n)) {}
    ~Node() { std::cout << "~" << name << "\n"; }
};

struct Named {
    std::string n;
    const std::string& name() const { return n; }
};

std::string label(int k) { return k > 0 ? "positive" : std::to_string(k); }

int main() {
    std::vector<std::unique_ptr<Node>> v;
    v.push_back(std::make_unique<Node>("a"));
    v.push_back(std::make_unique<Node>("b"));
    v.resize(3);
    std::cout << v.size() << (v[2] == nullptr) << "\n";
    v.resize(1);
    std::cout << "resized\n";
    v.clear();
    std::cout << "cleared " << v.size() << "\n";
    std::deque<std::unique_ptr<Node>> d;
    d.push_back(std::make_unique<Node>("c"));
    d.resize(2);
    d.resize(0);
    std::cout << "deque " << d.size() << "\n";

    Named x{"x"};
    const Named* p = &x;
    const Named* none = nullptr;
    std::cout << (p ? p->name() : "null") << " " << (none ? none->name() : "null") << "\n";
    std::string s = true ? "lit" : std::string("str");
    std::cout << s << " " << label(3) << " " << label(-2) << "\n";
    std::optional<std::string> o;
    std::cout << (o ? *o : "empty") << "\n";
    const char* c = "c-string";
    std::string t = false ? std::string("a") : c;
    std::cout << t << " " << (s.size() > 2 ? s : "short") << "\n";
}
)cpp");
}

TEST(conditional_with_base_and_derived) {
    like_gpp("conditional_with_base_and_derived", R"cpp(#include <iostream>
#include <string>
struct Base { std::string id = "base"; virtual ~Base() = default; virtual std::string who() const { return "Base " + id; } };
struct Derived : Base { std::string who() const override { return "Derived " + id; } };
struct Other { int k = 0; };
struct Mix : Other, Base { std::string who() const override { return "Mix"; } };
int main(int argc, char**) {
    Base b;
    Derived d;
    Mix m;
    const Base& r = argc > 1 ? b : d;
    std::cout << r.who() << "\n";
    const Base& r2 = argc > 5 ? static_cast<const Base&>(d) : m;
    std::cout << r2.who() << "\n";
    (argc > 0 ? b : d).id = "changed";
    std::cout << b.id << " " << d.id << "\n";
    for (int i = 0; i < 3; ++i) std::cout << (i % 2 ? std::string(i, '*') : "even") << ";";
    std::cout << "\n";
}
)cpp");
}

TEST(value_parameter_of_a_parameter_type) {
    // `template <typename T, T V>`: the value has the type of the earlier parameter
    like_gpp("value_parameter_of_a_parameter_type", R"cpp(#include <iostream>
template <typename T, T V>
struct Constant {
    static constexpr T value = V;
    T twice() const { return V * 2; }
};
template <typename T, T Mul, T Add>
T step(T x) { return Mul * x + Add; }
int main() {
    Constant<unsigned long, 0xb5026f5aa96619e9UL> big;
    std::cout << big.value << " " << big.twice() << "\n";
    Constant<int, -7> neg;
    std::cout << neg.value << " " << neg.twice() << "\n";
    std::cout << Constant<char, 'x'>::value << "\n";
    std::cout << step<unsigned, 4000000000u, 1u>(3) << " " << step<long, 3, -1>(5) << "\n";
}
)cpp");
}

TEST(random_engines_and_distributions) {
    like_gpp("random_engines_and_distributions", R"cpp(#include <algorithm>
#include <iostream>
#include <random>
#include <vector>

int main() {
    std::mt19937 g;  // default seed 5489
    for (int i = 0; i < 3; ++i) std::cout << g() << " ";
    std::cout << "\n";
    std::mt19937 g2(42);
    std::uniform_int_distribution<int> die(1, 6);
    for (int i = 0; i < 12; ++i) std::cout << die(g2) << " ";
    std::cout << "\n";
    std::uniform_int_distribution<long> big(-1000000000000L, 1000000000000L);
    for (int i = 0; i < 3; ++i) std::cout << big(g2) << " ";
    std::cout << "\n";
    std::uniform_real_distribution<double> u(0.0, 10.0);
    for (int i = 0; i < 4; ++i) std::cout << u(g2) << " ";
    std::cout << "\n";
    std::uniform_real_distribution<float> uf(-1.0f, 1.0f);
    for (int i = 0; i < 4; ++i) std::cout << uf(g2) << " ";
    std::cout << "\n";
    std::normal_distribution<double> n(100.0, 15.0);
    for (int i = 0; i < 5; ++i) std::cout << n(g2) << " ";
    std::cout << "\n";
    std::bernoulli_distribution coin(0.3);
    for (int i = 0; i < 10; ++i) std::cout << coin(g2);
    std::cout << "\n";
    std::exponential_distribution<double> e(2.0);
    for (int i = 0; i < 3; ++i) std::cout << e(g2) << " ";
    std::cout << "\n";
    std::discrete_distribution<int> dd{1, 2, 3, 4};
    for (int i = 0; i < 12; ++i) std::cout << dd(g2) << " ";
    std::cout << "\n";

    std::mt19937_64 g64(7);
    std::cout << g64() << " " << g64() << "\n";
    std::uniform_int_distribution<unsigned long> any64;
    std::cout << any64(g64) << " " << die(g64) << " " << u(g64) << " " << uf(g64) << "\n";

    std::minstd_rand m(3);
    std::cout << m() << " " << die(m) << " " << u(m) << " " << uf(m) << "\n";
    std::default_random_engine def;
    std::cout << def() << " " << die(def) << "\n";
    std::minstd_rand0 m0(0);
    std::cout << m0() << "\n";

    std::seed_seq seq{1, 2, 3};
    std::mt19937 gs(seq);
    std::cout << gs() << " " << gs() << "\n";
    std::seed_seq seq2{10, 20};
    std::mt19937_64 gs64(seq2);
    std::cout << gs64() << "\n";
    std::seed_seq seq3{5};
    std::minstd_rand ms(seq3);
    std::cout << ms() << "\n";

    g.discard(1000);
    std::cout << g() << "\n";

    std::vector<int> v(10);
    for (int i = 0; i < 10; ++i) v[i] = i;
    std::mt19937 sg(1);
    std::shuffle(v.begin(), v.end(), sg);
    for (int x : v) std::cout << x << " ";
    std::cout << "\n";
    std::vector<int> w(9);
    for (int i = 0; i < 9; ++i) w[i] = i;
    std::ranges::shuffle(w, sg);
    for (int x : w) std::cout << x << " ";
    std::cout << "\n";
    std::minstd_rand sm(9);
    std::shuffle(w.begin(), w.end(), sm);
    for (int x : w) std::cout << x << " ";
    std::cout << "\n";
    std::vector<int> big_v(100000);
    for (int i = 0; i < 100000; ++i) big_v[i] = i;
    std::shuffle(big_v.begin(), big_v.end(), sg);
    std::cout << big_v[0] << " " << big_v[99999] << "\n";

    std::vector<int> out;
    std::sample(v.begin(), v.end(), std::back_inserter(out), 4, sg);
    for (int x : out) std::cout << x << " ";
    std::cout << "\n";
    std::vector<int> out2;
    std::ranges::sample(big_v, std::back_inserter(out2), 3, sg);
    for (int x : out2) std::cout << x << " ";
    std::cout << "\n";
    std::cout << (g == g) << " " << std::mt19937::min() << " " << std::mt19937::max() << "\n";
    std::cout << std::generate_canonical<double, 53>(g2) << "\n";
}
)cpp");
}

TEST(random_shuffle_sample_and_seeds) {
    like_gpp("random_shuffle_sample_and_seeds", R"cpp(#include <algorithm>
#include <iostream>
#include <list>
#include <random>
#include <string>
#include <vector>

struct Card {
    std::string name;
    int value;
};

int main() {
    std::minstd_rand m(11);
    std::uniform_int_distribution<long> wide(0, 100000000000L);  // more than one value of minstd
    for (int i = 0; i < 4; ++i) std::cout << wide(m) << " ";
    std::cout << "\n";
    std::uniform_int_distribution<unsigned> all32;
    std::cout << all32(m) << " " << all32(m) << "\n";
    std::uniform_int_distribution<short> sh(-5, 5);
    for (int i = 0; i < 8; ++i) std::cout << sh(m) << " ";
    std::cout << "\n";
    std::normal_distribution<float> nf(0.0f, 1.0f);
    for (int i = 0; i < 4; ++i) std::cout << nf(m) << " ";
    std::cout << "\n";
    std::vector<double> weights = {0.5, 0.0, 2.5, 1.0};
    std::discrete_distribution<int> d(weights.begin(), weights.end());
    std::mt19937 g(2024);
    int hist[4] = {0, 0, 0, 0};
    for (int i = 0; i < 1000; ++i) ++hist[d(g)];
    std::cout << hist[0] << " " << hist[1] << " " << hist[2] << " " << hist[3] << "\n";
    for (double p : d.probabilities()) std::cout << p << " ";
    std::cout << "\n";
    std::discrete_distribution<int> one{7.0};
    std::cout << one(g) << " " << one.max() << "\n";

    g.seed(99);
    std::cout << g() << "\n";
    m.seed(5);
    m.discard(3);
    std::cout << m() << "\n";
    std::mt19937 h(99);
    std::cout << (g == h) << "\n";
    h();
    std::cout << (g == h) << "\n";

    std::seed_seq big_seq{1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u};
    std::mt19937_64 g64(big_seq);
    std::cout << g64() << "\n";
    std::vector<unsigned> out(5);
    big_seq.generate(out.begin(), out.end());
    for (unsigned x : out) std::cout << x << " ";
    std::cout << big_seq.size() << "\n";

    std::list<std::string> names = {"ann", "bo", "cy", "dee", "ed", "flo", "gus"};
    std::vector<std::string> picked;
    std::sample(names.begin(), names.end(), std::back_inserter(picked), 3, g);
    for (const auto& s : picked) std::cout << s << " ";
    std::cout << "\n";
    std::vector<std::string> all;
    std::sample(names.begin(), names.end(), std::back_inserter(all), 10, g);
    std::cout << all.size() << "\n";

    std::vector<Card> deck;
    for (int i = 1; i <= 13; ++i) deck.push_back({"card" + std::to_string(i), i});
    std::shuffle(deck.begin(), deck.end(), g);
    for (const auto& c : deck) std::cout << c.value << " ";
    std::cout << "\n";
    int arr[6] = {1, 2, 3, 4, 5, 6};
    std::shuffle(arr, arr + 6, std::mt19937(3));
    for (int x : arr) std::cout << x << " ";
    std::cout << "\n";
    std::uniform_int_distribution<int> die(1, 6);
    std::uniform_int_distribution<int>::param_type p(10, 20);
    std::cout << die(g, p) << " " << die.min() << " " << die.max() << "\n";
    std::uniform_real_distribution<double> ur;
    std::cout << ur.a() << " " << ur.b() << " " << ur(g) << "\n";

    std::random_device rd;
    std::mt19937 seeded(rd());
    int r = std::uniform_int_distribution<int>(1, 100)(seeded);
    std::cout << (r >= 1 && r <= 100) << " " << rd.min() << " " << rd.max() << "\n";
}
)cpp");
}

TEST(static_member_through_an_object) {
    like_gpp("static_member_through_an_object", R"cpp(#include <iostream>

struct K {
    static const int v = 3;
    static int n;
};
int K::n = 1;
K make() {
    std::cout << "made ";
    return K();
}
template <typename T, T V>
struct Constant {
    static constexpr T value = V;
};
int main() {
    K k;
    std::cout << k.v << "\n";
    k.n = 5;
    K* p = &k;
    p->n += 2;
    std::cout << K::n << " " << make().v << "\n";
    Constant<char, 'x'> c;
    std::cout << c.value << "\n";
}
)cpp");
}

TEST(nullptr_as_a_deduced_argument) {
    like_gpp("nullptr_as_a_deduced_argument", R"cpp(#include <cstddef>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

struct Node {
    int v;
    Node* next;
    Node(int a, Node* b) : v(a), next(b) {}
};
struct Named {
    const char* name;
    Named() : name("") {}
    Named(const char* n) : name(n ? n : "(none)") {}
};
template <typename T>
void show(T x) {
    std::cout << (x == nullptr) << " ";
}
template <typename T>
bool is_null(const T& x) {
    return x == nullptr;
}
template <typename... Ts>
int count(Ts... xs) {
    return sizeof...(xs);
}
int main() {
    auto p = std::make_unique<Node>(1, nullptr);
    auto q = std::make_shared<Node>(2, p.get());
    std::cout << p->v << " " << (p->next == nullptr) << " " << q->next->v << "\n";
    show(nullptr);
    int k = 3;
    show(&k);
    std::cout << is_null(nullptr) << " " << count(1, nullptr, 'c') << "\n";
    std::vector<Named> names;
    names.emplace_back(nullptr);
    names.emplace_back("bo");
    for (const auto& n : names) std::cout << n.name << " ";
    std::cout << "\n";
    std::pair<int*, int> pr = std::make_pair(nullptr, 4);
    std::cout << (pr.first == nullptr) << pr.second << "\n";
    std::nullptr_t z = nullptr;
    int* r = z;
    std::cout << (r == nullptr) << "\n";
    auto t = std::make_tuple(nullptr, 5);
    std::cout << (std::get<0>(t) == nullptr) << std::get<1>(t) << "\n";
}
)cpp");
}

TEST(enums_in_functions_and_class_templates) {
    like_gpp("enums_in_functions_and_class_templates", R"cpp(#include <iostream>
#include <string>

enum class Level : int;
void report(Level l);
enum Small : unsigned char;

template <typename T>
struct Box {
    enum class State { Empty, Full };
    enum { capacity = 4 };
    State state = State::Empty;
    T value{};
    void put(T v) {
        value = v;
        state = State::Full;
    }
    bool full() const { return state == State::Full; }
};

struct Shape {
    enum Kind { Circle, Square };
    Kind kind;
    std::string name() const {
        enum class Size { S = 1, M, L };
        Size s = kind == Circle ? Size::S : Size::L;
        return std::string(kind == Circle ? "circle" : "square") + std::to_string(static_cast<int>(s));
    }
};

enum class Level : int { Low = 1, High = 9 };
enum Small : unsigned char { Tiny = 7 };

void report(Level l) { std::cout << "level " << static_cast<int>(l) << "\n"; }

int classify(int x) {
    enum Sign { Negative = -1, Zero, Positive };
    if (x < 0) return Negative;
    return x == 0 ? Zero : Positive;
}

template <typename T>
int tagged(T) {
    enum class Tag { A = 10, B };
    return static_cast<int>(Tag::B);
}

int main() {
    enum class Dir { North, East, South, West };
    Dir d = Dir::South;
    std::cout << static_cast<int>(d) << " " << classify(-5) << classify(0) << classify(3) << "\n";
    Box<int> b;
    std::cout << b.full() << " ";
    b.put(3);
    std::cout << b.full() << " " << (b.state == Box<int>::State::Full) << " " << Box<double>::capacity << "\n";
    Box<std::string> bs;
    bs.put("x");
    std::cout << bs.full() << "\n";
    Shape s{Shape::Square};
    std::cout << s.name() << " " << Shape{Shape::Circle}.name() << "\n";
    report(Level::High);
    std::cout << static_cast<int>(Tiny) << " " << tagged(1) << tagged('c') << "\n";
}
)cpp");
}

TEST(string_literal_suffixes) {
    like_gpp("string_literal_suffixes", R"cpp(#include <chrono>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

using namespace std::literals;

std::string_view first_word(std::string_view s) { return s.substr(0, s.find(' ')); }
int operator""_twice(const char* s, std::size_t n) { return static_cast<int>(2 * n) + (s[0] == 'a'); }

int main() {
    auto s = "hello"s;
    std::cout << s.size() << " " << s + " world" << "\n";
    auto with_zero = "a\0b"s;
    std::cout << with_zero.size() << "\n";
    auto v = "one two"sv;
    std::cout << v.size() << " " << first_word(v) << "\n";
    std::vector<std::string> names = {"x"s, "yy"s};
    for (const auto& n : names) std::cout << n << n.size() << " ";
    std::cout << "\n";
    std::map<std::string, int> m;
    m["key"s] = 3;
    std::cout << m["key"] << " " << ("ab" "cd"s).size() << " " << "abc"_twice << "\n";
    auto d = 2s + 500ms;
    std::cout << std::chrono::duration_cast<std::chrono::milliseconds>(d).count() << "\n";
    {
        using namespace std::string_literals;
        std::cout << ("q"s + "r"s) << "\n";
    }
    std::cout << ("plain" == "plain"sv) << "\n";
}
)cpp");
}

TEST(decltype_auto) {
    like_gpp("decltype_auto", R"cpp(#include <iostream>
#include <string>
#include <utility>
#include <vector>

int g = 5;
int& get_ref() { return g; }
int get_val() { return 7; }
decltype(auto) fwd_ref() { return get_ref(); }
decltype(auto) fwd_val() { return get_val(); }
decltype(auto) paren_global() { return (g); }

template <typename C>
decltype(auto) first(C& c) {
    return c[0];
}
template <typename F, typename... A>
decltype(auto) call(F f, A&&... a) {
    return f(std::forward<A>(a)...);
}
struct Holder {
    std::string name = "box";
    const std::string& get() const { return name; }
    decltype(auto) view() const { return get(); }
};
int& pick(int& a, int&) { return a; }

int main() {
    fwd_ref() = 9;
    std::cout << g << " " << fwd_val() << "\n";
    paren_global() += 1;
    std::cout << g << "\n";
    std::vector<int> v = {1, 2, 3};
    first(v) = 10;
    std::cout << v[0] << "\n";
    int a = 1, b = 2;
    call(pick, a, b) = 42;
    std::cout << a << " " << call(get_val) << "\n";
    Holder h;
    std::cout << h.view() << " " << (&h.view() == &h.name) << "\n";
    decltype(auto) r = get_ref();
    r = 100;
    decltype(auto) x = get_val();
    x += 1;
    decltype(auto) cr = h.get();
    std::cout << g << " " << x << " " << cr << "\n";
}
)cpp");
}

TEST(std_declval) {
    like_gpp("std_declval", R"cpp(#include <iostream>
#include <type_traits>
#include <utility>
#include <vector>

struct A {
    int f() { return 1; }
    double g() const { return 2.5; }
};
template <typename T>
struct elem {
    using type = decltype(std::declval<T&>()[0]);
};

template <typename F, typename X>
auto apply(F f, X x) -> decltype(f(std::declval<X>())) {
    return f(x);
}

int main() {
    using T = decltype(std::declval<A>().f());
    T x = 3;
    decltype(std::declval<const A&>().g()) y = 1.5;
    std::cout << x << " " << y << "\n";
    std::cout << std::is_same_v<decltype(std::declval<int>()), int&&> << std::is_same_v<decltype(std::declval<int&>()), int&>
              << std::is_same_v<elem<std::vector<int>>::type, int&> << "\n";
    std::cout << apply([](int v) { return v * 2; }, 21) << "\n";
    std::cout << sizeof(std::declval<A>().g()) << "\n";
}
)cpp");
}

TEST(ostream_iterator) {
    like_gpp("ostream_iterator", R"cpp(#include <algorithm>
#include <iostream>
#include <iterator>
#include <list>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

int main() {
    std::vector<int> v = {3, 1, 2};
    std::copy(v.begin(), v.end(), std::ostream_iterator<int>(std::cout, " "));
    std::cout << "\n";
    std::sort(v.begin(), v.end());
    std::ranges::copy(v, std::ostream_iterator<int>(std::cout, ", "));
    std::cout << "\n";
    std::list<std::string> words = {"a", "bc", "def"};
    std::ostringstream out;
    std::copy(words.begin(), words.end(), std::ostream_iterator<std::string>(out, "|"));
    std::cout << out.str() << "\n";
    std::transform(v.begin(), v.end(), std::ostream_iterator<double>(std::cout), [](int x) { return x / 2.0; });
    std::cout << "\n";
    std::ostream_iterator<char> it(std::cout);
    *it = 'x';
    ++it;
    *it++ = 'y';
    std::cout << "\n";
    std::partial_sum(v.begin(), v.end(), std::ostream_iterator<int>(std::cout, " "));
    std::cout << "\n";
}
)cpp");
}

TEST(local_classes) {
    like_gpp("local_classes", R"cpp(#include <algorithm>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace geo {
double area(double w, double h) {
    struct Rect {
        double w, h;
        double area() const { return w * h; }
    };
    Rect r{w, h};
    return r.area();
}
}  // namespace geo

struct Shape {
    virtual ~Shape() = default;
    virtual std::string name() const = 0;
};

std::unique_ptr<Shape> make(int kind) {
    struct Circle : Shape {
        std::string name() const override { return "circle"; }
    };
    struct Square : Shape {
        int side;
        explicit Square(int s) : side(s) {}
        std::string name() const override { return "square " + std::to_string(side); }
    };
    if (kind == 0) return std::make_unique<Circle>();
    return std::make_unique<Square>(kind);
}

struct Counter {
    int total() const {
        struct Acc {
            int sum = 0;
            void add(int x) { sum += x; }
        };
        Acc a;
        for (int x : values) a.add(x);
        return a.sum;
    }
    std::vector<int> values = {1, 2, 3};
};

int twice(int x) {
    struct Local {
        static int twice(int v) { return 2 * v; }
    };
    return Local::twice(x);
}
int twice(double x) {
    struct Local {
        static int twice(double v) { return static_cast<int>(3 * v); }
    };
    return Local::twice(x);
}

int main() {
    struct Point {
        int x = 0, y = 0;
        Point() = default;
        Point(int a, int b) : x(a), y(b) {}
        bool operator<(const Point& o) const { return x < o.x; }
    };
    struct ByY {
        bool operator()(const Point& a, const Point& b) const { return a.y < b.y; }
    };
    struct Guard {
        const char* name;
        ~Guard() { std::cout << "~Guard " << name << "\n"; }
    };
    {
        Guard g1{"one"};
        Guard g2{"two"};
    }
    enum class Mode { Fast, Slow };
    struct Config {
        Mode mode = Mode::Slow;
        Point origin{7, 8};
    };
    {
        std::vector<Point> pts;
        pts.emplace_back(3, 1);
        pts.emplace_back(1, 2);
        pts.emplace_back(2, 0);
        std::sort(pts.begin(), pts.end());
        for (const auto& p : pts) std::cout << p.x << "," << p.y << " ";
        std::cout << "\n";
        std::sort(pts.begin(), pts.end(), ByY{});
        for (const auto& p : pts) std::cout << p.x << "," << p.y << " ";
        std::cout << "\n";
    }
    Config c;
    std::cout << (c.mode == Mode::Slow) << " " << c.origin.x << "\n";
    std::cout << geo::area(2, 3) << " " << make(0)->name() << " " << make(4)->name() << "\n";
    std::cout << Counter{}.total() << " " << twice(5) << " " << twice(1.5) << "\n";
    struct Node {
        int v;
        Node* next;
    };
    Node b{2, nullptr};
    Node a{1, &b};
    for (Node* n = &a; n; n = n->next) std::cout << n->v;
    std::cout << "\n";
}
)cpp");
}

TEST(local_classes_in_methods_lambdas_and_hierarchies) {
    like_gpp("local_classes_in_methods_lambdas_and_hierarchies", R"cpp(#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <typeinfo>

struct Machine {
    Machine() {
        struct Boot {
            int stage = 1;
        };
        std::cout << "boot " << Boot{}.stage << "\n";
    }
    ~Machine() {
        struct Halt {
            const char* msg = "halt";
        };
        std::cout << Halt{}.msg << "\n";
    }
    int run(int n) const {
        struct Step {
            int value;
            int next() const {
                struct Inner {
                    static int bump(int v) { return v + 1; }
                };
                return Inner::bump(value);
            }
        };
        Step s{n};
        return s.next();
    }
};

std::function<int(int)> adder(int k) {
    struct Add {
        int k;
        int operator()(int x) const { return x + k; }
    };
    return Add{k};
}

int main() {
    struct Base {
        virtual ~Base() = default;
        virtual int id() const { return 1; }
    };
    struct Derived : Base {
        int id() const override { return 2; }
    };
    Derived d;
    const Base& b = d;
    std::cout << b.id() << " " << (dynamic_cast<const Derived*>(&b) != nullptr) << " " << typeid(b).name() << "\n";
    Machine m;
    std::cout << m.run(41) << " " << adder(10)(5) << "\n";
    auto make = [](int v) {
        struct Box {
            int v;
        };
        return Box{v};
    };
    std::cout << make(7).v << "\n";
    struct Key {
        int a, b;
        bool operator<(const Key& o) const { return a != o.a ? a < o.a : b < o.b; }
    };
    std::map<Key, std::string> names;
    names[{2, 1}] = "two-one";
    names[{1, 5}] = "one-five";
    for (const auto& [k, v] : names) std::cout << k.a << k.b << "=" << v << " ";
    std::cout << "\n";
    union Bits {
        unsigned u;
        float f;
    };
    Bits bits;
    bits.f = 1.0f;
    std::cout << bits.u << "\n";
}
)cpp");
}

TEST(vector_constructs_elements_as_libstdcxx) {
    like_gpp("vector_constructs_elements_as_libstdcxx", R"cpp(#include <iostream>
#include <string>
#include <utility>
#include <vector>

// moves are `noexcept`: when the vector grows, elements are moved
struct Fast {
    int id;
    Fast(int i) : id(i) { std::cout << "F" << id << " "; }
    Fast(const Fast& o) : id(o.id) { std::cout << "Fc" << id << " "; }
    Fast(Fast&& o) noexcept : id(o.id) { std::cout << "Fm" << id << " "; o.id = -o.id; }
    Fast& operator=(const Fast& o) { std::cout << "F=c" << o.id << " "; id = o.id; return *this; }
    Fast& operator=(Fast&& o) noexcept { std::cout << "F=m" << o.id << " "; id = o.id; return *this; }
    ~Fast() { std::cout << "~F" << id << " "; }
};
// moves may throw: when the vector grows, elements are copied
struct Slow {
    int id;
    Slow(int i) : id(i) { std::cout << "S" << id << " "; }
    Slow(const Slow& o) : id(o.id) { std::cout << "Sc" << id << " "; }
    Slow(Slow&& o) : id(o.id) { std::cout << "Sm" << id << " "; o.id = -o.id; }
    Slow& operator=(const Slow& o) { std::cout << "S=c" << o.id << " "; id = o.id; return *this; }
    Slow& operator=(Slow&& o) { std::cout << "S=m" << o.id << " "; id = o.id; return *this; }
    ~Slow() { std::cout << "~S" << id << " "; }
};
// no default constructor, no assignment
struct Named {
    std::string name;
    explicit Named(const char* n) : name(n) {}
    Named(const Named&) = default;
    Named& operator=(const Named&) = delete;
};

template <typename T>
void run(const char* title) {
    std::cout << "== " << title << "\n";
    {
        std::vector<T> v;
        for (int i = 1; i <= 5; ++i) {
            v.emplace_back(i);
            std::cout << "| cap " << v.capacity() << "\n";
        }
        T x(9);
        v.push_back(x);
        std::cout << "| push_back copy\n";
        v.insert(v.begin() + 1, T(7));
        std::cout << "| insert rvalue\n";
        v.insert(v.begin(), x);
        std::cout << "| insert copy\n";
        v.emplace(v.begin() + 2, 8);
        std::cout << "| emplace\n";
        v.erase(v.begin() + 1);
        std::cout << "| erase\n";
        v.erase(v.begin() + 1, v.begin() + 3);
        std::cout << "| erase range\n";
        v.pop_back();
        std::cout << "| pop_back\n";
        v.reserve(20);
        std::cout << "| reserve " << v.size() << " " << v.capacity() << "\n";
        v.shrink_to_fit();
        std::cout << "| shrink_to_fit " << v.capacity() << "\n";
        v.resize(7, x);
        std::cout << "| resize up " << v.capacity() << "\n";
        v.resize(3, x);
        std::cout << "| resize down\n";
        std::vector<T> w = v;
        std::cout << "| copy\n";
        std::vector<T> m = std::move(w);
        std::cout << "| move " << w.size() << "\n";
        w = v;
        std::cout << "| copy assign to empty\n";
        w = m;
        std::cout << "| copy assign same size\n";
        m.emplace_back(4);
        std::cout << "| grow\n";
        v = m;
        std::cout << "| copy assign bigger " << v.capacity() << "\n";
        m = std::move(w);
        std::cout << "| move assign\n";
        v.clear();
        std::cout << "| clear " << v.capacity() << "\n";
    }
    std::cout << "| end\n";
}

int main() {
    run<Fast>("noexcept moves");
    run<Slow>("throwing moves");
    std::vector<Named> names;
    names.emplace_back("ann");
    names.push_back(Named("bob"));
    names.emplace_back("cy");
    std::vector<Named> copy(names);
    copy.pop_back();
    for (const auto& n : names) std::cout << n.name << " ";
    std::cout << copy.size() << "\n";
    std::vector<int> ints(3);
    ints.resize(5);
    std::vector<int> fill(4, 7);
    fill.assign(2, 3);
    fill.assign({1, 2, 3, 4, 5, 6});
    for (int i : ints) std::cout << i;
    for (int i : fill) std::cout << i;
    std::cout << " " << ints.capacity() << " " << fill.capacity() << "\n";
    std::vector<int> grow;
    for (int i = 0; i < 9; ++i) {
        grow.push_back(i);
        std::cout << grow.capacity() << " ";
    }
    std::cout << "\n";
    std::vector<std::string> words = {"a", "b"};
    words.insert(words.begin(), words[1]);
    words.insert(words.end(), words[0]);
    for (const auto& s : words) std::cout << s;
    std::cout << "\n";
}
)cpp");
}

TEST(vector_of_elements_without_default_constructor) {
    like_gpp("vector_of_elements_without_default_constructor", R"cpp(#include <algorithm>
#include <deque>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <vector>

struct Tracer {
    int v;
    Tracer(int x) : v(x) {}
    Tracer(const Tracer& o) : v(o.v) { std::cout << "c"; }
    Tracer(Tracer&& o) noexcept : v(o.v) { std::cout << "m"; }
    Tracer& operator=(const Tracer& o) { v = o.v; std::cout << "="; return *this; }
    Tracer& operator=(Tracer&& o) noexcept { v = o.v; std::cout << "M"; return *this; }
    ~Tracer() { std::cout << "~"; }
    bool operator<(const Tracer& o) const { return v < o.v; }
};
// implicit members: `noexcept` as its members' are
struct Record {
    std::string name;
    Tracer t;
};
struct Point {
    int x, y;
    Point(int a, int b) : x(a), y(b) {}
};

int main() {
    std::vector<Tracer> v;
    v.reserve(6);
    for (int x : {5, 2, 8, 1, 9, 3}) v.emplace_back(x);
    std::cout << "\n";
    std::sort(v.begin(), v.end());
    std::cout << "\n";
    for (const auto& t : v) std::cout << t.v;
    std::cout << "\n";
    std::vector<Record> recs;
    recs.push_back({"a", Tracer(1)});
    std::cout << "\n";
    recs.push_back({"b", Tracer(2)});
    std::cout << "\n";
    recs.push_back({"c", Tracer(3)});
    std::cout << " " << recs.capacity() << "\n";
    std::list<int> l = {4, 5, 6};
    std::vector<int> from_list(l.begin(), l.end());
    std::map<int, char> m = {{1, 'x'}, {2, 'y'}};
    std::vector<std::pair<int, char>> from_map(m.begin(), m.end());
    std::cout << from_list.size() << from_list.capacity() << from_map.size() << from_map.capacity() << "\n";
    auto evens = std::views::iota(1, 10) | std::views::filter([](int i) { return i % 2 == 0; }) | std::views::common;
    std::vector<int> ev(evens.begin(), evens.end());
    std::cout << ev.size() << " " << ev.capacity() << "\n";
    std::vector<std::vector<int>> grid(2, std::vector<int>(3, 1));
    grid.emplace_back(4, 2);
    grid[0].push_back(7);
    for (const auto& row : grid) {
        for (int x : row) std::cout << x;
        std::cout << "|";
    }
    std::cout << "\n";
    std::vector<std::unique_ptr<int>> ptrs;
    for (int i = 0; i < 5; ++i) ptrs.push_back(std::make_unique<int>(i * i));
    ptrs.erase(ptrs.begin() + 1);
    ptrs.insert(ptrs.begin(), std::make_unique<int>(100));
    ptrs.resize(6);
    for (const auto& p : ptrs) std::cout << (p ? *p : -1) << " ";
    std::cout << "\n";
    std::vector<std::deque<int>> dq;
    dq.emplace_back(2, 1);
    dq.emplace_back(1, 2);
    dq.emplace_back(3, 3);
    std::cout << dq.size() << dq[2].size() << "\n";
    std::vector<Point> pts;
    pts.emplace_back(1, 2);
    pts.emplace_back(3, 4);
    pts.insert(pts.begin(), Point(0, 0));
    pts.erase(pts.begin() + 1);
    for (const auto& p : pts) std::cout << p.x << p.y << " ";
    std::cout << "\n";
    std::vector<bool> flags(3);
    flags.push_back(true);
    std::cout << flags.size() << flags[3] << flags[0] << "\n";
}
)cpp");
}

TEST(is_nothrow_move_constructible) {
    like_gpp("is_nothrow_move_constructible", R"cpp(#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>
struct A { int x; };
struct B { B(B&&) {} };
struct C { C(C&&) noexcept {} };
struct D { D(const D&) {} };
struct E { std::string s; std::vector<int> v; };
struct F { D d; };
struct G { G(G&&) = default; std::string s; };
struct H { H(H&&) noexcept(false) {} };
struct I { I(I&&) = delete; };
#define T(...) std::cout << #__VA_ARGS__ << " " << std::is_nothrow_move_constructible_v<__VA_ARGS__> << std::is_copy_constructible_v<__VA_ARGS__> << "\n";
int main() {
    T(int) T(int*) T(A) T(B) T(C) T(D) T(E) T(F) T(G) T(H) T(I) T(std::string) T(std::vector<int>) T(std::deque<int>)
    T(std::map<int, int>) T(std::unique_ptr<int>) T(std::shared_ptr<int>) T(std::optional<std::string>) T(std::optional<D>)
    T(std::pair<int, std::string>) T(std::pair<int, D>)
}
)cpp");
}

TEST(stream_manipulators_and_iomanip) {
    like_gpp("stream_manipulators_and_iomanip", R"cpp(#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

struct Money {
    long cents;
};
std::ostream& operator<<(std::ostream& os, const Money& m) {
    return os << m.cents / 100 << '.' << std::setw(2) << std::setfill('0') << m.cents % 100 << std::setfill(' ');
}

int main() {
    std::cout << 255 << " " << std::hex << 255 << " " << std::showbase << 255 << " " << std::uppercase << 255
              << std::nouppercase << " " << std::oct << 8 << " " << 0 << std::dec << std::noshowbase << " " << 255
              << "\n";
    std::cout << std::hex << -1 << " " << short(-1) << " " << -1L << " " << 0u << " " << 4000000000u << std::dec
              << "\n";
    std::cout << std::setbase(16) << 4095 << std::setbase(10) << " " << std::setbase(8) << 64 << std::dec << "\n";
    double pi = 3.14159265358979;
    std::cout << pi << " " << std::setprecision(3) << pi << " " << std::fixed << pi << " " << std::scientific << pi
              << " " << std::uppercase << pi << std::nouppercase << " " << std::defaultfloat << 1234567.0 << " "
              << std::setprecision(10) << pi << std::setprecision(6) << "\n";
    std::cout << std::fixed << std::setprecision(2) << 1.005 << " " << 2.5 << " " << -0.0 << " " << 1e10
              << std::defaultfloat << "\n";
    std::cout << std::showpoint << 2.0 << " " << 1.5f << std::noshowpoint << " " << 2.0 << "\n";
    std::cout << std::showpos << 5 << " " << -5 << " " << 0 << " " << 5u << " " << 2.5 << " " << true
              << std::noshowpos << "\n";
    std::cout << std::hexfloat << 1.0 << " " << 0.5 << std::defaultfloat << "\n";
    std::cout << "[" << std::setw(6) << 42 << "][" << std::left << std::setw(6) << 42 << "][" << std::right
              << std::setw(6) << -42 << "][" << std::internal << std::setw(6) << -42 << "]\n";
    std::cout << "[" << std::setw(8) << std::showbase << std::hex << 255 << "][" << std::internal << std::setw(8)
              << 255 << std::dec << std::noshowbase << std::right << "]\n";
    std::cout << std::setfill('*') << "[" << std::setw(7) << "abc" << "][" << std::left << std::setw(7)
              << std::string("de") << "][" << std::setw(5) << std::string_view("f") << "][" << std::setw(3) << 'x'
              << "]" << std::right << std::setfill(' ') << "\n";
    std::cout << std::setw(5) << 1 << 2 << "|" << std::setw(4) << "" << "|\n";
    std::cout << std::boolalpha << true << " " << false << " " << std::setw(6) << true << std::noboolalpha << " "
              << true << "\n";
    std::cout << std::setw(8) << 3.5 << "|" << std::internal << std::setw(8) << -3.5 << std::right << "|\n";
    for (int i = 1; i <= 3; ++i)
        std::cout << std::left << std::setw(8) << ("item" + std::to_string(i)) << std::right << std::setw(6)
                  << std::fixed << std::setprecision(2) << i * 1.25 << "\n";
    std::cout << std::defaultfloat << std::setprecision(6);
    std::cout << Money{1205} << " " << Money{99} << "\n";
    std::cout << std::cout.precision() << " ";
    std::cout.precision(4);
    std::cout << 2.0 / 3 << " " << std::cout.precision() << " " << std::cout.width() << " ";
    std::cout.width(5);
    std::cout.fill('-');
    std::cout << 7 << " ";
    std::cout.put('!');
    std::cout.put('\n');
    std::cout.fill(' ');
    std::cout.flush();
    std::ostringstream os;
    os << std::hex << std::setw(4) << std::setfill('0') << 0xab << ":" << std::uppercase << 0xcd;
    os.precision(2);
    os << " " << std::dec << 3.14159;
    std::cout << os.str() << " " << 255 << "\n";
    std::ostringstream fresh;
    fresh << 255 << " " << 0.5;
    std::cout << fresh.str() << "\n";
    unsigned char uc = 'A';
    signed char sc = 'B';
    std::cout << std::hex << uc << sc << 'C' << std::dec << "\n";
    std::cerr << std::hex << 255 << "\n";
    std::cout << 255 << "\n";
}
)cpp");
}

TEST(comma_operator) {
    like_gpp("comma_operator", R"cpp(#include <iostream>
#include <string>
#include <vector>

int calls = 0;
int next_id() { return ++calls; }

struct Counter {
    int n = 0;
    Counter& operator++() {
        ++n;
        return *this;
    }
};

int main() {
    // two indices in one loop
    std::string s = "abcdef";
    for (size_t i = 0, j = s.size() - 1; i < j; ++i, --j) {
        char t = s[i];
        s[i] = s[j];
        s[j] = t;
    }
    std::cout << s << "\n";
    // class objects in the step
    Counter a, b;
    for (int k = 0; k < 3; ++k, ++a, ++b, ++b) {
    }
    std::cout << a.n << " " << b.n << "\n";
    // value of the last operand
    int x = (next_id(), next_id(), 10);
    std::cout << x << " " << calls << "\n";
    // as an lvalue
    int p = 1, q = 2;
    (p, q) = 7;
    std::cout << p << q << "\n";
    // in conditions: evaluated each time, left to right
    int n = 0;
    while (++n, n < 4) std::cout << n;
    std::cout << "\n";
    int m = 5;
    do --m;
    while (std::cout << m, m > 2);
    std::cout << "\n";
    // short-circuit and ?: keep their operands' order
    int r = 0;
    bool f = false;
    if (f && (++r, true)) std::cout << "never";
    int c = f ? (++r, 1) : (r += 10, 2);
    std::cout << r << c << "\n";
    // in an index and in a return
    std::vector<int> v = {4, 5, 6};
    std::cout << v[(++r, 1)] << " " << r << "\n";
    auto last = [](int u, int w) { return u++, u + w; };
    std::cout << last(1, 2) << "\n";
    // function arguments are not a comma operator, parentheses make one
    auto two = [](int u, int w) { return u * 10 + w; };
    std::cout << two((1, 2), 3) << "\n";
    // in a for initializer of expressions
    int i, j;
    for (i = 0, j = 10; i < j; i += 3, j -= 3) std::cout << i << ":" << j << " ";
    std::cout << "\n";
    int z = 0;
    z = (z += 2, z * 3);
    std::cout << z << "\n";
}
)cpp");
}

TEST(comma_operator_with_objects_and_templates) {
    like_gpp("comma_operator_with_objects_and_templates", R"cpp(#include <iostream>
#include <list>
#include <string>

struct Noisy {
    int v;
    Noisy(int x) : v(x) { std::cout << "N" << v << " "; }
    ~Noisy() { std::cout << "~N" << v << " "; }
    int get() const { return v; }
};

template <typename T>
T pick(T a, T b) {
    return a, b;
}

constexpr int twice_last(int a, int b) { return (a * 2, b * 2); }
static_assert(twice_last(1, 4) == 8);

int main() {
    // temporaries of the left part live until the end of the full expression
    int r = (Noisy(1).get(), Noisy(2).get());
    std::cout << "| " << r << "\n";
    std::list<int> l = {1, 2, 3, 4};
    auto it = l.begin();
    int i = 0;
    for (; it != l.end(); ++it, ++i) std::cout << i << *it << " ";
    std::cout << "\n";
    std::string a = "x", b = "y";
    a += "1", b += "2";
    std::cout << a << b << " " << pick(3, 4) << " " << pick(std::string("p"), std::string("q")) << "\n";
    int k = 0;
    ++k, --it;
    std::cout << k << (it == l.end()) << "\n";
}
)cpp");
}

TEST(cctype) {
    like_gpp("cctype", R"cpp(#include <algorithm>
#include <cctype>
#include <iostream>
#include <string>

int main() {
    std::string s = "Hello, World 42!\t~";
    int alpha = 0, digit = 0, space = 0, punct = 0, upper = 0, lower = 0, xdig = 0, blank = 0, cntrl = 0, graph = 0;
    for (char c : s) {
        unsigned char u = static_cast<unsigned char>(c);
        alpha += std::isalpha(u) != 0;
        digit += std::isdigit(u) != 0;
        space += std::isspace(u) != 0;
        punct += std::ispunct(u) != 0;
        upper += std::isupper(u) != 0;
        lower += std::islower(u) != 0;
        xdig += std::isxdigit(u) != 0;
        blank += std::isblank(u) != 0;
        cntrl += std::iscntrl(u) != 0;
        graph += std::isgraph(u) != 0;
    }
    std::cout << alpha << digit << space << punct << upper << lower << xdig << blank << cntrl << graph << "\n";
    std::string up = s, low = s;
    std::transform(up.begin(), up.end(), up.begin(), [](unsigned char c) { return std::toupper(c); });
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::cout << up << "|" << low << "\n";
    std::cout << std::toupper('a') << " " << char(std::toupper('q')) << " " << (std::isalnum('_') != 0) << "\n";
    // a word counter
    std::string text = "  the quick  brown\tfox ";
    int words = 0;
    bool in = false;
    for (char c : text) {
        if (std::isspace(static_cast<unsigned char>(c))) in = false;
        else if (!in) in = true, ++words;
    }
    std::cout << words << "\n";
    // parsing a number by hand
    std::string num = "  -1234xyz";
    size_t i = 0;
    while (i < num.size() && std::isspace(static_cast<unsigned char>(num[i]))) ++i;
    int sign = 1;
    if (num[i] == '-') sign = -1, ++i;
    long v = 0;
    while (i < num.size() && std::isdigit(static_cast<unsigned char>(num[i]))) v = v * 10 + (num[i++] - '0');
    std::cout << sign * v << " rest " << num.substr(i) << "\n";
    std::cout << (isdigit('7') != 0) << (::isalpha('x') != 0) << "\n";
}
)cpp");
}

TEST(charconv_integers_and_from_chars) {
    like_gpp("charconv_integers_and_from_chars", R"cpp(#include <charconv>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>

template <typename T>
std::string text(T v, int base = 10) {
    char buf[80];
    auto [end, ec] = std::to_chars(buf, buf + sizeof buf, v, base);
    if (ec != std::errc()) return "error";
    return std::string(buf, end);
}

template <typename T>
void parse(std::string_view s, int base = 10) {
    T v = 7;
    auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v, base);
    std::cout << "\"" << s << "\" -> ";
    if (ec == std::errc::invalid_argument) std::cout << "invalid";
    else if (ec == std::errc::result_out_of_range) std::cout << "out of range";
    else std::cout << +v;
    std::cout << " (read " << ptr - s.data() << ", value " << +v << ")\n";
}

void parse_fp(std::string_view s, std::chars_format fmt = std::chars_format::general) {
    double v = -1;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v, fmt);
    std::cout << "\"" << s << "\" -> " << (r.ec == std::errc() ? "ok " : r.ec == std::errc::invalid_argument ? "invalid " : "range ")
              << v << " (read " << r.ptr - s.data() << ")\n";
}

int main() {
    std::cout << text(0) << " " << text(-42) << " " << text(255, 16) << " " << text(255, 2) << " " << text(-255, 36)
              << " " << text(std::numeric_limits<long long>::min()) << " "
              << text(std::numeric_limits<unsigned long long>::max(), 16) << " " << text(static_cast<signed char>(-128))
              << " " << text(static_cast<unsigned short>(65535), 8) << "\n";
    char small[3];
    auto r = std::to_chars(small, small + 3, 1000);
    std::cout << (r.ec == std::errc::value_too_large) << (r.ptr == small + 3) << "\n";
    r = std::to_chars(small, small + 3, -12);
    std::cout << (r.ec == std::errc()) << std::string(small, r.ptr) << "\n";

    parse<int>("123abc");
    parse<int>("-2147483648");
    parse<int>("2147483648");
    parse<int>(" 12");
    parse<int>("+12");
    parse<int>("-");
    parse<int>("ff", 16);
    parse<int>("FF", 16);
    parse<int>("0x1f", 16);
    parse<unsigned>("-5");
    parse<unsigned>("4294967295");
    parse<unsigned>("4294967296");
    parse<signed char>("-129");
    parse<long long>("9223372036854775807");
    parse<int>("101", 2);
    parse<int>("z", 36);

    parse_fp("3.25");
    parse_fp("-1e3xyz");
    parse_fp(".5");
    parse_fp("5.");
    parse_fp("1e");
    parse_fp("1e+");
    parse_fp("inf");
    parse_fp("-Infinity");
    parse_fp("nan");
    parse_fp("1e400");
    parse_fp("1e-400");
    parse_fp(" 1");
    parse_fp("+1");
    parse_fp("0x10");
    parse_fp("1.5e3", std::chars_format::fixed);
    parse_fp("1.5", std::chars_format::scientific);
    parse_fp("1.5e3", std::chars_format::scientific);
    parse_fp("1.8p3", std::chars_format::hex);
    parse_fp("ff", std::chars_format::hex);
    parse_fp("abc");

    float f = 0;
    std::string fs = "0.1";
    auto fr = std::from_chars(fs.data(), fs.data() + fs.size(), f);
    char out[32];
    auto tr = std::to_chars(out, out + 32, f);
    std::cout << (fr.ec == std::errc()) << " " << std::string(out, tr.ptr) << "\n";
    // round trip
    for (double d : {0.1, 2.0 / 3, 1e-310, 6.02214076e23}) {
        char buf[64];
        auto [end, ec] = std::to_chars(buf, buf + 64, d);
        double back = 0;
        std::from_chars(buf, end, back);
        std::cout << std::string(buf, end) << (back == d ? " same" : " differs") << "\n";
    }
    char exact[16];
    auto [e2, ec2] = std::to_chars(exact, exact + 16, 3.14159, std::chars_format::fixed, 2);
    std::cout << std::string(exact, e2) << " " << static_cast<int>(ec2) << " " << static_cast<int>(std::errc::value_too_large) << "\n";
}
)cpp");
}

TEST(charconv_shortest_floating_point) {
    like_gpp("charconv_shortest_floating_point", R"cpp(#include <charconv>
#include <cstdio>
#include <iostream>
#include <string>
void show(double v) {
    char b[400];
    auto r = std::to_chars(b, b + sizeof b, v);
    std::string plain(b, r.ptr);
    r = std::to_chars(b, b + sizeof b, v, std::chars_format::general);
    std::string gen(b, r.ptr);
    r = std::to_chars(b, b + sizeof b, v, std::chars_format::fixed);
    std::string fix(b, r.ptr);
    r = std::to_chars(b, b + sizeof b, v, std::chars_format::scientific);
    std::string sci(b, r.ptr);
    r = std::to_chars(b, b + sizeof b, v, std::chars_format::hex);
    std::string hex(b, r.ptr);
    std::cout << plain << " | " << gen << " | " << fix << " | " << sci << " | " << hex << "\n";
}
int main() {
    for (double v : {0.0, -0.0, 1.0, 0.1, 0.001, 0.0001, 0.00001, 123456.0, 1234567.0, 1e15, 1e16, 1e17, 1e21, 1e22, 1e23, 123.456, 1.0/3, 2e-7, 5e-324, 1.7976931348623157e308, 100.0, 1e5, 1e6, 12345678901234567890.0})
        show(v);
    float f = 0.1f;
    char b[64];
    auto r = std::to_chars(b, b + 64, f);
    std::cout << std::string(b, r.ptr) << "\n";
    r = std::to_chars(b, b + 64, 1.0f / 3);
    std::cout << std::string(b, r.ptr) << "\n";
}
)cpp");
}

TEST(charconv_general_and_precision) {
    like_gpp("charconv_general_and_precision", R"cpp(#include <charconv>
#include <iostream>
#include <string>
int main() {
    for (double v : {12345678901.234567, 1234567.5, 9999999.0, 123456.7, 999999.0, 999999.5, 1e-4 * 1.5, 0.00012345678, 1.5e-5, 120000.0, 1200000.0})  {
        char b[400];
        auto r = std::to_chars(b, b + sizeof b, v, std::chars_format::general);
        std::string gen(b, r.ptr);
        r = std::to_chars(b, b + sizeof b, v);
        std::cout << gen << " | " << std::string(b, r.ptr) << "\n";
    }
    char b[10];
    auto r = std::to_chars(b, b + 3, 12345);
    std::cout << (r.ec == std::errc::value_too_large) << (r.ptr == b + 3) << "\n";
    r = std::to_chars(b, b + 3, 1.5);
    std::cout << (r.ec == std::errc::value_too_large) << (r.ptr == b + 3) << "\n";
    for (double v : {3.14159, -2.5, 1e10}) {
        char c[64];
        auto q = std::to_chars(c, c + 64, v, std::chars_format::fixed, 3);
        std::string a(c, q.ptr);
        q = std::to_chars(c, c + 64, v, std::chars_format::scientific, 2);
        std::string s(c, q.ptr);
        q = std::to_chars(c, c + 64, v, std::chars_format::general, 4);
        std::string g(c, q.ptr);
        q = std::to_chars(c, c + 64, v, std::chars_format::hex, 3);
        std::cout << a << " " << s << " " << g << " " << std::string(c, q.ptr) << "\n";
    }
}
)cpp");
}

TEST(placeholder_variables) {
    like_gpp("placeholder_variables", R"cpp(#include <iostream>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

struct T {
    int n;
    T(int k) : n(k) { std::cout << "make " << n << "\n"; }
    T(const T& o) : n(o.n + 10) { std::cout << "copy " << n << "\n"; }
    ~T() { std::cout << "drop " << n << "\n"; }
};

std::pair<int, std::string> lookup() { return {404, "not found"}; }
std::tuple<int, int, int> three() { return {1, 2, 3}; }

int main() {
    T _(1);
    T _(2);  // a second placeholder in the same block: both live until the end of the block
    {
        auto [code, _] = lookup();
        auto [_, text] = lookup();
        std::cout << code << " " << text << "\n";
    }
    auto [_, middle, _] = three();
    std::cout << middle << "\n";
    std::map<std::string, int> ages{{"ann", 31}, {"bo", 27}};
    int total = 0;
    for (const auto& [_, age] : ages) total += age;
    std::cout << total << "\n";
    for (const auto& [name, _] : ages) std::cout << name << "\n";
    std::vector<int> v{4, 5, 6};
    int count = 0;
    for (int _ : v) ++count;
    std::cout << count << "\n";
    int _ = 7;
    std::cout << "end\n";
}
)cpp", "", false, "c++26");
}

TEST(placeholder_fields_and_captures) {
    like_gpp("placeholder_fields_and_captures", R"cpp(#include <iostream>
#include <string>

// C++26: several fields and init-captures may be named `_`
struct Packet {
    int id;
    char _;  // padding nobody reads
    char _;
    int length;
};

struct Guard {
    std::string name;
    explicit Guard(std::string n) : name(std::move(n)) { std::cout << "enter " << name << "\n"; }
    ~Guard() { std::cout << "leave " << name << "\n"; }
};

int main() {
    Packet p{7, 'x', 'y', 64};
    std::cout << p.id << " " << p.length << " " << sizeof(Packet) << "\n";
    Packet q = p;
    std::cout << q.length << "\n";
    int base = 10;
    auto add = [_ = Guard("lambda a"), _ = Guard("lambda b"), base](int x) { return base + x; };
    std::cout << add(5) << "\n";
    {
        Guard _("block 1");
        Guard _("block 2");
        std::cout << "inside\n";
    }
    std::cout << "done\n";
}
)cpp", "", false, "c++26");
}

TEST(pack_indexing) {
    like_gpp("pack_indexing", R"cpp(#include <iostream>
#include <string>
#include <tuple>
#include <type_traits>

template <typename... Ts>
auto first(Ts... ts) {
    return ts...[0];
}

template <typename... Ts>
auto last(Ts... ts) {
    return ts...[sizeof...(Ts) - 1];
}

template <std::size_t I, typename... Ts>
auto nth(const Ts&... ts) {
    return ts...[I];
}

template <typename... Ts>
using Second = Ts...[1];

template <typename... Ts>
struct Row {
    using Head = Ts...[0];
    Ts...[0] head;
    static constexpr std::size_t size = sizeof...(Ts);
};

template <int... Ns>
constexpr int middle() {
    return Ns...[sizeof...(Ns) / 2];
}

template <typename... Ts>
void swap_ends(Ts&... ts) {
    auto tmp = ts...[0];
    ts...[0] = ts...[sizeof...(Ts) - 1];
    ts...[sizeof...(Ts) - 1] = tmp;
}

int main() {
    std::cout << first(4, 5.5, 'c') << " " << last(4, 5.5, 'c') << "\n";
    std::cout << nth<1>(std::string("a"), std::string("bc"), 3) << "\n";
    Second<int, double, char> d = 2.5;
    std::cout << d << " " << std::is_same_v<Second<int, long>, long> << "\n";
    Row<std::string, int> r{"head"};
    std::cout << r.head << " " << Row<int, int, int>::size << " " << std::is_same_v<Row<char>::Head, char> << "\n";
    static_assert(middle<1, 2, 3, 4, 5>() == 3);
    std::cout << middle<7, 8>() << "\n";
    int a = 1, b = 2, c = 3;
    swap_ends(a, b, c);
    std::cout << a << b << c << "\n";
}
)cpp", "", false, "c++26");
}

TEST(structured_bindings_cpp26) {
    like_gpp("structured_bindings_cpp26", R"cpp(#include <array>
#include <iostream>
#include <map>
#include <string>
#include <utility>

struct Point {
    int x, y;
};

std::pair<int, std::string> next_id() {
    static int n = 0;
    std::cout << "next_id\n";
    return {++n, "id" + std::to_string(n)};
}


struct Status {
    int code;
    std::string text;
    explicit operator bool() const { return code == 0; }
};

Status check(int v) { return {v % 2, v % 2 ? "odd" : "even"}; }

int main() {
    constexpr Point origin{0, 0};
    constexpr auto [ox, oy] = origin;
    std::cout << ox + oy << "\n";
    constexpr auto [w, h] = Point{3, 5};
    std::cout << w * h << "\n";
    auto [id, label] = next_id();
    std::cout << id << label << "\n";
    for (int v : {4, 7}) {
        if (auto [code, text] = check(v)) std::cout << v << " is " << text << "\n";
        else std::cout << v << " failed with " << code << " (" << text << ")\n";
    }
    std::map<std::string, int> m{{"a", 1}};
    if (auto [it, inserted] = m.insert({"b", 2}); inserted) std::cout << it->first << " inserted\n";
    [[maybe_unused]] auto [unused_x, unused_y] = Point{1, 2};
    auto [px [[maybe_unused]], py] = Point{3, 4};
    std::cout << py << "\n";
    switch (auto [k, t] = check(3); k) {
        case 1: std::cout << "switch " << t << "\n"; break;
        default: break;
    }
}
)cpp", "", false, "c++26");
}

TEST(attributes) {
    like_gpp("attributes", R"cpp(#include <iostream>
#include <string>
#include <utility>
#include <vector>

struct [[nodiscard]] Result {
    int value;
};

[[nodiscard]] int twice(int x) { return 2 * x; }
[[nodiscard("check the result")]] Result make(int v) { return {v}; }
[[deprecated("use twice")]] int old_twice(int x) { return x + x; }

enum class Color { Red, Green [[maybe_unused]], Blue };

class [[deprecated]] Legacy;

int classify(int n) {
    switch (n) {
        case 0:
            return 0;
        case 1:
            [[fallthrough]];
        case 2:
            return 12;
        default:
            break;
    }
    if (n > 100) [[unlikely]] {
        return -1;
    } else [[likely]] {
        return n;
    }
}

int clamp_positive(int x) {
    [[assume(x >= 0)]];
    return x;
}

void log([[maybe_unused]] const std::string& tag, int v) { std::cout << v << "\n"; }

int main() {
    [[maybe_unused]] int unused = twice(2);
    std::vector<int> v{1, 2, 3};
    std::cout << twice(v[1]) << " " << make(4).value << " " << classify(1) << " " << classify(500) << "\n";
    log("t", clamp_positive(7));
    auto f = [] [[nodiscard]] (int a) { return a + 1; };
    std::cout << f(1) << " " << static_cast<int>(Color::Blue) << "\n";
    for ([[maybe_unused]] int i : v) {
    }
    [[maybe_unused]] auto [a, b] = std::pair(1, 2);
}
)cpp", "", false, "c++26");
}

TEST(optional_as_range_and_string_plus_view) {
    like_gpp("optional_as_range_and_string_plus_view", R"cpp(#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <algorithm>

std::optional<int> parse(std::string_view s) {
    if (s.empty() || s[0] < '0' || s[0] > '9') return std::nullopt;
    return s[0] - '0';
}

int main() {
    std::optional<int> some = 4, none;
    for (int x : some) std::cout << "some " << x << "\n";
    for (int x : none) std::cout << "none " << x << "\n";
    for (int& x : some) x *= 10;
    std::cout << *some << " " << (some.end() - some.begin()) << (none.end() - none.begin()) << "\n";
    std::vector<int> found;
    for (std::string_view s : {"7", "x", "3"})
        for (int v : parse(s)) found.push_back(v);
    for (int v : found) std::cout << v;
    std::cout << "\n";
    std::optional<std::string> name = "ada";
    for (const auto& n : name) std::cout << n.size() << "\n";
    std::string s = "abc";
    std::string_view sv = "def";
    std::string t = s + sv;
    std::string u = sv + s;
    std::cout << t << " " << u << " " << (s + sv + s).size() << "\n";
}
)cpp", "", false, "c++26");
}

TEST(saturation_arithmetic_and_views_indices) {
    like_gpp("saturation_arithmetic_and_views_indices", R"cpp(#include <cstdint>
#include <iostream>
#include <limits>
#include <numeric>
#include <ranges>
#include <vector>

int main() {
    constexpr int imax = std::numeric_limits<int>::max();
    constexpr int imin = std::numeric_limits<int>::min();
    std::cout << std::add_sat(imax, 1) << " " << std::add_sat(imin, -1) << " " << std::add_sat(2, 3) << "\n";
    std::cout << std::sub_sat(imin, 1) << " " << std::sub_sat(imax, -1) << " " << std::sub_sat(3u, 5u) << "\n";
    std::cout << std::mul_sat(100000, 100000) << " " << std::mul_sat(-100000, 100000) << " "
              << std::mul_sat(-100000, -100000) << " " << std::mul_sat(7, -6) << "\n";
    std::cout << std::div_sat(imin, -1) << " " << std::div_sat(9, 2) << "\n";
    std::cout << +std::saturate_cast<unsigned char>(300) << " " << +std::saturate_cast<unsigned char>(-5) << " "
              << +std::saturate_cast<signed char>(-300) << " " << std::saturate_cast<int>(5000000000LL) << " "
              << std::saturate_cast<unsigned>(-1) << " " << std::saturate_cast<long long>(42u) << "\n";
    unsigned long long big = std::numeric_limits<unsigned long long>::max();
    std::cout << std::add_sat(big, 1ull) << " " << std::saturate_cast<long long>(big) << " "
              << std::mul_sat<short>(300, 300) << " " << std::add_sat<unsigned short>(65000, 1000) << "\n";
    static_assert(std::add_sat(imax, 5) == imax);
    static_assert(std::saturate_cast<unsigned char>(1000) == 255);

    std::vector<std::string> names{"ann", "bo", "cy"};
    for (auto i : std::views::indices(names.size())) std::cout << i << ":" << names[i] << " ";
    std::cout << "\n";
    int sum = 0;
    for (int i : std::views::indices(5)) sum += i;
    std::cout << sum << " " << std::ranges::size(std::views::indices(4)) << "\n";
}
)cpp", "", false, "c++26");
}

TEST(ranges_size_and_distance) {
    like_gpp("ranges_size_and_distance", R"cpp(#include <iostream>
#include <list>
#include <ranges>
#include <vector>

int main() {
    std::vector<int> v{1, 2, 3, 4, 5};
    std::list<int> l{1, 2, 3};
    auto evens = v | std::views::filter([](int x) { return x % 2 == 0; });
    std::cout << std::ranges::size(v) << " " << std::ranges::size(l) << " " << std::ranges::distance(evens) << " "
              << std::ranges::distance(l) << " " << std::ranges::distance(v.begin() + 1, v.end()) << " "
              << std::ranges::distance(l.begin(), l.end()) << " " << std::ranges::size(std::views::iota(3, 10)) << "\n";
}
)cpp");
}

TEST(inplace_vector) {
    like_gpp("inplace_vector", R"cpp(#include <algorithm>
#include <inplace_vector>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string>

struct Tracer {
    int id;
    Tracer(int i) : id(i) { std::cout << "make " << id << "\n"; }
    Tracer(const Tracer& o) : id(o.id) { std::cout << "copy " << id << "\n"; }
    Tracer(Tracer&& o) noexcept : id(o.id) { std::cout << "move " << id << "\n"; }
    Tracer& operator=(const Tracer& o) {
        id = o.id;
        std::cout << "assign " << id << "\n";
        return *this;
    }
    Tracer& operator=(Tracer&& o) noexcept {
        id = o.id;
        std::cout << "move-assign " << id << "\n";
        return *this;
    }
    ~Tracer() { std::cout << "drop " << id << "\n"; }
};

template <typename V>
void show(const V& v) {
    std::cout << "[";
    for (const auto& x : v) std::cout << " " << x;
    std::cout << " ] size " << v.size() << "\n";
}

int main() {
    std::inplace_vector<int, 5> v{3, 1, 2};
    show(v);
    v.push_back(9);
    v.emplace_back(7);
    show(v);
    std::cout << "capacity " << v.capacity() << " " << decltype(v)::max_size() << "\n";
    try {
        v.push_back(4);
    } catch (const std::bad_alloc& e) {
        std::cout << "full: " << e.what() << "\n";
    }
    std::cout << (v.try_push_back(4) == nullptr) << "\n";
    try {
        std::cout << v.at(7) << "\n";
    } catch (const std::out_of_range& e) {
        std::cout << e.what() << "\n";
    }
    std::sort(v.begin(), v.end());
    show(v);
    v.erase(v.begin() + 1);
    v.insert(v.begin(), 0);
    show(v);
    v.erase(v.begin() + 1, v.begin() + 3);
    show(v);
    std::erase_if(v, [](int x) { return x > 8; });
    show(v);
    v.resize(4, 5);
    show(v);
    v.resize(2);
    show(v);
    auto w = v;
    std::cout << (w == v) << (w < v) << "\n";
    w.insert(w.end(), {6, 6});
    show(w);
    w.pop_back();
    std::cout << w.front() << w.back() << w[1] << " " << w.empty() << "\n";
    w.clear();
    std::cout << w.empty() << "\n";

    std::inplace_vector<std::string, 3> names;
    names.emplace_back(3, 'x');
    names.push_back("bo");
    if (auto* p = names.try_emplace_back("cy")) *p += "!";
    if (names.try_emplace_back("dee") == nullptr) std::cout << "no room for dee\n";
    show(names);

    std::cout << "--- tracers\n";
    {
        std::inplace_vector<Tracer, 4> t;
        t.emplace_back(1);
        t.push_back(Tracer(2));
        Tracer three(3);
        t.push_back(three);
        std::cout << "copy all\n";
        auto u = t;
        std::cout << "assign 1 element\n";
        std::inplace_vector<Tracer, 4> one;
        one.emplace_back(8);
        u = one;
        std::cout << "pop\n";
        t.pop_back();
        std::cout << "end\n";
    }
}
)cpp", "", false, "c++26");
}

TEST(function_ref_copyable_and_move_only_function) {
    like_gpp("function_ref_copyable_and_move_only_function", R"cpp(#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

int twice(int x) { return 2 * x; }

int apply_all(const std::vector<int>& v, std::function_ref<int(int)> f) {
    int sum = 0;
    for (int x : v) sum += f(x);
    return sum;
}

struct Counter {
    int calls = 0;
    int operator()(int x) {
        ++calls;
        return x + 100;
    }
};

void each(std::function_ref<void(const std::string&)> visit) {
    for (const char* s : {"a", "bb", "ccc"}) visit(s);
}

int main() {
    std::vector<int> v{1, 2, 3};
    int k = 10;
    auto add_k = [&k](int x) { return x + k; };
    std::cout << apply_all(v, add_k) << " " << apply_all(v, twice) << " "
              << apply_all(v, [](int x) { return x * x; }) << "\n";
    Counter c;
    std::cout << apply_all(v, c) << " calls " << c.calls << "\n";  // refers to `c`: its count changes
    k = 20;
    std::function_ref<int(int)> r = add_k;
    std::cout << r(1) << "\n";
    std::size_t total = 0;
    each([&total](const std::string& s) { total += s.size(); });
    std::cout << total << "\n";

    std::copyable_function<int(int)> cf = [k](int x) { return x * k; };
    auto cf2 = cf;
    std::cout << cf(2) << " " << cf2(3) << " " << static_cast<bool>(cf) << "\n";
    std::copyable_function<int(int)> empty;
    std::cout << static_cast<bool>(empty) << "\n";
    empty = std::move(cf2);
    std::cout << empty(1) << " " << static_cast<bool>(cf2) << "\n";
    std::vector<std::copyable_function<std::string(const std::string&)>> steps;
    steps.push_back([](const std::string& s) { return s + "!"; });
    steps.push_back([](const std::string& s) { return "<" + s + ">"; });
    std::string text = "hi";
    for (auto& step : steps) text = step(text);
    std::cout << text << "\n";

    auto owned = std::make_unique<int>(41);
    std::move_only_function<int()> mo = [p = std::move(owned)]() { return *p + 1; };
    std::cout << mo() << " " << (owned == nullptr) << "\n";
    std::move_only_function<int()> mo2 = std::move(mo);
    std::cout << mo2() << " " << static_cast<bool>(mo) << "\n";
    mo2 = nullptr;
    std::cout << static_cast<bool>(mo2) << "\n";
}
)cpp", "", false, "c++26");
}

TEST(reflection_basics) {
    like_gpp("reflection_basics", R"cpp(#include <meta>
#include <iostream>
struct P { int x; double y; };
enum class Color { red, green, blue };
template <typename E>
constexpr std::string_view name_of(E e) {
    template for (constexpr auto m : std::define_static_array(std::meta::enumerators_of(^^E)))
        if (e == [:m:]) return std::meta::identifier_of(m);
    return "?";
}
int main() {
    std::cout << std::meta::identifier_of(^^P) << "\n";
    std::cout << name_of(Color::green) << "\n";
    P p{1, 2.5};
    template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^P, std::meta::access_context::unchecked())))
        std::cout << std::meta::identifier_of(m) << "=" << p.[:m:] << "\n";
}
)cpp", "", false, "c++26 -freflection");
}

TEST(reflection_enums_struct_printing_and_template_for) {
    like_gpp("reflection_enums_struct_printing_and_template_for", R"cpp(#include <iostream>
#include <meta>
#include <string>
#include <tuple>

enum class Level { low, medium = 10, high };

template <typename E>
    requires std::is_enum_v<E>
std::string to_string(E value) {
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^E))) {
        if (value == [:e:]) return std::string(std::meta::identifier_of(e));
    }
    return "<unnamed>";
}

template <typename E>
bool from_string(std::string_view s, E& out) {
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^E))) {
        if (s == std::meta::identifier_of(e)) {
            out = [:e:];
            return true;
        }
    }
    return false;
}

struct Point {
    int x;
    int y;
};

struct Employee {
    std::string name;
    int id;
    double salary;
    Point office;
};

template <typename T>
void print(const T& obj, int depth = 0) {
    constexpr auto ctx = std::meta::access_context::unchecked();
    std::cout << std::meta::identifier_of(^^T) << " {";
    bool first = true;
    template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
        if (!first) std::cout << ",";
        first = false;
        std::cout << " " << std::meta::identifier_of(m) << ": ";
        if constexpr (std::meta::is_class_type(std::meta::type_of(m)) &&
                      std::meta::type_of(m) != ^^std::string)
            print(obj.[:m:], depth + 1);
        else
            std::cout << obj.[:m:];
    }
    std::cout << " }";
    if (depth == 0) std::cout << "\n";
}

template <typename T>
constexpr std::size_t member_count() {
    return std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()).size();
}

consteval bool has_member(std::meta::info type, std::string_view name) {
    template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^Employee, std::meta::access_context::unchecked())))
        if (std::meta::identifier_of(m) == name) return true;
    return false;
}

struct Shape {
    double w = 2, h = 3;
    double area() const { return w * h; }
};

int main() {
    std::cout << to_string(Level::medium) << " " << to_string(Level::high) << " " << to_string(Level(4)) << "\n";
    Level l = Level::low;
    std::cout << from_string("high", l) << " " << static_cast<int>(l) << " " << from_string("huge", l) << "\n";

    Employee e{"Ann", 7, 5000.5, {3, 4}};
    print(e);
    print(Point{1, 2});
    std::cout << member_count<Employee>() << member_count<Point>() << "\n";
    static_assert(member_count<Point>() == 2);
    static_assert(std::meta::is_enum_type(^^Level) && std::meta::is_scoped_enum_type(^^Level));

    Shape s;
    constexpr auto area = ^^Shape::area;
    std::cout << s.[:area:]() << " " << std::meta::identifier_of(area) << "\n";
    s.[:^^Shape::w:] = 5;
    std::cout << s.area() << "\n";

    typename [:std::meta::type_of(^^Employee::salary):] pay = 1.5;
    std::cout << pay * 2 << "\n";

    std::tuple<int, std::string, double> t{1, "two", 3.5};
    template for (auto v : t) std::cout << v << " ";
    std::cout << "\n";
    Point p{8, 9};
    template for (auto v : p) std::cout << v << ";";
    std::cout << "\n";
    int sum = 0;
    template for (constexpr int k : {1, 2, 3, 4, 5}) {
        if (k == 2) continue;
        if (k == 5) break;
        sum += k;
    }
    std::cout << sum << "\n";
}
)cpp", "", false, "c++26 -freflection");
}

TEST(reflection_consteval_helpers) {
    like_gpp("reflection_consteval_helpers", R"cpp(#include <iostream>
#include <meta>
#include <string>

struct Config {
    int width = 640;
    int height = 480;
    bool fullscreen = false;
    std::string title = "demo";
};

consteval bool has_member(std::meta::info type, std::string_view name) {
    for (auto m : std::meta::nonstatic_data_members_of(type, std::meta::access_context::unchecked()))
        if (std::meta::identifier_of(m) == name) return true;
    return false;
}

consteval std::meta::info member_named(std::meta::info type, std::string_view name) {
    for (auto m : std::meta::nonstatic_data_members_of(type, std::meta::access_context::unchecked()))
        if (std::meta::identifier_of(m) == name) return m;
    return ^^void;
}

consteval std::size_t count_ints(std::meta::info type) {
    std::size_t n = 0;
    for (auto m : std::meta::nonstatic_data_members_of(type, std::meta::access_context::unchecked()))
        if (std::meta::type_of(m) == ^^int) ++n;
    return n;
}

template <typename T>
void set_int(T& obj, std::string_view name, int value) {
    template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()))) {
        if constexpr (std::meta::type_of(m) == ^^int) {
            if (std::meta::identifier_of(m) == name) obj.[:m:] = value;
        }
    }
}

int main() {
    static_assert(has_member(^^Config, "width"));
    static_assert(!has_member(^^Config, "depth"));
    Config c;
    c.[:member_named(^^Config, "height"):] = 1080;
    std::cout << c.height << " " << count_ints(^^Config) << "\n";
    set_int(c, "width", 1920);
    std::cout << c.width << "x" << c.height << " " << c.title << "\n";
    constexpr auto t = member_named(^^Config, "title");
    std::cout << std::meta::display_string_of(t) << " " << std::meta::is_public(t) << "\n";
}
)cpp", "", false, "c++26 -freflection");
}

TEST(reflection_namespaces_bases_and_splices) {
    like_gpp("reflection_namespaces_bases_and_splices", R"cpp(#include <iostream>
#include <meta>

namespace shop {
int stock = 12;
int twice(int x) { return 2 * x; }
struct Item {
    static int created;
    int price = 3;
};
int Item::created = 5;
}  // namespace shop

struct Named {
    const char* name = "base";
};
struct Sized {
    int size = 4;
};
struct Box : Named, Sized {
    int depth = 9;
};

template <typename T>
void dump_bases(const T& obj) {
    template for (constexpr auto b : std::define_static_array(std::meta::bases_of(^^T, std::meta::access_context::unchecked()))) {
        using B = typename [:std::meta::type_of(b):];
        const B& part = obj;
        std::cout << std::meta::identifier_of(std::meta::type_of(b)) << ":";
        template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^B, std::meta::access_context::unchecked())))
            std::cout << " " << std::meta::identifier_of(m) << "=" << part.[:m:];
        std::cout << "\n";
    }
}

int main() {
    std::cout << [:^^shop::stock:] << " " << [:^^shop::twice:](21) << " " << [:^^shop::Item::created:] << "\n";
    [:^^shop::stock:] += 1;
    std::cout << shop::stock << " " << std::meta::identifier_of(^^shop) << " " << std::meta::is_namespace(^^shop) << "\n";
    std::cout << std::meta::identifier_of(std::meta::parent_of(^^shop::Item)) << " "
              << std::meta::is_static_member(^^shop::Item::created) << std::meta::is_variable(^^shop::stock)
              << std::meta::is_function(^^shop::twice) << "\n";
    int local = 7;
    constexpr auto rl = ^^local;
    [:rl:] = 70;
    std::cout << local << " " << std::meta::identifier_of(rl) << "\n";
    Box b;
    dump_bases(b);
    constexpr auto nb = std::meta::bases_of(^^Box, std::meta::access_context::current()).size();
    std::cout << nb << " "
              << std::meta::is_same_type(std::meta::type_of(^^Box::depth), ^^int) << std::meta::is_same_type(^^int, ^^const int) << std::meta::display_string_of(^^const int) << "\n";
}
)cpp", "", false, "c++26 -freflection");
}

TEST(contracts) {
    like_gpp("contracts", R"cpp(#include <iostream>
#include <string>
#include <vector>

int isqrt(const int x) pre(x >= 0) post(r: r * r <= x && (r + 1) * (r + 1) > x) {
    int r = 0;
    while ((r + 1) * (r + 1) <= x) ++r;
    return r;
}

struct Stack {
    std::vector<int> items;
    void push(int v) post(!items.empty()) { items.push_back(v); }
    int pop() pre(!items.empty()) post(r: r >= 0) {
        int v = items.back();
        items.pop_back();
        return v;
    }
    const int& top() const pre(!items.empty()) post(r: r == items.back()) { return items.back(); }
    std::size_t size() const { return items.size(); }
};

struct Account {
    int balance = 0;
    void deposit(int amount) pre(amount > 0);
    int withdraw(const int amount) pre(amount <= balance) post(r: r == amount);
};
void Account::deposit(int amount) { balance += amount; }
int Account::withdraw(const int amount) {
    balance -= amount;
    return amount;
}

int twice(int v) pre(v < 1000);
int twice(int v) { return 2 * v; }

struct Range {
    int lo, hi;
    Range(int a, int b) pre(a <= b) : lo(a), hi(b) { std::cout << "Range " << lo << ".." << hi << "\n"; }
    int width() const post(r: r >= 0) { return hi - lo; }
};

std::string greet(const std::string& name) pre(!name.empty()) post(r: r.size() > name.size()) {
    return "Hello, " + name;
}

template <typename T>
T clamp_to(T v, const T lo, const T hi) pre(lo <= hi) post(r: lo <= r && r <= hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void count_down(int n) pre(n >= 0) {
    while (n > 0) {
        contract_assert(n > 0);
        std::cout << n-- << " ";
        if (n == 1) {
            std::cout << "(early) ";
            return;
        }
    }
    std::cout << "\n";
}

constexpr int half(int v) {
    contract_assert(v % 2 == 0);
    return v / 2;
}

int main() {
    std::cout << isqrt(17) << " " << isqrt(0) << " " << isqrt(100) << "\n";
    Stack s;
    s.push(3);
    s.push(5);
    std::cout << s.top() << " " << s.pop() << " " << s.size() << "\n";
    Range r(2, 9);
    std::cout << r.width() << "\n";
    std::cout << greet("Ann") << "\n";
    std::cout << clamp_to(15, 0, 10) << clamp_to(-3, 0, 10) << clamp_to(4.5, 0.0, 10.0) << "\n";
    Account acc;
    acc.deposit(50);
    std::cout << acc.withdraw(20) << " " << acc.balance << " " << twice(21) << "\n";
    count_down(4);
    std::cout << "\n";
    static_assert(half(8) == 4);
    std::cout << half(10) << "\n";
}
)cpp", "", false, "c++26 -fcontracts");
}

TEST(contract_violation_reports_like_gpp) {
    std::string src = R"(#include <iostream>
struct Account {
    int balance = 0;
    void withdraw(int amount) pre(amount > 0) pre(amount <= balance) post(balance >= 0) { balance -= amount; }
};
int main() {
    Account a{10};
    a.withdraw(3);
    std::cout << a.balance << "\n";
    a.withdraw(20);
    std::cout << "after\n";
})";
    auto run_with = [&](int semantic) {
        cpp2c::CompileOptions opts;
        opts.file_name = "account.cpp";
        opts.contract_semantic = semantic;
        fs::path d = work_dir("contract-violation");
        write_file(d / "prog.c", cpp2c::compile(src, opts));
        RunResult build = run(quote(cc()) + " -std=c11 -Wall -Wextra -Werror -o " + quote((d / "prog").string()) +
                              " " + quote((d / "prog.c").string()) + " -lm 2>&1");
        CHECK_EQ(build.out, std::string(""));
        return run("(" + quote((d / "prog").string()) + ") 2>&1");
    };
    RunResult enforce = run_with(2);
    CHECK(enforce.code != 0);  // abort
    CHECK_EQ(enforce.out, std::string("7\n"
                                      "contract violation in function void Account::withdraw(int) at account.cpp:4: "
                                      "amount <= balance\n"
                                      "[assertion_kind: pre, semantic: enforce, mode: predicate_false, terminating: yes]\n"
                                      "terminate called without an active exception\n"));
    RunResult observe = run_with(1);
    CHECK_EQ(observe.code, 0);
    CHECK_EQ(observe.out, std::string("7\n"
                                      "contract violation in function void Account::withdraw(int) at account.cpp:4: "
                                      "amount <= balance\n"
                                      "[assertion_kind: pre, semantic: observe, mode: predicate_false, terminating: no]\n"
                                      "contract violation in function void Account::withdraw(int) at account.cpp:4: "
                                      "balance >= 0\n"
                                      "[assertion_kind: post, semantic: observe, mode: predicate_false, terminating: no]\n"
                                      "after\n"));
    RunResult ignore = run_with(0);
    CHECK_EQ(ignore.code, 0);
    CHECK_EQ(ignore.out, std::string("7\nafter\n"));
}

TEST(embed) {  // C++26 `#embed`: the bytes of a file as a list of numbers
    like_gpp_files("embed", {{"main.cpp", R"cpp(#include <iostream>
#include <string>
#include <vector>

constexpr unsigned char hello[] = {
#embed "hello.txt"
};
const unsigned char bytes[] = {
#embed "bytes.bin" prefix(9, ) suffix(, 10)
};
const char text[] = {
#embed "hello.txt" limit(2) suffix(, 0)
};
const int empty[] = {
#embed "empty.bin" if_empty(42)
};
#if __has_embed("hello.txt") == 1 && __has_embed("empty.bin") == 2 && __has_embed("nothing.bin") == 0
const bool has = true;
#else
const bool has = false;
#endif
#define FILE_NAME "hello.txt"
int main() {
    static_assert(sizeof(hello) == 4);
    std::cout << sizeof(hello) << " " << hello[0] << hello[1] << hello[2] << " " << int(hello[3]) << "\n";
    for (unsigned char b : bytes) std::cout << int(b) << " ";
    std::cout << "\n" << text << " " << empty[0] << " " << has << "\n";
    std::vector<int> v{
#embed FILE_NAME
    };
    int sum = 0;
    for (int x : v) sum += x;
    std::cout << v.size() << " " << sum << "\n";
    std::string s(reinterpret_cast<const char*>(hello), sizeof(hello));
    std::cout << s;
}
)cpp"},
                             {"hello.txt", "Hi!\n"},
                             {"empty.bin", ""},
                             {"bytes.bin", std::string("\x00\x01\xff\x7f\x80", 5)}});
}

TEST(global_arrays_of_numbers) {
    like_gpp("global_arrays_of_numbers", R"cpp(#include <iostream>
#include <string_view>

const int primes[] = {2, 3, 5, 7, 11};
int counters[4] = {1, 2};
double weights[3] = {0.5, 1.5};
const char greeting[] = "hello";
char buffer[8] = "abc";
namespace cfg {
constexpr unsigned short ports[] = {80, 443, 8080};
long big[2] = {-1, 1L << 40};
}  // namespace cfg
constexpr int sum_primes() {
    int s = 0;
    for (int p : primes) s += p;
    return s;
}

int main() {
    std::cout << sizeof(primes) / sizeof(primes[0]) << " " << primes[4] << "\n";
    counters[3] = 9;
    for (int c : counters) std::cout << c << " ";
    std::cout << "\n" << weights[1] + weights[2] << " " << greeting << " " << sizeof(greeting) << "\n";
    buffer[3] = 'd';
    std::cout << buffer << " " << std::string_view(greeting).size() << "\n";
    for (auto p : cfg::ports) std::cout << p << ",";
    std::cout << " " << cfg::big[0] << " " << cfg::big[1] << "\n";
    std::cout << sum_primes() << "\n";
}
)cpp");
}

TEST(views_filter) {
    like_gpp("views_filter",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <vector>

                   std::generator<int> naturals() {
                       for (int i = 1;; ++i) co_yield i;
                   }

                   int main() {
                       std::vector<int> v{5, 2, 8, 1, 9, 4};
                       auto even = [](int x) { return x % 2 == 0; };
                       for (int x : v | std::views::filter(even)) std::cout << x << ' ';
                       std::cout << '\n';
                       for (int& x : v | std::views::filter([](int x) { return x > 4; })) x *= 10;  // changes
                                                                                                    // v
                       for (int x : v) std::cout << x << ' ';
                       std::cout << '\n';
                       for (int x : std::views::filter(v, even)) std::cout << x << ' ';
                       std::cout << '\n';
                       for (int x : std::views::iota(1, 30) | std::views::filter([](int x) { return x % 7 == 0; }))
                           std::cout << x << ' ';
                       std::cout << '\n';
                       auto threes = std::views::iota(1, 100) |
                                     std::views::filter([](int x) { return x % 3 == 0; }) |
                                     std::views::filter([](int x) { return x % 5 == 0; });
                       for (int x : threes) std::cout << x << ' ';
                       std::cout << '\n';
                       size_t limit = 3;
                       std::list<std::string> words{"a", "abcd", "xyz", "hello", "hi"};
                       for (const std::string& w : words | std::views::filter([limit](const std::string& s) {
                                                       return s.size() >= limit;
                                                   }))
                           std::cout << w << ' ';
                       std::cout << '\n';
                       std::map<std::string, int> ages{{"ann", 31}, {"bob", 17}, {"cy", 45}};
                       for (const auto& [name, age] : ages | std::views::filter([](const auto& p) { return p.second >= 18; }))
                           std::cout << name << '=' << age << ' ';
                       std::cout << '\n';
                       for (int x : naturals() | std::views::filter([](int x) { return x % 4 == 0; })) {
                           if (x > 20) break;
                           std::cout << x << ' ';
                       }
                       std::cout << '\n';
                       for (int x : std::vector<int>{1, 2, 3, 4} | std::views::filter(even)) std::cout << x;
                       std::cout << '\n';
                       const std::vector<int> cv{10, 11, 12};
                       for (int x : cv | std::views::filter(even)) std::cout << x << ' ';
                       auto none = v | std::views::filter([](int x) { return x < 0; });
                       std::cout << none.empty() << (v | std::views::filter(even)).empty() << '\n';
                       std::println("{}", std::views::iota(1, 11) | std::views::filter(even));
                       auto evens = v | std::views::filter(even);
                       auto it = evens.begin();
                       std::cout << *it << ' ';
                       ++it;
                       std::cout << *it << (it == evens.end()) << '\n';
                   }
             )cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_transform) {
    like_gpp("views_transform",
             R"cpp(#include <generator>
#include <iostream>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> naturals() {
    for (int i = 1;; ++i) co_yield i;
}

struct Person {
    std::string name;
    int age;
};

int main() {
    std::vector<int> v{1, 2, 3, 4, 5};
    for (int x : v | std::views::transform([](int x) { return x * x; })) std::cout << x << ' ';
    std::cout << '\n';
    for (const auto& s : std::views::transform(v, [](int x) { return std::to_string(x) + "!"; }))
        std::cout << s << ' ';
    std::cout << '\n';
    int offset = 100;
    auto shifted = std::views::iota(0, 4) | std::views::transform([offset](int x) { return x + offset; });
    for (int x : shifted) std::cout << x << ' ';
    std::cout << '\n';
    auto even_squares = v | std::views::filter([](int x) { return x % 2 == 0; }) |
                        std::views::transform([](int x) { return x * x; });
    for (int x : even_squares) std::cout << x << ' ';
    std::cout << '\n';
    auto odd_after = v | std::views::transform([](int x) { return x * 3; }) |
                     std::views::filter([](int x) { return x % 2 == 1; });
    for (int x : odd_after) std::cout << x << ' ';
    std::cout << '\n';
    std::vector<Person> people{{"Ann", 31}, {"Bob", 17}};
    for (const std::string& n : people | std::views::transform([](const Person& p) { return p.name; }))
        std::cout << n << ' ';
    std::cout << '\n';
    std::map<std::string, int> m{{"a", 1}, {"b", 2}};
    for (int x : m | std::views::transform([](const auto& kv) { return kv.second * 10; })) std::cout << x;
    std::cout << '\n';
    for (double d : naturals() | std::views::transform([](int x) { return x / 2.0; })) {
        if (d > 3) break;
        std::cout << d << ' ';
    }
    std::cout << '\n';
    std::println("{}", std::views::iota(1, 5) | std::views::transform([](int x) { return x * 1.5; }));
    std::println("{}", std::vector<int>{3, 4} | std::views::transform([](int x) { return std::string(x, '*'); }));
    auto t = v | std::views::transform([](int x) { return -x; });
    auto it = t.begin();
    ++it;
    std::cout << *it << t.empty() << '\n';
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(partial_specializations_with_class_aliases) {
    like_gpp("partial_specializations_with_class_aliases",
             R"cpp(#include <iostream>
#include <type_traits>

namespace ns {
template <typename V, typename P>
class FV;
template <typename V, typename F>
class TV;
struct FS {};
struct TS {};
template <typename R>
struct K {
    using type = int;
};
template <typename V, typename P>
struct K<FV<V, P>> {
    using type = FS;  // an alias of a class: the specialization's own
};
template <typename V, typename F>
struct K<TV<V, F>> {
    using type = TS;
};
template <typename V, typename P>
class FV {};
template <typename V, typename F>
class TV {};
}  // namespace ns

int main() {
    std::cout << std::is_same_v<ns::K<ns::FV<int, int>>::type, ns::FS>
              << std::is_same_v<ns::K<ns::TV<int, int>>::type, ns::TS>
              << std::is_same_v<ns::K<double>::type, int> << '\n';
}
)cpp");
}

TEST(views_take) {
    like_gpp("views_take",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> naturals() {
    for (int i = 1;; ++i) co_yield i;
}

int main() {
    std::vector<int> v{5, 2, 8, 1, 9, 4};
    for (int x : v | std::views::take(3)) std::cout << x << ' ';
    std::cout << '\n';
    for (int& x : v | std::views::take(2)) x = 0;  // changes v
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::take(v, 100)) std::cout << x;  // fewer than 100
    std::cout << '\n';
    for (int x : std::views::iota(1) | std::views::take(5)) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : naturals() | std::views::take(4)) std::cout << x << ' ';
    std::cout << '\n';
    auto even = [](int x) { return x % 2 == 0; };
    auto sq = [](int x) { return x * x; };
    for (int x : std::views::iota(1) | std::views::filter(even) | std::views::transform(sq) | std::views::take(4))
        std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::iota(1, 100) | std::views::take(10) | std::views::filter(even)) std::cout << x << ' ';
    std::cout << '\n';
    std::list<std::string> words{"alpha", "beta", "gamma"};
    for (const std::string& w : words | std::views::take(2)) std::cout << w << ' ';
    std::cout << '\n';
    auto t = v | std::views::take(4);
    std::cout << t.size() << (v | std::views::take(0)).empty() << std::views::take(v, 10).size()
              << (std::vector<int>{} | std::views::take(3)).empty() << '\n';
    std::println("{}", std::views::iota(10) | std::views::take(3));
    std::println("{}", naturals() | std::views::transform(sq) | std::views::take(5));
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(function_template_with_too_few_arguments_does_not_fit) {
    like_gpp("function_template_with_too_few_arguments_does_not_fit",
             R"cpp(#include <iostream>
#include <vector>

template <typename R>
struct Wrap {
    typename R::value_type first;  // only for ranges: `Wrap<int>` cannot be instantiated
};

template <typename R>
Wrap<R> pick(const R& r, long n) {
    return Wrap<R>{r[n]};
}
int pick(long n) { return static_cast<int>(n) * 2; }  // `pick(3)`: the template does not fit

template <typename T>
int scale(T x, int factor = 10) {
    return static_cast<int>(x) * factor;
}

int main() {
    std::vector<int> v{4, 5, 6};
    std::cout << pick(3) << ' ' << pick(v, 1).first << ' ' << scale(2) << ' ' << scale(2.5, 2) << '\n';
}
)cpp");
}

TEST(views_drop) {
    like_gpp("views_drop",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> naturals() {
    for (int i = 1;; ++i) co_yield i;
}

int main() {
    std::vector<int> v{5, 2, 8, 1, 9, 4};
    for (int x : v | std::views::drop(2)) std::cout << x << ' ';
    std::cout << '\n';
    for (int& x : v | std::views::drop(4)) x = 0;  // changes v
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::drop(v, 100)) std::cout << x;  // nothing
    std::cout << "|\n";
    for (int x : std::views::iota(1, 10) | std::views::drop(6)) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::iota(1) | std::views::drop(3) | std::views::take(4)) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : naturals() | std::views::drop(5) | std::views::take(3)) std::cout << x << ' ';
    std::cout << '\n';
    auto even = [](int x) { return x % 2 == 0; };
    auto sq = [](int x) { return x * x; };
    for (int x : std::views::iota(1, 20) | std::views::filter(even) | std::views::drop(2) | std::views::transform(sq))
        std::cout << x << ' ';
    std::cout << '\n';
    // pages of 3: drop then take
    for (int page = 0; page < 3; ++page) {
        std::print("page {}:", page);
        for (int x : std::views::iota(1, 9) | std::views::drop(page * 3) | std::views::take(3)) std::print(" {}", x);
        std::println("");
    }
    std::list<std::string> words{"alpha", "beta", "gamma"};
    for (const std::string& w : words | std::views::drop(1)) std::cout << w << ' ';
    std::map<std::string, int> m{{"a", 1}, {"b", 2}, {"c", 3}};
    for (const auto& [k, n] : m | std::views::drop(1)) std::cout << k << n;
    std::cout << '\n';
    auto d = v | std::views::drop(4);
    std::cout << d.size() << d.empty() << (v | std::views::drop(6)).empty() << std::views::drop(v, 0).size()
              << (std::vector<int>{1, 2} | std::views::drop(1)).size() << '\n';
    std::println("{}", std::views::iota(1, 6) | std::views::drop(2));
    std::println("{}", std::vector<std::string>{"x", "y", "z"} | std::views::drop(1));
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_reverse) {
    like_gpp("views_reverse",
             R"cpp(#include <iostream>
#include <list>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <vector>

int main() {
    std::vector<int> v{5, 2, 8, 1, 9, 4};
    for (int x : v | std::views::reverse) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::reverse(v)) std::cout << x;
    std::cout << '\n';
    int k = 0;
    for (int& x : v | std::views::reverse) x += 10 * k++;  // changes v
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
    std::list<std::string> words{"alpha", "beta", "gamma"};
    for (const std::string& w : words | std::views::reverse) std::cout << w << ' ';
    std::map<std::string, int> m{{"a", 1}, {"b", 2}, {"c", 3}};
    for (const auto& [key, n] : m | std::views::reverse) std::cout << key << n;
    std::cout << '\n';
    for (int x : std::views::iota(1, 6) | std::views::reverse) std::cout << x;
    std::cout << '\n';
    auto even = [](int x) { return x % 2 == 0; };
    auto sq = [](int x) { return x * x; };
    for (int x : std::views::iota(1, 11) | std::views::filter(even) | std::views::reverse) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::iota(1, 11) | std::views::reverse | std::views::filter(even) | std::views::transform(sq))
        std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::iota(1) | std::views::take(4) | std::views::reverse) std::cout << x;  // endless, taken
    std::cout << '\n';
    for (int x : v | std::views::drop(2) | std::views::reverse | std::views::take(2)) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : v | std::views::transform(sq) | std::views::reverse) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::vector<int>{1, 2, 3} | std::views::reverse) std::cout << x;
    const std::vector<int> cv{7, 8};
    for (int x : cv | std::views::reverse) std::cout << x;
    std::cout << '\n';
    auto r = v | std::views::reverse;
    std::cout << r.size() << r.empty() << (std::vector<int>{} | std::views::reverse).empty() << *r.begin() << '\n';
    std::println("{}", std::views::iota(1, 5) | std::views::reverse);
    std::println("{}", std::string("hello") | std::views::reverse);
    std::string word = "stressed";
    for (char c : word | std::views::reverse) std::cout << c;
    for (char c : word | std::views::filter([](char c) { return c != 's'; })) std::cout << c;
    std::cout << '\n';
}
)cpp");
}

TEST(objects_of_namespaces_called_and_void_deduced) {
    like_gpp("objects_of_namespaces_called_and_void_deduced",
             R"cpp(#include <iostream>
#include <string>
#include <vector>

namespace text {
template <typename D>
struct Shout {
    std::string operator()(const std::string& s) const { return s + "!"; }
    template <typename R>
    unsigned long operator()(const R& r, int times) const {
        return r.size() * times;
    }
};
inline constexpr Shout<void> shout{};  // an object with `operator()`, called like a function

struct Twice {
    int operator()(int x) const { return 2 * x; }
};
Twice twice;
}  // namespace text

template <typename R, typename D>
std::string operator|(const R& r, const text::Shout<D>& s) {  // `D` is deduced as `void`
    return s(r);
}

template <typename T>
struct Box {};
template <typename T>
int kind(Box<T>) {
    return 1;
}
template <typename T>
int kind(T*) {
    return 2;
}

int main() {
    std::vector<int> v{1, 2, 3};
    std::cout << text::shout("hi") << ' ' << text::shout(v, 2) << ' ' << text::twice(21) << '\n';
    using namespace text;
    std::cout << shout("there") << ' ' << (std::string("pipe") | text::shout) << '\n';
    int x = 0;
    void* p = &x;
    std::cout << kind(Box<void>{}) << kind(Box<int>{}) << kind(p) << '\n';
}
)cpp");
}

TEST(views_enumerate) {
    like_gpp("views_enumerate",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<char> letters() {
    for (char c = 'a';; ++c) co_yield c;
}

int main() {
    std::vector<int> v{5, 2, 8};
    for (auto [i, x] : v | std::views::enumerate) std::cout << i << ':' << x << ' ';
    std::cout << '\n';
    for (auto [i, x] : v | std::views::enumerate) x *= static_cast<int>(i + 1);  // changes v
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
    std::list<std::string> words{"alpha", "beta", "gamma"};
    for (const auto& [i, w] : std::views::enumerate(words)) std::cout << i << w << ' ';
    std::cout << '\n';
    std::map<std::string, int> m{{"x", 1}, {"y", 2}};
    for (const auto& [i, kv] : m | std::views::enumerate) std::cout << i << kv.first << kv.second << ' ';
    std::cout << '\n';
    for (auto [i, n] : std::views::iota(10, 13) | std::views::enumerate) std::cout << i << '=' << n << ' ';
    std::cout << '\n';
    for (auto [i, c] : letters() | std::views::enumerate | std::views::take(3)) std::cout << i << c;
    std::cout << '\n';
    auto even = [](int x) { return x % 2 == 0; };
    for (auto [i, x] : std::views::iota(1, 10) | std::views::filter(even) | std::views::enumerate)
        std::cout << i << '/' << x << ' ';
    std::cout << '\n';
    for (auto [i, x] : v | std::views::enumerate | std::views::reverse) std::cout << i << x << ' ';
    std::cout << '\n';
    for (auto t : std::vector<std::string>{"p", "q"} | std::views::enumerate)
        std::cout << std::get<0>(t) << std::get<1>(t);
    std::cout << '\n';
    std::string word = "hey";
    for (auto [i, c] : word | std::views::enumerate) std::cout << c << i;
    std::cout << '\n';
    auto e = v | std::views::enumerate;
    auto it = e.begin();
    ++it;
    auto [k, val] = *it;
    std::cout << e.size() << e.empty() << k << val << '\n';
    std::println("{}", v | std::views::enumerate);
    std::println("{}", std::vector<std::string>{"a", "b"} | std::views::enumerate);
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_zip) {
    like_gpp("views_zip",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> squares() {
    for (int i = 1;; ++i) co_yield i * i;
}

int main() {
    std::vector<int> a{1, 2, 3, 4};
    std::vector<std::string> b{"one", "two", "three"};
    for (auto [x, s] : std::views::zip(a, b)) std::cout << x << '=' << s << ' ';  // as long as `b`
    std::cout << '\n';
    for (auto [x, s] : std::views::zip(a, b)) {
        x *= 10;  // changes `a`
        s += "!";
    }
    for (int x : a) std::cout << x << ' ';
    for (const auto& s : b) std::cout << s << ' ';
    std::cout << '\n';
    const std::list<char> letters{'p', 'q', 'r', 's'};
    for (const auto& [i, c, x] : std::views::zip(std::views::iota(0), letters, a)) std::cout << i << c << x << ' ';
    std::cout << '\n';
    for (auto [n, sq] : std::views::zip(std::views::iota(1, 4), std::vector<int>{1, 4, 9, 16})) std::cout << n << '^' << sq << ' ';
    std::cout << '\n';
    for (auto [s, x] : std::views::zip(squares(), a)) std::cout << s << ',' << x << ' ';
    std::cout << '\n';
    std::map<std::string, int> m{{"a", 1}, {"b", 2}};
    for (const auto& [kv, x] : std::views::zip(m, a)) std::cout << kv.first << kv.second << x << ' ';
    std::cout << '\n';
    auto even = [](int x) { return x % 20 == 0; };
    for (auto [x, y] : std::views::zip(a | std::views::filter(even), std::views::iota(100))) std::cout << x << y << ' ';
    std::cout << '\n';
    for (auto [x, s] : std::views::zip(a, b) | std::views::reverse) std::cout << x << s << ' ';
    std::cout << '\n';
    for (auto [i, t] : std::views::zip(a, b) | std::views::enumerate) std::cout << i << std::get<1>(t) << ' ';
    std::cout << '\n';
    std::vector<int> c{7, 8};
    int dot = 0;
    for (auto [x, y] : std::views::zip(a, c)) dot += x * y;
    auto z = std::views::zip(a, b);
    std::cout << dot << ' ' << z.size() << z.empty() << std::views::zip(a, std::vector<int>{}).empty() << '\n';
    std::println("{}", std::views::zip(c, std::vector<std::string>{"x", "y"}));
    std::println("{}", std::views::zip(std::views::iota(1, 3), c, std::string("hi")));
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_chunk) {
    like_gpp("views_chunk",
             R"cpp(#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

int main() {
    std::vector<int> v{1, 2, 3, 4, 5, 6, 7};
    for (auto ch : v | std::views::chunk(3)) {
        for (int x : ch) std::cout << x << ' ';
        std::cout << "| ";
    }
    std::cout << '\n';
    for (auto ch : std::views::chunk(v, 2)) {
        int sum = 0;
        for (int& x : ch) {
            sum += x;
            x *= 10;  // changes v
        }
        std::cout << sum << ' ' << ch.size() << ch.front() << ch[0] << ' ';
    }
    std::cout << '\n';
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
    std::list<std::string> words{"a", "b", "c", "d", "e"};
    for (auto ch : words | std::views::chunk(2)) {
        std::string joined;
        for (const std::string& w : ch) joined += w;
        std::cout << joined << ' ';
    }
    std::cout << '\n';
    for (auto row : std::views::iota(1, 13) | std::views::chunk(4)) {
        for (int x : row) std::print("{:3}", x);
        std::println("");
    }
    auto even = [](int x) { return x % 2 == 0; };
    for (auto ch : std::views::iota(1) | std::views::filter(even) | std::views::chunk(2) | std::views::take(3))
        {
        for (int x : ch) std::cout << x;
        std::cout << ' ';
    }
    std::cout << '\n';
    std::string text = "abcdefgh";
    for (auto ch : text | std::views::chunk(3)) {
        for (char& c : ch) c = static_cast<char>(c - 32);  // changes text
        std::cout << ch[0];
    }
    std::cout << ' ' << text;
    std::cout << '\n';
    auto c = v | std::views::chunk(3);
    std::cout << c.size() << c.empty() << (std::vector<int>{} | std::views::chunk(2)).empty()
              << (std::vector<int>{1} | std::views::chunk(5)).size() << '\n';
    std::println("{}", std::views::iota(1, 8) | std::views::chunk(3));
    std::println("{}", std::vector<std::string>{"x", "y", "z"} | std::views::chunk(2));
    for (auto [i, ch] : v | std::views::chunk(4) | std::views::enumerate) std::cout << i << ':' << ch.size() << ' ';
    std::cout << '\n';
}
)cpp");
}

TEST(generator_without_coroutine) {
    like_gpp("generator_without_coroutine",
             R"cpp(#include <generator>
#include <iostream>
#include <memory>

int main() {
    std::unique_ptr<std::generator<int>> g;  // no coroutine in the program, but its destructor
    std::cout << (g == nullptr) << '\n';
}
)cpp");
}

TEST(views_slide) {
    like_gpp("views_slide",
             R"cpp(#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

int main() {
    std::vector<int> v{1, 2, 3, 4, 5};
    for (auto w : v | std::views::slide(3)) {
        for (int x : w) std::cout << x;
        std::cout << ' ';
    }
    std::cout << '\n';
    // moving average and differences of neighbours
    std::vector<double> prices{10, 12, 11, 15, 14, 16};
    for (auto w : prices | std::views::slide(3)) {
        double sum = 0;
        for (double p : w) sum += p;
        std::print("{:.2f} ", sum / 3);
    }
    std::println("");
    for (auto w : std::views::slide(v, 2)) std::cout << w[1] - w[0] << w.size() << ' ';
    std::cout << '\n';
    for (auto w : v | std::views::slide(2)) w[1] += w[0];  // changes v (a running sum)
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
    std::list<std::string> words{"a", "b", "c", "d"};
    for (auto w : words | std::views::slide(2)) {
        auto it = w.begin();
        ++it;
        std::cout << w.front() << *it << ' ';
    }
    std::cout << '\n';
    std::string text = "banana";
    int ana = 0;
    for (auto w : text | std::views::slide(3)) ana += w[0] == 'a' && w[1] == 'n' && w[2] == 'a';
    std::cout << ana << '\n';
    for (auto w : std::views::iota(1) | std::views::slide(3) | std::views::take(3)) std::cout << w.front() << w.size() << ' ';
    std::cout << '\n';
    auto even = [](int x) { return x % 2 == 0; };
    for (auto w : std::views::iota(1, 11) | std::views::filter(even) | std::views::slide(2)) {
        for (int x : w) std::cout << x << ',';
        std::cout << ' ';
    }
    std::cout << '\n';
    for (auto w : v | std::views::slide(4) | std::views::reverse) std::cout << w.front() << ' ';
    std::cout << '\n';
    auto s = v | std::views::slide(2);
    std::cout << s.size() << s.empty() << (v | std::views::slide(6)).empty() << (v | std::views::slide(5)).size()
              << (std::vector<int>{} | std::views::slide(1)).empty() << '\n';
    std::println("{}", std::views::iota(1, 6) | std::views::slide(2));
    std::println("{}", std::vector<std::string>{"x", "y", "z"} | std::views::slide(2));
}
)cpp");
}

TEST(views_join) {
    like_gpp("views_join",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<std::vector<int>> rows() {
    for (int r = 0; r < 3; ++r) co_yield std::vector<int>{r, r * 10};
}

int main() {
    std::vector<std::vector<int>> grid{{1, 2}, {}, {3}, {4, 5, 6}};
    for (int x : grid | std::views::join) std::cout << x << ' ';
    std::cout << '\n';
    for (int& x : std::views::join(grid)) x *= 10;  // changes grid
    for (const auto& row : grid) std::cout << row.size() << (row.empty() ? 0 : row.back()) << ' ';
    std::cout << '\n';
    const std::vector<std::string> words{"ab", "", "cde"};
    for (char c : words | std::views::join) std::cout << c;
    std::cout << '\n';
    std::list<std::vector<char>> parts{{'x'}, {'y', 'z'}};
    for (char c : parts | std::views::join) std::cout << c;
    std::cout << '\n';
    auto upper = [](const std::string& s) {
        std::string u = s;
        for (char& c : u) c = static_cast<char>(c - 32);
        return u;  // a value: kept by the view while its characters are read
    };
    for (char c : words | std::views::transform(upper) | std::views::join) std::cout << c;
    std::cout << '\n';
    auto range = [](int n) { return std::views::iota(0, n); };
    for (int x : std::views::iota(1, 5) | std::views::transform(range) | std::views::join) std::cout << x;
    std::cout << '\n';
    std::vector<int> flat{1, 2, 3, 4, 5, 6, 7};
    for (int x : flat | std::views::chunk(3) | std::views::join) std::cout << x;  // chunks back together
    std::cout << '\n';
    for (int x : rows() | std::views::join) std::cout << x << ' ';
    std::cout << '\n';
    std::map<int, std::vector<std::string>> groups{{1, {"a", "b"}}, {2, {"c"}}};
    for (const std::string& s : groups | std::views::transform([](const auto& kv) { return kv.second; }) | std::views::join)
        std::cout << s;
    std::cout << '\n';
    for (int x : grid | std::views::join | std::views::filter([](int x) { return x > 20; }) | std::views::take(2))
        std::cout << x << ' ';
    std::cout << '\n';
    std::vector<std::vector<int>> empties{{}, {}};
    std::cout << (empties | std::views::join).empty() << (grid | std::views::join).empty() << '\n';
    std::println("{}", grid | std::views::join);
    std::println("{}", std::vector<std::string>{"hi", "!"} | std::views::join);
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_split) {
    like_gpp("views_split",
             R"cpp(#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

int main() {
    std::string line = "the quick  brown fox";
    for (auto word : line | std::views::split(' ')) std::cout << '[' << std::string(word.begin(), word.end()) << ']';
    std::cout << '\n';
    std::string csv = ",a,bb,,c,";
    for (auto f : csv | std::views::split(',')) std::cout << f.size() << ' ';  // empty fields count
    std::cout << '\n';
    std::string text = "one--two--three";
    for (auto part : std::views::split(text, std::string_view("--"))) std::cout << std::string_view(part.begin(), part.end()) << ' ';
    std::cout << '\n';
    for (auto part : std::string("a1b2c3") | std::views::split(std::string("2"))) std::cout << std::string(part.begin(), part.end()) << ' ';
    std::cout << '\n';
    std::vector<int> nums{1, 2, 0, 3, 0, 0, 4, 5, 0};
    for (auto group : nums | std::views::split(0)) {
        int sum = 0;
        for (int& x : group) {
            sum += x;
            x *= 10;  // changes nums
        }
        std::cout << sum << ' ';
    }
    std::cout << '\n';
    for (int x : nums) std::cout << x << ' ';
    std::cout << '\n';
    std::vector<int> pat{3, 4};
    for (auto g : std::views::iota(1, 9) | std::views::split(pat)) std::cout << g.size() << g.front() << ' ';
    std::cout << '\n';
    for (auto g : std::string("abc") | std::views::split(std::string_view(""))) std::cout << g.front();  // empty pattern: each element
    std::cout << '\n';
    std::list<char> chars{'x', '-', 'y'};
    for (auto g : chars | std::views::split('-')) std::cout << g.front() << g.empty();
    std::cout << '\n';
    std::cout << (std::string() | std::views::split(',')).empty() << (std::string(",") | std::views::split(',')).empty() << '\n';
    int count = 0;
    for (auto p : std::string(",") | std::views::split(',')) count += 1 + static_cast<int>(p.size());
    std::cout << count << '\n';
    for (auto w : line | std::views::split(' ') | std::views::filter([](auto w) { return !w.empty(); }) | std::views::take(3))
        std::cout << w.size();
    std::cout << '\n';
    for (char c : std::string("a b c") | std::views::split(' ') | std::views::join) std::cout << c;
    std::cout << '\n';
    std::println("{}", std::string("ab,c") | std::views::split(','));
    std::println("{}", std::vector<int>{1, 0, 2, 3} | std::views::split(0));
    // `std::string` from two iterators, and the other constructors
    std::cout << std::string(chars.begin(), chars.end()) << std::string(3, 'x') << std::string("abc", 2)
              << std::string(line.begin() + 4, line.end() - 4) << '\n';
}
)cpp");
}

TEST(views_stride) {
    like_gpp("views_stride",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> naturals() {
    for (int i = 0;; ++i) co_yield i;
}

int main() {
    std::vector<int> v{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    for (int x : v | std::views::stride(3)) std::cout << x << ' ';
    std::cout << '\n';
    for (int& x : std::views::stride(v, 4)) x = -x;  // changes v
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : v | std::views::stride(3) | std::views::reverse) std::cout << x << ' ';  // 9 6 3 0
    std::cout << '\n';
    for (int x : v | std::views::stride(4) | std::views::reverse) std::cout << x << ' ';  // the last is 8
    std::cout << '\n';
    std::string s = "abcdefgh";
    for (char c : s | std::views::stride(2)) std::cout << c;
    std::cout << '\n';
    std::list<std::string> words{"a", "b", "c", "d", "e"};
    for (const std::string& w : words | std::views::stride(2)) std::cout << w;
    std::cout << '\n';
    for (int x : std::views::iota(0) | std::views::stride(5) | std::views::take(4)) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : naturals() | std::views::stride(7) | std::views::take(3)) std::cout << x << ' ';
    std::cout << '\n';
    auto sq = [](int x) { return x * x; };
    for (int x : std::views::iota(1, 11) | std::views::transform(sq) | std::views::stride(3)) std::cout << x << ' ';
    std::cout << '\n';
    // the columns of a 3x3 matrix stored row by row
    std::vector<int> m{1, 2, 3, 4, 5, 6, 7, 8, 9};
    for (int col = 0; col < 3; ++col) {
        for (int x : m | std::views::drop(col) | std::views::stride(3)) std::cout << x;
        std::cout << ' ';
    }
    std::cout << '\n';
    auto st = v | std::views::stride(3);
    std::cout << st.size() << st.empty() << st.stride() << (v | std::views::stride(100)).size()
              << (std::vector<int>{} | std::views::stride(2)).empty() << '\n';
    std::println("{}", std::views::iota(0, 20) | std::views::stride(6));
    std::println("{}", std::string("hello world") | std::views::stride(3));
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_adjacent_and_pairwise) {
    like_gpp("views_adjacent_and_pairwise",
             R"cpp(#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <tuple>
#include <vector>

int main() {
    std::vector<int> v{1, 4, 9, 16, 25};
    for (auto [a, b] : v | std::views::pairwise) std::cout << b - a << ' ';  // differences
    std::cout << '\n';
    for (auto [a, b, c] : v | std::views::adjacent<3>) std::cout << a + b + c << ' ';
    std::cout << '\n';
    for (auto [a, b] : std::views::adjacent<2>(v)) a = b;  // changes v
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
    std::string s = "hello";
    int doubles = 0;
    for (auto [x, y] : s | std::views::pairwise) doubles += x == y;
    std::cout << doubles << '\n';
    std::list<std::string> words{"a", "b", "c"};
    for (const auto& [x, y] : words | std::views::pairwise) std::cout << x << y << ' ';
    std::cout << '\n';
    for (auto [a, b, c, d] : std::views::iota(1) | std::views::adjacent<4> | std::views::take(2))
        std::cout << a * b * c * d << ' ';
    std::cout << '\n';
    for (auto t : std::views::iota(0, 4) | std::views::pairwise | std::views::reverse)
        std::cout << std::get<0>(t) << std::get<1>(t) << ' ';
    std::cout << '\n';
    auto even = [](int x) { return x % 2 == 0; };
    for (auto [a, b] : std::views::iota(1, 9) | std::views::filter(even) | std::views::pairwise) std::cout << a << b << ' ';
    std::cout << '\n';
    for (auto [a] : v | std::views::adjacent<1>) std::cout << a;
    std::cout << '\n';
    auto w = v | std::views::adjacent<3>;
    std::cout << w.size() << w.empty() << (v | std::views::adjacent<6>).empty() << (v | std::views::adjacent<5>).size()
              << (std::vector<int>{7} | std::views::pairwise).empty() << '\n';
    bool sorted = true;
    for (auto [a, b] : std::vector<int>{1, 2, 2, 5} | std::views::pairwise) sorted = sorted && a <= b;
    std::cout << sorted << '\n';
    std::println("{}", std::views::iota(1, 5) | std::views::pairwise);
    std::println("{}", std::string("abcd") | std::views::adjacent<3>);
}
)cpp");
}

TEST(variable_templates_of_class_type) {
    like_gpp("variable_templates_of_class_type",
             R"cpp(#include <iostream>
#include <string>

struct Scale {
    int factor;
    int operator()(int x) const { return x * factor; }
};

template <int N>
const Scale times{N};  // a variable template of a class type: an object per `N`

template <typename T>
struct Label {
    std::string text;
    explicit Label(const char* t) : text(t) {}
    unsigned long size() const { return sizeof(T); }
};
template <typename T>
const Label<T> label{"value"};

template <typename T>
constexpr T zero = T(0);  // numbers, as before

namespace units {
template <int N>
constexpr Scale km{N * 1000};
}

int main() {
    std::cout << times<3>(14) << ' ' << times<10>.factor << ' ' << units::km<2>(3) << '\n';
    std::cout << label<int>.text << label<int>.size() << label<double>.size() << zero<int> << zero<double> << '\n';
    const Scale* first = &times<3>;
    std::cout << (first == &times<3>) << (first == &times<4>) << '\n';  // one object per argument
}
)cpp");
}

TEST(views_adjacent_transform) {
    like_gpp("views_adjacent_transform",
             R"cpp(#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

int main() {
    std::vector<int> v{1, 4, 9, 16, 25};
    auto diff = [](int a, int b) { return b - a; };
    for (int d : v | std::views::pairwise_transform(diff)) std::cout << d << ' ';
    std::cout << '\n';
    for (int s : v | std::views::adjacent_transform<3>([](int a, int b, int c) { return a + b + c; })) std::cout << s << ' ';
    std::cout << '\n';
    for (int d : std::views::pairwise_transform(v, diff)) std::cout << d;
    for (int d : std::views::adjacent_transform<2>(v, diff)) std::cout << d;
    std::cout << '\n';
    // second differences: the differences of the differences
    for (int d : v | std::views::pairwise_transform(diff) | std::views::pairwise_transform(diff)) std::cout << d << ' ';
    std::cout << '\n';
    std::list<std::string> words{"ab", "cd", "ef"};
    for (const std::string& s : words | std::views::pairwise_transform([](const std::string& a, const std::string& b) {
                                    return a + "-" + b;
                                }))
        std::cout << s << ' ';
    std::cout << '\n';
    int scale = 10;
    for (double avg : std::views::iota(1) | std::views::adjacent_transform<2>([scale](int a, int b) { return (a + b) * scale / 2.0; }) |
                          std::views::take(3))
        std::cout << avg << ' ';
    std::cout << '\n';
    auto bigger = [](int a, int b) { return b > a; };
    std::vector<int> w{3, 5, 4, 8};
    for (bool up : w | std::views::pairwise_transform(bigger)) std::cout << up;
    std::cout << '\n';
    for (int d : v | std::views::pairwise_transform(diff) | std::views::reverse) std::cout << d << ' ';
    std::cout << '\n';
    for (int x : v | std::views::adjacent_transform<1>([](int a) { return -a; })) std::cout << x;
    std::cout << '\n';
    auto t = v | std::views::adjacent_transform<3>([](int a, int, int c) { return a * c; });
    std::cout << t.size() << t.empty() << (std::vector<int>{1} | std::views::pairwise_transform(diff)).empty() << '\n';
    std::println("{}", std::views::iota(1, 6) | std::views::pairwise_transform([](int a, int b) { return a * b; }));
    std::println("{}", std::string("abcd") | std::views::pairwise_transform([](char a, char b) { return std::string{a, b}; }));
}
)cpp");
}

TEST(string_from_braces) {
    like_gpp("string_from_braces",
             R"cpp(#include <iostream>
#include <string>
#include <vector>
int main() {
    char a = 'x', b = 'y';
    std::string s1{a, b};
    std::string s2(3, 'z');
    std::string s3{'h', 'i', '!'};
    std::string s4 = {'o', 'k'};
    std::string s5{"text"};
    std::string s6{};
    std::vector<std::string> v{{'a', 'b'}, std::string(2, 'c')};
    std::cout << s1 << s2 << s3 << s4 << s5 << s6.size() << v[0] << v[1] << '\n';
}
)cpp");
}

TEST(new_with_parentheses_and_braces) {
    like_gpp("new_with_parentheses_and_braces",
             R"cpp(#include <iostream>
#include <memory>
#include <string>
#include <vector>
struct P {
    int x, y;
};
int main() {
    std::string* a = new std::string(3, 'n');
    std::string* b = new std::string{'h', 'i'};
    std::vector<int>* c = new std::vector<int>(3, 7);
    std::vector<int>* d = new std::vector<int>{3, 7};
    P* p = new P{1, 2};
    P* q = new P();
    alignas(std::string) unsigned char buf[sizeof(std::string)];
    std::string* e = new (static_cast<void*>(buf)) std::string(2, 'z');
    std::cout << *a << *b << c->size() << d->size() << p->x << p->y << q->x << *e << '\n';
    using std::string;
    e->~string();
    delete a;
    delete b;
    delete c;
    delete d;
    delete p;
    delete q;
    auto u = std::make_unique<std::string>(4, 'u');
    std::cout << *u << '\n';
}
)cpp");
}

TEST(views_cartesian_product) {
    like_gpp("views_cartesian_product",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> rows() {
    for (int r = 1; r <= 2; ++r) co_yield r;
}

int main() {
    std::vector<int> a{1, 2, 3};
    std::vector<std::string> b{"x", "y"};
    for (auto [n, s] : std::views::cartesian_product(a, b)) std::cout << n << s << ' ';
    std::cout << '\n';
    for (auto [n, s] : std::views::cartesian_product(a, b)) s += std::to_string(n);  // changes b
    for (const auto& s : b) std::cout << s << ' ';
    std::cout << '\n';
    const std::list<char> c{'p', 'q'};
    for (const auto& [i, j, k] : std::views::cartesian_product(std::views::iota(0, 2), c, std::vector<int>{7, 8}))
        std::cout << i << j << k << ' ';
    std::cout << '\n';
    int pairs = 0;
    for (auto [i, j] : std::views::cartesian_product(std::views::iota(0, 4), std::views::iota(0, 4))) pairs += i < j;
    std::cout << pairs << '\n';
    for (auto [r, col] : std::views::cartesian_product(rows(), std::views::iota(1, 4))) std::cout << r * col << ' ';
    std::cout << '\n';
    std::vector<int> none;
    auto p = std::views::cartesian_product(a, b);
    std::cout << p.size() << p.empty() << std::views::cartesian_product(a, none).empty()
              << std::views::cartesian_product(none, a).empty() << std::views::cartesian_product(a, a, a).size() << '\n';
    for (auto [x, y] : std::views::cartesian_product(a, a) | std::views::filter([](auto t) { return std::get<0>(t) == std::get<1>(t); }))
        std::cout << x << y << ' ';
    std::cout << '\n';
    for (auto [i, t] : std::views::cartesian_product(a, b) | std::views::enumerate | std::views::take(2))
        std::cout << i << std::get<0>(t) << ' ';
    std::cout << '\n';
    std::println("{}", std::views::cartesian_product(std::views::iota(0, 2), std::string("ab")));
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_chunk_by) {
    like_gpp("views_chunk_by",
             R"cpp(#include <functional>
#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

int main() {
    std::vector<int> v{1, 2, 2, 3, 0, 4, 5, 2};
    for (auto run : v | std::views::chunk_by(std::ranges::less_equal{})) {  // ascending runs
        for (int x : run) std::cout << x;
        std::cout << ' ';
    }
    std::cout << '\n';
    std::string s = "aaabccdd";
    for (auto g : s | std::views::chunk_by(std::equal_to<char>())) std::cout << g.front() << g.size();  // run lengths
    std::cout << '\n';
    for (auto g : std::views::chunk_by(v, [](int a, int b) { return (a % 2) == (b % 2); })) {
        int sum = 0;
        for (int& x : g) {
            sum += x;
            x = -x;  // changes v
        }
        std::cout << sum << ' ';
    }
    std::cout << '\n';
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';
    std::list<std::string> words{"apple", "avocado", "banana", "blueberry", "cherry"};
    for (auto g : words | std::views::chunk_by([](const std::string& a, const std::string& b) { return a[0] == b[0]; })) {
        std::cout << g.front()[0] << ':';
        for (const std::string& w : g) std::cout << w.size();
        std::cout << ' ';
    }
    std::cout << '\n';
    auto consecutive = [](int a, int b) { return b == a + 1; };
    std::vector<int> ids{1, 2, 3, 7, 8, 10};
    for (auto r : ids | std::views::chunk_by(consecutive)) std::print("{}-{} ", r.front(), r[r.size() - 1]);
    std::println("");
    for (auto g : std::views::iota(0, 10) | std::views::chunk_by([](int a, int b) { return a / 3 == b / 3; }) | std::views::take(2))
        std::cout << g.size();
    std::cout << '\n';
    std::cout << (std::vector<int>{} | std::views::chunk_by(consecutive)).empty() << (ids | std::views::chunk_by(consecutive)).empty() << '\n';
    std::cout << std::ranges::less{}(1, 2.5) << std::ranges::greater_equal{}(std::string("b"), "a")
              << std::ranges::not_equal_to{}(3, 3) << std::ranges::equal_to{}('x', 'x') << std::ranges::greater{}(1, 2)
              << '\n';
    std::println("{}", std::vector<int>{1, 1, 2, 3, 3} | std::views::chunk_by(std::equal_to<int>()));
}
)cpp");
}

TEST(views_concat) {
    // C++26: compared with g++ -std=c++26 (its std::generator needs copy elision)
    like_gpp("views_concat",
             R"cpp(#include <array>
#include <generator>
#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> gen() {
    for (int i = 10; i < 13; ++i) co_yield i;
}

int main() {
    std::vector<int> a{1, 2, 3};
    std::list<int> b{4, 5};
    for (int x : std::views::concat(a, b)) std::cout << x << ' ';
    std::cout << '\n';
    for (int& x : std::views::concat(a, b)) x *= 10;  // changes a and b
    for (int x : a) std::cout << x << ' ';
    for (int x : b) std::cout << x << ' ';
    std::cout << '\n';
    std::array<int, 2> c{7, 8};
    for (int x : std::views::concat(std::views::iota(0, 3), a, c)) std::cout << x << ' ';  // int, int&, int&: int
    std::cout << '\n';
    std::vector<std::string> w1{"one", "two"};
    const std::vector<std::string> w2{"three"};
    for (const std::string& s : std::views::concat(w1, w2, std::vector<std::string>{"four"})) std::cout << s << ' ';
    std::cout << '\n';
    std::vector<int> none;
    auto v = std::views::concat(none, a, none);
    std::cout << v.size() << v.empty() << std::views::concat(none, none).empty() << '\n';
    for (int x : std::views::concat(a, b) | std::views::reverse) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::concat(a, b) | std::views::filter([](int x) { return x > 20; }) | std::views::take(3))
        std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::concat(gen(), c)) std::cout << x << ' ';
    std::cout << '\n';
    std::string s1 = "ab", s2 = "cd";
    std::string joined;
    for (char ch : std::views::concat(s1, s2)) joined += ch;
    std::cout << joined << '\n';
    std::println("{}", std::views::concat(std::views::iota(1, 3), std::vector<int>{9}));
}
)cpp",
             "", true, "c++26");
}

TEST(conditional_operator_lvalues) {
    like_gpp("conditional_operator_lvalues",
             R"cpp(#include <iostream>
#include <string>
#include <type_traits>
void more();
int main() {
    more();
    int a = 1, b = 2;
    const int c = 3;
    long l = 4;
    bool t = a < b;
    (t ? a : b) = 9;
    std::string s = "x", u = "y";
    (t ? s : u) += "!";
    std::cout << a << b << s << u << std::is_same_v<decltype(t ? a : b), int&> << std::is_same_v<decltype(t ? a : c), const int&>
              << std::is_same_v<decltype(t ? a : l), long> << std::is_same_v<decltype(t ? a : 5), int> << '\n';
}
void more() {
    char a = 'a', b = 'b';
    short s = 1;
    bool t = s > 0;
    std::cout << sizeof(t ? a : b) << sizeof(t ? a : 'z') << sizeof(t ? s : s) << sizeof(t ? a : s)
              << std::is_same_v<decltype(t ? a : b), char&> << (t ? a : b) << (t ? s : a) << '\n';
}
)cpp");
}

TEST(views_as_rvalue) {
    like_gpp("views_as_rvalue",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <memory>
#include <print>
#include <ranges>
#include <string>
#include <type_traits>
#include <vector>

std::generator<std::string> words() {
    co_yield "gen1";
    co_yield "gen2";
}

int main() {
    std::vector<std::string> v{"alpha", "beta", "gamma"};
    std::vector<std::string> out;
    for (std::string s : v | std::views::as_rvalue) out.push_back(std::move(s));  // moves out of v
    for (const std::string& s : out) std::cout << s << ' ';
    std::cout << "| " << v.size() << '[' << v[0] << v[1] << v[2] << "]\n";

    std::vector<std::string> w{"x", "y"};
    for (const std::string& s : std::views::as_rvalue(w)) std::cout << s;  // binds: no move
    std::cout << w[0] << w[1] << '\n';
    for (auto&& s : w | std::views::as_rvalue) std::cout << std::is_same_v<decltype(s), std::string&&>;
    std::cout << '\n';

    std::list<std::unique_ptr<int>> ptrs;
    ptrs.push_back(std::make_unique<int>(1));
    ptrs.push_back(std::make_unique<int>(2));
    std::vector<std::unique_ptr<int>> owned;
    for (auto&& p : ptrs | std::views::as_rvalue) owned.push_back(std::move(p));
    std::cout << *owned[0] << *owned[1] << (ptrs.front() == nullptr) << ptrs.size() << '\n';

    const std::vector<std::string> c{"const"};
    for (std::string s : c | std::views::as_rvalue) std::cout << s;  // const: copied
    std::cout << c[0] << '\n';

    std::vector<std::string> r{"one", "two", "three"};
    for (std::string s : r | std::views::as_rvalue | std::views::reverse | std::views::take(2)) std::cout << s << ' ';
    std::cout << '[' << r[0] << '|' << r[1] << '|' << r[2] << "]\n";

    for (int i : std::views::iota(1, 4) | std::views::as_rvalue) std::cout << i;
    std::cout << '\n';
    for (std::string s : words() | std::views::as_rvalue) std::cout << s;
    std::cout << '\n';
    auto view = std::views::as_rvalue(std::vector<int>{4, 5});
    std::cout << view.size() << view.empty() << '\n';
    std::println("{}", std::vector<int>{1, 2} | std::views::as_rvalue);
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(move_from_const_and_rvalue_reference_locals) {
    like_gpp("move_from_const_and_rvalue_reference_locals",
             R"cpp(#include <iostream>
#include <string>
#include <type_traits>
#include <utility>
struct K {
    K() {}
    K(const K&) { std::cout << "copy "; }
    K(K&&) { std::cout << "move "; }
};
void take(const K&) { std::cout << "const& "; }
void take(K&&) { std::cout << "&& "; }
int main() {
    const std::string a = "x";
    std::string b = std::move(a);  // copies
    const K k;
    K k2 = std::move(k);
    K k3(std::move(k));
    K m;
    K k4 = std::move(m);
    take(std::move(k));
    take(std::move(m));
    std::cout << a << b << '\n';
    std::string s = "s";
    std::string&& r = std::move(s);
    auto&& x = std::move(s);
    auto&& y = s;
    std::cout << std::is_same_v<decltype(r), std::string&&> << std::is_same_v<decltype(x), std::string&&>
              << std::is_same_v<decltype(y), std::string&> << '\n';
}
)cpp");
}

TEST(call_returning_rvalue_reference) {
    like_gpp("call_returning_rvalue_reference",
             R"cpp(#include <iostream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
struct W {
    std::vector<std::string>* v;
    std::string&& get(int i) const { return std::move((*v)[i]); }
};
int main() {
    std::vector<std::string> v{"alpha", "beta"};
    W w{&v};
    std::string a = w.get(0);  // moves
    std::string&& r = w.get(1);  // no move yet
    std::cout << a << '[' << v[0] << ']' << r << v[1] << std::is_same_v<decltype(w.get(0)), std::string&&> << '\n';
    auto&& x = w.get(1);
    std::string b(std::move(x));
    std::cout << b << '[' << v[1] << "]\n";
}
)cpp");
}

TEST(views_as_const) {
    like_gpp("views_as_const",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <type_traits>
#include <vector>

std::generator<int> nums() {
    for (int i = 1; i <= 3; ++i) co_yield i * i;
}

template <typename V>
void show(V v) {
    for (const int& x : v) std::cout << x << ' ';
    std::cout << '\n';
}

int main() {
    std::vector<int> v{3, 1, 4};
    for (auto&& x : v | std::views::as_const) std::cout << x << std::is_same_v<decltype(x), const int&> << ' ';
    std::cout << '\n';
    show(std::views::as_const(v));
    v[0] = 30;  // the view refers to v
    auto c = v | std::views::as_const;
    std::cout << *c.begin() << c.size() << c.empty() << '\n';
    std::list<std::string> words{"one", "two"};
    for (const std::string& w : words | std::views::as_const | std::views::reverse) std::cout << w << ' ';
    std::cout << '\n';
    for (auto&& x : std::views::iota(1, 4) | std::views::as_const) std::cout << x << std::is_same_v<decltype(x), int&&>;
    std::cout << '\n';
    for (auto&& s : words | std::views::as_rvalue | std::views::as_const)
        std::cout << std::is_same_v<decltype(s), const std::string&&>;
    std::cout << '\n';
    for (int x : nums() | std::views::as_const) std::cout << x << ' ';
    std::cout << '\n';
    std::map<std::string, int> m{{"a", 1}, {"b", 2}};
    for (const auto& [k, n] : m | std::views::as_const) std::cout << k << n;
    std::cout << '\n';
    for (int x : std::vector<int>{5, 6, 7} | std::views::as_const | std::views::filter([](int x) { return x % 2; }))
        std::cout << x;
    std::cout << '\n';
    std::println("{}", v | std::views::as_const);
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_elements_keys_values) {
    like_gpp("views_elements_keys_values",
             R"cpp(#include <iostream>
#include <list>
#include <map>
#include <print>
#include <ranges>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

int main() {
    std::map<std::string, int> ages{{"ann", 31}, {"bob", 27}, {"cid", 45}};
    for (const std::string& name : ages | std::views::keys) std::cout << name << ' ';
    std::cout << '\n';
    for (int& age : ages | std::views::values) ++age;  // changes the map
    for (int age : std::views::values(ages)) std::cout << age << ' ';
    std::cout << '\n';
    for (auto&& k : ages | std::views::keys) std::cout << std::is_same_v<decltype(k), const std::string&>;
    std::cout << '\n';

    std::vector<std::tuple<int, char, double>> rows{{1, 'a', 0.5}, {2, 'b', 1.5}};
    for (char c : rows | std::views::elements<1>) std::cout << c;
    for (double& d : std::views::elements<2>(rows)) d *= 2;
    std::cout << std::get<2>(rows[1]) << '\n';

    std::vector<std::pair<std::string, int>> pv{{"x", 1}, {"y", 2}, {"z", 3}};
    int sum = 0;
    for (int n : pv | std::views::values | std::views::filter([](int n) { return n != 2; })) sum += n;
    std::cout << sum << '\n';
    for (const auto& s : pv | std::views::keys | std::views::reverse | std::views::take(2)) std::cout << s;
    std::cout << '\n';

    std::vector<int> a{10, 20};
    std::list<std::string> b{"p", "q"};
    for (int& x : std::views::zip(a, b) | std::views::elements<0>) x += 1;  // tuple<int&, string&>
    std::cout << a[0] << a[1] << '\n';
    for (auto i : std::views::enumerate(b) | std::views::keys) std::cout << i;
    for (const std::string& s : std::views::enumerate(b) | std::views::values) std::cout << s;
    std::cout << '\n';

    const std::map<int, std::string> cm{{1, "one"}, {2, "two"}};
    for (auto&& v : cm | std::views::values) std::cout << v << std::is_same_v<decltype(v), const std::string&>;
    std::cout << '\n';
    std::unordered_map<std::string, int> um{{"only", 1}};
    for (auto& v : um | std::views::values) v = 9;
    std::cout << um["only"] << '\n';
    auto ks = std::vector<std::pair<int, int>>{{1, 2}, {3, 4}} | std::views::keys;
    std::cout << ks.size() << ks.empty() << '\n';
    std::println("{} {}", ages | std::views::keys, ages | std::views::values);
}
)cpp");
}

TEST(get_and_tuple_element_of_pair) {
    like_gpp("get_and_tuple_element_of_pair",
             R"cpp(#include <iostream>
#include <map>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
int main() {
    std::pair<int, std::string> p{1, "one"};
    std::get<0>(p) = 2;
    std::get<1>(p) += "!";
    const auto& cp = p;
    std::cout << std::get<0>(cp) << std::get<1>(cp) << std::tuple_size_v<std::pair<int, char>>
              << std::is_same_v<std::tuple_element_t<1, std::pair<int, char>>, char>
              << std::is_same_v<std::tuple_element_t<0, std::tuple<long, int>>, long> << '\n';
    std::map<std::string, int> m{{"k", 7}};
    for (auto& e : m) std::cout << std::get<0>(e) << std::get<1>(e) << '\n';
}
)cpp");
}

TEST(const_template_argument) {
    like_gpp("const_template_argument",
             R"cpp(#include <iostream>
#include <map>
#include <type_traits>
#include <utility>
int main() {
    std::map<int, int> m{{1, 2}};
    std::cout << std::is_same_v<std::pair<const int, int>, std::pair<int, int>>
              << std::is_same_v<decltype((m.begin()->first)), const int&> << '\n';
}
)cpp");
}

TEST(views_common) {
    like_gpp("views_common",
             R"cpp(#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

int main() {
    auto evens = std::views::iota(1, 11) | std::views::filter([](int x) { return x % 2 == 0; }) | std::views::common;
    std::vector<int> v(evens.begin(), evens.end());
    for (int x : v) std::cout << x << ' ';
    std::cout << v.size() << '\n';

    std::vector<std::string> parts{"ab", "cd", "e"};
    auto chars = parts | std::views::join | std::views::common;
    std::string joined(chars.begin(), chars.end());
    std::cout << joined << '\n';

    std::list<int> l{5, 6, 7};
    auto taken = std::views::common(l | std::views::take(2));
    std::vector<int> t(taken.begin(), taken.end());
    std::cout << t.size() << t[0] << t[1] << '\n';
    auto it = taken.begin();
    auto end = taken.end();
    int n = 0;
    while (it != end) {
        *it *= 10;  // changes l
        ++it;
        ++n;
    }
    std::cout << n << l.front() << ' ' << taken.size() << taken.empty() << '\n';

    std::vector<int> copy(l.begin(), l.end());  // the new constructor with list iterators
    std::vector<int> fill(3, 7);              // still three sevens
    std::cout << copy.size() << copy[2] << fill.size() << fill[0] << '\n';
    for (int x : std::vector<int>{1, 2, 3} | std::views::transform([](int x) { return x * x; }) | std::views::common)
        std::cout << x;
    std::cout << '\n';
    auto empty = std::vector<int>{} | std::views::common;
    std::cout << empty.empty() << (empty.begin() == empty.end()) << '\n';
    std::println("{}", std::views::iota(0, 4) | std::views::common);
}
)cpp");
}

TEST(views_concat_common) {
    like_gpp("views_concat_common",
             R"cpp(#include <iostream>
#include <ranges>
#include <string>
int main() {
    std::string a = "ab", b = "cd";
    auto c = std::views::concat(a, b) | std::views::common;
    std::string s(c.begin(), c.end());
    std::cout << s << '\n';
}
)cpp",
             "", false, "c++26");  // views::concat is C++26
}

TEST(views_take_while) {
    like_gpp("views_take_while",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> naturals() {
    for (int i = 1;; ++i) co_yield i;
}

int main() {
    std::vector<int> v{2, 4, 6, 7, 8, 10};
    for (int x : v | std::views::take_while([](int x) { return x % 2 == 0; })) std::cout << x << ' ';
    std::cout << '\n';
    for (int& x : std::views::take_while(v, [](int x) { return x < 5; })) x = -x;  // changes v
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';

    std::string line = "  hello world";
    int spaces = 0;
    for (char c : line | std::views::take_while([](char c) { return c == ' '; })) spaces += c == ' ';
    std::cout << spaces << '\n';
    std::string word;
    for (char c : line | std::views::drop(2) | std::views::take_while([](char c) { return c >= 'a' && c <= 'z'; }))
        word += c;
    std::cout << word << '\n';

    for (int n : naturals() | std::views::take_while([](int n) { return n * n < 50; })) std::cout << n;  // endless
    std::cout << '\n';
    int limit = 20;
    for (int n : std::views::iota(1) | std::views::transform([](int n) { return n * 3; }) |
                     std::views::take_while([limit](int n) { return n <= limit; }))
        std::cout << n << ' ';
    std::cout << '\n';

    std::list<std::string> words{"apple", "avocado", "banana", "apricot"};
    auto as = words | std::views::take_while([](const std::string& w) { return w[0] == 'a'; });
    int count = 0;
    for (const std::string& w : as) count += static_cast<int>(w.size() > 0);
    std::cout << count << as.empty() << *as.begin() << '\n';
    auto none = v | std::views::take_while([](int x) { return x > 100; });
    std::cout << none.empty() << (none.begin() == none.end()) << '\n';
    for (int x : std::vector<int>{1, 2, 3, 1} | std::views::take_while([](int x) { return x < 3; }) | std::views::common)
        std::cout << x;
    std::cout << '\n';
    std::println("{}", std::views::iota(1, 10) | std::views::take_while([](int x) { return x != 4; }));
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_drop_while) {
    like_gpp("views_drop_while",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> countdown() {
    for (int i = 5; i >= 0; --i) co_yield i;
}

int main() {
    std::vector<int> v{1, 3, 5, 6, 7, 8};
    for (int x : v | std::views::drop_while([](int x) { return x % 2 == 1; })) std::cout << x << ' ';
    std::cout << '\n';
    for (int& x : std::views::drop_while(v, [](int x) { return x < 6; })) x *= 10;  // changes v
    for (int x : v) std::cout << x << ' ';
    std::cout << '\n';

    std::string line = "   trim me  ";
    std::string left;
    for (char c : line | std::views::drop_while([](char c) { return c == ' '; })) left += c;
    std::cout << '[' << left << "]\n";
    auto not_space = [](char c) { return c == ' '; };
    std::string trimmed;
    for (char c : line | std::views::drop_while(not_space) | std::views::reverse | std::views::drop_while(not_space) |
                      std::views::reverse)
        trimmed += c;
    std::cout << '[' << trimmed << "]\n";

    for (int n : countdown() | std::views::drop_while([](int n) { return n > 2; })) std::cout << n;
    std::cout << '\n';
    for (int n : std::views::iota(1) | std::views::drop_while([](int n) { return n < 5; }) | std::views::take(3))
        std::cout << n;
    std::cout << '\n';
    std::list<std::string> lines{"#", "# comment", "code", "# not skipped"};
    for (const std::string& l : lines | std::views::drop_while([](const std::string& l) { return l[0] == '#'; }))
        std::cout << l << '|';
    std::cout << '\n';
    auto all = v | std::views::drop_while([](int) { return true; });
    auto none = v | std::views::drop_while([](int x) { return x > 100; });
    std::cout << all.empty() << none.empty() << *none.begin() << '\n';
    auto c = std::vector<int>{0, 0, 4, 2} | std::views::drop_while([](int x) { return x == 0; }) | std::views::common;
    std::vector<int> copy(c.begin(), c.end());
    std::cout << copy.size() << copy[0] << '\n';
    std::println("{}", std::views::iota(1, 8) | std::views::drop_while([](int x) { return x < 4; }));
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(views_counted) {
    like_gpp("views_counted",
             R"cpp(#include <deque>
#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

int main() {
    std::vector<int> v{10, 20, 30, 40, 50};
    for (int x : std::views::counted(v.begin() + 1, 3)) std::cout << x << ' ';
    std::cout << '\n';
    auto c = std::views::counted(v.begin() + 2, 2);
    c[0] = 300;  // changes v
    std::cout << c.size() << c.empty() << c.front() << c[1] << v[2] << '\n';

    int arr[] = {1, 2, 3, 4};
    int sum = 0;
    for (int x : std::views::counted(arr, 3)) sum += x;
    std::cout << sum << '\n';

    std::list<std::string> l{"a", "b", "c", "d"};
    for (const std::string& s : std::views::counted(l.begin(), 2)) std::cout << s;
    std::cout << std::views::counted(l.begin(), 3).size() << '\n';
    for (std::string& s : std::views::counted(l.begin(), 4)) s += "!";
    std::cout << l.back() << '\n';

    std::deque<int> d{5, 6, 7};
    auto dc = std::views::counted(d.begin() + 1, 2);
    std::cout << dc[0] << dc[1] << '\n';
    for (int x : std::views::counted(v.begin(), 5) | std::views::reverse) std::cout << x << ' ';
    std::cout << '\n';
    for (int x : std::views::counted(v.begin(), 5) | std::views::filter([](int x) { return x > 25; }) |
                     std::views::take(2))
        std::cout << x << ' ';
    std::cout << '\n';
    std::string s = "counted";
    std::string part;
    for (char ch : std::views::counted(s.begin() + 2, 3)) part += ch;
    std::cout << part << std::views::counted(s.begin(), 0).empty() << '\n';
    std::println("{}", std::views::counted(v.begin() + 3, 2));
}
)cpp");
}

TEST(views_istream) {
    like_gpp("views_istream",
             R"cpp(#include <iostream>
#include <print>
#include <ranges>
#include <sstream>
#include <string>
#include <vector>

int main() {
    std::istringstream nums("3 1 4 1 5 9");
    int sum = 0;
    for (int x : std::views::istream<int>(nums)) sum += x;
    std::cout << sum << ' ' << nums.eof() << '\n';

    std::istringstream words("the quick brown fox");
    for (const std::string& w : std::views::istream<std::string>(words) | std::views::take(2)) std::cout << w << '|';
    std::string rest;
    words >> rest;  // take(2) read only two words
    std::cout << rest << '\n';

    std::istringstream mixed("1 2 x 3");
    std::vector<int> got;
    for (int x : std::views::istream<int>(mixed)) got.push_back(x);  // stops at "x"
    std::cout << got.size() << mixed.fail() << '\n';

    std::istringstream ds("0.5 1.5 2.5");
    for (double d : std::views::istream<double>(ds) | std::views::transform([](double d) { return d * 2; }))
        std::cout << d << ' ';
    std::cout << '\n';

    std::istringstream evens("1 2 3 4 5 6");
    for (int x : std::views::istream<int>(evens) | std::views::filter([](int x) { return x % 2 == 0; }))
        std::cout << x;
    std::cout << '\n';

    std::istringstream cs("a b c");
    std::ranges::istream_view<char> chars(cs);
    for (char& c : chars) c = static_cast<char>(c - 32);
    std::istringstream cs2("x y");
    for (char c : std::ranges::istream_view<char>(cs2)) std::cout << c;
    std::cout << '\n';

    std::istringstream empty("");
    int n = 0;
    for (int x : std::views::istream<int>(empty)) n += x + 1;
    std::cout << n << '\n';
    std::istringstream en("7 8 9");
    for (auto [i, x] : std::views::istream<int>(en) | std::views::enumerate) std::cout << i << ':' << x << ' ';
    std::cout << '\n';
    std::istringstream line("10 20 30");
    int total = 0;
    for (int x : std::views::istream<int>(line) | std::views::take_while([](int x) { return x < 25; })) total += x;
    std::cout << total << '\n';
}
)cpp");
}

TEST(views_zip_transform) {
    like_gpp("views_zip_transform",
             R"cpp(#include <functional>
#include <generator>
#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <vector>

std::generator<int> ones() {
    for (;;) co_yield 1;
}

int main() {
    std::vector<int> a{1, 2, 3, 4};
    std::list<int> b{10, 20, 30};
    for (int s : std::views::zip_transform(std::plus<int>(), a, b)) std::cout << s << ' ';  // shortest: 3
    std::cout << '\n';
    std::vector<double> price{2.5, 4.0}, qty{3, 2};
    double total = 0;
    for (double t : std::views::zip_transform([](double p, double q) { return p * q; }, price, qty)) total += t;
    std::cout << total << '\n';
    std::vector<std::string> names{"ann", "bob"};
    std::vector<int> ages{31, 27};
    for (const std::string& line :
         std::views::zip_transform([](const std::string& n, int age) { return n + "=" + std::to_string(age); }, names,
                                   ages))
        std::cout << line << ' ';
    std::cout << '\n';
    for (int x : std::views::zip_transform([](int x, int y, int z) { return x * 100 + y * 10 + z; }, a,
                                           std::vector<int>{5, 6}, std::views::iota(7)))
        std::cout << x << ' ';
    std::cout << '\n';
    for (int& x : std::views::zip_transform([](int& x, int) -> int& { return x; }, a, b)) x = 0;  // references into a
    std::cout << a[0] << a[2] << a[3] << '\n';
    for (int x : std::views::zip_transform([](int x) { return -x; }, b)) std::cout << x;  // one range
    std::cout << '\n';
    int offset = 100;
    for (int x : std::views::zip_transform([offset](int x, int one) { return x + one + offset; }, b, ones()))
        std::cout << x << ' ';
    std::cout << '\n';
    auto zt = std::views::zip_transform(std::multiplies<int>(), b, b);
    std::cout << zt.size() << zt.empty() << *zt.begin() << '\n';
    for (int x : zt | std::views::filter([](int x) { return x > 150; }) | std::views::take(1)) std::cout << x;
    std::cout << '\n';
    std::println("{}", std::views::zip_transform(std::plus<int>(), std::views::iota(0, 3), std::vector<int>{5, 5, 5}));
}
)cpp",
             "", true);  // g++'s std::generator needs copy elision
}

TEST(apply_and_transform_returning_references) {
    like_gpp("apply_and_transform_returning_references",
             R"cpp(#include <iostream>
#include <ranges>
#include <string>
#include <tuple>
#include <vector>
int main() {
    std::tuple<int, std::string> t{1, "a"};
    std::apply([](int& n, std::string& s) { s += "!"; n = 4; }, t);
    const std::tuple<int, int> ct{2, 3};
    int sum = std::apply([](const int& a, const int& b) { return a + b; }, ct);
    int x = 7, y = 8;
    auto refs = std::tie(x, y);
    std::apply([](int& a, int& b) { a += 10; b += 10; }, refs);
    auto f = [](int a, int b) { return std::to_string(a) + std::to_string(b); };
    std::cout << std::get<0>(t) << std::get<1>(t) << sum << x << y << std::apply(f, ct)
              << std::apply([](int n) { return n * 2; }, std::tuple<int>{21}) << '\n';
    std::vector<int> v{1, 5, 3, 8};
    // the larger of each pair, as a reference into v
    for (int& m : v | std::views::pairwise_transform([](int& a, int& b) -> int& { return a > b ? a : b; })) m = 0;
    for (int e : v) std::cout << e;
    std::cout << '\n';
}
)cpp");
}

TEST(views_repeat) {
    like_gpp("views_repeat",
             R"cpp(#include <iostream>
#include <print>
#include <ranges>
#include <string>
#include <vector>

int main() {
    for (int x : std::views::repeat(7, 3)) std::cout << x;
    std::cout << '\n';
    for (char c : std::views::repeat('-') | std::views::take(10)) std::cout << c;  // endless
    std::cout << '\n';
    auto r = std::views::repeat(std::string("ab"), 4);
    std::cout << r.size() << r.empty() << r[2] << r.front() << *r.begin() << (r.end() - r.begin()) << '\n';
    std::string line;
    for (const std::string& s : std::views::repeat(std::string("ab"), 3)) line += s;
    std::cout << line << '\n';
    for (char c : std::views::repeat(std::string("xy"), 2) | std::views::join) std::cout << c << '.';
    std::cout << '\n';
    std::vector<std::string> names{"ann", "bob", "cid"};
    for (auto [name, greeting] : std::views::zip(names, std::views::repeat(std::string("hi")))) std::cout << greeting << ' ' << name << ' ';
    std::cout << '\n';
    for (auto [i, v] : std::views::repeat(5) | std::views::take(3) | std::views::enumerate) std::cout << i << v << ' ';
    std::cout << '\n';
    std::vector<int> zeros(std::views::repeat(0, 4).begin(), std::views::repeat(0, 4).end());
    std::cout << zeros.size() << zeros[3] << '\n';
    auto none = std::views::repeat(1, 0);
    std::cout << none.empty() << none.size() << std::views::repeat(1).empty() << '\n';
    for (const char* s : std::views::repeat("text", 2)) std::cout << s;
    std::cout << '\n';
    for (int x : std::views::repeat(3, 4) | std::views::transform([](int x) { return x * x; }) | std::views::reverse) std::cout << x;
    std::cout << '\n';
    std::println("{}", std::views::repeat(2, 3));
}
)cpp");
}

TEST(views_cache_latest) {
    // C++26: compared with g++ -std=c++26 (its std::generator needs copy elision)
    like_gpp("views_cache_latest",
             R"cpp(#include <generator>
#include <iostream>
#include <list>
#include <ranges>
#include <string>
#include <type_traits>
#include <vector>

std::generator<int> gen() {
    for (int i = 1; i <= 4; ++i) co_yield i;
}

int main() {
    std::vector<int> v{1, 2, 3, 4, 5};
    int calls = 0;
    auto square = [&calls](int x) {
        ++calls;
        return x * x;
    };
    for (int x : v | std::views::transform(square) | std::views::filter([](int x) { return x % 2 == 1; }))
        std::cout << x << ' ';
    std::cout << "calls " << calls << '\n';  // the kept ones are computed twice
    calls = 0;
    for (int x : v | std::views::transform(square) | std::views::cache_latest |
                     std::views::filter([](int x) { return x % 2 == 1; }))
        std::cout << x << ' ';
    std::cout << "calls " << calls << '\n';  // once each

    for (auto&& x : v | std::views::cache_latest) std::cout << std::is_same_v<decltype(x), int&>;
    for (auto&& x : v | std::views::transform(square) | std::views::cache_latest)
        std::cout << std::is_same_v<decltype(x), int&>;  // to the cached value, as libstdc++
    std::cout << '\n';
    for (int& x : std::views::cache_latest(v)) x *= 10;  // references into v
    std::cout << v[0] << v[4] << '\n';

    std::list<std::string> words{"a", "bb", "ccc"};
    int made = 0;
    auto upper = [&made](const std::string& w) {
        ++made;
        return w + "!";
    };
    for (const std::string& s : words | std::views::transform(upper) | std::views::cache_latest |
                                    std::views::filter([](const std::string& s) { return s.size() > 2; }))
        std::cout << s;
    std::cout << ' ' << made << '\n';
    for (int x : gen() | std::views::cache_latest | std::views::take(3)) std::cout << x;
    std::cout << '\n';
    calls = 0;
    auto twice = std::vector<int>{3, 4} | std::views::transform(square) | std::views::cache_latest;
    for (auto it = twice.begin(); it != twice.end(); ++it) std::cout << *it + *it << ' ';  // read twice
    std::cout << calls << '\n';
}
)cpp",
             "", true, "c++26");
}

TEST(views_as_input) {
    // C++26 (`views::to_input` in drafts and early GCC 16 snapshots): compared with g++ -std=c++26
    // if it has `views::as_input`, and always with the output of GCC 16.2
    const std::string src = R"cpp(#include <iostream>
#include <list>
#include <print>
#include <ranges>
#include <string>
#include <type_traits>
#include <vector>

int main() {
    std::vector<int> v{1, 2, 3};
    auto r = v | std::views::as_input;
    for (int& x : r) x *= 2;  // the elements of v, unchanged references
    std::cout << v[0] << v[1] << v[2] << ' ' << r.size() << r.empty() << '\n';
    for (auto&& x : std::views::as_input(v)) std::cout << std::is_same_v<decltype(x), int&>;
    std::cout << '\n';
    std::list<std::string> words{"one", "two", "three"};
    for (const std::string& w : words | std::views::as_input | std::views::filter([](const std::string& w) { return w.size() == 3; }))
        std::cout << w << ' ';
    std::cout << '\n';
    for (int x : std::views::iota(1, 10) | std::views::as_input | std::views::transform([](int x) { return x * x; }) |
                     std::views::take(4))
        std::cout << x << ' ';
    std::cout << '\n';
    for (auto [i, x] : std::vector<int>{7, 8} | std::views::as_input | std::views::enumerate) std::cout << i << x << ' ';
    std::cout << '\n';
    auto none = std::vector<int>{} | std::views::as_input;
    std::cout << none.empty() << none.size() << '\n';
    std::println("{}", std::views::iota(0, 3) | std::views::as_input);
}
)cpp";
    const std::string out = gpp_has("c++26", "<ranges>", "__cpp_lib_ranges_as_input")
                                ? like_gpp("views_as_input", src, "", false, "c++26")
                                : stdout_of("views_as_input", src);
    CHECK_EQ(out, std::string("246 30\n"
                                 "111\n"
                                 "one two \n"
                                 "1 4 9 16 \n"
                                 "07 18 \n"
                                 "10\n"
                                 "[0, 1, 2]\n"));
}

TEST(any) {
    like_gpp("any",
             R"cpp(#include <any>
#include <iostream>
#include <map>
#include <string>
#include <vector>

                   struct Noisy {
                       int id;
                       Noisy(int i) : id(i) { std::cout << "make " << id << "\n"; }
                       Noisy(const Noisy& o) : id(o.id) { std::cout << "copy " << id << "\n"; }
                       ~Noisy() { std::cout << "drop " << id << "\n"; }
                   };

                   struct Point {
                       int x, y;
                   };

                   std::string describe(const std::any& a) {
                       if (!a.has_value()) return "empty";
                       if (const int* i = std::any_cast<int>(&a)) return "int " + std::to_string(*i);
                       if (const double* d = std::any_cast<double>(&a)) return "double " + std::to_string(*d);
                       if (const std::string* s = std::any_cast<std::string>(&a)) return "string " + *s;
                       if (const char* const* c = std::any_cast<const char*>(&a)) return std::string("chars"
                                                                                                     " ") + *c;
                       if (std::any_cast<Point>(&a)) return "point";
                       return "other";
                   }

                   int main() {
                       std::any a;
                       std::cout << a.has_value() << " " << describe(a) << "\n";
                       a = 42;
                       std::cout << a.has_value() << " " << describe(a) << " " << std::any_cast<int>(a) << "\n";
                       a = 2.5;
                       std::cout << describe(a) << "\n";
                       a = std::string("text");
                       std::cout << describe(a) << " " << std::any_cast<std::string&>(a).size() << "\n";
                       std::any_cast<std::string&>(a) += "!";
                       std::cout << std::any_cast<const std::string&>(a) << "\n";
                       a = "literal";
                       std::cout << describe(a) << "\n";
                       a = Point{3, 4};
                       std::cout << describe(a) << " " << std::any_cast<Point>(a).y << "\n";

                       try {
                           std::any_cast<int>(a);
                       } catch (const std::bad_any_cast& e) {
                           std::cout << "caught: " << e.what() << "\n";
                       }
                       try {
                           std::any empty;
                           std::any_cast<double>(empty);
                       } catch (const std::bad_cast& e) {
                           std::cout << "caught as bad_cast: " << e.what() << "\n";
                       }
                       std::cout << (std::any_cast<int>(&a) == nullptr) << "\n";

                       std::vector<std::any> bag = {1, std::string("two"), 3.0, 'c'};
                       for (const auto& x : bag) std::cout << describe(x) << "; ";
                       std::cout << "\n";

                       std::any b = a;
                       a.reset();
                       std::cout << a.has_value() << b.has_value() << std::any_cast<Point&>(b).x << "\n";
                       a.swap(b);
                       std::cout << a.has_value() << b.has_value() << "\n";

                       std::any c = std::make_any<std::string>(3, 'z');
                       std::cout << std::any_cast<std::string>(c) << "\n";
                       std::string& s = c.emplace<std::string>("emplaced");
                       s += "?";
                       std::cout << std::any_cast<std::string>(c) << "\n";

                       std::map<std::string, std::any> props;
                       props["width"] = 10;
                       props["title"] = std::string("window");
                       props["ratio"] = 1.5;
                       for (const auto& [k, v] : props) std::cout << k << "=" << describe(v) << " ";
                       std::cout << "\n";

                       {
                           std::any n = Noisy(1);
                           std::any m = n;
                           n = 5;
                           std::cout << "switched\n";
                           m.emplace<Noisy>(2);
                           std::cout << "end of block\n";
                       }
                       const std::any ca = 7;
                       std::cout << std::any_cast<int>(ca) + 1 << *std::any_cast<int>(&ca) << "\n";
                   }
             )cpp");
}

TEST(tuple) {
    like_gpp("tuple",
             R"cpp(#include <iostream>
#include <map>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

                   std::tuple<int, std::string, double> record(int id) {
                       return std::make_tuple(id, std::string("item"), id * 1.5);
                   }

                   std::tuple<int, int> divmod(int a, int b) {
                       return {a / b, a % b};
                   }

                   struct Point {
                       int x, y;
                   };

                   int add3(int a, int b, int c) {
                       return a + b + c;
                   }

                   int main() {
                       std::tuple<int, std::string, double> t(1, "one", 1.5);
                       std::cout << std::get<0>(t) << " " << std::get<1>(t) << " " << std::get<2>(t) << "\n";
                       std::get<0>(t) = 7;
                       std::get<std::string>(t) += "!";
                       std::cout << std::get<int>(t) << " " << std::get<1>(t) << " " << std::tuple_size_v<decltype(t)> << "\n";

                       auto r = record(4);
                       std::cout << std::get<0>(r) << std::get<1>(r) << std::get<2>(r) << "\n";

                       auto [q, rem] = divmod(17, 5);
                       std::cout << q << " " << rem << "\n";
                       auto& [id, name, value] = t;
                       id = 9;
                       name = "renamed";
                       std::cout << std::get<0>(t) << " " << std::get<1>(t) << " " << value << "\n";
                       const auto& [ci, cn, cv] = r;
                       std::cout << ci << cn << cv << "\n";

                       int a = 0, b = 0;
                       std::tie(a, b) = divmod(23, 4);
                       std::cout << a << " " << b << "\n";
                       std::tie(a, std::ignore) = std::make_tuple(100, std::string("dropped"));
                       std::cout << a << "\n";
                       std::tie(a, b) = std::make_pair(5, 6);
                       std::cout << a << b << "\n";

                       std::tuple<int, int> p1(1, 2), p2(1, 3), p3(1, 2);
                       std::cout << (p1 == p3) << (p1 != p2) << (p1 < p2) << (p2 < p1) << (p1 <= p3)
                                 << (p2 > p1) << (p1 >= p2) << "\n";
                       std::cout << (std::tie(a, b) < std::tie(b, a)) << "\n";

                       std::vector<std::tuple<std::string, int, int>> people = {
                           {"ann", 30, 170}, {"bob", 25, 180}, std::make_tuple(std::string("cy"), 30, 160)};
                       for (const auto& [n, age, h] : people) std::cout << n << ":" << age << ":" << h << " ";
                       std::cout << "\n";

                       std::map<std::tuple<int, int>, std::string> grid;
                       grid[std::make_tuple(1, 2)] = "a";
                       grid[std::make_tuple(0, 5)] = "b";
                       grid[{1, 0}] = "c";
                       for (const auto& [k, v] : grid) std::cout << std::get<0>(k) << std::get<1>(k) << v << " ";
                       std::cout << "\n";

                       std::cout << std::apply(add3, std::make_tuple(1, 2, 3)) << " "
                                 << std::apply([](const std::string& s, int n) { return s.size() + n; },
                                               std::make_tuple(std::string("abc"), 4))
                                 << "\n";
                       auto printer = [](const auto&... xs) { ((std::cout << xs << ";"), ...); };
                       std::apply([](int x, const std::string& s, double d) { std::cout << x << s << d << "\n"; }, t);

                       std::tuple<> empty;
                       std::cout << std::tuple_size_v<decltype(empty)> << (empty == std::tuple<>()) << "\n";
                       std::tuple<Point, char> pc(Point{1, 2}, 'z');
                       std::cout << std::get<0>(pc).x << std::get<Point>(pc).y << std::get<char>(pc) << "\n";
                       std::cout << std::is_same_v<std::tuple_element_t<1, decltype(t)>, std::string> << "\n";
                       std::tuple<int, int> s1(1, 2), s2(3, 4);
                       s1.swap(s2);
                       std::cout << std::get<0>(s1) << std::get<0>(s2) << "\n";
                       std::tuple<long, std::string> conv(3, "conv");
                       std::tuple<int, int> fromPair = std::make_pair(8, 9);
                       std::cout << std::get<0>(conv) << std::get<1>(conv) << std::get<1>(fromPair) << "\n";
                       std::tuple<int, std::string> dflt;
                       std::cout << std::get<0>(dflt) << "[" << std::get<1>(dflt) << "]\n";
                       (void)printer;
                   }
             )cpp");
}

TEST(tuple_like_bindings_and_tie) {
    like_gpp("tuple2",
             R"cpp(#include <iostream>
#include <map>
#include <string>
#include <tuple>

                   // a class of its own made tuple-like: structured bindings use `tuple_size` and `get`
                   struct Version {
                       int major, minor, patch;
                   };
                   namespace std {
                   template <>
                   struct tuple_size<Version> {
                       static constexpr size_t value = 2;
                   };
                   template <size_t I>
                   struct tuple_element<I, Version> {
                       using type = int;
                   };
                   }  // namespace std
                   template <size_t I>
                   int get(const Version& v) {
                       if constexpr (I == 0)
                           return v.major;
                       else
                           return v.minor * 100 + v.patch;
                   }

                   std::tuple<bool, std::string> parse(const std::string& s) {
                       if (s.empty()) return {false, "empty"};
                       return {true, s + s};
                   }

                   int main() {
                       Version v{1, 2, 3};
                       auto [maj, rest] = v;
                       std::cout << maj << " " << rest << "\n";

                       for (const std::string s : {"", "ab"}) {
                           auto [ok, text] = parse(s);
                           std::cout << ok << ":" << text << " ";
                       }
                       std::cout << "\n";

                       std::map<std::string, std::tuple<int, double>> stats;
                       stats["a"] = std::make_tuple(1, 0.5);
                       stats["b"] = {2, 1.5};
                       for (const auto& [key, val] : stats) {
                           const auto& [count, avg] = val;
                           std::cout << key << count << avg << " ";
                       }
                       std::cout << "\n";

                       std::tuple<std::tuple<int, char>, std::string> nested(std::make_tuple(4, 'q'), "out");
                       std::cout << std::get<1>(std::get<0>(nested)) << std::get<1>(nested) << "\n";

                       const auto ct = std::make_tuple(2, 3);
                       std::apply([](int a, int b) { std::cout << a * b << "\n"; }, ct);
                       int total = 0;
                       std::apply([&](int a, int b) { total = a + b; }, ct);
                       std::cout << total << " " << std::get<0>(ct) << "\n";

                       int x = 1;
                       std::string y = "y";
                       auto refs = std::tie(x, y);
                       std::get<0>(refs) = 42;
                       std::get<1>(refs) += "z";
                       std::cout << x << y << "\n";
                       std::tuple<int, std::string> copy = refs;
                       x = 0;
                       std::cout << std::get<0>(copy) << std::get<1>(copy) << "\n";
                   }
             )cpp");
}

TEST(tuple_cat_and_mixed_comparisons) {
    like_gpp("tuple3",
             R"cpp(#include <iostream>
#include <string>
#include <tuple>
                   int main() {
                       auto t = std::tuple_cat(std::make_tuple(1, 'c'), std::make_tuple(std::string("s")), std::make_tuple(2.5));
                       std::cout << std::tuple_size_v<decltype(t)> << std::get<0>(t) << std::get<1>(t)
                                 << std::get<2>(t) << std::get<3>(t) << "\n";
                       auto [a, b, c, d] = t;
                       std::cout << a << b << c << d << "\n";
                       auto e = std::tuple_cat(std::tuple<>(), std::make_tuple(7));
                       std::cout << std::get<0>(e) << "\n";
                       std::tuple<int> x(1);
                       std::tuple<long> y(2);
                       std::cout << (x == y) << (x < y) << (x != y) << (y > x) << (x <= y) << (x >= y) << "\n";
                       std::tuple<int, std::string> p(1, "a"), q(1, "b");
                       std::cout << (p < q) << (q <= p) << (p == q) << "\n";
                   }
             )cpp");
}

TEST(brace_assignment_const_deduction_and_ordering) {
    like_gpp("brace_assign",
             R"cpp(#include <iostream>
#include <map>
#include <string>
                   struct P {
                       int a, b;
                   };
                   template <typename T>
                   int size_of(T& x) {
                       return sizeof(x);
                   }
                   template <typename T>
                   const char* which(T&) {
                       return "T&";
                   }
                   template <typename T>
                   const char* which(const T&) {
                       return "const T&";
                   }
                   int main() {
                       P p{1, 2};
                       p = {3, 4};
                       int x = 1;
                       x = {5};
                       std::map<std::pair<int, int>, std::string> m;
                       m[{1, 2}] = "one-two";
                       const char c = 'a';
                       int i = 0;
                       const int ci = 1;
                       std::cout << p.a << p.b << x << m[{1, 2}] << size_of(c) << which(i) << which(ci) << "\n";
                   }
             )cpp");
}

TEST(variant) {
    like_gpp(
        "variant",
        R"cpp(#include <iostream>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

              struct Circle {
                  double r;
              };
              struct Rect {
                  double w, h;
              };
              using Shape = std::variant<Circle, Rect>;

              struct Area {
                  double operator()(const Circle& c) const { return 3 * c.r * c.r; }
                  double operator()(const Rect& r) const { return r.w * r.h; }
              };

              struct Noisy {
                  int id;
                  Noisy(int i) : id(i) { std::cout << "make " << id << "\n"; }
                  Noisy(const Noisy& o) : id(o.id) { std::cout << "copy " << id << "\n"; }
                  ~Noisy() { std::cout << "drop " << id << "\n"; }
              };

              using Value = std::variant<int, double, std::string, bool>;

              std::string describe(const Value& v) {
                  return std::visit(
                      [](const auto& x) -> std::string {
                          using T = std::remove_cvref_t<decltype(x)>;
                          if constexpr (std::is_same_v<T, int>)
                              return "int " + std::to_string(x);
                          else if constexpr (std::is_same_v<T, double>)
                              return "double";
                          else if constexpr (std::is_same_v<T, std::string>)
                              return "string " + x;
                          else
                              return x ? "true" : "false";
                      },
                      v);
              }

              int main() {
                  Value v;
                  std::cout << v.index() << " " << std::get<int>(v) << " " << describe(v) << "\n";
                  v = 3.5;
                  std::cout << v.index() << " " << std::get<1>(v) << " " << describe(v) << "\n";
                  v = std::string("text");
                  std::cout << v.index() << " " << std::get<std::string>(v) << " " << describe(v) << "\n";
                  v = "chars";
                  std::cout << v.index() << " " << describe(v) << "\n";
                  v = true;
                  std::cout << v.index() << " " << describe(v) << "\n";
                  v = 42;
                  std::cout << std::holds_alternative<int>(v) << std::holds_alternative<double>(v) << "\n";

                  try {
                      std::get<std::string>(v);
                  } catch (const std::bad_variant_access& e) {
                      std::cout << "caught: " << e.what() << "\n";
                  }
                  try {
                      std::get<2>(v);
                  } catch (const std::exception& e) {
                      std::cout << "caught: " << e.what() << "\n";
                  }

                  if (int* p = std::get_if<int>(&v)) std::cout << "get_if " << *p << "\n";
                  std::cout << (std::get_if<double>(&v) == nullptr) << (std::get_if<0>(&v) != nullptr) << "\n";
                  std::get<int>(v) += 8;
                  std::get<0>(v) *= 2;
                  std::cout << std::get<int>(v) << "\n";

                  std::vector<Shape> shapes = {Circle{1}, Rect{2, 3}, Circle{2}};
                  double total = 0;
                  for (const Shape& s : shapes) total += std::visit(Area{}, s);
                  std::cout << "total " << total << "\n";
                  int circles = 0;
                  for (const auto& s : shapes)
                      std::visit(
                          [&](const auto& x) {
                              circles += std::is_same_v<std::remove_cvref_t<decltype(x)>, Circle>;
                          },
                          s);
                  std::cout << "circles " << circles << "\n";

                  std::variant<int, std::string> a = 5, b = std::string("x"), c = 7;
                  std::cout << (a == c) << (a != c) << (a < c) << (a < b) << (b < a) << (a <= c) << (b >= a)
                            << (a > b) << "\n";
                  c = a;
                  std::cout << (a == c) << "\n";
                  a.swap(b);
                  std::cout << a.index() << b.index() << " " << std::get<std::string>(a) << std::get<int>(b) << "\n";

                  std::variant<std::monostate, int, std::string> m;
                  std::cout << m.index() << std::holds_alternative<std::monostate>(m) << "\n";
                  m.emplace<2>("built");
                  std::cout << std::get<2>(m) << "\n";
                  m.emplace<int>(9);
                  std::cout << std::get<int>(m) << " " << std::variant_size_v<decltype(m)> << " "
                            << std::is_same_v<std::variant_alternative_t<2, decltype(m)>, std::string> << " "
                            << std::variant_npos + 1 << m.valueless_by_exception() << "\n";

                  {
                      std::variant<int, Noisy> n = Noisy(1);
                      std::variant<int, Noisy> n2 = n;
                      n = 4;
                      std::cout << "switched\n";
                      n2.emplace<Noisy>(2);
                      std::cout << "end of block\n";
                  }

                  const Value cv = std::string("const");
                  std::cout << std::get<std::string>(cv) << " " << *std::get_if<2>(&cv) << " " << describe(cv) << "\n";
                  std::variant<long, std::string> l = 3;
                  std::cout << l.index() << "\n";
              }
        )cpp");
}

TEST(variant_valueless_and_auto_ref) {
    like_gpp(
        "variant2",
        R"cpp(#include <iostream>
#include <map>
#include <type_traits>
#include <string>
#include <variant>
#include <vector>

              struct Thrower {
                  Thrower(int n) {
                      if (n < 0) throw std::string("negative");
                  }
              };

              struct Heavy {
                  std::string name;
                  Heavy(int n) : name("heavy") {
                      if (n < 0) throw std::string("heavy failed");
                  }
              };

              struct Counter {
                  std::vector<int> items;
                  int calls = 0;
                  auto& data() {
                      ++calls;
                      return items;
                  }
                  const auto& first() const { return items[0]; }
              };

              using Token = std::variant<std::monostate, long, char, std::string>;

              std::vector<Token> lex(const std::string& s) {
                  std::vector<Token> out;
                  size_t i = 0;
                  while (i < s.size()) {
                      char c = s[i];
                      if (c == ' ') {
                          ++i;
                      } else if (c >= '0' && c <= '9') {
                          long n = 0;
                          while (i < s.size() && s[i] >= '0' && s[i] <= '9') n = n * 10 + (s[i++] - '0');
                          out.push_back(n);
                      } else if (c >= 'a' && c <= 'z') {
                          std::string w;
                          while (i < s.size() && s[i] >= 'a' && s[i] <= 'z') w += s[i++];
                          out.push_back(w);
                      } else {
                          out.push_back(c);
                          ++i;
                      }
                  }
                  out.push_back(std::monostate{});
                  return out;
              }

              struct Printer {
                  void operator()(std::monostate) const { std::cout << "<end>"; }
                  void operator()(long n) const { std::cout << "num(" << n << ")"; }
                  void operator()(char c) const { std::cout << "op(" << c << ")"; }
                  void operator()(const std::string& s) const { std::cout << "id(" << s << ")"; }
              };

              int main() {
                  for (const Token& t : lex("x1 + 42*(y - 7)")) std::visit(Printer{}, t);
                  std::cout << "\n";

                  std::variant<int, Thrower> v = 5;
                  try {
                      v.emplace<Thrower>(-1);
                  } catch (const std::string& e) {
                      std::cout << "thrown: " << e << " valueless " << v.valueless_by_exception() << " "
                                << (v.index() == std::variant_npos) << "\n";
                  }
                  try {
                      std::get<int>(v);
                  } catch (const std::bad_variant_access& e) {
                      std::cout << e.what() << "\n";
                  }
                  try {
                      std::visit([](const auto&) { return 0; }, v);
                  } catch (const std::bad_variant_access& e) {
                      std::cout << e.what() << "\n";
                  }
                  std::variant<std::string, Heavy> h = std::string("before");
                  try {
                      h.emplace<Heavy>(-1);
                  } catch (const std::string& e) {
                      std::cout << e << " valueless " << h.valueless_by_exception() << " "
                                << (h.index() == std::variant_npos) << "\n";
                  }
                  try {
                      std::get<std::string>(h);
                  } catch (const std::bad_variant_access& e) {
                      std::cout << e.what() << "\n";
                  }
                  try {
                      std::visit([](const auto&) { return 0; }, h);
                  } catch (const std::bad_variant_access& e) {
                      std::cout << e.what() << "\n";
                  }
                  auto h3 = h;
                  std::cout << h3.valueless_by_exception() << "\n";
                  h = std::string("after");
                  std::cout << h.valueless_by_exception() << std::get<0>(h) << "\n";
                  std::cout
                      << std::is_trivially_copyable_v<
                             int> << std::is_trivially_copyable_v<Thrower> << std::is_trivially_copyable_v<Heavy> << std::is_trivially_copyable_v<std::string> << std::is_trivially_copyable_v<int[3]> << std::is_trivially_copyable_v<int*> << "\n";
                  v = 8;
                  std::cout << v.valueless_by_exception() << std::get<0>(v) << "\n";

                  Counter c;
                  c.data().push_back(3);
                  c.data().push_back(4);
                  std::cout << c.items.size() << c.calls << c.first() << "\n";

                  std::map<std::string, std::variant<int, std::string>> config;
                  config["port"] = 8080;
                  config["host"] = std::string("example");
                  for (const auto& [k, val] : config) {
                      std::cout << k << "=";
                      if (const int* p = std::get_if<int>(&val))
                          std::cout << *p;
                      else
                          std::cout << std::get<std::string>(val);
                      std::cout << " ";
                  }
                  std::cout << "\n";
                  std::variant<int, double> num = 2;
                  num = 2.5;
                  double sum = std::visit([](auto x) { return static_cast<double>(x) * 2; }, num);
                  std::cout << sum << " " << std::get<double>(num) << "\n";
              }
        )cpp");
}

TEST(variant_alternative_choice) {
    // as in C++20: the same type, else a conversion that does not narrow
    like_gpp("variant_choice",
             R"cpp(#include <iostream>
#include <string>
#include <variant>
                   int main() {
                       std::variant<long, std::string> a = 1;
                       std::variant<double, std::string> b = 2.5f;
                       std::variant<long, std::string> c = 1u;
                       std::variant<int, std::string> d = (short)1;
                       std::variant<long, double> e = 1;
                       std::variant<bool, std::string> f = "x";
                       std::variant<bool, int> g = 1;
                       std::cout << a.index() << b.index() << c.index() << d.index() << e.index() << f.index()
                                 << g.index() << "\n";
                   }
             )cpp");
}

TEST(alias_in_partial_specialization) {
    like_gpp("alias_partial",
             R"cpp(#include <iostream>
                   template <unsigned long I, typename... Ts>
                   struct At {};
                   template <typename T, typename... Rest>
                   struct At<0, T, Rest...> {
                       using type = T;
                   };
                   template <unsigned long I, typename T, typename... Rest>
                   struct At<I, T, Rest...> {
                       using type = typename At<I - 1, Rest...>::type;
                   };
                   int main() {
                       typename At<1, int, double, char>::type d = 2.5;
                       typename At<2, int, double, char>::type c = 'x';
                       std::cout << d << c << "\n";
                   }
             )cpp");
}

TEST(string_view) {
    like_gpp("string_view",
             R"cpp(#include <format>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

                   size_t count_vowels(std::string_view s) {
                       size_t n = 0;
                       for (char c : s)
                           if (std::string_view("aeiou").find(c) != std::string_view::npos) ++n;
                       return n;
                   }

                   std::vector<std::string_view> split(std::string_view s, char sep) {
                       std::vector<std::string_view> parts;
                       for (;;) {
                           size_t at = s.find(sep);
                           parts.push_back(s.substr(0, at));
                           if (at == std::string_view::npos) break;
                           s.remove_prefix(at + 1);
                       }
                       return parts;
                   }

                   std::string_view trim(std::string_view s) {
                       size_t first = s.find_first_not_of(" \t");
                       if (first == std::string_view::npos) return {};
                       size_t last = s.find_last_not_of(" \t");
                       return s.substr(first, last - first + 1);
                   }

                   int sign(int v) {
                       return v < 0 ? -1 : v > 0 ? 1 : 0;
                   }

                   int main() {
                       std::string text = "hello, wonderful world";
                       std::string_view all = text;
                       std::string_view lit = "literal";
                       std::string_view part(text.data() + 7, 9);
                       std::cout << all << " | " << lit << " | " << part << " | " << part.size()
                                 << part.length() << part.empty() << std::string_view().empty() << "\n";
                       std::cout << count_vowels(text) << count_vowels("queue") << count_vowels(part) << "\n";
                       for (std::string_view w : split("a,bb,,ccc", ',')) std::cout << "[" << w << "]";
                       std::cout << "\n";
                       std::cout << "[" << trim("  padded text \t") << "][" << trim("   ") << "]\n";
                       std::cout << all.front() << all.back() << all[4] << all.at(1) << " " << *all.data() << "\n";
                       try {
                           all.at(100);
                       } catch (const std::out_of_range& e) {
                           std::cout << e.what() << "\n";
                       }
                       try {
                           all.substr(30);
                       } catch (const std::out_of_range& e) {
                           std::cout << e.what() << "\n";
                       }
                       std::cout << all.find("wo") << " " << all.find('o') << " " << all.find('o', 5) << " "
                                 << all.rfind('o') << " " << all.rfind("o", 10) << " "
                                 << (all.find("xyz") == std::string_view::npos) << " " << all.find("") << " "
                                 << all.rfind("") << "\n";
                       std::cout << all.find_first_of("lw") << " " << all.find_last_of("lw") << " "
                                 << all.find_first_not_of("hel") << " " << all.find_last_not_of('d') << " "
                                 << all.find_first_of('z') << "\n";
                       std::cout << all.starts_with("hello") << all.starts_with('h') << all.ends_with("world")
                                 << all.ends_with('x') << all.contains("wonder") << all.contains('z') << "\n";
                       std::cout << sign(std::string_view("abc").compare("abd"))
                                 << sign(std::string_view("abc").compare("ab"))
                                 << sign(std::string_view("abc").compare("abc"))
                                 << sign(all.compare(0, 5, "hello")) << "\n";
                       std::string_view a = "apple", b = "banana";
                       std::cout << (a == b) << (a != b) << (a < b) << (a <= b) << (a > b) << (a >= b)
                                 << (a == "apple") << ("apple" == a) << (text == all) << (all == text)
                                 << (text != a) << "\n";
                       std::string copy(part);
                       copy += "!";
                       copy += part.substr(0, 3);
                       copy.append(std::string_view("?"));
                       std::cout << copy << " " << copy.size() << "\n";
                       char buf[8] = {};
                       size_t n = all.copy(buf, 5, 7);
                       std::cout << n << buf << "\n";
                       std::string_view r = all;
                       r.remove_prefix(7);
                       r.remove_suffix(6);
                       std::cout << r << "|" << r.size() << "\n";
                       a.swap(b);
                       std::cout << a << b << "\n";
                       for (auto it = part.end(); it != part.begin();) std::cout << *--it;
                       std::cout << "\n";
                       std::unordered_map<std::string_view, int> counts;
                       for (std::string_view w : split("x y x z x y", ' ')) ++counts[w];
                       std::cout << counts["x"] << counts["y"] << counts["z"] << " " << counts.size() << "\n";
                       std::cout << (std::hash<std::string_view>{}("key") == std::hash<std::string>{}("key")) << "\n";
                       std::cout << std::format("<{}> <{:>8}> <{:-<6}>", lit, part.substr(0, 4), std::string_view("ab")) << "\n";
                   }
             )cpp");
}

TEST(default_arguments_in_function_scope) {
    like_gpp("default_scope",
             R"cpp(#include <iostream>
                   namespace ns {
                   const int base = 10;
                   struct S {
                       int f(int x = k + base) const { return x; }
                       static const int k = 7;
                   };
                   }  // namespace ns
                   struct A {
                       static const int value = 3;
                   };
                   template <typename T>
                   constexpr int get() {
                       return T::value;
                   }
                   static_assert(get<A>() == 3);
                   int main() {
                       int k = 100;  // not seen by the default argument
                       ns::S s;
                       std::cout << s.f() << " " << s.f(1) << " " << k << " " << get<A>() << "\n";
                   }
             )cpp");
}

TEST(span) {
    like_gpp("span",
             R"cpp(#include <array>
#include <iostream>
#include <span>
#include <string>
#include <vector>

                   int sum(std::span<const int> s) {
                       int total = 0;
                       for (int x : s) total += x;
                       return total;
                   }

                   void twice(std::span<int> s) {
                       for (int& x : s) x *= 2;
                   }

                   template <typename T>
                   void show(std::span<T> s) {
                       std::cout << "[";
                       for (size_t i = 0; i < s.size(); ++i) std::cout << (i ? " " : "") << s[i];
                       std::cout << "] size " << s.size() << "\n";
                   }

                   double average(std::span<const double, 3> s) {
                       return (s[0] + s[1] + s[2]) / 3;
                   }

                   int main() {
                       int raw[5] = {1, 2, 3, 4, 5};
                       std::vector<int> v{10, 20, 30};
                       const std::vector<int> cv{7, 8};
                       std::array<int, 4> arr{4, 3, 2, 1};
                       std::cout << sum(raw) << " " << sum(v) << " " << sum(cv) << " " << sum(arr) << "\n";
                       twice(raw);
                       twice(v);
                       twice(arr);
                       show(std::span<int>(raw));
                       show(std::span<int>(v));
                       show(std::span<int>(arr));
                       std::span<int> all(raw);
                       show(all.first(2));
                       show(all.last(2));
                       show(all.subspan(1, 3));
                       show(all.subspan(3));
                       std::span<int, 2> two = all.first<2>();
                       std::cout << two.size() << " " << two.extent << " " << two[1] << " " << all.last<1>()[0] << "\n";
                       std::span<int> part(raw + 1, 2);
                       std::span<int> range(v.data(), v.data() + v.size());
                       std::cout << part.front() << part.back() << " " << range.back() << " " << *range.data()
                                 << " " << range.size_bytes() << " " << range.empty()
                                 << std::span<int>().empty() << "\n";
                       part[0] = 99;
                       std::cout << raw[1] << "\n";
                       std::span<const int> ro = all;
                       std::cout << ro[1] << " " << sum(ro.subspan(2)) << "\n";
                       for (auto it = all.begin(); it != all.end(); ++it) *it += 1;
                       show(all);
                       std::vector<std::string> words{"one", "two", "three"};
                       std::span<std::string> ws(words);
                       ws[1] += "!";
                       show(ws);
                       std::span<const std::string> cws = ws;
                       std::cout << cws.back().size() << words[1] << "\n";
                       double d[3] = {1.0, 2.0, 4.5};
                       std::cout << average(d) << " " << sizeof(std::span<int>) << " "
                                 << (std::span<int>::extent == std::dynamic_extent) << "\n";
                   }
             )cpp");
}

TEST(array_references_and_const_template_arguments) {
    like_gpp("array_refs",
             R"cpp(#include <iostream>
#include <type_traits>
#include <vector>

                   int sum3(const int (&a)[3]) {
                       int s = 0;
                       for (int x : a) s += x;
                       return s;
                   }
                   void twice(int (&a)[3]) {
                       for (int& x : a) x *= 2;
                   }
                   template <typename T, size_t N>
                   size_t len(T (&)[N]) {
                       return N;
                   }
                   template <typename T, size_t N>
                   T last(const T (&a)[N]) {
                       return a[N - 1];
                   }

                   template <typename T>
                   struct Ref {
                       T* p;
                       T& get() const { return *p; }
                   };
                   template <typename T>
                   struct Holder {
                       Ref<T> r;
                   };
                   template <typename T>
                   struct Name {
                       static const char* of() { return "other"; }
                   };
                   template <>
                   struct Name<int*> {
                       static const char* of() { return "int*"; }
                   };
                   template <>
                   struct Name<const int*> {
                       static const char* of() { return "const int*"; }
                   };

                   int main() {
                       int a[3] = {1, 2, 3};
                       twice(a);
                       double d[5] = {1.5};
                       std::cout << sum3(a) << " " << len(a) << len(d) << " " << last(a) << last(d) << " " << sizeof(a) << "\n";
                       const std::vector<int> cv{6};
                       std::vector<int> v{7};
                       Ref<const int> r1{cv.data()};
                       Ref<const int> r2{v.data()};
                       Ref<int> r3{v.data()};
                       Holder<const int> h{{cv.data()}};
                       r3.get() = 8;
                       std::cout << r1.get() << r2.get() << h.r.get() << " " << Name<int*>::of() << " "
                                 << Name<const int*>::of() << " "
                                 << std::is_convertible_v<
                                        int*, const int*> << std::is_convertible_v<const int*, int*> << "\n";
                   }
             )cpp");
}

TEST(array) {
    like_gpp("array",
             R"cpp(#include <array>
#include <iostream>
#include <stdexcept>
#include <string>

                   struct Point {
                       int x, y;
                   };

                   struct Rec {
                       int id[3];
                       Point at;
                       std::string names[2];
                       double w;
                   };

                   template <typename T, size_t N>
                   void show(const std::array<T, N>& a) {
                       for (const auto& x : a) std::cout << x << " ";
                       std::cout << "| " << a.size() << "\n";
                   }

                   int sum(const std::array<int, 4>& a) {
                       int s = 0;
                       for (int x : a) s += x;
                       return s;
                   }

                   std::array<int, 3> make() {
                       return {7, 8, 9};
                   }

                   int main() {
                       std::array<int, 4> a{3, 1, 4, 1};
                       std::array<int, 4> b = {5, 9, 2, 6};
                       std::array<int, 4> z{};
                       std::array<int, 4> partial{1, 2};
                       show(a);
                       show(z);
                       show(partial);
                       std::cout << a[2] << a.at(3) << a.front() << a.back() << *a.data() << a.empty() << a.max_size() << "\n";
                       try {
                           a.at(4);
                       } catch (const std::out_of_range& e) {
                           std::cout << e.what() << "\n";
                       }
                       a[0] = 30;
                       std::get<1>(a) = 10;
                       std::cout << std::get<0>(a) << " " << sum(a) << " " << sum(b) << "\n";
                       std::array<int, 4> c = a;
                       c.back() = 0;
                       std::cout << (c == a) << (c != a) << (c < a) << (a < c) << "\n";
                       a.swap(b);
                       show(a);
                       show(b);
                       a = b;
                       show(a);
                       a.fill(a[1]);
                       show(a);
                       for (auto it = b.begin(); it != b.end(); ++it) *it *= 2;
                       show(b);
                       for (auto it = b.cend(); it != b.cbegin();) std::cout << *--it;
                       std::cout << "\n";
                       show(make());
                       std::array<std::string, 3> words{"one", "two", "three"};
                       words[1] += "!";
                       show(words);
                       std::array<Point, 2> pts{{{1, 2}, {3, 4}}};
                       std::cout << pts[1].x << pts[0].y << "\n";
                       std::array<std::array<int, 3>, 2> grid{{{1, 2, 3}, {4, 5, 6}}};
                       int total = 0;
                       for (const auto& row : grid)
                           for (int v : row) total += v;
                       std::cout << total << " " << grid[1][2] << " " << sizeof(grid) << " "
                                 << sizeof(std::array<char, 5>) << "\n";
                       constexpr std::array<int, 3> k{1, 2, 3};
                       static_assert(k.size() == 3);
                       Rec r1{1, 2, 3, 4, 5, "a", "b", 1.5};
                       Rec r2{{7, 8}, {9, 10}, {"c"}, 2.5};
                       Rec r3{};
                       std::cout << r1.id[2] << r1.at.y << r1.names[1] << r1.w << " " << r2.id[1] << r2.id[2]
                                 << r2.at.x << r2.names[0] << r2.names[1].size() << r2.w << " " << r3.id[0]
                                 << r3.at.x << r3.names[0].size() << r3.w << "\n";
                       auto [p, q, r] = make();
                       std::cout << p + q + r << "\n";
                   }
             )cpp");
}

TEST(stack_and_queue) {
    like_gpp("stack_queue",
             R"cpp(#include <iostream>
#include <list>
#include <queue>
#include <stack>
#include <string>
#include <vector>

                   struct Task {
                       int prio;
                       std::string name;
                   };
                   struct ByPrio {
                       bool operator()(const Task& a, const Task& b) const { return a.prio < b.prio; }
                   };

                   int main() {
                       std::stack<int> s;
                       for (int i = 1; i <= 5; ++i) s.push(i * i);
                       s.emplace(36);
                       std::cout << s.size() << " " << s.top() << "\n";
                       s.top() = 99;
                       while (!s.empty()) {
                           std::cout << s.top() << " ";
                           s.pop();
                       }
                       std::cout << "\n";
                       std::stack<std::string, std::vector<std::string>> words;
                       words.push("a");
                       words.push("b");
                       std::stack<std::string, std::vector<std::string>> other = words;
                       other.push("c");
                       std::cout << (words == other) << (words != other) << (words < other) << other.top() << "\n";
                       words.swap(other);
                       std::cout << words.size() << other.size() << "\n";
                       std::stack<char, std::list<char>> chars;
                       for (char c : std::string("abc")) chars.push(c);
                       std::string reversed;
                       for (; !chars.empty(); chars.pop()) reversed += chars.top();
                       std::cout << reversed << "\n";

                       std::queue<int> q;
                       for (int i = 0; i < 5; ++i) q.push(i * 10);
                       q.emplace(77);
                       std::cout << q.front() << " " << q.back() << " " << q.size() << "\n";
                       q.front() = 5;
                       while (!q.empty()) {
                           std::cout << q.front() << " ";
                           q.pop();
                       }
                       std::cout << "\n";
                       std::queue<std::string, std::list<std::string>> lq;
                       lq.push("x");
                       lq.push("y");
                       lq.pop();
                       std::cout << lq.front() << lq.size() << "\n";

                       std::priority_queue<int> pq;
                       for (int x : {5, 1, 8, 3, 9, 2, 8, 7}) pq.push(x);
                       std::cout << pq.size() << " " << pq.top() << "\n";
                       while (!pq.empty()) {
                           std::cout << pq.top() << " ";
                           pq.pop();
                       }
                       std::cout << "\n";
                       std::priority_queue<int, std::vector<int>, std::greater<int>> minq;
                       for (int x : {5, 1, 8, 3}) minq.push(x);
                       for (; !minq.empty(); minq.pop()) std::cout << minq.top() << " ";
                       std::cout << "\n";
                       // equal priorities come out in the order of libstdc++'s heap
                       std::priority_queue<Task, std::vector<Task>, ByPrio> tasks;
                       const char* names[] = {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l"};
                       for (int i = 0; i < 12; ++i) tasks.push(Task{i % 3, names[i]});
                       tasks.emplace(Task{1, "m"});
                       for (; !tasks.empty(); tasks.pop()) std::cout << tasks.top().prio << tasks.top().name << " ";
                       std::cout << "\n";
                       std::vector<int> data{4, 1, 7, 7, 2, 9, 0, 4};
                       std::priority_queue<int> heap(std::less<int>(), data);
                       for (; !heap.empty(); heap.pop()) std::cout << heap.top() << " ";
                       std::cout << "\n";
                       std::priority_queue<Task, std::vector<Task>, ByPrio> made(
                           ByPrio(), std::vector<Task>{{2, "x"}, {1, "y"}, {2, "z"}, {1, "w"}, {2, "v"}});
                       for (; !made.empty(); made.pop()) std::cout << made.top().name;
                       std::cout << "\n";
                   }
             )cpp");
}

TEST(deque) {
    like_gpp("deque", R"cpp(#include <iostream>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>

                            template <typename T>
                            void show(const std::deque<T>& d) {
                                for (const auto& x : d) std::cout << x << " ";
                                std::cout << "| " << d.size() << "\n";
                            }

                            int main() {
                                std::deque<int> d{3, 4, 5};
                                d.push_front(2);
                                d.push_front(1);
                                d.push_back(6);
                                d.emplace_front(0);
                                d.emplace_back(7);
                                show(d);
                                std::cout << d.front() << d.back() << d[3] << d.at(4) << "\n";
                                try {
                                    d.at(42);
                                } catch (const std::out_of_range& e) {
                                    std::cout << e.what() << "\n";
                                }
                                // references stay valid while elements are added at both ends
                                int& first = d.front();
                                int& last = d.back();
                                for (int i = 0; i < 2000; ++i) {
                                    d.push_front(-i);
                                    d.push_back(100 + i);
                                }
                                first = 1000;
                                last = 2000;
                                std::cout << d.size() << " " << d[1999] << " " << d[2000] << " " << d[2007] << " " << d[2008] << "\n";
                                for (int i = 0; i < 1995; ++i) {
                                    d.pop_front();
                                    d.pop_back();
                                }
                                show(d);
                                auto it = d.begin() + 3;
                                it = d.insert(it, 42);
                                std::cout << *it << " " << (it - d.begin()) << "\n";
                                d.insert(d.end() - 1, 99);
                                show(d);
                                it = d.erase(d.begin() + 1);
                                std::cout << *it << "\n";
                                d.erase(d.begin() + 2, d.begin() + 5);
                                show(d);
                                for (auto r = d.end(); r != d.begin();) std::cout << *--r << " ";
                                std::cout << "\n";
                                auto i2 = d.cbegin();
                                i2 += 2;
                                std::cout << i2[1] << " " << *(i2 - 1) << " " << (d.cend() - i2) << (i2 < d.cend()) << "\n";
                                for (auto& x : d) x *= 2;
                                show(d);

                                std::deque<std::string> words(2, "hi");
                                words.push_front("first");
                                words.resize(5, "yo");
                                show(words);
                                std::deque<std::string> copy = words;
                                copy.pop_front();
                                std::cout << (copy == words) << (copy != words) << (words < copy) << "\n";
                                words = copy;
                                show(words);
                                std::deque<std::string> moved = std::move(copy);
                                std::cout << moved.size() << copy.size() << copy.empty() << "\n";
                                moved.swap(copy);
                                std::cout << moved.size() << copy.size() << "\n";
                                copy.clear();
                                std::cout << copy.empty() << "\n";

                                std::deque<std::unique_ptr<int>> ptrs;
                                ptrs.push_back(std::make_unique<int>(2));
                                ptrs.push_front(std::make_unique<int>(1));
                                ptrs.emplace_back(new int(3));
                                int sum = 0;
                                for (const auto& p : ptrs) sum += *p;
                                std::cout << sum << "\n";
                                std::deque<int> e(4);
                                show(e);
                                std::deque<int>::const_iterator ci = e.begin();
                                std::cout << *ci << "\n";
                            }
    )cpp");
    like_gpp("member_swap", R"cpp(#include <iostream>
#include <string>
#include <utility>

                                  class Buffer {
                                  public:
                                      Buffer(std::string name, int size) : name_(name), size_(size) {}
                                      void swap(Buffer& other) {
                                          std::swap(name_, other.name_);
                                          std::swap(size_, other.size_);
                                      }
                                      void print() const { std::cout << name_ << size_ << "\n"; }

                                  private:
                                      std::string name_;
                                      int size_;
                                  };

                                  int main() {
                                      Buffer a("a", 1), b("b", 2);
                                      a.swap(b);
                                      a.print();
                                      b.print();
                                      std::swap(a, b);
                                      a.print();
                                  }
    )cpp");
}

TEST(list) {
    like_gpp("list", R"cpp(#include <iostream>
#include <list>
#include <memory>
#include <string>

                           template <typename T>
                           void show(const std::list<T>& l) {
                               for (const auto& x : l) std::cout << x << " ";
                               std::cout << "| " << l.size() << "\n";
                           }

                           struct Item {
                               std::string name;
                               int prio;
                           };

                           int main() {
                               std::list<int> l{5, 3, 8, 1};
                               l.push_back(9);
                               l.push_front(0);
                               l.emplace_back(4);
                               l.emplace_front(7);
                               show(l);
                               std::cout << l.front() << l.back() << "\n";
                               auto it = l.begin();
                               ++it;
                               ++it;
                               it = l.insert(it, 42);
                               l.insert(l.end(), 2, 6);
                               show(l);
                               it = l.erase(it);
                               std::cout << *it << "\n";
                               l.pop_front();
                               l.pop_back();
                               show(l);
                               l.sort();
                               show(l);
                               l.reverse();
                               show(l);
                               l.sort(std::greater<int>());
                               show(l);
                               l.push_back(3);
                               l.push_back(3);
                               l.sort();
                               std::cout << l.unique() << " ";
                               show(l);
                               std::cout << l.remove(8) << l.remove_if([](int x) { return x % 2 == 1; }) << " ";
                               show(l);

                               std::list<int> a{1, 4, 7, 10}, b{2, 4, 6, 12};
                               a.merge(b);
                               show(a);
                               show(b);
                               std::list<int> c{100, 200};
                               auto keep = c.begin();
                               a.splice(a.begin(), c);
                               show(a);
                               std::cout << *keep << c.empty() << "\n";
                               std::list<int> d{7, 8, 9};
                               auto nine = --d.end();
                               a.splice(a.end(), d, nine);
                               show(a);
                               show(d);
                               a.splice(a.begin(), d, d.begin(), d.end());
                               show(a);
                               for (auto r = a.end(); r != a.begin();) std::cout << *--r << " ";
                               std::cout << "\n";

                               // stable sort keeps the order of equal elements
                               std::list<Item> items{{"a", 2}, {"b", 1}, {"c", 2},
                                                     {"d", 1}, {"e", 3}, {"f", 1}};
                               items.sort([](const Item& x, const Item& y) { return x.prio < y.prio; });
                               for (const auto& [name, prio] : items) std::cout << name << prio << " ";
                               std::cout << "\n";

                               std::list<std::string> words(3, "hi");
                               words.resize(5, "yo");
                               show(words);
                               words.resize(2);
                               show(words);
                               std::list<std::string> copy = words;
                               copy.front() += "!";
                               std::cout << (copy == words) << (copy != words) << (words < copy) << "\n";
                               copy = std::list<std::string>{"x", "y", "z"};
                               words = copy;
                               show(words);
                               std::list<std::string> moved = std::move(copy);
                               std::cout << moved.size() << copy.size() << "\n";
                               moved.swap(copy);
                               std::cout << moved.size() << copy.size() << "\n";
                               words.clear();
                               std::cout << words.empty() << "\n";

                               std::list<std::unique_ptr<int>> owners;
                               owners.push_back(std::make_unique<int>(5));
                               owners.emplace_back(new int(6));
                               owners.push_front(std::make_unique<int>(4));
                               int sum = 0;
                               for (const auto& p : owners) sum += *p;
                               std::cout << sum << "\n";
                               std::list<int> e(3);
                               show(e);
                               for (int& x : e) x = 2;
                               show(e);
                               std::list<int>::iterator f = e.begin();
                               *f = 1;
                               std::list<int>::const_iterator g = e.cbegin();
                               std::cout << *g << "\n";
                           }
    )cpp");
}

TEST(conversion_between_classes) {
    like_gpp("class_conversion", R"cpp(#include <iostream>
#include <list>
#include <map>
#include <unordered_map>

                                       template <typename T>
                                       struct Box {
                                           T v;
                                       };
                                       template <typename T>
                                       struct View {
                                           View(const Box<T>& b) : v(b.v) {}
                                           T v;
                                       };
                                       int peek(const View<int>& w) {
                                           return w.v;
                                       }

                                       int main() {
                                           Box<int> b{7};
                                           View<int> w = b;
                                           w = Box<int>{8};
                                           std::cout << w.v << peek(b) << "\n";
                                           std::list<int> l{1, 2, 3};
                                           std::list<int>::const_iterator ci = l.begin();
                                           ++ci;
                                           ci = l.begin();
                                           std::cout << *ci << "\n";
                                           std::map<int, int> m{{1, 10}};
                                           std::map<int, int>::const_iterator mc = m.find(1);
                                           std::unordered_map<int, int> u{{2, 20}};
                                           std::unordered_map<int, int>::const_iterator uc = u.begin();
                                           uc = u.find(2);
                                           std::cout << mc->second << uc->second << "\n";
                                       }
    )cpp");
}

TEST(map) {
    like_gpp("map", R"cpp(#include <iostream>
#include <map>
#include <string>
#include <vector>

                          struct Desc {
                              bool operator()(int a, int b) const { return a > b; }
                          };

                          void show(const std::map<std::string, int>& m) {
                              for (const auto& [k, v] : m) std::cout << k << "=" << v << " ";
                              std::cout << m.size() << "\n";
                          }

                          int main() {
                              std::map<std::string, int> m{{"pear", 3}, {"apple", 1}, {"fig", 2}};
                              show(m);
                              m["banana"] = 5;
                              m["apple"] += 10;
                              show(m);
                              std::string words[] = {"b", "a", "c", "a", "b", "a"};
                              std::map<std::string, int> freq;
                              for (const auto& w : words) ++freq[w];
                              show(freq);
                              auto r = m.insert({"fig", 99});
                              std::cout << r.second << r.first->second << "\n";
                              m.insert_or_assign("fig", 7);
                              m.emplace("kiwi", 4);
                              show(m);
                              std::cout << m.count("kiwi") << m.contains("plum") << m.at("pear") << "\n";
                              try {
                                  m.at("plum");
                              } catch (const std::out_of_range& e) {
                                  std::cout << e.what() << "\n";
                              }
                              m.erase("banana");
                              m.erase(m.begin());
                              show(m);
                              auto lb = m.lower_bound("g");
                              std::cout << lb->first << " " << m.upper_bound("kiwi")->first << "\n";
                              std::map<int, std::vector<int>, Desc> d;
                              for (int i = 0; i < 12; ++i) d[i % 5].push_back(i);
                              for (auto it = d.begin(); it != d.end(); ++it) {
                                  std::cout << it->first << ":";
                                  for (int x : it->second) std::cout << x;
                                  std::cout << " ";
                              }
                              std::cout << "\n";
                              std::map<int, int> big;
                              for (int i = 0; i < 3000; ++i) big[i * 7919 % 3001] = i;
                              for (auto it = big.begin(); it != big.end();) {
                                  if (it->first % 2)
                                      it = big.erase(it);
                                  else
                                      ++it;
                              }
                              long s = 0;
                              for (const auto& p : big) s += p.first * 3 + p.second;
                              std::cout << big.size() << " " << s << " " << big.begin()->first << " " << (--big.end())->first << "\n";
                              auto copy = m;
                              copy["zz"] = 0;
                              std::cout << (copy == m) << (copy != m) << "\n";
                              auto moved = std::move(copy);
                              std::cout << moved.size() << copy.size() << copy.empty() << "\n";
                              std::map<int, int>::iterator f = big.find(10);
                              std::cout << (f != big.end()) << " " << (big.find(11) == big.end()) << "\n";
                              m.clear();
                              show(m);
                          }
    )cpp");
}

TEST(multimap_and_multiset) {
    like_gpp("multimap_multiset", R"cpp(#include <iostream>
#include <map>
#include <set>
#include <string>

                                        struct ByLength {
                                            bool operator()(const std::string& a, const std::string& b) const { return a.size() < b.size(); }
                                        };

                                        template <typename C>
                                        void show(const C& c) {
                                            for (const auto& x : c) std::cout << x << " ";
                                            std::cout << "| " << c.size() << "\n";
                                        }

                                        int main() {
                                            std::multiset<int> ms{5, 1, 5, 3, 1, 5};
                                            show(ms);
                                            auto it = ms.insert(3);
                                            std::cout << *it << " " << ms.count(5) << ms.count(1) << ms.count(4) << ms.contains(3) << "\n";
                                            auto [lo, hi] = ms.equal_range(5);
                                            for (auto i = lo; i != hi; ++i) std::cout << *i;
                                            std::cout << "\n";
                                            std::cout << ms.erase(5) << " ";
                                            show(ms);
                                            ms.erase(ms.find(1));
                                            show(ms);
                                            ms.emplace(0);
                                            for (int i = 0; i < 500; ++i) ms.insert(i % 7);
                                            std::cout << ms.size() << " " << ms.count(6) << " " << *ms.lower_bound(4) << " " << *--ms.end() << "\n";

                                            // equal keys keep their insertion order
                                            std::multiset<std::string, ByLength> words{"pear",  "fig",
                                                                                       "kiwi",  "plum",
                                                                                       "apple", "date",
                                                                                       "yam"};
                                            show(words);
                                            words.insert("lime");
                                            show(words);
                                            std::cout << words.count("abcd") << " " << *words.upper_bound("abc") << "\n";

                                            std::multimap<std::string, int> mm{{"b", 2}, {"a", 1}, {"b", 20}, {"c", 3}, {"a", 10}};
                                            mm.insert({"b", 200});
                                            mm.emplace("a", 100);
                                            for (const auto& [k, v] : mm) std::cout << k << v << " ";
                                            std::cout << mm.size() << "\n";
                                            auto range = mm.equal_range("b");
                                            for (auto i = range.first; i != range.second; ++i) i->second += 1;
                                            for (auto i = mm.lower_bound("b"); i != mm.upper_bound("b"); ++i) std::cout << i->second << " ";
                                            std::cout << mm.count("a") << mm.count("z") << "\n";
                                            std::cout << mm.erase("a") << " ";
                                            for (const auto& [k, v] : mm) std::cout << k << v << " ";
                                            std::cout << "\n";
                                            auto f = mm.find("b");
                                            std::cout << f->first << f->second << "\n";
                                            std::multimap<std::string, int> copy = mm;
                                            copy.insert({"b", 2});
                                            std::cout << (copy == mm) << (copy != mm) << copy.size() << mm.size() << "\n";
                                            std::multimap<std::string, int> moved = std::move(copy);
                                            std::cout << moved.size() << copy.size() << "\n";
                                            for (auto i = moved.begin(); i != moved.end();) {
                                                if (i->second % 2 == 0)
                                                    i = moved.erase(i);
                                                else
                                                    ++i;
                                            }
                                            for (const auto& [k, v] : moved) std::cout << k << v << " ";
                                            std::cout << "\n";

                                            std::map<int, int> m{{1, 1}, {2, 4}, {3, 9}};
                                            auto er = m.equal_range(2);
                                            std::cout << er.first->second << er.second->second << "\n";
                                            std::set<int> s{1, 2, 3};
                                            auto sr = s.equal_range(5);
                                            std::cout << (sr.first == s.end()) << (sr.second == s.end()) << "\n";
                                            const std::multimap<int, char> cm{{1, 'x'}, {1, 'y'}};
                                            for (auto [b, e] = cm.equal_range(1); b != e; ++b) std::cout << b->second;
                                            std::cout << "\n";
                                        }
    )cpp");
}

TEST(unordered_map) {
    like_gpp("unordered_map", R"cpp(#include <iostream>
#include <string>
#include <unordered_map>

                                    int main() {
                                        std::unordered_map<int, int> m;
                                        for (int i = 0; i < 40; ++i) m[(i * 37) % 101] = i;
                                        std::cout << m.size() << " " << m.bucket_count() << "\n";
                                        for (const auto& p : m) std::cout << p.first << ":" << p.second << " ";
                                        std::cout << "\n";
                                        m.erase(37);
                                        m.erase(m.begin());
                                        std::cout << m.count(37) << m.contains(74) << " " << m.at(74) << "\n";
                                        for (auto it = m.begin(); it != m.end(); ++it) std::cout << it->first << " ";
                                        std::cout << "\n";
                                        std::unordered_map<std::string, int> w;
                                        std::string text[] = {"the", "quick", "brown", "fox", "jumps", "over",
                                                              "the", "lazy",  "dog",   "the", "fox"};
                                        for (const auto& t : text) ++w[t];
                                        for (const auto& p : w) std::cout << p.first << "=" << p.second << " ";
                                        std::cout << w.bucket_count() << "\n";
                                        auto r = w.insert({"cat", 7});
                                        std::cout << r.second << " " << r.first->first << "\n";
                                        r = w.insert(std::make_pair(std::string("cat"), 8));
                                        std::cout << r.second << " " << r.first->second << "\n";
                                        auto c = w;
                                        c["zebra"] = 1;
                                        std::cout << (c == w) << " " << c.size() << w.size() << "\n";
                                        for (const auto& p : c) std::cout << p.first << " ";
                                        std::cout << "\n";
                                        w.reserve(100);
                                        std::cout << w.bucket_count() << "\n";
                                        for (const auto& p : w) std::cout << p.first << " ";
                                        std::cout << "\n";
                                        try {
                                            w.at("nope");
                                        } catch (const std::out_of_range& e) {
                                            std::cout << "caught " << e.what() << "\n";
                                        }
                                        w.clear();
                                        std::cout << w.empty() << w.bucket_count() << "\n";
                                    }
    )cpp");
}

TEST(range_for_over_brace_list) {
    like_gpp("range_for_brace_list", R"cpp(#include <iostream>
#include <string>
#include <vector>
                                           struct Noisy {
                                               int id;
                                               Noisy(int i) : id(i) { std::cout << "make " << id << "\n"; }
                                               Noisy(const Noisy& o) : id(o.id + 10) { std::cout << "copy " << id << "\n"; }
                                               ~Noisy() { std::cout << "drop " << id << "\n"; }
                                           };
                                           int twice(int x) {
                                               return 2 * x;
                                           }
                                           int main() {
                                               for (int x : {3, 1, 4}) std::cout << x;
                                               std::cout << "\n";
                                               for (const char* w : {"to", "be", "or"}) std::cout << w << " ";
                                               std::cout << "\n";
                                               for (const auto& s : {std::string("a"), std::string("bc")}) std::cout << s.size();
                                               std::cout << "\n";
                                               int a = 5, b = 7;
                                               for (auto& v : {a, b, twice(a)}) std::cout << v << " ";
                                               std::cout << "\n";
                                               for (auto v : {1.5, 2.5}) std::cout << v * 2 << " ";
                                               std::cout << "\n";
                                               std::cout << "loop\n";
                                               for (const Noisy& n : {Noisy(1), Noisy(2)}) std::cout << "see " << n.id << "\n";
                                               std::cout << "after\n";
                                               std::vector<int> sums;
                                               for (int i : {1, 2})
                                                   for (int j : {10, 20}) sums.push_back(i + j);
                                               for (int x : sums) std::cout << x << " ";
                                               std::cout << "\n";
                                               for (char c : {'x', 'y'}) {
                                                   if (c == 'y') break;
                                                   std::cout << c;
                                               }
                                               std::cout << "\n";
                                           }
    )cpp");
}

TEST(unordered_set) {
    like_gpp("unordered_set", R"cpp(#include <iostream>
#include <string>
#include <unordered_set>
#include <vector>

                                    enum class Fruit { Apple, Pear, Plum };

                                    struct Point {
                                        int x, y;
                                        bool operator==(const Point& o) const { return x == o.x && y == o.y; }
                                    };
                                    struct PointHash {
                                        size_t operator()(const Point& p) const { return std::hash<int>()(p.x) * 31 + std::hash<int>()(p.y); }
                                    };

                                    template <typename S>
                                    void show(const S& s) {
                                        for (const auto& x : s) std::cout << x << " ";
                                        std::cout << "| " << s.size() << " " << s.bucket_count() << "\n";
                                    }

                                    int main() {
                                        std::unordered_set<int> a{5, 3, 17, 3, 42, 8, 5};
                                        show(a);
                                        for (int i = 0; i < 50; ++i) a.insert(i * 13 % 97);
                                        show(a);
                                        auto r = a.insert(42);
                                        std::cout << r.second << *r.first << "\n";
                                        std::cout << a.erase(13) << a.erase(1000) << a.count(26) << a.contains(13) << "\n";
                                        for (auto it = a.begin(); it != a.end();) {
                                            if (*it % 2)
                                                it = a.erase(it);
                                            else
                                                ++it;
                                        }
                                        show(a);
                                        std::unordered_set<std::string> words;
                                        std::vector<std::string> ws{"to", "be",   "or", "not", "to",
                                                                    "be", "that", "is", "the", "question"};
                                        for (const auto& w : ws) words.insert(w);
                                        show(words);
                                        words.emplace("whether");
                                        words.reserve(64);
                                        show(words);
                                        std::unordered_set<std::string> copy = words;
                                        copy.erase("to");
                                        std::cout << (copy == words) << (copy != words) << copy.size() << "\n";
                                        show(copy);
                                        std::unordered_set<std::string> moved = std::move(copy);
                                        std::cout << moved.size() << copy.size() << copy.empty() << "\n";
                                        copy = moved;
                                        show(copy);
                                        std::unordered_set<char> letters;
                                        for (char c : std::string("mississippi")) letters.insert(c);
                                        show(letters);
                                        std::unordered_set<double> ds{0.5, -1.25, 3e8, 0.0};
                                        show(ds);
                                        std::unordered_set<Fruit> fruits{Fruit::Plum, Fruit::Apple};
                                        std::cout << fruits.count(Fruit::Pear) << fruits.count(Fruit::Plum) << "\n";
                                        std::unordered_set<Point, PointHash> pts{{1, 2}, {2, 1}, {1, 2}};
                                        for (const auto& p : pts) std::cout << p.x << p.y << " ";
                                        std::cout << pts.size() << "\n";
                                        std::unordered_set<int>::iterator f = a.find(26);
                                        std::cout << (f != a.end()) << (a.find(27) == a.end()) << "\n";
                                        a.clear();
                                        show(a);
                                        a.insert(7);
                                        show(a);
                                        std::unordered_set<int> hinted(100);
                                        hinted.insert(1);
                                        show(hinted);
                                    }
    )cpp");
    like_gpp("swap", R"cpp(#include <iostream>
#include <string>
#include <utility>
#include <vector>
                           int main() {
                               int a = 1, b = 2;
                               std::swap(a, b);
                               std::string s = "left", t = "right";
                               std::swap(s, t);
                               std::vector<int> v{1, 2, 3}, w{9};
                               std::swap(v, w);
                               std::cout << a << b << s << t << v.size() << w.size() << "\n";
                           }
    )cpp");
}

TEST(unordered_multimap_and_multiset) {
    like_gpp("unordered_multi", R"cpp(#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>

                                      template <typename C>
                                      void show(const C& c) {
                                          for (const auto& x : c) std::cout << x << " ";
                                          std::cout << "| " << c.size() << " " << c.bucket_count() << "\n";
                                      }
                                      template <typename M>
                                      void show_map(const M& m) {
                                          for (const auto& [k, v] : m) std::cout << k << ":" << v << " ";
                                          std::cout << "| " << m.size() << " " << m.bucket_count() << "\n";
                                      }

                                      int main() {
                                          std::unordered_multiset<int> a{5, 1, 5, 3, 1, 5, 14, 27};
                                          show(a);
                                          a.insert(1);
                                          a.insert(40);
                                          a.emplace(5);
                                          show(a);
                                          for (int i = 0; i < 60; ++i) a.insert(i % 9 * 13);
                                          show(a);
                                          std::cout << a.count(5) << a.count(13) << a.count(2) << a.contains(26) << "\n";
                                          auto [lo, hi] = a.equal_range(26);
                                          int n = 0;
                                          for (auto i = lo; i != hi; ++i) n += *i;
                                          std::cout << n << " " << a.erase(26) << " " << a.erase(1000) << "\n";
                                          show(a);
                                          for (auto it = a.begin(); it != a.end();) {
                                              if (*it % 2)
                                                  it = a.erase(it);
                                              else
                                                  ++it;
                                          }
                                          show(a);

                                          // strings: small tables are searched element by element in
                                          // libstdc++
                                          std::unordered_multiset<std::string> w;
                                          for (const char* s : {"a", "b", "a", "c", "b", "a", "d", "e", "a"}) w.insert(s);
                                          show(w);
                                          for (int i = 0; i < 30; ++i) w.insert(std::string(1, static_cast<char>('a' + i % 6)));
                                          show(w);
                                          std::cout << w.count("a") << w.count("f") << w.count("z") << "\n";
                                          w.erase("b");
                                          show(w);
                                          std::unordered_multiset<std::string> wl{"x", "y", "x",
                                                                                  "z", "y", "x"};
                                          show(wl);

                                          std::unordered_multimap<std::string, int> m{
                                              {"one", 1}, {"two", 2}, {"one", 11}, {"three", 3}, {"two", 22}};
                                          show_map(m);
                                          m.insert({"one", 111});
                                          m.emplace("four", 4);
                                          m.emplace("two", 222);
                                          show_map(m);
                                          for (int i = 0; i < 25; ++i) m.emplace("k" + std::to_string(i % 4), i);
                                          show_map(m);
                                          m.insert({"one", 1111});
                                          show_map(m);
                                          auto r = m.equal_range("two");
                                          for (auto i = r.first; i != r.second; ++i) i->second += 1000;
                                          std::cout << m.count("one") << m.count("k2") << m.count("none") << " " << m.find("k1")->second << "\n";
                                          std::cout << m.erase("k3") << "\n";
                                          show_map(m);

                                          std::unordered_multimap<int, char> im;
                                          for (int i = 0; i < 40; ++i) im.emplace(i % 7, static_cast<char>('a' + i % 26));
                                          show_map(im);
                                          im.rehash(200);
                                          show_map(im);
                                          auto copy = im;
                                          copy.emplace(3, 'z');
                                          std::cout << (copy == im) << (copy != im) << " ";
                                          copy.erase(copy.find(3));
                                          std::unordered_multimap<int, char> same = im;
                                          std::cout << (same == im) << "\n";
                                          auto moved = std::move(copy);
                                          std::cout << moved.size() << copy.size() << "\n";
                                          std::unordered_multiset<int> s1{1, 2, 2, 3}, s2{2, 3, 2, 1}, s3{1, 2, 3, 3};
                                          std::cout << (s1 == s2) << (s1 == s3) << "\n";
                                          std::unordered_map<int, int> um{{1, 2}};
                                          auto er = um.equal_range(1);
                                          std::cout << er.first->second << (er.second == um.end()) << "\n";
                                          std::unordered_set<int> us{4};
                                          std::cout << (us.equal_range(5).first == us.end()) << "\n";
                                      }
    )cpp");
    like_gpp("hash_stress", R"cpp(#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
                                  unsigned seed = 12345;
                                  unsigned rnd() {
                                      seed = seed * 1103515245u + 12345u;
                                      return (seed >> 16) & 0x7fff;
                                  }
                                  int main() {
                                      std::unordered_multimap<std::string, int> mm;
                                      std::unordered_multiset<int> ms;
                                      std::unordered_map<std::string, int> m;
                                      std::unordered_set<long> s;
                                      for (int step = 0; step < 3000; ++step) {
                                          unsigned r = rnd();
                                          std::string key = "k" + std::to_string(r % 37);
                                          if (r % 5 == 0) {
                                              mm.erase(key);
                                              ms.erase(static_cast<int>(r % 41));
                                              m.erase(key);
                                              s.erase(static_cast<long>(r % 300));
                                          } else {
                                              mm.emplace(key, step);
                                              ms.insert(static_cast<int>(r % 41));
                                              m[key] += step;
                                              s.insert(static_cast<long>(r % 300));
                                          }
                                          if (step % 997 == 0) {
                                              mm.rehash(step / 3);
                                              ms.reserve(step / 2);
                                          }
                                      }
                                      unsigned long h = 0;
                                      for (const auto& [k, v] : mm) h = h * 31 + k.size() + static_cast<unsigned long>(v);
                                      for (int x : ms) h = h * 31 + static_cast<unsigned long>(x);
                                      for (const auto& [k, v] : m) h = h * 31 + static_cast<unsigned long>(v) + k[1];
                                      for (long x : s) h = h * 31 + static_cast<unsigned long>(x);
                                      std::cout << mm.size() << " " << mm.bucket_count() << " " << ms.size()
                                                << " " << ms.bucket_count() << " " << m.size() << " "
                                                << s.size() << " " << s.bucket_count() << " " << h << "\n";
                                      int k = 0;
                                      for (const auto& [key, v] : mm)
                                          if (k++ < 15) std::cout << key << "=" << v << " ";
                                      std::cout << "\n";
                                  }
    )cpp");
}

TEST(unordered_map_and_set_keys) {
    like_gpp("unordered_map_keys",
             R"cpp(#include <iostream>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

                   enum Color { Red, Green, Blue };

                   struct Point {
                       int x, y;
                       bool operator==(const Point& o) const { return x == o.x && y == o.y; }
                   };
                   struct PointHash {
                       size_t operator()(const Point& p) const { return std::hash<int>()(p.x) * 31 + std::hash<int>()(p.y); }
                   };
                   struct ByLength {
                       bool operator()(const std::string& a, const std::string& b) const {
                           return a.size() < b.size() || (a.size() == b.size() && a < b);
                       }
                   };

                   void show(const std::unordered_map<std::string, int>& m) {
                       for (const auto& p : m) std::cout << p.first << "=" << p.second << " ";
                       std::cout << "\n";
                   }

                   int main() {
                       std::unordered_map<std::string, int> m{
                           {"one", 1}, {"two", 2}, {"three", 3}, {"a rather long key here", 4}};
                       show(m);
                       std::unordered_map<std::string, int>::iterator it = m.find("two");
                       it->second = 22;
                       show(m);
                       std::unordered_map<int, std::string> big;
                       for (int i = 0; i < 1000; ++i) big[i * 7919 % 10007] = std::to_string(i);
                       std::cout << big.size() << " " << big.bucket_count() << "\n";
                       int n = 0;
                       for (auto i = big.begin(); i != big.end();) {
                           if (i->first % 3 == 0)
                               i = big.erase(i);
                           else
                               ++i;
                           ++n;
                       }
                       std::cout << n << " " << big.size() << "\n";
                       int k = 0;
                       for (const auto& p : big) {
                           if (k++ < 20) std::cout << p.first << " ";
                       }
                       std::cout << "\n";
                       std::unordered_map<Color, int> colors;
                       colors[Blue] = 3;
                       colors[Red] = 1;
                       colors[Green] = 2;
                       for (const auto& p : colors) std::cout << p.first << p.second << " ";
                       std::cout << "\n";
                       std::unordered_map<char, int> chars;
                       for (char c : std::string("hello world")) chars[c]++;
                       for (const auto& p : chars) std::cout << p.first << p.second << " ";
                       std::cout << "\n";
                       std::unordered_map<double, int> ds;
                       ds[1.5] = 1;
                       ds[0.0] = 2;
                       ds[-2.25] = 3;
                       ds[1e10] = 4;
                       for (const auto& p : ds) std::cout << p.first << ":" << p.second << " ";
                       std::cout << "\n";
                       std::unordered_map<Point, std::string, PointHash> pts;
                       pts[Point{1, 2}] = "a";
                       pts[Point{2, 1}] = "b";
                       pts.emplace(Point{3, 3}, "c");
                       for (const auto& p : pts) std::cout << p.first.x << p.first.y << p.second << " ";
                       std::cout << pts.count(Point{2, 1}) << "\n";
                       std::unordered_map<int, std::vector<int>> groups;
                       for (int i = 0; i < 20; ++i) groups[i % 4].push_back(i);
                       for (const auto& g : groups) {
                           std::cout << g.first << ":";
                           for (int v : g.second) std::cout << v << ",";
                           std::cout << " ";
                       }
                       std::cout << "\n";
                       std::set<std::string, ByLength> byLen{"pear", "fig", "banana", "kiwi", "apple"};
                       for (const auto& s : byLen) std::cout << s << " ";
                       std::cout << "\n";
                       std::set<std::pair<int, int>> ps{{2, 1}, {1, 5}, {1, 2}, {2, 1}};
                       for (const auto& p : ps) std::cout << p.first << "," << p.second << " ";
                       std::cout << ps.size() << "\n";
                       std::set<int>::iterator si;
                       std::set<int> s{5, 3, 8};
                       si = s.find(3);
                       std::cout << *si << " " << (s.find(4) == s.end()) << "\n";
                       std::set<int> big2;
                       for (int i = 0; i < 2000; ++i) big2.insert(i * 7919 % 2003);
                       for (int i = 0; i < 2000; i += 2) big2.erase(i);
                       long sum = 0;
                       int prev = -1;
                       bool sorted = true;
                       for (int x : big2) {
                           sum += x;
                           if (x <= prev) sorted = false;
                           prev = x;
                       }
                       std::cout << big2.size() << " " << sum << " " << sorted << "\n";
                       for (auto r = big2.end(); r != big2.begin();) {
                           --r;
                           if (*r < 1990) break;
                           std::cout << *r << " ";
                       }
                       std::cout << "\n";
                       std::set<int> moved = std::move(s);
                       std::cout << moved.size() << s.size() << "\n";
                       auto mm = std::move(m);
                       std::cout << mm.size() << m.size() << "\n";
                       m["new"] = 1;
                       show(m);
                       std::pair<std::string, int> pr = std::make_pair("x", 1);
                       std::cout << pr.first << pr.second << (pr == std::make_pair(std::string("x"), 1)) << "\n";
                   }
             )cpp");
}

TEST(structured_bindings) {
    like_gpp("structured_bindings", R"cpp(#include <iostream>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
                                          struct P {
                                              int x;
                                              double y;
                                              std::string s;
                                          };
                                          P make() {
                                              return P{1, 2.5, "p"};
                                          }
                                          int main() {
                                              auto [x, y, s] = make();
                                              std::cout << x << y << s << "\n";
                                              P p{3, 4.5, "q"};
                                              auto& [a, b, c] = p;
                                              a = 30;
                                              c += "!";
                                              std::cout << p.x << p.s << b << "\n";
                                              const auto [u, v, w] = p;
                                              std::cout << u << v << w << "\n";
                                              int arr[3] = {7, 8, 9};
                                              int& i = arr[0];
                                              int& j = arr[1];
                                              int& k = arr[2];
                                              j = 80;
                                              std::cout << arr[1] << i << k << "\n";
                                              std::pair<int, std::string> pr{1, "one"};
                                              auto&& [n, name] = pr;
                                              std::cout << n << name << "\n";
                                              std::set<std::pair<int, int>> ps{{1, 2}, {0, 5}};
                                              for (auto [l, r] : ps) std::cout << l << r << " ";
                                              std::cout << "\n";
                                              std::unordered_map<int, P> mp;
                                              mp[1] = P{1, 1.5, "a"};
                                              for (auto& [key, val] : mp) {
                                                  auto& [q1, q2, q3] = val;
                                                  q3 = "changed";
                                                  std::cout << key << q1 << q2 << "\n";
                                              }
                                              std::cout << mp[1].s << "\n";
                                          }
    )cpp");
    like_gpp("structured_bindings_map", R"cpp(#include <iostream>
#include <string>
#include <unordered_map>
                                              int main() {
                                                  std::unordered_map<std::string, int> m{{"a", 1}, {"b", 2}};
                                                  for (const auto& [k, v] : m) std::cout << k << v << "\n";
                                                  for (auto& [k, v] : m) v *= 10;
                                                  auto [it, ok] = m.insert({"c", 3});
                                                  std::cout << it->first << ok << m["a"] << "\n";
                                              }
    )cpp");
}

TEST(template_class_keyword) {  // `class` instead of `typename` in a template parameter list
    like_gpp("template_class_keyword", R"cpp(#include <iostream>
                                             template <class T, class U = int>
                                             struct Pair {
                                                 T a;
                                                 U b;
                                             };
                                             template <class... Ts>
                                             int count(Ts...) {
                                                 return sizeof...(Ts);
                                             }
                                             int main() {
                                                 Pair<double> p{1.5, 2};
                                                 std::cout << p.a << p.b << count(1, 'x', 2.0) << "\n";
                                             }
    )cpp");
}

TEST(multiple_files) {
    like_gpp_files("multi", {{"main.cpp", R"cpp(#include <iostream>
#include "shape.hpp"
#include "util.hpp"

                                                namespace {
                                                struct Impl {
                                                    std::string s = "main-impl";
                                                };
                                                int helper() {
                                                    return 42;
                                                }
                                                }  // namespace

                                                static int counter = 1;
                                                const int LIMIT = 20;

                                                int main() {
                                                    std::vector<Shape*> v = make_shapes();
                                                    double total = 0;
                                                    for (const Shape* s : v) total += s->area();
                                                    std::cout << util::banner("total") << " " << total << "\n";
                                                    std::cout << "created=" << created << " version=" << VERSION << "\n";
                                                    std::cout
                                                        << "main: LIMIT=" << LIMIT << " counter=" << counter
                                                        << " helper=" << helper() << " impl=" << Impl{}.s
                                                        << " sq=" << sq(5) << " twice=" << twice(2.5) << "\n";
                                                    std::cout << util::banner("x") << " calls=" << util::calls() << "\n";
                                                    Color c = Color::Green;
                                                    std::cout << (c == Color::Green ? "green" : "red") << "\n";
                                                    free_shapes(v);
                                                    return 0;
                                                }
                              )cpp"},
                             {"shape.cpp", R"cpp(#include "shape.hpp"
#include <iostream>

                                                 int created = 0;

                                                 namespace {
                                                 struct Impl {
                                                     int v = 7;
                                                 };
                                                 int helper() {
                                                     return Impl{}.v;
                                                 }
                                                 }  // namespace

                                                 static int counter = 100;
                                                 const int LIMIT = 10;

                                                 Shape::Shape(std::string name) : name_(std::move(name)) {
                                                     ++created;
                                                     counter += helper();
                                                 }

                                                 Square::Square(double s) : Shape("square"), s_(s) {}
                                                 double Square::area() const {
                                                     return s_ * s_;
                                                 }

                                                 std::vector<Shape*> make_shapes() {
                                                     std::vector<Shape*> v;
                                                     for (int i = 1; i <= 3; ++i) v.push_back(new Square(i));
                                                     std::cout << "shape.cpp: LIMIT=" << LIMIT << " counter=" << counter << " twice=" << twice(LIMIT) << "\n";
                                                     return v;
                                                 }

                                                 void free_shapes(std::vector<Shape*>& v) {
                                                     for (Shape* s : v) delete s;
                                                     v.clear();
                                                 }
                              )cpp"},
                             {"util.cpp", R"cpp(#include "util.hpp"

                                                static int n_calls = 0;

                                                namespace util {
                                                namespace {
                                                std::string frame(const std::string& s) {
                                                    return "[" + s + "]";
                                                }
                                                }  // namespace
                                                std::string banner(const std::string& s) {
                                                    ++n_calls;
                                                    return frame(s);
                                                }
                                                int calls() {
                                                    return n_calls;
                                                }
                                                }  // namespace util
                              )cpp"},
                             {"shape.hpp", R"cpp(#pragma once
#include <string>
#include <vector>
#include "util.hpp"

                                                 const int VERSION = 3;
                                                 extern int created;

                                                 class Shape {
                                                 public:
                                                     explicit Shape(std::string name);
                                                     virtual ~Shape() = default;
                                                     virtual double area() const = 0;
                                                     const std::string& name() const { return name_; }

                                                 private:
                                                     std::string name_;
                                                 };

                                                 class Square : public Shape {
                                                 public:
                                                     explicit Square(double s);
                                                     double area() const override;

                                                 private:
                                                     double s_;
                                                 };

                                                 template <typename T>
                                                 T twice(T x) {
                                                     return x + x;
                                                 }

                                                 inline int sq(int x) {
                                                     return x * x;
                                                 }

                                                 std::vector<Shape*> make_shapes();
                                                 void free_shapes(std::vector<Shape*>& v);
                              )cpp"},
                             {"util.hpp", R"cpp(#ifndef UTIL_HPP
#define UTIL_HPP
#include <string>
                                                namespace util {
                                                std::string banner(const std::string& s);
                                                int calls();
                                                }  // namespace util
                                                enum class Color { Red, Green };
#endif
                              )cpp"}});
    // one function, two definitions: as the linker would, cpp2c rejects it
    try {
        cpp2c::compile(
            std::vector<cpp2c::SourceFile>{{"a.cpp", "int f() { return 1; }\n"},
                                           {"b.cpp", "int f() { return 2; }\nint main() { return f(); }\n"}});
        throw test::Failure{"  two definitions of `f` were accepted"};
    } catch (const cpp2c::CompileError& e) {
        if (std::string(e.what()).find("defined more than once") == std::string::npos)
            throw test::Failure{std::string("  unexpected error: ") + e.what()};
    }
}
