// Polymorphism: abstract base class, virtual methods, virtual destructor.
#include <iostream>
using namespace std;

class Shape {
public:
    Shape(const char* name) : name_(name) { count++; }
    virtual ~Shape() { count--; cout << "~Shape(" << name_ << ")" << endl; }
    virtual double area() const = 0;
    virtual double perimeter() const = 0;
    void describe() const {
        cout << name_ << ": area " << area() << ", perimeter " << perimeter() << endl;
    }
    static int count;
protected:
    const char* name_;
};

int Shape::count = 0;

class Rectangle : public Shape {
public:
    Rectangle(double w, double h) : Shape("Rectangle"), w_(w), h_(h) {}
    Rectangle(double side, const char* name) : Shape(name), w_(side), h_(side) {}
    double area() const override { return w_ * h_; }
    double perimeter() const override { return 2 * (w_ + h_); }
private:
    double w_, h_;
};

class Square : public Rectangle {
public:
    Square(double s) : Rectangle(s, "Square") {}
    ~Square() { cout << "~Square" << endl; }
};

class Circle : public Shape {
public:
    Circle(double r) : Shape("Circle"), r_(r) {}
    double area() const override { return 3.14159 * r_ * r_; }
    double perimeter() const override;
private:
    double r_;
};

double Circle::perimeter() const { return 2 * 3.14159 * r_; }

double total_area(Shape* shapes[], int n) {
    double sum = 0;
    for (int i = 0; i < n; i++) {
        sum += shapes[i]->area();
    }
    return sum;
}

int main() {
    Shape* shapes[3] = { new Rectangle(3, 4), new Circle(1), new Square(2) };
    cout << "Number of shapes: " << Shape::count << endl;
    for (int i = 0; i < 3; i++) {
        shapes[i]->describe();
    }
    cout << "Total area: " << total_area(shapes, 3) << endl;
    for (int i = 0; i < 3; i++) {
        delete shapes[i];
    }
    cout << "Number of shapes: " << Shape::count << endl;
    return 0;
}
