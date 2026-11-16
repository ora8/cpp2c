// Template-Spezialisierungen: explizit, partiell, Funktionen und Methoden,
// dazu Template-Metaprogrammierung mit Konstanten zur Übersetzungszeit.
#include <iostream>
using namespace std;

// --- Rekursion zur Übersetzungszeit: Fakultät und Fibonacci
template <int N>
struct Fak {
    static const long wert = N * Fak<N - 1>::wert;
};

template <>
struct Fak<0> {
    static const long wert = 1;
};

template <int N>
struct Fib {
    static const int wert = Fib<N - 1>::wert + Fib<N - 2>::wert;
};
template <> struct Fib<0> { static const int wert = 0; };
template <> struct Fib<1> { static const int wert = 1; };

const int GROESSE = Fak<4>::wert;   // 24, als Konstante nutzbar

// --- Typeigenschaften mit partieller Spezialisierung
template <typename T>
struct IstZeiger {
    static const bool wert = false;
};

template <typename T>
struct IstZeiger<T*> {
    static const bool wert = true;
};

template <typename A, typename B>
struct Gleich {
    static const bool wert = false;
};

template <typename T>
struct Gleich<T, T> {
    static const bool wert = true;
};

// --- Partielle Ordnung: die speziellste Spezialisierung gewinnt
template <typename A, typename B>
struct Art {
    static const char* name() { return "allgemein"; }
};

template <typename T>
struct Art<T, int> {
    static const char* name() { return "<T, int>"; }
};

template <typename T>
struct Art<T*, int> {
    static const char* name() { return "<T*, int>"; }
};

// --- Explizite Spezialisierung einer ganzen Klasse
template <typename T>
class Behaelter {
public:
    Behaelter(T w) : wert_(w) {}
    void zeige() const { cout << "Wert " << wert_ << endl; }
    const char* art() const { return "allgemein"; }
private:
    T wert_;
};

template <>
class Behaelter<bool> {
public:
    Behaelter(bool b) : bit_(b ? 1 : 0) {}
    void zeige() const;
    const char* art() const { return "bool, platzsparend"; }
private:
    unsigned char bit_;
};

void Behaelter<bool>::zeige() const { cout << (bit_ ? "wahr" : "falsch") << endl; }   // ohne template<>

// --- Spezialisierung nur einer Methode
template <typename T>
class Kiste {
public:
    Kiste(T w) : w_(w) {}
    void beschreibe() const { cout << "Kiste mit " << w_ << endl; }
private:
    T w_;
};

template <>
void Kiste<double>::beschreibe() const { cout << "Kiste mit Kommazahl " << w_ << endl; }

// --- Funktionstemplates
template <typename T>
const char* typname() { return "unbekannt"; }
template <> const char* typname<int>() { return "int"; }
template <> const char* typname<double>() { return "double"; }

template <typename T>
void drucke(const T& x) { cout << "allgemein: " << x << endl; }

template <>
void drucke(const bool& b) { cout << "bool: " << (b ? "ja" : "nein") << endl; }

// --- Wertparameter mit Spezialisierung
template <typename T, int N>
struct Vektor {
    T d[N];
    static int dimension() { return N; }
    const char* name() const { return "Vektor"; }
};

template <typename T>
struct Vektor<T, 0> {
    static int dimension() { return 0; }
    const char* name() const { return "leerer Vektor"; }
};

int main() {
    cout << "5! = " << Fak<5>::wert << ", 20! = " << Fak<20>::wert << endl;
    cout << "fib(10) = " << Fib<10>::wert << ", fib(30) = " << Fib<30>::wert << endl;
    int feld[GROESSE];
    feld[GROESSE - 1] = 7;
    cout << "GROESSE = " << GROESSE << ", letztes = " << feld[GROESSE - 1] << endl;

    cout << IstZeiger<int>::wert << IstZeiger<int*>::wert << IstZeiger<double**>::wert << " "
         << Gleich<int, int>::wert << Gleich<int, long>::wert << endl;

    cout << Art<double, char>::name() << " " << Art<double, int>::name() << " " << Art<char*, int>::name() << endl;

    Behaelter<int> bi(42);
    Behaelter<bool> bb(true);
    bi.zeige();
    bb.zeige();
    cout << bi.art() << " / " << bb.art() << endl;

    Kiste<int> ki(3);
    Kiste<double> kd(2.5);
    ki.beschreibe();
    kd.beschreibe();

    cout << typname<int>() << " " << typname<double>() << " " << typname<char>() << endl;
    drucke(5);
    drucke(true);
    drucke('x');

    Vektor<double, 3> v3;
    Vektor<int, 0> v0;
    cout << v3.name() << " " << Vektor<double, 3>::dimension() << ", " << v0.name() << " " << Vektor<int, 0>::dimension() << endl;
    return 0;
}
