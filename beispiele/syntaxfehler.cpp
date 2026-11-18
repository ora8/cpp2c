// Beispiel für die Fehlerliste bei Syntaxfehlern: Der Parser überspringt nach
// jedem Fehler den Rest des Konstrukts und macht an der nächsten sicheren
// Stelle weiter. Absichtlich nicht übersetzbar – die erwartete Ausgabe steht
// in syntaxfehler.fehler.
//
//   ./build/cpp2c beispiele/syntaxfehler.cpp
#include <iostream>
using namespace std;

class Punkt {
public:
    Punkt(int x, int y) : x_(x), y_(y) {}
    int x() const { return x_ }           // (1) `;` fehlt vor `}`
    int y() const { return y_; }
private:
    int x_, y_;
}                                         // (2) `;` nach der Klasse fehlt

int laenge(const Punkt& p) {
    return p.x() * p.x() + p.y() * p.y();
}

int main() {
    Punkt p(3, 4);
    int a = laenge(p)                     // (3) `;` am Zeilenende fehlt
    int b = (a + 1;                       // (4) `)` fehlt
    for (int i = 0; i < 3; i++ {          // (5) `)` fehlt – der ganze Block wird übersprungen
        cout << i << endl;
    }
    if (a > b) cout << "gross" << endl    // (6) `;` fehlt vor `else`
    else cout << "klein" << endl;
    return 0;
}
