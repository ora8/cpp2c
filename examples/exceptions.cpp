// Exceptions: throw, try/catch (by type, by base class, catch (...)), throw; and
// the standard exceptions of <stdexcept>. Objects are destroyed on the way to the handler.
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

struct Noisy {
    std::string name;
    Noisy(const char* n) : name(n) { std::cout << "make " << name << "\n"; }
    ~Noisy() { std::cout << "drop " << name << "\n"; }
};

struct Error {
    int code;
};

int depth(int n) {
    Noisy guard("depth");
    if (n == 0) throw Error{42};
    return depth(n - 1) + 1;
}

void rethrower() {
    try {
        throw 7;
    } catch (int v) {
        std::cout << "inner " << v << "\n";
        throw;
    }
}

int checked_div(int a, int b) {
    if (b == 0) throw std::invalid_argument("division by zero");
    return a / b;
}

int at(const std::vector<int>& v, int i) {
    if (i < 0 || i >= (int)v.size()) throw std::out_of_range("index " + std::to_string(i));
    return v[i];
}

// a small test runner: a failed check throws, the runner catches
struct Failure {
    std::string msg;
};

struct Case {
    const char* name;
    std::function<void()> fn;
};

int run_all(const std::vector<Case>& cases) {
    int failed = 0;
    for (const auto& c : cases) {
        try {
            c.fn();
            std::cout << "ok     " << c.name << "\n";
        } catch (const Failure& f) {
            ++failed;
            std::cout << "FAILED " << c.name << ": " << f.msg << "\n";
        } catch (const std::exception& e) {
            ++failed;
            std::cout << "FAILED " << c.name << ": unexpected exception: " << e.what() << "\n";
        }
    }
    return failed;
}

int main() {
    try {
        Noisy a("a");
        depth(2);
        std::cout << "not reached\n";
    } catch (const Error& e) {
        std::cout << "caught Error " << e.code << "\n";
    }
    try {
        rethrower();
    } catch (int v) {
        std::cout << "outer " << v << "\n";
    }
    try {
        try {
            throw 3.5;
        } catch (int) {
            std::cout << "not reached\n";
        }
    } catch (...) {
        std::cout << "caught something\n";
    }
    int sum = 0;
    for (int i = 0; i < 5; ++i) {
        try {
            if (i % 2) throw i;
            sum += 10;
        } catch (int k) {
            sum += k;
        }
    }
    std::cout << "sum " << sum << "\n";

    std::vector<Case> cases;
    cases.push_back(Case{"good", [] { checked_div(4, 2); }});
    cases.push_back(Case{"check", [] {
                             if (checked_div(4, 2) != 3) throw Failure{"4 / 2 != 3"};
                         }});
    cases.push_back(Case{"div", [] { checked_div(1, 0); }});
    cases.push_back(Case{"range", [] {
                             std::vector<int> v = {1, 2};
                             at(v, 5);
                         }});
    cases.push_back(Case{"runtime", [] { throw std::runtime_error("boom"); }});
    std::cout << run_all(cases) << " of " << cases.size() << " failed\n";
}
