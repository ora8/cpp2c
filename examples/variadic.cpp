// Variadic templates: parameter packs, expansion, sizeof..., fold expressions.
#include <iostream>
using namespace std;

// --- Recursion over a pack: ends with an ordinary function
void print() { cout << endl; }

template <typename T, typename... Rest>
void print(const T& first, const Rest&... rest) {
    cout << first;
    if (sizeof...(rest) > 0) cout << ", ";
    print(rest...);
}

// --- Fold expressions (C++17)
template <typename... Ts>
auto sum(Ts... values) {
    return (values + ... + 0);
}

template <typename... Ts>
bool all_positive(Ts... values) {
    return (... && (values > 0));
}

template <typename... Ts>
void line(const Ts&... values) {
    ((cout << "[" << values << "]"), ...);
    cout << endl;
}

template <typename... Ts>
void output(const Ts&... values) {
    (cout << ... << values) << endl;
}

// --- Pack expansion with a pattern
int square(int x) { return x * x; }

template <typename... Ts>
int sum_of_squares(Ts... values) {
    return sum(square(values)...);
}

template <typename... Ts>
int count(Ts... values) {
    int arr[] = {0, values...};
    return sizeof...(Ts) + arr[0];
}

// --- Variadic class templates: tuple through recursion
template <typename... Ts>
struct Tuple;

template <>
struct Tuple<> {
    static const int size = 0;
    void show() const { cout << ")" << endl; }
};

template <typename T, typename... Rest>
struct Tuple<T, Rest...> : public Tuple<Rest...> {
    T head;
    static const int size = 1 + sizeof...(Rest);
    Tuple(T k, Rest... r) : Tuple<Rest...>(r...), head(k) {}
    void show() const {
        cout << head << (sizeof...(Rest) > 0 ? " " : "");
        Tuple<Rest...>::show();
    }
};

template <typename... Ts>
Tuple<Ts...> build_tuple(Ts... values) {
    return Tuple<Ts...>(values...);
}

// --- Value packs
template <int... Ns>
struct Sum {
    static const int value = (Ns + ... + 0);
    static const int count = sizeof...(Ns);
};

template <typename... Ts>
struct Count {
    static const int value = sizeof...(Ts);
};

int main() {
    print(1, 2.5, 'x', "Text", true);
    print("alone");
    cout << sum(1, 2, 3, 4) << " " << sum(1.5, 2.5) << " " << sum() << endl;
    cout << all_positive(1, 2, 3) << all_positive(1, -2, 3) << all_positive() << endl;
    line(1, "two", 3.0);
    output("a", 1, 'b', 2.5);
    cout << sum_of_squares(1, 2, 3) << " " << count(5, 6, 7) << endl;

    Tuple<int, double, const char*> t(1, 2.5, "three");
    cout << "(";
    t.show();
    cout << Tuple<int, double, const char*>::size << " " << t.head << endl;
    auto u = build_tuple('a', 42);
    cout << "(";
    u.show();

    cout << Sum<1, 2, 3, 4>::value << " " << Sum<1, 2, 3, 4>::count << " " << Sum<>::value << " "
         << Count<int, char, double>::value << endl;
    return 0;
}
