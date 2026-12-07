// A stack with a fixed array, operator overloading and copies.
#include <cstdio>

class Stapel {
public:
    Stapel() : groesse_(0) {}
    bool leer() const { return groesse_ == 0; }
    int groesse() const { return groesse_; }
    void push(int wert) {
        if (groesse_ < 16) {
            daten_[groesse_++] = wert;
        }
    }
    int pop() { return daten_[--groesse_]; }
    int oben() const { return daten_[groesse_ - 1]; }
    int operator[](int i) const { return daten_[i]; }
    Stapel& operator+=(int wert) {
        push(wert);
        return *this;
    }
private:
    int daten_[16];
    int groesse_;
};

void drucke(const char* titel, const Stapel& s) {
    printf("%s [", titel);
    for (int i = 0; i < s.groesse(); i++) {
        printf(i == 0 ? "%d" : ", %d", s[i]);
    }
    printf("]\n");
}

int main() {
    Stapel s;
    for (int i = 1; i <= 5; ++i) {
        s.push(i * i);
    }
    s += 100;
    (s += 200) += 300;
    drucke("s", s);

    Stapel kopie = s;
    kopie.pop();
    kopie.pop();
    drucke("kopie", kopie);
    drucke("s unverändert", s);

    Stapel zugewiesen;
    zugewiesen = kopie;
    int summe = 0;
    while (!zugewiesen.leer()) {
        summe += zugewiesen.pop();
    }
    printf("Summe der Kopie: %d\n", summe);
    return 0;
}
