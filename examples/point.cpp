#include <iostream>

class Point {
public:
    Point(int x, int y) : x_(x), y_(y) {}
    int x() const { return x_; }
    int y() const { return y_; }
    Point operator+(const Point& o) const { return Point(x_ + o.x_, y_ + o.y_); }
    bool operator==(const Point& o) const { return x_ == o.x_ && y_ == o.y_; }
    void move(int dx, int dy = 0) { x_ += dx; y_ += dy; }
private:
    int x_, y_;
};

std::ostream& operator<<(std::ostream& os, const Point& p) {
    os << "(" << p.x() << ", " << p.y() << ")";
    return os;
}

int main() {
    Point a(1, 2);
    Point b = Point(3, 4);
    Point c = a + b;
    std::cout << "a = " << a << ", b = " << b << ", a + b = " << c << std::endl;
    c.move(10);
    std::cout << "moved: " << c << std::endl;
    std::cout << "equal? " << (a == Point(1, 2)) << std::endl;
    return 0;
}
