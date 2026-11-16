// Variadische Templates: Parameterpacks, Expansion, sizeof..., Fold-Ausdrücke.
#include <iostream>
using namespace std;

// --- Rekursion über ein Pack: Ende mit einer gewöhnlichen Funktion
void drucke() { cout << endl; }

template <typename T, typename... Rest>
void drucke(const T& erstes, const Rest&... rest) {
    cout << erstes;
    if (sizeof...(rest) > 0) cout << ", ";
    drucke(rest...);
}

// --- Fold-Ausdrücke (C++17)
template <typename... Ts>
auto summe(Ts... werte) {
    return (werte + ... + 0);
}

template <typename... Ts>
bool alle_positiv(Ts... werte) {
    return (... && (werte > 0));
}

template <typename... Ts>
void zeile(const Ts&... werte) {
    ((cout << "[" << werte << "]"), ...);
    cout << endl;
}

template <typename... Ts>
void ausgabe(const Ts&... werte) {
    (cout << ... << werte) << endl;
}

// --- Pack-Expansion mit Muster
int quadrat(int x) { return x * x; }

template <typename... Ts>
int summe_der_quadrate(Ts... werte) {
    return summe(quadrat(werte)...);
}

template <typename... Ts>
int anzahl(Ts... werte) {
    int feld[] = {0, werte...};
    return sizeof...(Ts) + feld[0];
}

// --- Variadische Klassentemplates: Tupel durch Rekursion
template <typename... Ts>
struct Tupel;

template <>
struct Tupel<> {
    static const int groesse = 0;
    void zeige() const { cout << ")" << endl; }
};

template <typename T, typename... Rest>
struct Tupel<T, Rest...> : public Tupel<Rest...> {
    T kopf;
    static const int groesse = 1 + sizeof...(Rest);
    Tupel(T k, Rest... r) : Tupel<Rest...>(r...), kopf(k) {}
    void zeige() const {
        cout << kopf << (sizeof...(Rest) > 0 ? " " : "");
        Tupel<Rest...>::zeige();
    }
};

template <typename... Ts>
Tupel<Ts...> mache_tupel(Ts... werte) {
    return Tupel<Ts...>(werte...);
}

// --- Wert-Packs
template <int... Ns>
struct Summe {
    static const int wert = (Ns + ... + 0);
    static const int anzahl = sizeof...(Ns);
};

template <typename... Ts>
struct Zaehle {
    static const int wert = sizeof...(Ts);
};

int main() {
    drucke(1, 2.5, 'x', "Text", true);
    drucke("allein");
    cout << summe(1, 2, 3, 4) << " " << summe(1.5, 2.5) << " " << summe() << endl;
    cout << alle_positiv(1, 2, 3) << alle_positiv(1, -2, 3) << alle_positiv() << endl;
    zeile(1, "zwei", 3.0);
    ausgabe("a", 1, 'b', 2.5);
    cout << summe_der_quadrate(1, 2, 3) << " " << anzahl(5, 6, 7) << endl;

    Tupel<int, double, const char*> t(1, 2.5, "drei");
    cout << "(";
    t.zeige();
    cout << Tupel<int, double, const char*>::groesse << " " << t.kopf << endl;
    auto u = mache_tupel('a', 42);
    cout << "(";
    u.zeige();

    cout << Summe<1, 2, 3, 4>::wert << " " << Summe<1, 2, 3, 4>::anzahl << " " << Summe<>::wert << " "
         << Zaehle<int, char, double>::wert << endl;
    return 0;
}
