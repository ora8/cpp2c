// Smart pointers: std::unique_ptr, std::make_unique, std::shared_ptr, std::weak_ptr
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct Shape {
    virtual ~Shape() { std::cout << "~Shape\n"; }
    virtual double area() const = 0;
    virtual std::string name() const = 0;
};

struct Circle : Shape {
    double r;
    explicit Circle(double r) : r(r) {}
    ~Circle() override { std::cout << "~Circle " << r << "\n"; }
    double area() const override { return 3.0 * r * r; }
    std::string name() const override { return "circle"; }
};

struct Square : Shape {
    double s;
    explicit Square(double s) : s(s) {}
    ~Square() override { std::cout << "~Square " << s << "\n"; }
    double area() const override { return s * s; }
    std::string name() const override { return "square"; }
};

struct Node {
    int value;
    std::unique_ptr<Node> next;
    explicit Node(int v) : value(v) {}
};

std::unique_ptr<Shape> make_shape(bool round) {
    if (round) return std::make_unique<Circle>(2.0);
    return std::make_unique<Square>(3.0);
}

int main() {
    std::vector<std::unique_ptr<Shape>> shapes;
    shapes.push_back(make_shape(true));
    shapes.push_back(make_shape(false));
    shapes.push_back(std::make_unique<Circle>(1.0));
    for (const auto& s : shapes) std::cout << s->name() << " " << s->area() << "\n";
    std::unique_ptr<Shape> first = std::move(shapes[0]);
    std::cout << (shapes[0] == nullptr) << " " << first->name() << "\n";
    shapes.erase(shapes.begin());
    std::cout << shapes.size() << "\n";

    std::unique_ptr<Node> head;
    for (int i = 1; i <= 3; ++i) {
        auto n = std::make_unique<Node>(i);
        n->next = std::move(head);
        head = std::move(n);
    }
    for (Node* p = head.get(); p; p = p->next.get()) std::cout << p->value << " ";
    std::cout << "\n";

    std::shared_ptr<std::string> a = std::make_shared<std::string>("shared");
    std::weak_ptr<std::string> w = a;
    {
        std::shared_ptr<std::string> b = a;
        std::cout << a.use_count() << " " << *b << " " << b->size() << "\n";
        auto locked = w.lock();
        std::cout << a.use_count() << " " << w.expired() << "\n";
    }
    std::cout << a.use_count() << "\n";
    std::shared_ptr<Shape> sh = std::make_shared<Circle>(5.0);
    std::shared_ptr<Shape> sh2 = sh;
    std::cout << sh.use_count() << " " << sh2->area() << "\n";
    a.reset();
    std::cout << w.expired() << " " << (w.lock() == nullptr) << "\n";
    first.reset();
    std::cout << "end\n";
}
