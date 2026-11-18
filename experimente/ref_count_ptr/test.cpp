// Korrektheitstests für ref_count_ptr. Mit -fsanitize=address,undefined übersetzen,
// dann fallen Lecks, doppelte Freigaben und Zugriffe auf Freigegebenes auf.
#include "../../src/ref_count_ptr.hpp"

#include <cassert>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

using cpp2c::make_ref_count_ptr;
using cpp2c::ref_count_ptr;

static int lebend = 0;  // wie viele Zaehler-Objekte gerade existieren

struct Zaehler {
    int wert;
    explicit Zaehler(int w) : wert(w) { ++lebend; }
    ~Zaehler() { --lebend; }
};

int main() {
    {  // Erzeugen, Kopieren, Zerstören
        auto a = make_ref_count_ptr<Zaehler>(42);
        assert(a.use_count() == 1 && a->wert == 42 && lebend == 1);
        {
            ref_count_ptr<Zaehler> b = a;
            assert(a.use_count() == 2 && b == a);
        }
        assert(a.use_count() == 1 && lebend == 1);
    }
    assert(lebend == 0);

    {  // Verschieben fasst den Zähler nicht an
        auto a = make_ref_count_ptr<Zaehler>(1);
        ref_count_ptr<Zaehler> b = std::move(a);
        assert(a == nullptr && !a && b.use_count() == 1);
    }
    assert(lebend == 0);

    {  // Zuweisung, auch an sich selbst
        auto a = make_ref_count_ptr<Zaehler>(1);
        auto b = make_ref_count_ptr<Zaehler>(2);
        b = a;  // altes Objekt 2 wird freigegeben
        assert(lebend == 1 && a.use_count() == 2 && b->wert == 1);
        b = b;
        assert(b.use_count() == 2);
        b = std::move(b);
        assert(lebend == 1);
        a.reset();
        assert(b.use_count() == 1 && b->wert == 1);
    }
    assert(lebend == 0);

    {  // In Containern
        auto a = make_ref_count_ptr<Zaehler>(7);
        std::vector<ref_count_ptr<Zaehler>> v(1000, a);
        assert(a.use_count() == 1001);
        v.resize(10);
        assert(a.use_count() == 11);
        v.clear();
        assert(a.use_count() == 1);
    }
    assert(lebend == 0);

    {  // Mit const T, wie das HideSet in cpp2c
        using Hide = ref_count_ptr<const std::set<std::string>>;
        Hide h = make_ref_count_ptr<const std::set<std::string>>(std::set<std::string>{"A", "B"});
        Hide k = h;
        assert(k->count("A") == 1 && h.use_count() == 2);
        Hide leer;
        assert(leer.get() == nullptr && leer.use_count() == 0);
    }

    {  // Zuweisung, die ihre eigene Quelle freigibt; unvollständiger Typ
        struct Knoten {
            int wert;
            ref_count_ptr<Knoten> next;
        };
        auto p = make_ref_count_ptr<Knoten>(Knoten{1, make_ref_count_ptr<Knoten>(Knoten{2, nullptr})});
        p = p->next;  // Knoten 1 stirbt, mit ihm die Quelle `p->next`
        assert(p->wert == 2 && p.use_count() == 1);
        p = std::move(p->next);
        assert(!p);
    }

    static_assert(sizeof(ref_count_ptr<int>) == sizeof(void*));
    std::puts("Alle ref_count_ptr-Tests bestanden.");
}
