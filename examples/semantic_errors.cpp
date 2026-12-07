// Example for the error list: cpp2c reports all errors in one pass
// and suppresses follow-up errors. Intentionally not compilable – the expected
// output is in semantic_errors.errors.
//
//   ./build/cpp2c examples/semantic_errors.cpp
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
    int s = a + * b;          // (1) `*` applied to an int
    return s;
}

int main() {
    Konto k(100);
    k.buche("zehn");          // (2) text instead of a number
    k.saldo_ = 5;             // (3) private field
    Konto z("hundert");       // (4) no matching constructor
    z.buche(1);               //     follow-up error: z does not exist – not reported
    z.buche(2);               //     ditto
    int x = k.gibtsnicht();   // (5) method does not exist
    cout << x + 1 << endl;    //     follow-up error: x does not exist – not reported
    cout << y << endl;        // (6) y never declared
    return summe(1, 2);
}
