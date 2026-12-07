// Correctness tests for ref_count_ptr. Compile with -fsanitize=address,undefined,
// then leaks, double frees and use-after-free are detected.
#include "../../src/ref_count_ptr.hpp"

#include <cassert>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

using cpp2c::make_ref_count_ptr;
using cpp2c::ref_count_ptr;

static int lebend = 0;  // how many Zaehler (counter) objects exist right now

struct Zaehler {
    int wert;
    explicit Zaehler(int w) : wert(w) { ++lebend; }
    ~Zaehler() { --lebend; }
};

int main() {
    {  // create, copy, destroy
        auto a = make_ref_count_ptr<Zaehler>(42);
        assert(a.use_count() == 1 && a->wert == 42 && lebend == 1);
        {
            ref_count_ptr<Zaehler> b = a;
            assert(a.use_count() == 2 && b == a);
        }
        assert(a.use_count() == 1 && lebend == 1);
    }
    assert(lebend == 0);

    {  // moving does not touch the counter
        auto a = make_ref_count_ptr<Zaehler>(1);
        ref_count_ptr<Zaehler> b = std::move(a);
        assert(a == nullptr && !a && b.use_count() == 1);
    }
    assert(lebend == 0);

    {  // assignment, also to itself
        auto a = make_ref_count_ptr<Zaehler>(1);
        auto b = make_ref_count_ptr<Zaehler>(2);
        b = a;  // old object 2 is released
        assert(lebend == 1 && a.use_count() == 2 && b->wert == 1);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wself-assign-overloaded"
#pragma GCC diagnostic ignored "-Wself-move"
        b = b;  // intentional self-assignment
        assert(b.use_count() == 2);
        b = std::move(b);  // intentional self-move
#pragma GCC diagnostic pop
        assert(lebend == 1);
        a.reset();
        assert(b.use_count() == 1 && b->wert == 1);
    }
    assert(lebend == 0);

    {  // in containers
        auto a = make_ref_count_ptr<Zaehler>(7);
        std::vector<ref_count_ptr<Zaehler>> v(1000, a);
        assert(a.use_count() == 1001);
        v.resize(10);
        assert(a.use_count() == 11);
        v.clear();
        assert(a.use_count() == 1);
    }
    assert(lebend == 0);

    {  // with const T, like the HideSet in cpp2c
        using Hide = ref_count_ptr<const std::set<std::string>>;
        Hide h = make_ref_count_ptr<const std::set<std::string>>(std::set<std::string>{"A", "B"});
        Hide k = h;
        assert(k->count("A") == 1 && h.use_count() == 2);
        Hide leer;
        assert(leer.get() == nullptr && leer.use_count() == 0);
    }

    {  // assignment that releases its own source; incomplete type
        struct Knoten {
            int wert;
            ref_count_ptr<Knoten> next;
        };
        auto p = make_ref_count_ptr<Knoten>(Knoten{1, make_ref_count_ptr<Knoten>(Knoten{2, nullptr})});
        p = p->next;  // node 1 dies, and with it the source `p->next`
        assert(p->wert == 2 && p.use_count() == 1);
        p = std::move(p->next);
        assert(!p);
    }

    static_assert(sizeof(ref_count_ptr<int>) == sizeof(void*));
    std::puts("All ref_count_ptr tests passed.");
}
