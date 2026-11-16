// Integrationstests: übersetzt C++ mit cpp2c, dann mit dem C-Compiler
// (Warnungen sind Fehler), führt das Programm aus und vergleicht die Ausgabe
// mit `*.erwartet` bzw. mit dem Ergebnis von g++.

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

/// Führt einen Shell-Befehl aus und liefert Exit-Code und Standardausgabe.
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

/// cpp2c + C-Compiler; liefert die Ausgabe des Programms.
std::string stdout_of(const std::string& name, const std::string& src) {
    std::string c_code;
    try {
        c_code = cpp2c::compile(src);
    } catch (const cpp2c::CompileError& e) {
        throw test::Failure{"  cpp2c meldet für " + name + ":\n" + e.render(src, name)};
    }
    fs::path d = work_dir(name);
    write_file(d / "prog.c", c_code);
    RunResult build = run(quote(cc()) + " -std=c11 -Wall -Wextra -Wno-unused-parameter -Werror -o " +
                          quote((d / "prog").string()) + " " + quote((d / "prog.c").string()) + " -lm 2>&1");
    if (build.code != 0) throw test::Failure{"  C-Compiler meldet für " + name + ":\n" + build.out};
    RunResult r = run(quote((d / "prog").string()));
    if (r.code != 0) throw test::Failure{"  " + name + " endete mit Code " + std::to_string(r.code)};
    return r.out;
}

bool have_gpp() { return run("g++ --version >/dev/null 2>&1").code == 0; }

/// Dasselbe Programm mit g++ (ohne optionale Kopier-Elision, wie cpp2c).
std::string gpp_stdout(const std::string& name, const std::string& src) {
    fs::path d = work_dir("gpp-" + name);
    write_file(d / "prog.cpp", src);
    RunResult build = run("g++ -std=c++17 -fno-elide-constructors -w -o " + quote((d / "prog").string()) + " " +
                          quote((d / "prog.cpp").string()) + " 2>&1");
    if (build.code != 0) throw test::Failure{"  g++ lehnt " + name + " ab:\n" + build.out};
    return run(quote((d / "prog").string())).out;
}

/// Prüft, dass cpp2c und g++ dieselbe Ausgabe liefern; gibt sie zurück.
std::string wie_gpp(const std::string& name, const std::string& src) {
    std::string got = stdout_of(name, src);
    if (have_gpp()) {
        std::string want = gpp_stdout(name, src);
        if (got != want) {
            throw test::Failure{"  Ausgabe von " + name + " weicht von g++ ab\n  cpp2c:\n" + got + "\n  g++:\n" + want};
        }
    }
    return got;
}

std::vector<fs::path> beispiele() {
    std::vector<fs::path> v;
    for (const auto& e : fs::directory_iterator(fs::path(CPP2C_SOURCE_DIR) / "beispiele"))
        if (e.path().extension() == ".cpp") v.push_back(e.path());
    std::sort(v.begin(), v.end());
    return v;
}

}  // namespace

// ----- Beispielprogramme -------------------------------------------------------

TEST(beispiele_wie_erwartet) {
    auto files = beispiele();
    CHECK(!files.empty());
    for (const auto& f : files) {
        std::string name = f.stem().string();
        std::string got = stdout_of(name, read_file(f));
        fs::path erw = f;
        erw.replace_extension(".erwartet");
        CHECK(fs::exists(erw));
        if (got != read_file(erw)) throw test::Failure{"  Ausgabe von " + name + " weicht von " + erw.string() + " ab"};
    }
}

TEST(beispiele_wie_gpp) {
    for (const auto& f : beispiele()) wie_gpp(f.stem().string(), read_file(f));
}

// ----- Klassensemantik -----------------------------------------------------------

TEST(reihenfolge_von_konstruktion_und_zerstoerung) {
    CHECK_EQ(wie_gpp("reihenfolge", R"(#include <iostream>
        struct T { const char* n; T(const char* x) : n(x) { std::cout << "+" << n; } ~T() { std::cout << "-" << n; } };
        struct M { T a; T b; M() : b("b"), a("a") {} };   // Deklarationsreihenfolge zählt
        struct B { T t; B() : t("B") {} ~B() { std::cout << "~B"; } };
        struct D : public B { T u; D() : u("D") {} ~D() { std::cout << "~D"; } };
        int main() { { M m; } std::cout << "|"; { D d; } std::cout << "\n"; })"),
             std::string("+a+b-b-a|+B+D~D-D~B-B\n"));
}

TEST(virtuelle_aufrufe_in_konstruktor_und_destruktor) {
    wie_gpp("virtuell_ctor", R"(#include <iostream>
        struct B { B() { wer(); } virtual ~B() { wer(); } virtual void wer() { std::cout << "B "; } };
        struct D : public B { D() { wer(); } ~D() { wer(); } void wer() override { std::cout << "D "; } };
        int main() { B* p = new D(); p->wer(); delete p; std::cout << "\n"; })");
}

TEST(ueberschreiben_ueber_mehrere_stufen_und_basisaufruf) {
    CHECK_EQ(wie_gpp("stufen", R"(#include <iostream>
        class A { public: virtual int f() const { return 1; } int g() const { return f() * 10; } };
        class B : public A { public: int f() const override { return 2; } };
        class C : public B { public: int f() const override { return B::f() + 100; } };
        int zeige(const A& a) { return a.g(); }
        int main() { C c; B b; A a; std::cout << zeige(a) << " " << zeige(b) << " " << zeige(c) << "\n"; })"),
             std::string("10 20 1020\n"));
}

TEST(slicing_und_kopien) {
    wie_gpp("slicing", R"(#include <iostream>
        struct B { int x = 1; virtual int wer() const { return x; } };
        struct D : public B { int y = 2; int wer() const override { return x + y * 10; } };
        int per_wert(B b) { return b.wer(); }
        int per_ref(const B& b) { return b.wer(); }
        int main() { D d; B b = d; std::cout << per_wert(d) << " " << per_ref(d) << " " << b.wer() << "\n"; })");
}

TEST(temporaere_objekte_und_rueckgabe) {
    wie_gpp("temporaer", R"(#include <iostream>
        struct T {
            int v;
            T(int x) : v(x) { std::cout << "+" << v; }
            T(const T& o) : v(o.v) { std::cout << "c" << v; }
            ~T() { std::cout << "-" << v; }
            T plus(const T& o) const { return T(v + o.v); }
        };
        T mach(int x) { return T(x); }
        T benannt(int x) { T t(x); return t; }
        int main() {
            T a = mach(1);
            std::cout << "|";
            T b = benannt(2);
            std::cout << "|" << a.plus(b).v << "|";
            const T& r = mach(7);
            std::cout << r.v << "|\n";
        })");
}

TEST(zuweisung_mit_und_ohne_eigenen_operator) {
    wie_gpp("zuweisung", R"(#include <iostream>
        struct I { int n = 0; I& operator=(const I& o) { n = o.n + 1; std::cout << "="; return *this; } };
        struct H { I i; int k = 5; };
        int main() { H a, b; b.k = 9; a = b; a = b = a; std::cout << a.i.n << " " << a.k << "\n"; })");
}

TEST(verschachtelte_objekte_als_felder) {
    wie_gpp("felder", R"(#include <iostream>
        class Motor { public: Motor(int ps) : ps_(ps) {} int ps() const { return ps_; } private: int ps_; };
        class Auto {
        public:
            Auto(const char* n, int ps) : name_(n), motor_(ps) {}
            void zeige() const { std::cout << name_ << " mit " << motor_.ps() << " PS\n"; }
        private:
            const char* name_;
            Motor motor_;
        };
        int main() { Auto a("Käfer", 34); a.zeige(); Auto b = a; b.zeige(); })");
}

TEST(delete_ueber_basiszeiger_ohne_virtuellen_destruktor) {
    CHECK_EQ(wie_gpp("nichtvirtuell", R"(#include <iostream>
        struct B { ~B() { std::cout << "~B\n"; } };
        struct D : public B { int x; };
        int main() { D* d = new D(); B* b = d; delete b; })"),
             std::string("~B\n"));
}

TEST(schleifen_mit_objekten_und_continue) {
    wie_gpp("schleifen", R"(#include <iostream>
        struct T { int v; T(int x) : v(x) {} ~T() { std::cout << "~" << v << " "; } };
        int main() {
            for (int i = 0; i < 4; i++) { T t(i); if (i == 1) continue; if (i == 3) break; std::cout << "body" << i << " "; }
            int n = 0;
            while (T(n).v < 2) { n++; }
            std::cout << "\n";
        })");
}

TEST_MAIN
