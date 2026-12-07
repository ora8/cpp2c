// Example for the error list: cpp2c reports all errors in one pass
// and suppresses follow-up errors. Intentionally not compilable – the expected
// output is in semantic_errors.errors.
//
//   ./build/cpp2c examples/semantic_errors.cpp
#include <iostream>
using namespace std;

class Account {
public:
    Account(long b) : balance_(b) {}
    long balance() const { return balance_; }
    void book(long b) { balance_ += b; }
private:
    long balance_;
};

int sum(int a, int b) {
    int s = a + * b;          // (1) `*` applied to an int
    return s;
}

int main() {
    Account k(100);
    k.book("ten");            // (2) text instead of a number
    k.balance_ = 5;           // (3) private field
    Account z("hundred");     // (4) no matching constructor
    z.book(1);                //     follow-up error: z does not exist – not reported
    z.book(2);                //     ditto
    int x = k.doesnotexist(); // (5) method does not exist
    cout << x + 1 << endl;    //     follow-up error: x does not exist – not reported
    cout << y << endl;        // (6) y never declared
    return sum(1, 2);
}
