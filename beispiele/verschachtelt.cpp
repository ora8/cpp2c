// Verschachtelte Klassen: in Klassen und in Klassentemplates.
#include <iostream>
using namespace std;

class Bank {
public:
    class Konto {                       // öffentliche verschachtelte Klasse
    public:
        Konto(const char* inhaber, long saldo) : inhaber_(inhaber), saldo_(saldo) { ++anzahl; }
        void zeige() const;
        long saldo() const { return saldo_; }
    private:
        const char* inhaber_;
        long saldo_;
        friend class Bank;
    };

    Bank() : n_(0) {}
    void eroeffne(const char* inhaber, long saldo) {
        if (n_ < 4) konten_[n_++] = new Konto(inhaber, saldo);
    }
    ~Bank() {
        for (int i = 0; i < n_; i++) delete konten_[i];
    }
    long summe() const;
    void zinsen(int prozent) {
        for (int i = 0; i < n_; i++) konten_[i]->saldo_ += konten_[i]->saldo_ * prozent / 100;
    }
    Konto* erstes() { return konten_[0]; }

    static int anzahl;
    static const char* waehrung() { return "CHF"; }

private:
    struct Pruefer;                     // nur vorwärts deklariert
    Konto* konten_[4];
    int n_;
};

int Bank::anzahl = 0;

void Bank::Konto::zeige() const {      // Methode der verschachtelten Klasse
    // verschachtelte Klassen sehen die statischen Elemente der äusseren direkt
    cout << inhaber_ << ": " << saldo_ << " " << waehrung() << " (" << anzahl << " Konten)" << endl;
}

long Bank::summe() const {
    long s = 0;
    for (int i = 0; i < n_; i++) s += konten_[i]->saldo();
    return s;
}

// --- Verschachtelte Klassen in einem Klassentemplate: Liste mit Iterator
template <typename T>
class Liste {
    struct Knoten {                     // privat
        T wert;
        Knoten* naechster;
        Knoten(T w, Knoten* n) : wert(w), naechster(n) {}
    };

public:
    class Iterator {
    public:
        Iterator(Knoten* k) : k_(k) {}
        bool gueltig() const { return k_ != nullptr; }
        T& wert() { return k_->wert; }
        void weiter() { k_ = k_->naechster; }
    private:
        Knoten* k_;
    };

    Liste() : kopf_(nullptr), groesse_(0) {}
    ~Liste() {
        while (kopf_) {
            Knoten* k = kopf_;
            kopf_ = kopf_->naechster;
            delete k;
        }
    }
    void vorne(T w) {
        kopf_ = new Knoten(w, kopf_);
        groesse_++;
    }
    Iterator anfang() const { return Iterator(kopf_); }
    int groesse() const { return groesse_; }

private:
    Knoten* kopf_;
    int groesse_;
};

template <typename T>
T summe(const Liste<T>& l) {
    T s = T();
    for (typename Liste<T>::Iterator it = l.anfang(); it.gueltig(); it.weiter()) s = s + it.wert();
    return s;
}

struct Aussen {
    struct Mitte {
        struct Innen {
            int tiefe() const { return 3; }
        };
        Innen innen;
    };
    Mitte mitte;
};

int main() {
    Bank b;
    b.eroeffne("Anna", 1000);
    b.eroeffne("Ben", 250);
    b.zinsen(10);
    b.erstes()->zeige();
    cout << "Summe: " << b.summe() << " " << Bank::waehrung() << ", Konten: " << Bank::anzahl << endl;

    Bank::Konto extra("Clara", 42);
    extra.zeige();

    Liste<int> zahlen;
    for (int i = 1; i <= 4; i++) zahlen.vorne(i * i);
    for (Liste<int>::Iterator it = zahlen.anfang(); it.gueltig(); it.weiter()) cout << it.wert() << " ";
    cout << "(" << zahlen.groesse() << ", Summe " << summe(zahlen) << ")" << endl;

    Liste<double> kommas;
    kommas.vorne(1.5);
    kommas.vorne(2.25);
    Liste<double>::Iterator it = kommas.anfang();
    it.wert() = 9.75;
    for (; it.gueltig(); it.weiter()) cout << it.wert() << " ";
    cout << endl;

    Aussen a;
    Aussen::Mitte::Innen tief;
    cout << a.mitte.innen.tiefe() + tief.tiefe() << endl;
    return 0;
}
