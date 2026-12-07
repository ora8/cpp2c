// Example for the error list on syntax errors: after each error the parser
// skips the rest of the construct and continues at the next safe
// point. Intentionally not compilable – the expected output is
// in syntax_errors.errors.
//
//   ./build/cpp2c examples/syntax_errors.cpp
#include <iostream>
using namespace std;

class Point {
public:
    Point(int x, int y) : x_(x), y_(y) {}
    int x() const { return x_ }           // (1) `;` missing before `}`
    int y() const { return y_; }
private:
    int x_, y_;
}                                         // (2) `;` after the class is missing

int length(const Point& p) {
    return p.x() * p.x() + p.y() * p.y();
}

int main() {
    Point p(3, 4);
    int a = length(p)                     // (3) `;` at end of line is missing
    int b = (a + 1;                       // (4) `)` missing
    for (int i = 0; i < 3; i++ {          // (5) `)` missing – the whole block is skipped
        cout << i << endl;
    }
    if (a > b) cout << "big" << endl      // (6) `;` missing before `else`
    else cout << "small" << endl;
    return 0;
}
