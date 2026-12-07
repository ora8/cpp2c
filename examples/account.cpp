// Encapsulation, overloading, default arguments, references, static members.
#include <iostream>
using namespace std;

class Konto {
public:
    Konto(const char* inhaber, long startguthaben = 0)
        : inhaber_(inhaber), saldo_(startguthaben), nummer_(++naechste_nummer_) {}

    bool abheben(long betrag) {
        if (betrag <= 0 || betrag > saldo_) {
            return false;
        }
        saldo_ -= betrag;
        return true;
    }
    void einzahlen(long betrag) { saldo_ += betrag; }
    void einzahlen(int franken, int rappen) { saldo_ += franken * 100 + rappen; }

    long saldo() const { return saldo_; }
    int nummer() const { return nummer_; }
    const char* inhaber() const { return inhaber_; }

    static int anzahl() { return naechste_nummer_; }

    friend void ueberweise(Konto& von, Konto& nach, long betrag);

private:
    const char* inhaber_;
    long saldo_;
    int nummer_;
    static int naechste_nummer_;
};

int Konto::naechste_nummer_ = 0;

void ueberweise(Konto& von, Konto& nach, long betrag) {
    if (von.abheben(betrag)) {
        nach.saldo_ += betrag;
    }
}

void zeige(const Konto& k) {
    cout << "Konto " << k.nummer() << " (" << k.inhaber() << "): "
         << k.saldo() / 100 << "." << k.saldo() % 100 / 10 << k.saldo() % 10 << " CHF" << endl;
}

void verdopple(int& x) { x *= 2; }

int main() {
    Konto anna("Anna", 10000);
    Konto ben("Ben");
    ben.einzahlen(25, 50);
    ben.einzahlen(1000L);
    zeige(anna);
    zeige(ben);
    ueberweise(anna, ben, 2575);
    cout << "Nach Überweisung:" << endl;
    zeige(anna);
    zeige(ben);
    cout << "Abheben 1 Mio: " << (anna.abheben(100000000) ? "ok" : "abgelehnt") << endl;
    cout << "Konten eröffnet: " << Konto::anzahl() << endl;

    int zahl = 21;
    verdopple(zahl);
    int& ref = zahl;
    ref += 1;
    cout << "zahl = " << zahl << endl;

    Konto* zeiger = &anna;
    zeiger->einzahlen(1);
    cout << "Anna jetzt: " << zeiger->saldo() << " Rappen" << endl;
    return 0;
}
