# cpp2c

Ein Compiler, **geschrieben in C++20**, der eine **Teilmenge von C++ nach C11** übersetzt.
Der Schwerpunkt liegt auf **Klassen**. Er zeigt konkret, was ein C++-Compiler hinter den
Kulissen tut:
- aus Klassen werden `struct`s und aus Methoden Funktionen mit `this`-Zeiger,
- aus virtuellen Methoden werden vtables,
- Konstruktoren und Destruktoren werden zu genau den richtigen Zeitpunkten aufgerufen.

Keine externen Abhängigkeiten, nur ein C++20-Compiler und CMake.

Es gibt dasselbe Projekt auch in Rust: [`../rust-cpp2c`](../rust-cpp2c). Beide Versionen
haben dieselbe Architektur und erzeugen (bis auf die Schreibweise einzelner
Gleitkomma-Literale) denselben C-Code.

```text
Quelltext ─► Lexer ─► Parser ─► Semantik ─► Codegenerierung ─► C-Code ─► cc ─► Programm
             Tokens    AST      TIR (typisiert, „abgesenkt“)
```

## Bauen

```bash
cmake -S . -B build -G Ninja
```

```bash
cmake --build build
```

Ohne Ninja einfach `-G Ninja` weglassen. Standard ist ein Release-Build.

## Benutzen

Übersetzen und direkt ausführen:

```bash
./build/cpp2c beispiele/formen.cpp --run
```

Nur den C-Code erzeugen (schreibt `beispiele/formen.c`):

```bash
./build/cpp2c beispiele/formen.cpp
```

C-Code auf die Standardausgabe:

```bash
./build/cpp2c beispiele/punkt.cpp -o -
```

| Option        | Bedeutung                                                              |
|---------------|------------------------------------------------------------------------|
| `-o <datei>`  | C-Ausgabe in `<datei>` (`-` = Standardausgabe), Standard: `<quelle>.c` |
| `-r`, `--run` | mit dem C-Compiler übersetzen (`-lm`) und sofort ausführen             |
| `--cc <cc>`   | C-Compiler wählen (Standard: `$CC`, sonst `cc`)                        |

## Beispiel

```cpp
class Tier {
public:
    virtual ~Tier() {}
    virtual const char* laut() const = 0;
};

class Hund : public Tier {
public:
    const char* laut() const override { return "Wuff"; }
};

int main() {
    Tier* t = new Hund();
    std::cout << t->laut() << std::endl;
    delete t;
}
```

wird zu (gekürzt):

```c
struct Tier {
    struct Tier_vt *_vptr;
};

struct Tier_vt {
    char *(*laut)(struct Tier *);
    void (*_dtor)(struct Tier *);
};

struct Hund {
    struct Tier _base;          /* Basisklasse als erstes Feld */
};

static struct Hund_vt Hund_vtable = {
    .laut = Hund_laut,
    ._dtor = Hund_dtor,
};

static char *Hund_laut(struct Tier *_self) {
    struct Hund *this = (struct Hund *)_self;
    return "Wuff";
}

static void Hund_ctor(struct Hund *this) {
    Tier_ctor(&this->_base);                               /* erst die Basis */
    this->_base._vptr = (struct Tier_vt *)&Hund_vtable;    /* dann die eigene vtable */
}

int main(void) {
    struct Hund *_n1 = cpp_new(sizeof(struct Hund));
    memset(_n1, 0, sizeof(*_n1));
    Hund_ctor(_n1);
    struct Tier *t = ((struct Tier *)_n1);
    fprintf(stdout, "%s", t->_vptr->laut(t));            /* virtueller Aufruf */
    ...
    _d2->_vptr->_dtor(_d2);                                /* virtueller Destruktor */
    free(_d2);
}
```

## Was cpp2c von Klassen versteht

**Grundlagen**
- `class` und `struct` mit `public`/`protected`/`private`, Zugriffsprüfung, `friend`-Funktionen
  und -Klassen
- Felder mit Initialisierern (`int x = 0;`) und Felder vom Klassentyp
- Methoden im Klassenrumpf oder ausserhalb (`double Kreis::umfang() const { ... }`)
- `const`-Methoden mit Prüfung der `const`-Korrektheit
- `static`-Felder (`int Form::anzahl = 0;`) und `static`-Methoden
- `this`, implizites `this->feld`, Namensverdeckung durch abgeleitete Klassen

**Konstruktion und Zerstörung (RAII)**
- Konstruktoren (überladbar, Standardargumente) mit Initialisierungsliste; Initialisierung in
  Deklarationsreihenfolge, wie C++ es vorschreibt
- Destruktoren: rückwärts am Blockende, bei `return`, `break` und `continue`; Felder und
  Basisklasse nach dem Destruktorrumpf
- temporäre Objekte, die am Ende des vollständigen Ausdrucks zerstört werden;
  Lebensdauerverlängerung bei `const T& r = f();`
- Kopierkonstruktor und Zuweisungsoperator: benutzerdefiniert oder implizit (elementweise)
- implizite Standardkonstruktoren und `= default`
- Aggregate: `Vektor v{1, 2};`, `Vektor w = {3, 4};`
- `new`/`delete`

**Vererbung und Polymorphie**
- Einfachvererbung (`public`), beliebig tief
- `virtual`, `override`, rein virtuelle Methoden (`= 0`), abstrakte Klassen
- virtuelle Destruktoren, `delete` über Basiszeiger
- korrektes Verhalten virtueller Aufrufe in Konstruktor und Destruktor
- qualifizierte Basisaufrufe `Basis::methode()`
- Umwandlung abgeleitet → Basis für Zeiger und Referenzen; Slicing bei Übergabe als Wert

**Operatoren und Überladung**
- Überladung freier Funktionen, Methoden und Konstruktoren nach Parametertypen (Rangfolge
  exakt, Promotion, Konvertierung; Mehrdeutigkeiten werden erkannt)
- Operatorüberladung als Methode oder freie Funktion: `+ - * / % == != < <= > >= ! = += -=
  *= /= [] <<`, auch `ostream& operator<<(ostream&, const T&)`

**Sonst**
- Referenzen `T&`/`const T&` als Parameter, lokale Variablen und Rückgabewerte
- `int`, `long`, `unsigned`, `char`, `bool`, `double`, …, Zeiger, Arrays aus Zahlen und Zeigern
- `if`, `while`, `do … while`, `for`, `break`, `continue`, `?:`, `auto`, `static_cast`, C-Casts
- `std::cout`/`std::cerr` mit `<<` und `std::endl`, `printf`, einige Funktionen aus
  `<cmath>`/`<cstdlib>`
- `#include` wird überlesen, `using namespace std;` und `std::` werden akzeptiert

## So wird übersetzt

| C++                           | C                                                            |
|-------------------------------|--------------------------------------------------------------|
| `class K : public B { ... }`  | `struct K { struct B _base; ... }`                           |
| Methode `K::f(int)`           | `K_f(struct K *this, int)`; bei Überladung `K_f_i`, `K_f_d`  |
| virtuelle Methode             | Eintrag in `struct K_vt`; Aufruf `obj->_vptr->f(obj, ...)`   |
| Konstruktor/Destruktor        | `K_ctor(...)`, `K_dtor(...)`                                 |
| `T&` / `const T&`             | `T *`                                                        |
| Klasse als Wert-Parameter     | Aufrufer legt eine Kopie an und übergibt ihre Adresse        |
| Klasse als Rückgabewert       | zusätzlicher Parameter `_ret`, das Objekt wird dort gebaut   |
| `std::cout << x`              | `fprintf(stdout, "%d", x)`                                   |
| `new K(1)` / `delete p`       | `cpp_new(sizeof(struct K))` + `K_ctor` / Destruktor + `free` |

Kopien werden wie in C++17 behandelt: Temporäre Werte werden direkt am Ziel konstruiert
(`K k = K(1);`, `return K(1);`). Die *optionale* Elision benannter Rückgabewerte (NRVO)
macht cpp2c nicht. Ein `return lokal;` ruft also den Kopierkonstruktor auf, wie
`g++ -fno-elide-constructors`.

## Fehlermeldungen

```text
fehler: `Konto::saldo_` ist privat
 --> privat.cpp:9:6
  |
9 |     k.saldo_ = 1000;
  |      ^
```

Geprüft werden u. a. Zugriffsrechte, `const`-Korrektheit, abstrakte Klassen, `override` ohne
überschriebene Methode, fehlende Standardkonstruktoren, mehrdeutige Überladungen, Typen von
Argumenten und Rückgabewerten sowie deklarierte, aber nie definierte Funktionen.

## Grenzen

Nicht unterstützt: Templates und die Standardbibliothek (`std::string`, `std::vector`, …),
Mehrfach- und virtuelle Vererbung, `namespace` (ausser `std`), `enum`, `switch`, Ausnahmen,
Lambdas, Move-Semantik (`T&&`), `operator()`, `++`/`--` als überladene Operatoren,
Konvertierungsoperatoren, Arrays von Objekten, `new T[n]`, globale Objekte vom Klassentyp,
statische lokale Variablen, `sizeof`, Präprozessor ausser `#include`.

Die Reihenfolge, in der Funktionsargumente ausgewertet werden, ist in C++ nicht festgelegt.
cpp2c arbeitet von links nach rechts, g++ oft von rechts nach links. Bei Argumenten mit
Seiteneffekten kann die Ausgabe darum abweichen.

## Aufbau

| Datei                     | Aufgabe                                                              |
|---------------------------|----------------------------------------------------------------------|
| `src/lexer.*`             | Tokens, Literale, `#include` überlesen                               |
| `src/parser.*`            | rekursiver Abstieg; kennt Klassennamen, um Deklarationen zu erkennen |
| `src/ast.hpp`             | Syntaxbaum                                                           |
| `src/sema.hpp`            | gemeinsame Datenstrukturen der Semantikanalyse                       |
| `src/sema.cpp`            | Klassen, Vererbung, vtable-Aufbau, implizite Elemente, Name-Mangling |
| `src/sema_expr.cpp`       | Namensauflösung, Konvertierungen, Überladungsauflösung, Operatoren   |
| `src/sema_stmt.cpp`       | Anweisungen, Konstruktor-Prolog, Destruktor-Epilog, Referenzen       |
| `src/tir.hpp`             | typisierte Zwischendarstellung (C++-Konzepte bereits aufgelöst)      |
| `src/codegen.*`           | C-Ausgabe: Strukturen, vtables, Lebensdauer von Objekten             |
| `src/types.*`             | Typen und arithmetische Konvertierungen (LP64)                       |
| `src/compiler.*`          | Schnittstelle `cpp2c::compile()`                                     |
| `src/main.cpp`            | Kommandozeilenprogramm                                               |

Fehler werden als `cpp2c::CompileError` (mit Position) geworfen und im Hauptprogramm
ausgegeben. Die Bäume nutzen `unique_ptr` (AST) bzw. `shared_ptr` auf unveränderliche
Knoten (TIR).

## Beispiele

| Datei              | Zeigt                                                                  |
|--------------------|------------------------------------------------------------------------|
| `punkt.cpp`        | Klasse, `const`-Methoden, Operatoren, `operator<<`, Standardargumente   |
| `formen.cpp`       | abstrakte Klasse, `virtual`/`override`, mehrstufige Vererbung, `static` |
| `lebensdauer.cpp`  | Reihenfolge von Konstruktoren/Destruktoren, Kopien, Temporäre, `return` |
| `konto.cpp`        | Kapselung, `friend`, Überladung, Referenzen, statische Methoden         |
| `stapel.cpp`       | Array-Feld, `operator[]`, `operator+=` mit `*this`, Kopie und Zuweisung |
| `rundgang.cpp`     | Aggregate, freie Operatoren, `auto`, `do-while`, NRVO-freie Rückgabe    |

## Tests

```bash
cmake --build build && ctest --test-dir build --output-on-failure
```

Eine eigene kleine Testumgebung (`tests/test.hpp`), keine externen Abhängigkeiten:

- `unit_tests`: Lexer, Parser (Rangfolge, Deklaration oder Ausdruck), Typen, Codegenerierung
- `fehler_tests`: Fehlermeldungen und ihre Positionen
- `integration_tests`: alle Beispiele gegen `*.erwartet` **und gegen g++**
  (`-std=c++17 -fno-elide-constructors`) sowie gezielte Semantiktests, z. B. Reihenfolge
  von Konstruktion und Zerstörung, virtuelle Aufrufe im Konstruktor, Slicing, temporäre
  Objekte, Zuweisung, `continue` mit Objekten im Schleifenrumpf

Einzelne Tests lassen sich über einen Namensteil auswählen, z. B. `./build/integration_tests slicing`.

Der erzeugte C-Code wird in den Tests mit `-Wall -Wextra -Werror` übersetzt. Er kompiliert
mit GCC und Clang ohne Warnungen. cpp2c selbst baut mit g++ und clang++ unter
`-Wall -Wextra -Wpedantic` ohne Warnungen.
