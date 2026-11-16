// Rundgang durch weitere Sprachmittel.
#include <iostream>
using namespace std;

struct Vektor {            // Aggregat: alles öffentlich, kein Konstruktor
    double x;
    double y;
};

Vektor operator+(const Vektor& a, const Vektor& b) { return Vektor{a.x + b.x, a.y + b.y}; }
Vektor operator*(double k, const Vektor& v) { return Vektor{k * v.x, k * v.y}; }
bool operator==(const Vektor& a, const Vektor& b) { return a.x == b.x && a.y == b.y; }
ostream& operator<<(ostream& os, const Vektor& v) { return os << "<" << v.x << ", " << v.y << ">"; }

class Text {
public:
    Text(const char* s = "") : s_(s), kopien_(0) {}
    Text(const Text& o) : s_(o.s_), kopien_(o.kopien_ + 1) {}
    Text& operator=(const Text& o) {
        s_ = o.s_;
        kopien_ = o.kopien_ + 10;
        return *this;
    }
    int kopien() const { return kopien_; }
    const char* c_str() const { return s_; }
private:
    const char* s_;
    int kopien_;
};

Text erzeuge(const char* s) {
    Text t(s);
    return t;                // benannter Wert: Kopie (ohne NRVO)
}

class Zaehler {
public:
    static int naechster() { return ++stand_; }
    static void zuruecksetzen() { stand_ = 0; }
private:
    static int stand_;
};
int Zaehler::stand_ = 100;

int quadrat(int x) { return x * x; }
double quadrat(double x) { return x * x; }
long summe(int a, int b, int c = 10) { return a + b + c; }

int main() {
    Vektor a{1, 2};
    Vektor b = {3.5, -1};
    Vektor c = a + 2 * b;
    cout << "c = " << c << ", gleich? " << (c == Vektor{8, 0}) << endl;

    Text t = erzeuge("hallo");
    Text u;
    u = t;
    cout << t.c_str() << " " << t.kopien() << " / " << u.kopien() << endl;

    cout << Zaehler::naechster() << " " << Zaehler::naechster() << endl;
    Zaehler::zuruecksetzen();
    cout << Zaehler::naechster() << endl;

    cout << quadrat(7) << " " << quadrat(1.5) << " " << summe(1, 2) << " " << summe(1, 2, 3) << endl;

    auto zahl = 42;
    auto halb = zahl / 4.0;
    unsigned int u32 = 4000000000u;
    long long gross = 1LL << 40;
    char zeichen = 'A' + 2;
    bool wahr = zahl > 40;
    cout << zahl << " " << halb << " " << u32 << " " << gross << " " << zeichen << " " << wahr << endl;
    cout << 'x' << ' ' << (int)zeichen << " " << static_cast<double>(7) / 2 << " " << 1e6 << " " << 0.1 << endl;

    int werte[] = {5, 3, 8, 1};
    int n = 4;
    for (int i = 0; i < n - 1; i++)
        for (int j = 0; j < n - 1 - i; j++)
            if (werte[j] > werte[j + 1]) {
                int tmp = werte[j];
                werte[j] = werte[j + 1];
                werte[j + 1] = tmp;
            }
    int* p = werte;
    cout << "sortiert:";
    do {
        cout << " " << *p;
        p++;
    } while (p != werte + n);
    cout << endl;

    int k = 0;
    while (true) {
        k += 3;
        if (k % 2 == 0) continue;
        if (k > 20) break;
    }
    cout << "k = " << k << ", Rest " << -7 % 3 << ", Ternär " << (k > 10 ? "gross" : "klein") << endl;
    return 0;
}
