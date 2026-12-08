// std::function, function objects (std::plus, std::less, ...) and std::invoke
#include <functional>
#include <iostream>
#include <string>
#include <vector>

int apply(const std::function<int(int)>& f, int x) { return f(x); }

std::function<int(int)> make_adder(int n) {
    return [n](int x) { return x + n; };
}

struct Multiplier {
    int k;
    int operator()(int x) const { return x * k; }
};

class Button {
public:
    void on_click(std::function<void(const std::string&)> handler) { handlers_.push_back(handler); }
    void click(const std::string& who) const {
        for (const auto& h : handlers_) h(who);
    }
private:
    std::vector<std::function<void(const std::string&)>> handlers_;
};

template <typename T, typename Op>
T fold(const std::vector<T>& v, T init, Op op) {
    T acc = init;
    for (const auto& x : v) acc = op(acc, x);
    return acc;
}

int main() {
    std::function<int(int)> square = [](int x) { return x * x; };
    std::cout << square(9) << " " << apply(square, 3) << " " << apply([](int x) { return -x; }, 4) << "\n";

    auto add5 = make_adder(5);
    std::cout << add5(10) << "\n";

    std::function<int(int)> f = Multiplier{3};
    std::cout << f(7) << "\n";
    std::function<int(int)> g = f;
    f = [](int x) { return x - 1; };
    std::cout << f(7) << " " << g(7) << "\n";

    std::function<int(int)> fib = [&fib](int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); };
    std::cout << fib(15) << "\n";

    std::function<void()> empty;
    std::cout << (empty ? "set" : "empty") << " " << (fib ? "set" : "empty") << "\n";

    int clicks = 0;
    Button b;
    b.on_click([&clicks](const std::string& who) { ++clicks; std::cout << "hello " << who << "\n"; });
    b.on_click([](const std::string& who) { std::cout << "bye " << who << "\n"; });
    b.click("ann");
    b.click("bob");
    std::cout << clicks << "\n";

    std::vector<int> v = {1, 2, 3, 4, 5};
    std::cout << fold(v, 0, std::plus<int>()) << " " << fold(v, 1, std::multiplies<>()) << " "
              << fold(v, 100, std::minus<int>{}) << "\n";
    std::cout << std::less<int>()(1, 2) << std::greater<>()(1, 2) << std::equal_to<std::string>()("a", "a") << "\n";
    std::cout << std::invoke([](int a, int b) { return a * 10 + b; }, 4, 2) << "\n";

    std::function<double(double, double)> op = std::divides<double>();
    std::cout << op(1, 4) << "\n";
    std::vector<std::function<int(int)>> chain = {square, add5, [](int x) { return x / 2; }};
    int x = 3;
    for (const auto& step : chain) x = step(x);
    std::cout << x << "\n";
}
