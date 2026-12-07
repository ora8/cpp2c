// A tour of further language features.
#include <iostream>
using namespace std;

struct Vector {            // aggregate: everything public, no constructor
    double x;
    double y;
};

Vector operator+(const Vector& a, const Vector& b) { return Vector{a.x + b.x, a.y + b.y}; }
Vector operator*(double k, const Vector& v) { return Vector{k * v.x, k * v.y}; }
bool operator==(const Vector& a, const Vector& b) { return a.x == b.x && a.y == b.y; }
ostream& operator<<(ostream& os, const Vector& v) { return os << "<" << v.x << ", " << v.y << ">"; }

class Text {
public:
    Text(const char* s = "") : s_(s), copies_(0) {}
    Text(const Text& o) : s_(o.s_), copies_(o.copies_ + 1) {}
    Text& operator=(const Text& o) {
        s_ = o.s_;
        copies_ = o.copies_ + 10;
        return *this;
    }
    int copies() const { return copies_; }
    const char* c_str() const { return s_; }
private:
    const char* s_;
    int copies_;
};

Text create(const char* s) {
    Text t(s);
    return t;                // named value: copy (without NRVO)
}

class Counter {
public:
    static int next() { return ++state_; }
    static void reset() { state_ = 0; }
private:
    static int state_;
};
int Counter::state_ = 100;

int square(int x) { return x * x; }
double square(double x) { return x * x; }
long sum(int a, int b, int c = 10) { return a + b + c; }

int main() {
    Vector a{1, 2};
    Vector b = {3.5, -1};
    Vector c = a + 2 * b;
    cout << "c = " << c << ", equal? " << (c == Vector{8, 0}) << endl;

    Text t = create("hello");
    Text u;
    u = t;
    cout << t.c_str() << " " << t.copies() << " / " << u.copies() << endl;

    cout << Counter::next() << " " << Counter::next() << endl;
    Counter::reset();
    cout << Counter::next() << endl;

    cout << square(7) << " " << square(1.5) << " " << sum(1, 2) << " " << sum(1, 2, 3) << endl;

    auto number = 42;
    auto quarter = number / 4.0;
    unsigned int u32 = 4000000000u;
    long long big = 1LL << 40;
    char letter = 'A' + 2;
    bool flag = number > 40;
    cout << number << " " << quarter << " " << u32 << " " << big << " " << letter << " " << flag << endl;
    cout << 'x' << ' ' << (int)letter << " " << static_cast<double>(7) / 2 << " " << 1e6 << " " << 0.1 << endl;

    int values[] = {5, 3, 8, 1};
    int n = 4;
    for (int i = 0; i < n - 1; i++)
        for (int j = 0; j < n - 1 - i; j++)
            if (values[j] > values[j + 1]) {
                int tmp = values[j];
                values[j] = values[j + 1];
                values[j + 1] = tmp;
            }
    int* p = values;
    cout << "sorted:";
    do {
        cout << " " << *p;
        p++;
    } while (p != values + n);
    cout << endl;

    int k = 0;
    while (true) {
        k += 3;
        if (k % 2 == 0) continue;
        if (k > 20) break;
    }
    cout << "k = " << k << ", remainder " << -7 % 3 << ", ternary " << (k > 10 ? "big" : "small") << endl;
    return 0;
}
