// RAII: constructors and destructors in the right order.
#include <iostream>
using namespace std;

class Trace {
public:
    Trace(const char* name) : name_(name) { cout << "  + " << name_ << endl; }
    Trace(const Trace& o) : name_(o.name_) { cout << "  + copy of " << name_ << endl; }
    ~Trace() { cout << "  - " << name_ << endl; }
    const char* name() const { return name_; }
private:
    const char* name_;
};

class Pair {
public:
    Pair() : first_("first"), second_("second") { cout << "  Pair done" << endl; }
    ~Pair() { cout << "  Pair is torn down" << endl; }
private:
    Trace first_;
    Trace second_;
};

class Base {
public:
    Base() { cout << "  Base()" << endl; }
    ~Base() { cout << "  ~Base()" << endl; }
};

class Derived : public Base {
public:
    Derived() : t_("field of Derived") { cout << "  Derived()" << endl; }
    ~Derived() { cout << "  ~Derived()" << endl; }
private:
    Trace t_;
};

void by_value(Trace t) { cout << "  in by_value: " << t.name() << endl; }
void by_reference(const Trace& t) { cout << "  in by_reference: " << t.name() << endl; }

int early_return(int n) {
    Trace a("a in early_return");
    if (n > 0) {
        Trace b("b in early_return");
        return n * 2;
    }
    return 0;
}

int main() {
    cout << "Block:" << endl;
    {
        Trace x("x");
        Trace y("y");
    }
    cout << "Fields:" << endl;
    {
        Pair p;
    }
    cout << "Inheritance:" << endl;
    {
        Derived d;
    }
    cout << "Parameters:" << endl;
    {
        Trace z("z");
        by_value(z);
        by_reference(z);
        by_reference(Trace("temporary"));
    }
    cout << "return:" << endl;
    cout << "  result " << early_return(5) << endl;
    cout << "Loop with break:" << endl;
    for (int i = 0; i < 5; i++) {
        Trace t("loop");
        if (i == 1) {
            break;
        }
    }
    cout << "new/delete:" << endl;
    Trace* h = new Trace("heap");
    delete h;
    cout << "End" << endl;
    return 0;
}
