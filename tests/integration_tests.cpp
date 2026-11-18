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
std::string stdout_of(const std::string& name, const std::string& src, const cpp2c::CompileOptions& opts = {}) {
    std::string c_code;
    try {
        c_code = cpp2c::compile(src, opts);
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
std::string gpp_stdout(const std::string& name, const std::string& src, const std::string& include_dir = "") {
    fs::path d = work_dir("gpp-" + name);
    write_file(d / "prog.cpp", src);
    std::string inc = include_dir.empty() ? "" : " -I " + quote(include_dir);
    RunResult build = run("g++ -std=c++17 -fno-elide-constructors -w" + inc + " -o " + quote((d / "prog").string()) +
                          " " + quote((d / "prog.cpp").string()) + " 2>&1");
    if (build.code != 0) throw test::Failure{"  g++ lehnt " + name + " ab:\n" + build.out};
    return run(quote((d / "prog").string())).out;
}

/// Prüft, dass cpp2c und g++ dieselbe Ausgabe liefern; gibt sie zurück.
/// `dir`: Ordner der Quelldatei (für `#include "..."`).
std::string wie_gpp(const std::string& name, const std::string& src, const std::string& dir = "") {
    cpp2c::CompileOptions opts;
    if (!dir.empty()) {
        opts.file_name = (fs::path(dir) / (name + ".cpp")).string();
        opts.include_dirs.push_back(dir);
    }
    std::string got = stdout_of(name, src, opts);
    if (have_gpp()) {
        std::string want = gpp_stdout(name, src, dir);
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

/// Beispiele mit `.fehler`-Datei sind absichtlich fehlerhaft: Dort steht die
/// erwartete Fehlerausgabe (mit dem blossen Dateinamen in den `-->`-Zeilen).
bool absichtlich_fehlerhaft(const fs::path& f) {
    fs::path p = f;
    return fs::exists(p.replace_extension(".fehler"));
}

TEST(beispiele_mit_fehlern) {
    int anzahl = 0;
    for (const auto& f : beispiele()) {
        if (!absichtlich_fehlerhaft(f)) continue;
        ++anzahl;
        std::string src = read_file(f);
        cpp2c::CompileOptions opts;
        opts.file_name = f.string();
        std::string got;
        try {
            cpp2c::compile(src, opts);
        } catch (const cpp2c::CompileError& e) {
            got = e.render(src, f.filename().string());
        }
        fs::path erw = f;
        erw.replace_extension(".fehler");
        if (got.empty()) throw test::Failure{"  " + f.string() + " hätte fehlschlagen sollen"};
        if (got != read_file(erw)) {
            throw test::Failure{"  Fehlerausgabe von " + f.string() + " weicht von " + erw.string() + " ab:\n" + got};
        }
    }
    CHECK(anzahl > 0);
}

TEST(beispiele_wie_erwartet) {
    auto files = beispiele();
    CHECK(!files.empty());
    for (const auto& f : files) {
        if (absichtlich_fehlerhaft(f)) continue;
        std::string name = f.stem().string();
        cpp2c::CompileOptions opts;
        opts.file_name = f.string();
        std::string got = stdout_of(name, read_file(f), opts);
        fs::path erw = f;
        erw.replace_extension(".erwartet");
        CHECK(fs::exists(erw));
        if (got != read_file(erw)) throw test::Failure{"  Ausgabe von " + name + " weicht von " + erw.string() + " ab"};
    }
}

TEST(beispiele_wie_gpp) {
    for (const auto& f : beispiele())
        if (!absichtlich_fehlerhaft(f)) wie_gpp(f.stem().string(), read_file(f), f.parent_path().string());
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

// ----- Templates -----------------------------------------------------------------

TEST(template_vererbung_virtuell_und_lazy) {
    wie_gpp("template_mix", R"(#include <iostream>
        using namespace std;
        template <typename T> class Basis {
        public:
            Basis(T w) : wert_(w) { cout << "Basis(" << w << ") "; }
            virtual ~Basis() { cout << "~Basis "; }
            virtual T doppelt() const { return wert_ + wert_; }
            T wert() const { return wert_; }
        protected:
            T wert_;
        };
        template <typename T> class Abgeleitet : public Basis<T> {
        public:
            Abgeleitet(T w, T z) : Basis<T>(w), zusatz_(z) {}
            ~Abgeleitet() { cout << "~Abgeleitet "; }
            T doppelt() const override { return Basis<T>::doppelt() + zusatz_; }
        private:
            T zusatz_;
        };
        class Zaehler : public Basis<int> { public: Zaehler() : Basis<int>(100) {} int doppelt() const override { return -1; } };
        template <typename T> class Stapel {
        public:
            Stapel();
            ~Stapel();
            void push(const T& x);
            T pop();
            bool leer() const { return n_ == 0; }
            void nur_fuer_zahlen() { daten_[0] = daten_[0] * 2; }
        private:
            T daten_[8];
            int n_;
        };
        template <typename T> Stapel<T>::Stapel() : n_(0) {}
        template <typename T> Stapel<T>::~Stapel() { cout << "[~Stapel " << n_ << "] "; }
        template <typename T> void Stapel<T>::push(const T& x) { daten_[n_++] = x; }
        template <typename T> T Stapel<T>::pop() { return daten_[--n_]; }
        struct Text { const char* s; Text(const char* x = "") : s(x) {} };
        template <typename T> T summe(Stapel<T>& s) { T x = T(); while (!s.leer()) x = x + s.pop(); return x; }
        int main() {
            Basis<int>* b = new Abgeleitet<int>(3, 4);
            cout << b->doppelt() << " " << b->wert() << endl;
            delete b;
            Zaehler z;
            Basis<int>& r = z;
            cout << r.doppelt() << endl;
            Stapel<int> s;
            for (int i = 1; i <= 4; i++) s.push(i * i);
            s.nur_fuer_zahlen();
            cout << summe(s) << endl;
            Stapel<Text> t;          // nur_fuer_zahlen() wird hier nie übersetzt
            t.push(Text("a"));
            cout << t.pop().s << endl;
        })");
}

TEST(template_deduktion_und_ueberladung) {
    CHECK_EQ(wie_gpp("deduktion", R"(#include <iostream>
        template <typename T, int N> struct Feld { T d[N]; };
        template <typename T, int N> int laenge(const Feld<T, N>& f) { return N; }
        template <typename T> T potenz(T b, int e) { return e == 0 ? T(1) : b * potenz(b, e - 1); }
        template <typename T> void zeige(const T& x) { std::cout << "allgemein:" << x << " "; }
        void zeige(int x) { std::cout << "int:" << x << " "; }
        template <typename T> T groesster(T a, T b) { return a > b ? a : b; }
        int main() {
            Feld<double, 7> f;
            std::cout << laenge(f) << " " << potenz(2, 10) << " " << potenz(1.5, 2) << " ";
            zeige(3); zeige(2.5); zeige('c'); zeige<int>(4);
            std::cout << groesster<double>(1, 2.5) << "\n";
        })"),
             std::string("7 1024 2.25 int:3 allgemein:2.5 allgemein:c allgemein:4 2.5\n"));
}

TEST(template_objekt_arrays_und_kopien) {
    wie_gpp("objektarrays", R"(#include <iostream>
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

TEST(spezialisierungen_mit_objekten) {
    wie_gpp("spez_objekte", R"(#include <iostream>
        using namespace std;
        struct Spur { const char* n; Spur(const char* x) : n(x) { cout << "+" << n << " "; } ~Spur() { cout << "-" << n << " "; } };
        template <class T> class Halter {
        public:
            Halter(T w) : s_("allgemein"), w_(w) {}
            void zeige() const { cout << "Wert " << w_ << endl; }
        private:
            Spur s_;
            T w_;
        };
        template <class T> class Halter<T*> {   // für Zeiger: Ziel zeigen
        public:
            Halter(T* p) : s_("zeiger"), p_(p) {}
            void zeige() const { cout << "zeigt auf " << *p_ << endl; }
        private:
            Spur s_;
            T* p_;
        };
        template <> class Halter<const char*> {
        public:
            Halter(const char* t) : t_(t) {}
            ~Halter();
            void zeige() const { cout << "Text " << t_ << endl; }
        private:
            const char* t_;
        };
        Halter<const char*>::~Halter() { cout << "~Text "; }
        template <class T> struct Zaehler { static int n; void zaehle() { n++; } };
        template <class T> int Zaehler<T>::n = 0;
        template <> void Zaehler<double>::zaehle() { n += 10; }
        int main() {
            int x = 7;
            {
                Halter<int> a(3);
                Halter<int*> b(&x);
                Halter<const char*> c("hallo");
                a.zeige(); b.zeige(); c.zeige();
            }
            cout << endl;
            Zaehler<int> zi; Zaehler<double> zd;
            zi.zaehle(); zi.zaehle(); zd.zaehle();
            cout << Zaehler<int>::n << " " << Zaehler<double>::n << endl;
        })");
}

TEST(konstanten_zur_uebersetzungszeit) {
    CHECK_EQ(wie_gpp("konstanten", R"(#include <iostream>
        template <int N> struct Zweihoch { static const int wert = 2 * Zweihoch<N - 1>::wert; };
        template <> struct Zweihoch<0> { static const int wert = 1; };
        template <int A, int B> struct Max { static const int wert = A > B ? A : B; };
        template <class T, int N> struct Feld { T d[N]; int groesse() const { return N; } };
        const int BASIS = 3;
        int main() {
            Feld<int, Zweihoch<4>::wert> f;
            Feld<char, Max<BASIS, 2 * BASIS>::wert + 1> g;
            int puffer[BASIS * 2];
            puffer[5] = Zweihoch<10>::wert;
            std::cout << f.groesse() << " " << g.groesse() << " " << puffer[5] << "\n";
        })"),
             std::string("16 7 1024\n"));
}

TEST(variadisch_ueberladung_ordnung_und_objekte) {
    wie_gpp("variadisch2", R"(#include <iostream>
using namespace std;

struct Spur {
    int v;
    Spur(int x) : v(x) { cout << "+" << v << " "; }
    Spur(const Spur& o) : v(o.v) { cout << "c" << v << " "; }
    ~Spur() { cout << "-" << v << " "; }
};
ostream& operator<<(ostream& os, const Spur& s) { return os << "S" << s.v; }

template <class T> void f(T x) { cout << "eins "; }
template <class T, class... R> void f(T x, R... r) { cout << "viele(" << sizeof...(R) << ") "; }

template <class... Ts> struct Liste {};
template <class... Ts> int laenge(const Liste<Ts...>& l) { return sizeof...(Ts); }

template <class... Ts> struct Art { static const char* name() { return "allgemein"; } };
template <class T, class... R> struct Art<T, R...> { static const char* name() { return "<T, R...>"; } };
template <class... R> struct Art<int, R...> { static const char* name() { return "<int, R...>"; } };
template <> struct Art<> { static const char* name() { return "<>"; } };

template <class... Ts> void zeige_alle(const Ts&... xs) { ((cout << xs << " "), ...); cout << "| "; }
template <class... Ts> bool irgendeins(Ts... xs) { return (xs || ...); }
template <class... Ts> int produkt(Ts... xs) { return (1 * ... * xs); }

void tu(int x) { cout << "tu" << x << " "; }
template <class... Ts> void fuer_alle(Ts... xs) { (tu(xs), ...); }

template <class T, class... Ts> T erstes(T x, Ts... rest) { return x; }

int main() {
    f(1); f(1, 2); f(1, 'a', 2.5); cout << endl;
    cout << laenge(Liste<int, char, double>()) << " " << laenge(Liste<>()) << endl;
    cout << Art<double, int>::name() << " " << Art<int, double>::name() << " " << Art<int>::name() << " " << Art<>::name() << endl;
    {
        Spur a(1), b(2);
        zeige_alle(a, b, 3);
        cout << endl;
    }
    cout << endl;
    cout << irgendeins() << irgendeins(false, true) << " " << produkt() << " " << produkt(2, 3, 4) << endl;
    fuer_alle(1, 2, 3); cout << endl;
    cout << erstes<int, double, char>(7, 1.5, 'c') << " " << erstes(Spur(9)) << endl;
}
)");
}

TEST(member_templates_vererbung_und_konstruktoren) {
    wie_gpp("member_templates2", R"(#include <iostream>
using namespace std;

struct Basis {
    template <typename T> void zeige(T x) const { cout << "Basis:" << x << " "; }
    template <typename T> T verdoppelt(T x) const { return hilfe<T>(x) * 2; }
    template <typename T> T hilfe(T x) const { return x; }
};

struct Abgeleitet : public Basis {
    void test() const { zeige(1); this->zeige('c'); cout << verdoppelt(2.5) << " "; }
};

struct Verdeckt : public Basis {
    void zeige(int x) const { cout << "Verdeckt:" << x << " "; }   // verdeckt das Basis-Template
};

class Wert {
public:
    template <typename T> Wert(T x);
    int get() const { return v_; }
private:
    int v_;
};
template <typename T> Wert::Wert(T x) : v_(static_cast<int>(x) * 10) {}

template <typename T>
class Huelle {
public:
    Huelle(T x) : x_(x) {}
    template <typename U> Huelle(const Huelle<U>& h);
    T get() const { return x_; }
    template <typename U> void setze(U u) { x_ = static_cast<T>(u); }
private:
    T x_;
};
template <typename T>
template <typename U>
Huelle<T>::Huelle(const Huelle<U>& h) : x_(static_cast<T>(h.get()) + 1) {}

struct Spur {
    int v;
    Spur(int x) : v(x) { cout << "+" << v << " "; }
    Spur(const Spur& o) : v(o.v) { cout << "c" << v << " "; }
    ~Spur() { cout << "-" << v << " "; }
    template <typename T> Spur(T a, T b) : v(static_cast<int>(a + b)) { cout << "T" << v << " "; }
};

int main() {
    Abgeleitet a;
    a.test();
    a.zeige(7);
    cout << endl;
    Verdeckt v;
    v.zeige(3);
    v.zeige(2.5);
    cout << endl;
    Wert w1(4), w2(2.7);
    cout << w1.get() << " " << w2.get() << endl;
    Huelle<double> hd(1.5);
    Huelle<int> hi(hd);
    hi.setze(9.9);
    cout << hi.get() << " " << Huelle<double>(hi).get() << endl;
    {
        Spur s1(1.5, 2.5);
        Spur s2(3, 4);
        Spur s3 = s2;
    }
    cout << endl;
}
)");
}

// ----- Präprozessor ---------------------------------------------------------------

TEST(praeprozessor_include_pfade) {
    fs::path d = work_dir("include");
    fs::create_directories(d / "lib");
    write_file(d / "lib" / "mathe.h", "#pragma once\n#define DOPPELT(x) (2 * (x))\ninline int drei() { return 3; }\n");
    write_file(d / "haupt.h", "#ifndef HAUPT_H\n#define HAUPT_H\n#include <mathe.h>\nint vier() { return DOPPELT(2); }\n#endif\n");
    std::string src = "#include <iostream>\n#include \"haupt.h\"\n#include \"haupt.h\"\n#include <mathe.h>\n"
                      "int main() { std::cout << drei() + vier() << \" \" << DOPPELT(1 + 1) << std::endl; }\n";
    write_file(d / "prog.cpp", src);
    cpp2c::CompileOptions o;
    o.file_name = (d / "prog.cpp").string();
    o.include_dirs.push_back((d / "lib").string());
    CHECK_EQ(stdout_of("include", src, o), std::string("7 4\n"));
    o.defines.emplace_back("ZUSATZ", "40");
    CHECK_EQ(stdout_of("define", "#include <iostream>\nint main() { std::cout << ZUSATZ + 2 << std::endl; }", o),
             std::string("42\n"));
}

TEST(verschachtelte_klassen_ausserhalb_definiert) {
    wie_gpp("verschachtelt2", R"(#include <iostream>
using namespace std;
class A {
public:
    class B;
    struct Basis {
        virtual int f() const { return 1; }
        virtual ~Basis() {}
    };
    struct Abgeleitet : Basis {
        int f() const override { return 2 + geheim(); }
    };
    static int zaehler;
    static int hole() { return zaehler; }
    A() : x_(7) {}
    int lies(const B& b) const;
private:
    int x_;
    static int geheim() { return 40; }
};
class A::B {
public:
    B(int v) : v_(v) { ++zaehler; }
    int summe(const A& a) const { return a.x_ + v_ + hole(); }
    static B mache(int v) { return B(v * 2); }
    int v_;
};
int A::zaehler = 0;
int A::lies(const B& b) const { return b.v_ + x_; }
int main() {
    A a;
    A::B b(3);
    A::B c = A::B::mache(5);
    A::B* p = new A::B(1);
    cout << b.summe(a) << " " << c.v_ << " " << a.lies(*p) << " " << A::hole() << endl;
    delete p;
    A::Abgeleitet d;
    const A::Basis& r = d;
    cout << r.f() << endl;
    A::B tmp = A::B(9);
    cout << tmp.v_ << endl;
    return 0;
}
)");
}

TEST_MAIN
