// Laufzeitvergleich ref_count_ptr ↔ std::shared_ptr.
//
// std::shared_ptr wird zweimal gemessen: zuerst, solange das Programm nur
// einen Thread hat, dann nachdem einmal ein std::thread gestartet wurde.
// libstdc++ prüft nämlich `__libc_single_threaded` und zählt in einem
// einfädigen Programm ohne atomare Befehle. Nach dem ersten Thread bleibt
// die Variable für immer `false`.
#include "../../src/ref_count_ptr.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

using cpp2c::make_ref_count_ptr;
using cpp2c::ref_count_ptr;

struct Obj {
    int x = 1;
};

template <class T>
inline void keep(T const& v) {  // verhindert, dass der Optimierer Arbeit weglässt
    asm volatile("" : : "r,m"(v) : "memory");
}

template <class F>
double best_ns(long ops, F f) {  // bestes von 7 Läufen, in ns pro Operation
    double best = 1e300;
    for (int r = 0; r < 7; ++r) {
        auto t0 = std::chrono::steady_clock::now();
        f();
        auto t1 = std::chrono::steady_clock::now();
        best = std::min(best, std::chrono::duration<double, std::nano>(t1 - t0).count() / ops);
    }
    return best;
}

template <class P>
[[gnu::noinline]] void by_value(P p) {  // Kopie hinein, Zerstörung am Ende
    keep(p);
}

template <class P>
struct Token {  // wie cpp2c::Token mit HideSet, stark vereinfacht
    int kind;
    P hide;
};

struct Results {
    double make, call, vec, tokens;
};

template <class P, class Make>
Results run(Make make) {
    constexpr long N = 20'000'000;
    Results r{};
    P p = make();

    // 1. Erzeugen und Freigeben (Allokation + Zähler)
    r.make = best_ns(N / 10, [&] {
        for (long i = 0; i < N / 10; ++i) {
            P q = make();
            keep(q);
        }
    });

    // 2. Kopie als Funktionsargument: ein Inkrement, ein Dekrement
    r.call = best_ns(N, [&] {
        for (long i = 0; i < N; ++i) by_value<P>(p);
    });

    // 3. Viele Kopien in einen Vektor und wieder weg
    std::vector<P> v;
    v.reserve(1000);
    r.vec = best_ns(N, [&] {
        for (long i = 0; i < N / 1000; ++i) {
            v.assign(1000, p);
            keep(v.data());
            v.clear();
        }
    });

    // 4. Token-Folge kopieren, wie der Präprozessor bei der Makroexpansion
    std::vector<Token<P>> toks(1000, Token<P>{0, p});
    r.tokens = best_ns(N, [&] {
        for (long i = 0; i < N / 1000; ++i) {
            std::vector<Token<P>> copy = toks;
            keep(copy.data());
        }
    });
    return r;
}

int main() {
    auto neu_rc = [] { return make_ref_count_ptr<Obj>(); };
    auto neu_sp = [] { return std::make_shared<Obj>(); };

    Results rc = run<ref_count_ptr<Obj>>(neu_rc);
    Results sp1 = run<std::shared_ptr<Obj>>(neu_sp);
    std::thread([] {}).join();  // ab jetzt gilt das Programm als mehrfädig
    Results sp2 = run<std::shared_ptr<Obj>>(neu_sp);

    std::printf("ns pro Operation (kleiner ist besser)\n\n");
    std::printf("%-28s %14s %14s %14s\n", "", "ref_count_ptr", "shared_ptr", "shared_ptr");
    std::printf("%-28s %14s %14s %14s\n", "", "", "(1 Thread)", "(mehrfädig)");
    auto row = [](const char* name, double a, double b, double c) {
        std::printf("%-28s %14.2f %14.2f %14.2f\n", name, a, b, c);
    };
    row("Erzeugen + Freigeben", rc.make, sp1.make, sp2.make);
    row("Kopie als Argument", rc.call, sp1.call, sp2.call);
    row("Kopien im Vektor", rc.vec, sp1.vec, sp2.vec);
    row("Token-Vektor kopieren", rc.tokens, sp1.tokens, sp2.tokens);
    std::printf("\nsizeof: ref_count_ptr %zu, shared_ptr %zu Bytes\n", sizeof(ref_count_ptr<Obj>), sizeof(std::shared_ptr<Obj>));
}
