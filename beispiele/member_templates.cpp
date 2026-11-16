// Member-Templates: Methoden- und Konstruktor-Templates in Klassen und Klassentemplates.
#include <iostream>
using namespace std;

// --- Member-Templates in einer gewöhnlichen Klasse
class Protokoll {
public:
    Protokoll(const char* name) : name_(name), zeilen_(0) {}

    template <typename T>
    void schreibe(const T& wert) {
        cout << name_ << "[" << ++zeilen_ << "]: " << wert << endl;
    }

    void schreibe(bool b) {                       // gewöhnliche Methode hat Vorrang
        cout << name_ << "[" << ++zeilen_ << "]: " << (b ? "ja" : "nein") << endl;
    }

    template <typename T, typename... Rest>
    void alle(const T& erstes, const Rest&... rest);   // Definition ausserhalb

    template <typename T>
    static T doppelt(T x) { return x + x; }

    template <typename Ziel>
    Ziel als(double x) const { return static_cast<Ziel>(x); }

    int zeilen() const { return zeilen_; }

private:
    void alle() {}
    const char* name_;
    int zeilen_;
};

template <typename T, typename... Rest>
void Protokoll::alle(const T& erstes, const Rest&... rest) {
    schreibe(erstes);
    alle(rest...);
}

// --- Member-Templates in einem Klassentemplate
template <typename T>
class Box {
public:
    Box(T w) : wert_(w) {}

    template <typename U>
    Box(const Box<U>& andere) : wert_(static_cast<T>(andere.wert())) {    // umwandelnder Konstruktor
        cout << "(umgewandelt) ";
    }

    T wert() const { return wert_; }

    template <typename U>
    Box<U> umwandeln() const;

    template <typename F>
    auto anwenden(F faktor) const { return wert_ * faktor; }

    template <typename U>
    bool operator==(const Box<U>& o) const { return wert_ == o.wert(); }

private:
    T wert_;
};

template <typename T>
template <typename U>
Box<U> Box<T>::umwandeln() const {
    return Box<U>(static_cast<U>(wert_));
}

struct Zaehler {
    int n = 0;
    template <int Schritt>
    void weiter() { n += Schritt; }
};

int main() {
    Protokoll p("log");
    p.schreibe(42);
    p.schreibe(3.5);
    p.schreibe("Text");
    p.schreibe(true);
    p.schreibe<int>('A');
    p.alle(1, 'x', 2.25);
    cout << Protokoll::doppelt(21) << " " << Protokoll::doppelt<double>(1.25) << " " << p.als<int>(9.99) << endl;
    cout << "Zeilen: " << p.zeilen() << endl;

    Box<double> d(3.75);
    Box<int> i = d.umwandeln<int>();
    Box<int> j(d);
    cout << i.wert() << " " << j.wert() << " " << d.anwenden(2) << " " << i.anwenden(1.5) << endl;
    cout << (i == j) << " " << (i == d) << " " << (Box<int>(3) == Box<double>(3.0)) << endl;

    Zaehler z;
    z.weiter<5>();
    z.template weiter<10>();
    cout << z.n << endl;
    return 0;
}
