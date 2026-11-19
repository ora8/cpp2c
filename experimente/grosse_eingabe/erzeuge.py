#!/usr/bin/env python3
"""Erzeugt eine große Quelldatei für Laufzeitmessungen von cpp2c.

Aufruf: python3 erzeuge.py N [M] > gross.cpp
N Blöcke mit je einer Klasse, einem Klassentemplate, einer Vererbung und
einigen Funktionen; main ruft alles auf. Mit M bekommt jedes Klassentemplate
zusätzlich M Methoden, die nie aufgerufen werden (wie in Bibliotheks-Templates).
"""
import sys

n = int(sys.argv[1]) if len(sys.argv) > 1 else 1000
ungenutzt = int(sys.argv[2]) if len(sys.argv) > 2 else 0
out = ["// Erzeugt von experimente/grosse_eingabe/erzeuge.py", "#include <iostream>", "using namespace std;", ""]
def ungenutzte_methoden():
    return "".join(f"""
    T maximum{k}() const {{
        T m = daten[0];
        for (int j = 1; j < anzahl; ++j) {{
            if (daten[j] > m) m = daten[j];
        }}
        return m + {k};
    }}""" for k in range(ungenutzt))

for i in range(n):
    out.append(f"""
class Konto{i} {{
public:
    Konto{i}(const char* inhaber, long start = 0) : inhaber_(inhaber), saldo_(start) {{}}
    bool abheben(long betrag) {{
        if (betrag <= 0 || betrag > saldo_) {{
            return false;
        }}
        saldo_ -= betrag;
        return true;
    }}
    void einzahlen(long betrag) {{ saldo_ += betrag; }}
    long saldo() const {{ return saldo_; }}
    const char* inhaber() const {{ return inhaber_; }}
private:
    const char* inhaber_;
    long saldo_;
}};

template <typename T, int N>
struct Puffer{i} {{
    T daten[N];
    int anzahl = 0;
    void rein(T x) {{ if (anzahl < N) daten[anzahl++] = x; }}
    T summe() const {{
        T s = 0;
        for (int k = 0; k < anzahl; ++k) s += daten[k];
        return s;
    }}{ungenutzte_methoden()}
}};

class Form{i} {{
public:
    virtual ~Form{i}() {{}}
    virtual double flaeche() const = 0;
}};

class Rechteck{i} : public Form{i} {{
public:
    Rechteck{i}(double b, double h) : b_(b), h_(h) {{}}
    double flaeche() const override {{ return b_ * h_; }}
private:
    double b_;
    double h_;
}};

int quadratsumme{i}(int bis) {{
    int summe = 0;
    for (int k = 1; k <= bis; ++k) {{
        summe += k * k;
    }}
    return summe;
}}

long teste{i}() {{
    Konto{i} konto("Anna", 1000);
    konto.einzahlen({i});
    konto.abheben(10);
    Puffer{i}<int, 8> p;
    p.rein(1);
    p.rein({i});
    Rechteck{i} r(2.0, 3.0);
    const Form{i}& f = r;
    return konto.saldo() + p.summe() + quadratsumme{i}(10) + (long)f.flaeche();
}}""")
out.append("\nint main() {\n    long gesamt = 0;")
for i in range(n):
    out.append(f"    gesamt += teste{i}();")
out.append('    cout << "gesamt = " << gesamt << endl;\n    return 0;\n}')
print("\n".join(out))
