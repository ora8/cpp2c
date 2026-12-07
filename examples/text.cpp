// Text processing with <string>, <sstream>, <format> and <print>.
#include <format>
#include <iostream>
#include <print>
#include <sstream>
#include <string>
#include <vector>

struct Point {
    int x, y;
};

std::ostream& operator<<(std::ostream& os, const Point& p) { return os << "(" << p.x << ", " << p.y << ")"; }

void report(std::ostream& os, int n) { os << "n = " << n; }

int main() {
    // ----- std::ostringstream / std::istringstream -----
    std::ostringstream out;
    out << "pi ~ " << 3.25 << ", answer " << 42 << ' ' << Point{1, 2} << std::endl;
    report(out, 7);
    std::string s = out.str();
    std::cout << s << "|" << s.size() << "\n";

    std::istringstream in("12 -7 3.5 word x\nsecond line\nthird");
    int a = 0, b = 0;
    double d = 0;
    std::string w;
    char c = '?';
    in >> a >> b >> d >> w >> c;
    std::cout << a + b << " " << d << " " << w << " " << c << "\n";
    std::string line;
    getline(in, line);
    std::cout << "[" << line << "]";
    while (getline(in, line)) std::cout << "[" << line << "]";
    std::cout << " eof " << in.eof() << "\n";

    std::istringstream nums("1 2 3 4 oops 5");
    int x, sum = 0;
    while (nums >> x) sum += x;
    std::cout << sum << " " << nums.fail() << "\n";

    std::vector<std::string> words;
    std::istringstream text("the quick  brown fox");
    std::string word;
    while (text >> word) words.push_back(word);
    std::cout << words.size() << " " << words[2] << "\n";

    // ----- std::format / std::print / std::println -----
    std::string name = "cpp2c";
    std::println("Hello, {}!", name);
    std::println("{} + {} = {}", 1, 2.5, 1 + 2.5);
    std::print("{0}-{1}-{0}\n", 'a', "b");
    std::println("[{:>8}] [{:<8}] [{:^8}] [{:*^9}]", "right", "left", "mid", 42);
    std::println("{:+d} {: d} {:05d} {:#x} {:#X} {:#o} {:#b} {:x}", 7, 7, -42, 255, 255, 8, 5, 3735928559u);
    std::println("{:.2f} {:10.3e} {:g} {:.3} {} {} {}", 3.14159, 12345.678, 0.0001, 2.0 / 3, 100.0, 1e5, 0.1);
    std::println("{} {} {:d} {:>6}", true, false, true, 'x');
    std::ostringstream pt;
    pt << Point{1, 2};
    std::println("{{literal}} {}", pt.str());
    std::println("{:>10}|{:.3}|", std::string("text"), "truncate");
    std::string f = std::format("{:08.3f}|{:<6}|", -3.5, 10);
    std::println("{} ({} chars)", f, f.size());
    std::vector<int> v = {1, 2, 3};
    for (int x : v) std::print("{} ", x * x);
    std::println();
}
