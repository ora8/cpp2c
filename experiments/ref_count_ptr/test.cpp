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

static int alive = 0;  // how many Counter objects exist right now

struct Counter {
    int value;
    explicit Counter(int w) : value(w) { ++alive; }
    ~Counter() { --alive; }
};

int main() {
    {  // create, copy, destroy
        auto a = make_ref_count_ptr<Counter>(42);
        assert(a.use_count() == 1 && a->value == 42 && alive == 1);
        {
            ref_count_ptr<Counter> b = a;
            assert(a.use_count() == 2 && b == a);
        }
        assert(a.use_count() == 1 && alive == 1);
    }
    assert(alive == 0);

    {  // moving does not touch the counter
        auto a = make_ref_count_ptr<Counter>(1);
        ref_count_ptr<Counter> b = std::move(a);
        assert(a == nullptr && !a && b.use_count() == 1);
    }
    assert(alive == 0);

    {  // assignment, also to itself
        auto a = make_ref_count_ptr<Counter>(1);
        auto b = make_ref_count_ptr<Counter>(2);
        b = a;  // old object 2 is released
        assert(alive == 1 && a.use_count() == 2 && b->value == 1);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wself-assign-overloaded"
#pragma GCC diagnostic ignored "-Wself-move"
        b = b;  // intentional self-assignment
        assert(b.use_count() == 2);
        b = std::move(b);  // intentional self-move
#pragma GCC diagnostic pop
        assert(alive == 1);
        a.reset();
        assert(b.use_count() == 1 && b->value == 1);
    }
    assert(alive == 0);

    {  // in containers
        auto a = make_ref_count_ptr<Counter>(7);
        std::vector<ref_count_ptr<Counter>> v(1000, a);
        assert(a.use_count() == 1001);
        v.resize(10);
        assert(a.use_count() == 11);
        v.clear();
        assert(a.use_count() == 1);
    }
    assert(alive == 0);

    {  // with const T, like the HideSet in cpp2c
        using Hide = ref_count_ptr<const std::set<std::string>>;
        Hide h = make_ref_count_ptr<const std::set<std::string>>(std::set<std::string>{"A", "B"});
        Hide k = h;
        assert(k->count("A") == 1 && h.use_count() == 2);
        Hide leer;
        assert(leer.get() == nullptr && leer.use_count() == 0);
    }

    {  // assignment that releases its own source; incomplete type
        struct Node {
            int value;
            ref_count_ptr<Node> next;
        };
        auto p = make_ref_count_ptr<Node>(Node{1, make_ref_count_ptr<Node>(Node{2, nullptr})});
        p = p->next;  // node 1 dies, and with it the source `p->next`
        assert(p->value == 2 && p.use_count() == 1);
        p = std::move(p->next);
        assert(!p);
    }

    static_assert(sizeof(ref_count_ptr<int>) == sizeof(void*));
    std::puts("All ref_count_ptr tests passed.");
}
