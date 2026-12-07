// Example for the error list in the preprocessor: after an error in a
// directive processing continues with the next line, after a faulty
// macro call with the next token. Intentionally not compilable – the
// expected output is in preprocessor_errors.errors.
//
//   ./build/cpp2c examples/preprocessor_errors.cpp
#include <iostream>
#include "configuration.hpp"          // (1) header does not exist

#define SQUARE(x) ((x) * (x))
#define SUM(a, ) ((a) + (b))          // (2) parameter name missing
#define SIZE 100
#define SIZE 200                      // (3) redefined differently

#if SIZE > (10                        // (4) `)` missing – the block counts as inactive
int mode = 1;
#elif                                 // (5) condition missing
int mode = 2;
#endif

#ifdef                                // (6) macro name missing
#endif
#incldue <cmath>                      // (7) typo in the directive
#error Version 1 is no longer supported   // (8)
#error Please set CONFIGURATION       // (9) both #error are reported

int main() {
    int q = SQUARE(3, 4);             // (10) two arguments instead of one
    const char* greeting = "Hello;    // (11) string not terminated
    char c = 'ab';                    // (12) two characters in the character literal
    return q + SQUARE(2);
}

#if 1                                 // (13) `#endif` missing
