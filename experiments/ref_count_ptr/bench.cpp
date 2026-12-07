// Runtime comparison ref_count_ptr ↔ std::shared_ptr.
//
// std::shared_ptr is measured twice: first while the program has only
// one thread, then after a std::thread has been started once.
// The reason: libstdc++ checks `__libc_single_threaded` and counts without
// atomic instructions in a single-threaded program. After the first thread
// the variable stays `false` forever.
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
inline void keep(T const& v) {  // prevents the optimizer from omitting work
    asm volatile("" : : "r,m"(v) : "memory");
}

template <class F>
double best_ns(long ops, F f) {  // best of 7 runs, in ns per operation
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
[[gnu::noinline]] void by_value(P p) {  // copy in, destruction at the end
    keep(p);
}

template <class P>
struct Token {  // like cpp2c::Token with HideSet, heavily simplified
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

    // 1. create and release (allocation + counter)
    r.make = best_ns(N / 10, [&] {
        for (long i = 0; i < N / 10; ++i) {
            P q = make();
            keep(q);
        }
    });

    // 2. copy as a function argument: one increment, one decrement
    r.call = best_ns(N, [&] {
        for (long i = 0; i < N; ++i) by_value<P>(p);
    });

    // 3. many copies into a vector and gone again
    std::vector<P> v;
    v.reserve(1000);
    r.vec = best_ns(N, [&] {
        for (long i = 0; i < N / 1000; ++i) {
            v.assign(1000, p);
            keep(v.data());
            v.clear();
        }
    });

    // 4. copy a token sequence, as the preprocessor does during macro expansion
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
    std::thread([] {}).join();  // from now on the program counts as multi-threaded
    Results sp2 = run<std::shared_ptr<Obj>>(neu_sp);

    std::printf("ns per operation (lower is better)\n\n");
    std::printf("%-28s %14s %14s %14s\n", "", "ref_count_ptr", "shared_ptr", "shared_ptr");
    std::printf("%-28s %14s %14s %14s\n", "", "", "(1 thread)", "(multi-thread)");
    auto row = [](const char* name, double a, double b, double c) {
        std::printf("%-28s %14.2f %14.2f %14.2f\n", name, a, b, c);
    };
    row("create + release", rc.make, sp1.make, sp2.make);
    row("copy as argument", rc.call, sp1.call, sp2.call);
    row("copies in a vector", rc.vec, sp1.vec, sp2.vec);
    row("copy token vector", rc.tokens, sp1.tokens, sp2.tokens);
    std::printf("\nsizeof: ref_count_ptr %zu, shared_ptr %zu bytes\n", sizeof(ref_count_ptr<Obj>), sizeof(std::shared_ptr<Obj>));
}
