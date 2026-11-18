// Beispiel für die Fehlerliste im Präprozessor: Nach einem Fehler in einer
// Direktive geht es mit der nächsten Zeile weiter, nach einem fehlerhaften
// Makroaufruf mit dem nächsten Token. Absichtlich nicht übersetzbar – die
// erwartete Ausgabe steht in praeprozessorfehler.fehler.
//
//   ./build/cpp2c beispiele/praeprozessorfehler.cpp
#include <iostream>
#include "konfiguration.hpp"          // (1) Header gibt es nicht

#define QUADRAT(x) ((x) * (x))
#define SUMME(a, ) ((a) + (b))        // (2) Parametername fehlt
#define GROESSE 100
#define GROESSE 200                   // (3) anders umdefiniert

#if GROESSE > (10                     // (4) `)` fehlt – der Block gilt als nicht aktiv
int modus = 1;
#elif                                 // (5) Bedingung fehlt
int modus = 2;
#endif

#ifdef                                // (6) Makroname fehlt
#endif
#inklude <cmath>                      // (7) Tippfehler in der Direktive
#error Version 1 wird nicht mehr unterstuetzt   // (8)
#error Bitte KONFIGURATION setzen     // (9) beide #error werden gemeldet

int main() {
    int q = QUADRAT(3, 4);            // (10) zwei Argumente statt einem
    const char* gruss = "Hallo;       // (11) Zeichenkette nicht abgeschlossen
    char c = 'ab';                    // (12) zwei Zeichen im Zeichenliteral
    return q + QUADRAT(2);
}

#if 1                                 // (13) `#endif` fehlt
