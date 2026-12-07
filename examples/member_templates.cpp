// Member templates: method and constructor templates in classes and class templates.
#include <iostream>
using namespace std;

// --- Member templates in an ordinary class
class Log {
public:
    Log(const char* name) : name_(name), lines_(0) {}

    template <typename T>
    void write(const T& value) {
        cout << name_ << "[" << ++lines_ << "]: " << value << endl;
    }

    void write(bool b) {                       // the ordinary method takes precedence
        cout << name_ << "[" << ++lines_ << "]: " << (b ? "yes" : "no") << endl;
    }

    template <typename T, typename... Rest>
    void all(const T& first, const Rest&... rest);   // definition outside the class

    template <typename T>
    static T twice(T x) { return x + x; }

    template <typename Target>
    Target as(double x) const { return static_cast<Target>(x); }

    int lines() const { return lines_; }

private:
    void all() {}
    const char* name_;
    int lines_;
};

template <typename T, typename... Rest>
void Log::all(const T& first, const Rest&... rest) {
    write(first);
    all(rest...);
}

// --- Member templates in a class template
template <typename T>
class Box {
public:
    Box(T v) : value_(v) {}

    template <typename U>
    Box(const Box<U>& other) : value_(static_cast<T>(other.value())) {    // converting constructor
        cout << "(converted) ";
    }

    T value() const { return value_; }

    template <typename U>
    Box<U> convert() const;

    template <typename F>
    auto apply(F factor) const { return value_ * factor; }

    template <typename U>
    bool operator==(const Box<U>& o) const { return value_ == o.value(); }

private:
    T value_;
};

template <typename T>
template <typename U>
Box<U> Box<T>::convert() const {
    return Box<U>(static_cast<U>(value_));
}

struct Counter {
    int n = 0;
    template <int Step>
    void advance() { n += Step; }
};

int main() {
    Log p("log");
    p.write(42);
    p.write(3.5);
    p.write("Text");
    p.write(true);
    p.write<int>('A');
    p.all(1, 'x', 2.25);
    cout << Log::twice(21) << " " << Log::twice<double>(1.25) << " " << p.as<int>(9.99) << endl;
    cout << "Lines: " << p.lines() << endl;

    Box<double> d(3.75);
    Box<int> i = d.convert<int>();
    Box<int> j(d);
    cout << i.value() << " " << j.value() << " " << d.apply(2) << " " << i.apply(1.5) << endl;
    cout << (i == j) << " " << (i == d) << " " << (Box<int>(3) == Box<double>(3.0)) << endl;

    Counter z;
    z.advance<5>();
    z.template advance<10>();
    cout << z.n << endl;
    return 0;
}
