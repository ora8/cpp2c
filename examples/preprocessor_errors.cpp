// Example for the error list in the preprocessor: after an error in a
// directive processing continues with the next line, after a faulty
// macro call with the next token. Intentionally not compilable – the
// expected output is in preprocessor_errors.errors.
//
//   ./build/cpp2c examples/preprocessor_errors.cpp
#include <iostream>
#include "konfiguration.hpp"          // (1) header does not exist

#define QUADRAT(x) ((x) * (x))
#define SUMME(a, ) ((a) + (b))        // (2) parameter name missing
#define GROESSE 100
#define GROESSE 200                   // (3) redefined differently

#if GROESSE > (10                     // (4) `)` missing – the block counts as inactive
int modus = 1;
#elif                                 // (5) condition missing
int modus = 2;
#endif

#ifdef                                // (6) macro name missing
#endif
#inklude <cmath>                      // (7) typo in the directive
#error Version 1 wird nicht mehr unterstuetzt   // (8)
#error Bitte KONFIGURATION setzen     // (9) both #error are reported

int main() {
    int q = QUADRAT(3, 4);            // (10) two arguments instead of one
    const char* gruss = "Hallo;       // (11) Zeichenkette nicht abgeschlossen
    char c = 'ab';                    // (12) two characters in the character literal
    return q + QUADRAT(2);
}

#if 1                                 // (13) `#endif` missing
