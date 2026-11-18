// Beispiel für die Fehlerliste: cpp2c meldet alle Fehler in einem Durchgang
// und unterdrückt Folgefehler. Absichtlich nicht übersetzbar – die erwartete
// Ausgabe steht in fehler.fehler.
//
//   ./build/cpp2c beispiele/fehler.cpp
#include <iostream>
using namespace std;

class Konto {
public:
    Konto(long s) : saldo_(s) {}
    long saldo() const { return saldo_; }
    void buche(long b) { saldo_ += b; }
private:
    long saldo_;
};

int summe(int a, int b) {
    int s = a + * b;          // (1) `*` auf einen int
    return s;
}

int main() {
    Konto k(100);
    k.buche("zehn");          // (2) Text statt Zahl
    k.saldo_ = 5;             // (3) privates Feld
    Konto z("hundert");       // (4) kein passender Konstruktor
    z.buche(1);               //     Folgefehler: z gibt es nicht – wird nicht gemeldet
    z.buche(2);               //     dito
    int x = k.gibtsnicht();   // (5) Methode gibt es nicht
    cout << x + 1 << endl;    //     Folgefehler: x gibt es nicht – wird nicht gemeldet
    cout << y << endl;        // (6) y nie deklariert
    return summe(1, 2);
}
