#include <iostream>

class Punkt {
public:
    Punkt(int x, int y) : x_(x), y_(y) {}
    int x() const { return x_; }
    int y() const { return y_; }
    Punkt operator+(const Punkt& o) const { return Punkt(x_ + o.x_, y_ + o.y_); }
    bool operator==(const Punkt& o) const { return x_ == o.x_ && y_ == o.y_; }
    void verschiebe(int dx, int dy = 0) { x_ += dx; y_ += dy; }
private:
    int x_, y_;
};

std::ostream& operator<<(std::ostream& os, const Punkt& p) {
    os << "(" << p.x() << ", " << p.y() << ")";
    return os;
}

int main() {
    Punkt a(1, 2);
    Punkt b = Punkt(3, 4);
    Punkt c = a + b;
    std::cout << "a = " << a << ", b = " << b << ", a + b = " << c << std::endl;
    c.verschiebe(10);
    std::cout << "verschoben: " << c << std::endl;
    std::cout << "gleich? " << (a == Punkt(1, 2)) << std::endl;
    return 0;
}
