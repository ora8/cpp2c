// Template specializations: explicit, partial, functions and methods,
// plus template metaprogramming with compile-time constants.
#include <iostream>
using namespace std;

// --- Compile-time recursion: factorial and Fibonacci
template <int N>
struct Factorial {
    static const long value = N * Factorial<N - 1>::value;
};

template <>
struct Factorial<0> {
    static const long value = 1;
};

template <int N>
struct Fib {
    static const int value = Fib<N - 1>::value + Fib<N - 2>::value;
};
template <> struct Fib<0> { static const int value = 0; };
template <> struct Fib<1> { static const int value = 1; };

const int SIZE = Factorial<4>::value;   // 24, usable as a constant

// --- Type traits with partial specialization
template <typename T>
struct IsPointer {
    static const bool value = false;
};

template <typename T>
struct IsPointer<T*> {
    static const bool value = true;
};

template <typename A, typename B>
struct IsSame {
    static const bool value = false;
};

template <typename T>
struct IsSame<T, T> {
    static const bool value = true;
};

// --- Partial ordering: the most specialized specialization wins
template <typename A, typename B>
struct Kind {
    static const char* name() { return "general"; }
};

template <typename T>
struct Kind<T, int> {
    static const char* name() { return "<T, int>"; }
};

template <typename T>
struct Kind<T*, int> {
    static const char* name() { return "<T*, int>"; }
};

// --- Explicit specialization of a whole class
template <typename T>
class Container {
public:
    Container(T w) : value_(w) {}
    void show() const { cout << "value " << value_ << endl; }
    const char* kind() const { return "general"; }
private:
    T value_;
};

template <>
class Container<bool> {
public:
    Container(bool b) : bit_(b ? 1 : 0) {}
    void show() const;
    const char* kind() const { return "bool, space-saving"; }
private:
    unsigned char bit_;
};

void Container<bool>::show() const { cout << (bit_ ? "true" : "false") << endl; }   // without template<>

// --- Specialization of a single method
template <typename T>
class Crate {
public:
    Crate(T w) : w_(w) {}
    void describe() const { cout << "Crate with " << w_ << endl; }
private:
    T w_;
};

template <>
void Crate<double>::describe() const { cout << "Crate with a floating-point number " << w_ << endl; }

// --- Function templates
template <typename T>
const char* type_name() { return "unknown"; }
template <> const char* type_name<int>() { return "int"; }
template <> const char* type_name<double>() { return "double"; }

template <typename T>
void print(const T& x) { cout << "general: " << x << endl; }

template <>
void print(const bool& b) { cout << "bool: " << (b ? "yes" : "no") << endl; }

// --- Value parameters with specialization
template <typename T, int N>
struct Vector {
    T d[N];
    static int dimension() { return N; }
    const char* name() const { return "Vector"; }
};

template <typename T>
struct Vector<T, 0> {
    static int dimension() { return 0; }
    const char* name() const { return "empty Vector"; }
};

int main() {
    cout << "5! = " << Factorial<5>::value << ", 20! = " << Factorial<20>::value << endl;
    cout << "fib(10) = " << Fib<10>::value << ", fib(30) = " << Fib<30>::value << endl;
    int arr[SIZE];
    arr[SIZE - 1] = 7;
    cout << "SIZE = " << SIZE << ", last = " << arr[SIZE - 1] << endl;

    cout << IsPointer<int>::value << IsPointer<int*>::value << IsPointer<double**>::value << " "
         << IsSame<int, int>::value << IsSame<int, long>::value << endl;

    cout << Kind<double, char>::name() << " " << Kind<double, int>::name() << " " << Kind<char*, int>::name() << endl;

    Container<int> bi(42);
    Container<bool> bb(true);
    bi.show();
    bb.show();
    cout << bi.kind() << " / " << bb.kind() << endl;

    Crate<int> ki(3);
    Crate<double> kd(2.5);
    ki.describe();
    kd.describe();

    cout << type_name<int>() << " " << type_name<double>() << " " << type_name<char>() << endl;
    print(5);
    print(true);
    print('x');

    Vector<double, 3> v3;
    Vector<int, 0> v0;
    cout << v3.name() << " " << Vector<double, 3>::dimension() << ", " << v0.name() << " " << Vector<int, 0>::dimension() << endl;
    return 0;
}
