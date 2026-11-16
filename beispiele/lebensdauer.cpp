// RAII: Konstruktoren und Destruktoren in der richtigen Reihenfolge.
#include <iostream>
using namespace std;

class Spur {
public:
    Spur(const char* name) : name_(name) { cout << "  + " << name_ << endl; }
    Spur(const Spur& o) : name_(o.name_) { cout << "  + Kopie von " << name_ << endl; }
    ~Spur() { cout << "  - " << name_ << endl; }
    const char* name() const { return name_; }
private:
    const char* name_;
};

class Paar {
public:
    Paar() : erstes_("erstes"), zweites_("zweites") { cout << "  Paar fertig" << endl; }
    ~Paar() { cout << "  Paar wird abgebaut" << endl; }
private:
    Spur erstes_;
    Spur zweites_;
};

class Basis {
public:
    Basis() { cout << "  Basis()" << endl; }
    ~Basis() { cout << "  ~Basis()" << endl; }
};

class Abgeleitet : public Basis {
public:
    Abgeleitet() : s_("Feld von Abgeleitet") { cout << "  Abgeleitet()" << endl; }
    ~Abgeleitet() { cout << "  ~Abgeleitet()" << endl; }
private:
    Spur s_;
};

void per_wert(Spur s) { cout << "  in per_wert: " << s.name() << endl; }
void per_referenz(const Spur& s) { cout << "  in per_referenz: " << s.name() << endl; }

int frueh_zurueck(int n) {
    Spur a("a in frueh_zurueck");
    if (n > 0) {
        Spur b("b in frueh_zurueck");
        return n * 2;
    }
    return 0;
}

int main() {
    cout << "Block:" << endl;
    {
        Spur x("x");
        Spur y("y");
    }
    cout << "Felder:" << endl;
    {
        Paar p;
    }
    cout << "Vererbung:" << endl;
    {
        Abgeleitet d;
    }
    cout << "Parameter:" << endl;
    {
        Spur z("z");
        per_wert(z);
        per_referenz(z);
        per_referenz(Spur("temporär"));
    }
    cout << "return:" << endl;
    cout << "  Ergebnis " << frueh_zurueck(5) << endl;
    cout << "Schleife mit break:" << endl;
    for (int i = 0; i < 5; i++) {
        Spur s("Schleife");
        if (i == 1) {
            break;
        }
    }
    cout << "new/delete:" << endl;
    Spur* h = new Spur("Heap");
    delete h;
    cout << "Ende" << endl;
    return 0;
}
