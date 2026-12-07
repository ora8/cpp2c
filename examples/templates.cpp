// Templates: function and class templates, deduction, value parameters.
#include <iostream>
using namespace std;

template <typename T>
T groesster(T a, T b) {
    return a > b ? a : b;
}

template <class T>
void tausche(T& a, T& b) {
    T tmp = a;
    a = b;
    b = tmp;
}

template <typename T, int N>
class Feld {
public:
    Feld() : anzahl_(0) {}
    void hinzu(const T& x) {
        if (anzahl_ < N) daten_[anzahl_++] = x;
    }
    T& operator[](int i) { return daten_[i]; }
    int groesse() const { return anzahl_; }
    int kapazitaet() const { return N; }
    T summe() const;
private:
    T daten_[N];
    int anzahl_;
};

template <typename T, int N>
T Feld<T, N>::summe() const {
    T s = T();
    for (int i = 0; i < anzahl_; i++) s = s + daten_[i];
    return s;
}

template <typename A, typename B = A>
struct Paar {
    A erstes;
    B zweites;
    Paar(A a, B b) : erstes(a), zweites(b) {}
    Paar<B, A> umgedreht() const { return Paar<B, A>(zweites, erstes); }
};

template <typename A, typename B>
ostream& operator<<(ostream& os, const Paar<A, B>& p) {
    return os << "(" << p.erstes << ", " << p.zweites << ")";
}

class Bruch {
public:
    Bruch(int z = 0, int n = 1) : z_(z), n_(n) {}
    Bruch operator+(const Bruch& o) const { return Bruch(z_ * o.n_ + o.z_ * n_, n_ * o.n_); }
    bool operator>(const Bruch& o) const { return z_ * o.n_ > o.z_ * n_; }
    friend ostream& operator<<(ostream& os, const Bruch& b) { return os << b.z_ << "/" << b.n_; }
private:
    int z_, n_;
};

template <typename T>
class Knoten {
public:
    T wert;
    Knoten<T>* naechster;
    Knoten(T w, Knoten* n) : wert(w), naechster(n) {}
};

template <typename T>
class Liste {
public:
    Liste() : kopf_(nullptr), anzahl_(0) { erzeugt++; }
    ~Liste() {
        while (kopf_) {
            Knoten<T>* k = kopf_;
            kopf_ = kopf_->naechster;
            delete k;
        }
    }
    void vorne(T w) {
        kopf_ = new Knoten<T>(w, kopf_);
        anzahl_++;
    }
    void zeige() const {
        for (Knoten<T>* k = kopf_; k; k = k->naechster) cout << k->wert << " ";
        cout << "(" << anzahl_ << " Elemente)" << endl;
    }
    static int erzeugt;
private:
    Knoten<T>* kopf_;
    int anzahl_;
};

template <typename T>
int Liste<T>::erzeugt = 0;

int quadrat(int x) { return x * x; }
template <typename T> T quadrat(T x) { return x * x; }

int main() {
    cout << groesster(3, 7) << " " << groesster(2.5, 1.5) << " " << groesster<double>(1, 2.5) << endl;
    cout << groesster(Bruch(1, 2), Bruch(2, 3)) << endl;

    int a = 1, b = 2;
    tausche(a, b);
    cout << "a = " << a << ", b = " << b << endl;

    Feld<int, 5> f;
    for (int i = 1; i <= 7; i++) f.hinzu(i * 10);
    f[0] = 1;
    cout << "Feld: " << f.groesse() << "/" << f.kapazitaet() << ", Summe " << f.summe() << endl;

    Feld<Bruch, 3> brueche;
    brueche.hinzu(Bruch(1, 2));
    brueche.hinzu(Bruch(1, 3));
    cout << "Bruchsumme " << brueche.summe() << endl;

    Paar<int, double> p(1, 2.5);
    Paar<char> gleich('x', 'y');
    cout << p << " " << p.umgedreht() << " " << gleich << endl;

    Liste<int> zahlen;
    zahlen.vorne(3);
    zahlen.vorne(2);
    zahlen.vorne(1);
    zahlen.zeige();
    Liste<Paar<int, int>> paare;
    paare.vorne(Paar<int, int>(4, 5));
    paare.zeige();
    cout << "Listen<int>: " << Liste<int>::erzeugt << ", Listen<Paar>: " << Liste<Paar<int, int>>::erzeugt << endl;

    cout << quadrat(5) << " " << quadrat(1.5) << " " << quadrat<int>(3) << endl;
    return 0;
}
