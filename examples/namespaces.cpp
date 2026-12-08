// Namespaces, static local variables, functions as callbacks and `{...}` arguments:
// a small test registry in the style of tests/test.hpp.
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace check {

struct Case {
    std::string name;
    std::function<void()> fn;
};

// a static local: created on the first call, destroyed at the end of the program
std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

struct Register {
    Register(const char* name, std::function<void()> fn) { registry().push_back({name, fn}); }
};

namespace detail {
int failures = 0;
void report(const std::string& what) {
    ++failures;
    std::cout << "  failed: " << what << "\n";
}
}  // namespace detail

void expect(bool ok, const std::string& what) {
    if (!ok) detail::report(what);
}

int run_all() {
    for (const auto& c : registry()) {
        int before = detail::failures;
        c.fn();
        std::cout << (detail::failures == before ? "ok     " : "FAILED ") << c.name << "\n";
    }
    return detail::failures;
}

}  // namespace check

namespace geometry {
struct Point {
    int x, y;
};
int dot(const Point& a, const Point& b) { return a.x * b.x + a.y * b.y; }
}  // namespace geometry

int next_id() {
    static int id = 100;  // a constant initializer: no flag needed
    return ++id;
}

void test_dot() {
    using geometry::Point;
    check::expect(geometry::dot(Point{1, 2}, Point{3, 4}) == 11, "dot");
}

void test_ids() {
    int a = next_id();
    int b = next_id();
    check::expect(b == a + 1, "ids follow each other");
    check::expect(a == 100, "first id is 100");  // fails: it is 101
}

namespace g = geometry;

void test_alias() { check::expect(g::dot({2, 0}, {5, 7}) == 10, "alias"); }

check::Register r1("dot", test_dot);  // a function name where a std::function is expected
check::Register r2("ids", test_ids);
check::Register r3("alias", test_alias);

int main() {
    using namespace check;
    int failed = run_all();
    std::cout << failed << " check(s) failed, next id " << next_id() << "\n";
}
