// Lambdas: captures by value and by reference, `[=]`/`[&]`/`[this]`, init captures with
// `mutable`, generic lambdas (`auto` parameters), lambdas returned from functions and
// lambdas in templates. cpp2c turns each lambda into a closure class with an `operator()`.
#include <iostream>
#include <string>
#include <vector>

template <typename F>
int apply(F f, int x) { return f(x); }

template <typename T, typename F>
void each(const std::vector<T>& v, F f) {
    for (const auto& x : v) f(x);
}

template <typename F>
auto twice(F f) {
    return [f](int x) { return f(f(x)); };
}

template <typename T>
T sum_below(const std::vector<T>& v, T limit) {
    T total = T();
    each(v, [&total, limit](const T& x) {
        if (x < limit) total += x;
    });
    return total;
}

class Account {
public:
    Account(std::string owner, int balance) : owner_(owner), balance_(balance) {}
    void add_all(const std::vector<int>& amounts) {
        each(amounts, [this](int a) { deposit(a); });
        each(amounts, [&](int a) { log_ += a > 100 ? 'B' : 's'; });
    }
    int balance() const { return balance_; }
    std::string log() const { return log_; }
    int scaled(int k) const {
        auto f = [=, this] { return balance_ * k + bonus(); };
        return f();
    }

private:
    void deposit(int a) { balance_ += a; }
    int bonus() const { return 1; }
    std::string owner_;
    int balance_;
    std::string log_;
};

int main() {
    auto square = [](int x) { return x * x; };
    std::cout << square(7) << " " << apply(square, 5) << "\n";

    int base = 10;
    auto add = [base](int x) { return base + x; };  // a copy: later changes do not matter
    base = 100;
    std::cout << add(1) << " " << apply(add, 2) << "\n";

    int counter = 0;
    auto inc = [&counter]() { ++counter; };  // a reference
    inc();
    inc();
    std::cout << counter << "\n";

    int total = 0;
    std::vector<int> v = {1, 2, 3, 4};
    each(v, [&](int x) { total += x; });
    std::cout << total << "\n";

    std::string prefix = "item";
    each(v, [=](int x) { std::cout << prefix << x << " "; });
    std::cout << "\n";

    auto generic = [](auto a, auto b) { return a + b; };
    std::cout << generic(1, 2) << " " << generic(1.5, 2.25) << " "
              << generic(std::string("ab"), std::string("cd")) << "\n";

    auto next = [n = 0]() mutable { return ++n; };
    next();
    std::cout << next() << "\n";

    auto plus3 = twice([](int x) { return x + 3; });
    std::cout << plus3(1) << "\n";

    auto curry = [](int a) { return [a](int b) { return a * b; }; };
    std::cout << curry(6)(7) << "\n";

    auto truncate = [](double d) -> int { return d * 2; };
    std::cout << truncate(2.7) << "\n";

    Account acc("ann", 10);
    std::vector<int> amounts = {50, 200};
    acc.add_all(amounts);
    std::cout << acc.balance() << " " << acc.log() << " " << acc.scaled(2) << "\n";

    auto nested = [&total](int k) {
        auto inner = [&] { return total * k; };
        return inner();
    };
    std::cout << nested(3) << "\n";

    std::vector<double> d = {0.5, 2.5, 1.5};
    std::cout << sum_below(v, 4) << " " << sum_below(d, 2.0) << "\n";

    auto print_all = [](const auto&... xs) {
        ((std::cout << xs << ' '), ...);
        std::cout << "\n";
    };
    print_all(1, "two", 3.5);

    [] { std::cout << "called at once\n"; }();
    const int limit = 5;
    auto under = [](int x) { return x < limit; };  // a constant needs no capture
    std::cout << under(3) << under(7) << "\n";
}
