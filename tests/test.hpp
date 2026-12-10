// Minimal test framework without external dependencies.
//
//   TEST(name) { CHECK(condition); CHECK_EQ(a, b); }
//
// The test program runs all registered tests; with an argument only
// the tests whose name contains it.
#pragma once

#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace test {

struct Case {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

struct Failure {
    std::string msg;
};

struct Register {
    Register(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

template <typename T>
std::string show(const T& v) {
    std::ostringstream os;
    os << v;
    return os.str();
}

inline int run_all(int argc, char** argv) {
    std::string filter = argc > 1 ? argv[1] : "";
    int failed = 0, run = 0;
    for (const auto& c : registry()) {
        if (!filter.empty() && std::string(c.name).find(filter) == std::string::npos) continue;
        ++run;
        try {
            c.fn();
            std::cout << "ok     " << c.name << "\n";
        } catch (const Failure& f) {
            ++failed;
            std::cout << "FAILED " << c.name << "\n" << f.msg << "\n";
        } catch (const std::exception& e) {
            ++failed;
            std::cout << "FAILED " << c.name << "\n  unexpected exception: " << e.what() << "\n";
        }
    }
    std::cout << "\n" << run - failed << " of " << run << " tests passed\n";
    return failed == 0 ? 0 : 1;
}

}  // namespace test

#define TEST_CAT2(a, b) a##b
#define TEST_CAT(a, b) TEST_CAT2(a, b)
#define TEST(name)                                                       \
    static void test_##name();                                          \
    static test::Register TEST_CAT(reg_, name)(#name, test_##name);     \
    static void test_##name()

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond))                                                                         \
            throw test::Failure{std::string("  ") + __FILE__ + ":" + std::to_string(__LINE__) + \
                                ": CHECK(" #cond ") failed"};                        \
    } while (0)

#define CHECK_EQ(a, b)                                                                               \
    do {                                                                                             \
        const auto& va_ = (a);                                                                       \
        const auto& vb_ = (b);                                                                       \
        if (!(va_ == vb_))                                                                           \
            throw test::Failure{std::string("  ") + __FILE__ + ":" + std::to_string(__LINE__) +        \
                                ": " #a " == " #b "\n    left:   " + test::show(va_) +                 \
                                "\n    right:  " + test::show(vb_)};                                 \
    } while (0)

#define TEST_MAIN \
    int main(int argc, char** argv) { return test::run_all(argc, argv); }
