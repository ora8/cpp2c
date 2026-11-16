// Polymorphie: abstrakte Basisklasse, virtuelle Methoden, virtueller Destruktor.
#include <iostream>
using namespace std;

class Form {
public:
    Form(const char* name) : name_(name) { anzahl++; }
    virtual ~Form() { anzahl--; cout << "~Form(" << name_ << ")" << endl; }
    virtual double flaeche() const = 0;
    virtual double umfang() const = 0;
    void beschreibe() const {
        cout << name_ << ": Fläche " << flaeche() << ", Umfang " << umfang() << endl;
    }
    static int anzahl;
protected:
    const char* name_;
};

int Form::anzahl = 0;

class Rechteck : public Form {
public:
    Rechteck(double b, double h) : Form("Rechteck"), b_(b), h_(h) {}
    Rechteck(double seite, const char* name) : Form(name), b_(seite), h_(seite) {}
    double flaeche() const override { return b_ * h_; }
    double umfang() const override { return 2 * (b_ + h_); }
private:
    double b_, h_;
};

class Quadrat : public Rechteck {
public:
    Quadrat(double s) : Rechteck(s, "Quadrat") {}
    ~Quadrat() { cout << "~Quadrat" << endl; }
};

class Kreis : public Form {
public:
    Kreis(double r) : Form("Kreis"), r_(r) {}
    double flaeche() const override { return 3.14159 * r_ * r_; }
    double umfang() const override;
private:
    double r_;
};

double Kreis::umfang() const { return 2 * 3.14159 * r_; }

double gesamtflaeche(Form* formen[], int n) {
    double summe = 0;
    for (int i = 0; i < n; i++) {
        summe += formen[i]->flaeche();
    }
    return summe;
}

int main() {
    Form* formen[3] = { new Rechteck(3, 4), new Kreis(1), new Quadrat(2) };
    cout << "Anzahl Formen: " << Form::anzahl << endl;
    for (int i = 0; i < 3; i++) {
        formen[i]->beschreibe();
    }
    cout << "Gesamtfläche: " << gesamtflaeche(formen, 3) << endl;
    for (int i = 0; i < 3; i++) {
        delete formen[i];
    }
    cout << "Anzahl Formen: " << Form::anzahl << endl;
    return 0;
}
