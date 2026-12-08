// std::optional: a value that may be missing, std::nullopt, std::bad_optional_access
#include <iostream>
#include <optional>
#include <string>
#include <vector>

struct Point {
    int x, y;
    Point(int x, int y) : x(x), y(y) {}
    int sum() const { return x + y; }
};

std::optional<int> parse_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    return std::nullopt;
}

std::optional<std::string> find_name(const std::vector<std::string>& names, const std::string& prefix) {
    for (const auto& n : names)
        if (n.substr(0, prefix.size()) == prefix) return n;
    return {};
}

int main() {
    for (char c : std::string("4x7")) {
        auto d = parse_digit(c);
        if (d)
            std::cout << c << " -> " << *d << "\n";
        else
            std::cout << c << " -> none\n";
    }
    std::vector<std::string> names = {"alice", "bob", "carol"};
    auto n = find_name(names, "bo");
    std::cout << n.value_or("?") << " " << n->size() << " " << find_name(names, "z").value_or("?") << "\n";
    std::optional<std::string> s;
    std::cout << s.has_value() << " " << (s == std::nullopt) << "\n";
    s = "a long string that does not fit into the small buffer";
    std::optional<std::string> t = s;
    s = std::nullopt;
    std::cout << s.has_value() << " " << *t << "\n";
    t.reset();
    std::optional<Point> p;
    p.emplace(3, 4);
    std::cout << p->sum() << " " << p.value().x << "\n";
    auto m = std::make_optional(42);
    std::cout << (m == 42) << " " << (m != std::nullopt) << " " << (m < std::optional<int>(43)) << "\n";
    std::optional<int> e;
    std::cout << e.value_or(-1) << "\n";
    try {
        std::cout << e.value() << "\n";
    } catch (const std::bad_optional_access& x) {
        std::cout << "caught: " << x.what() << "\n";
    }
}
