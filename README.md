# cpp2c

Ein Compiler, **geschrieben in C++20**, der eine **Teilmenge von C++ nach C11** übersetzt.
Der Schwerpunkt liegt auf **Klassen** und **Templates**, dazu kommt ein vollständiger
**Präprozessor**. Er zeigt konkret, was ein C++-Compiler hinter den Kulissen tut:
- aus Klassen werden `struct`s und aus Methoden Funktionen mit `this`-Zeiger,
- aus virtuellen Methoden werden vtables,
- Konstruktoren und Destruktoren werden zu genau den richtigen Zeitpunkten aufgerufen,
- jede Template-Instanz wird eine eigene Klasse bzw. Funktion (`Stapel<int>` → `struct Stapel_i`).

Keine externen Abhängigkeiten, nur ein C++20-Compiler und CMake.

Es gibt eine ältere Version desselben Projekts in Rust: [`../rust-cpp2c`](../rust-cpp2c)
(gleiche Architektur, aber ohne Präprozessor und Templates).

```text
Quelltext ─► Lexer ─► Präprozessor ─► Parser ─► Semantik ─► Codegenerierung ─► C-Code ─► cc
             Tokens   Tokens          AST       TIR (typisiert, „abgesenkt“)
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
| `-I <ordner>` | Suchpfad für `#include` (mehrfach, auch `-Iordner`)                    |
| `-D NAME[=W]` | Makro definieren (auch `-DNAME=W`)                                     |
| `-E`          | nur den Präprozessor ausführen und das Ergebnis ausgeben               |

Nur vorverarbeiten, etwa um Makros zu verstehen:

```bash
./build/cpp2c -E beispiele/makros.cpp
```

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

## Präprozessor

Der Präprozessor arbeitet wie in einem echten Compiler auf Tokens, vor dem Parser:

- `#include "datei"` sucht relativ zur einbindenden Datei, dann in den `-I`-Pfaden;
  `#include <datei>` sucht in den `-I`-Pfaden. Bekannte Standard-Header (`<iostream>`,
  `<cmath>`, …) werden überlesen, die Bibliothek ist eingebaut.
- `#pragma once` und klassische Include-Guards
- `#define` / `#undef` für Objekt- und Funktionsmakros, mit `#` (Zeichenkette), `##`
  (Verketten) und `__VA_ARGS__`. Rekursion wird wie im Standard über „Hide-Sets“ verhindert
  (`#define x x + 1` expandiert genau einmal).
- `#if`, `#elif`, `#else`, `#endif`, `#ifdef`, `#ifndef`, `defined(X)`; Ausdrücke mit allen
  Operatoren der Sprache C (ohne Seiteneffekte), unbekannte Namen werden zu 0
- `#error`, `#warning`, `#pragma once`; andere Pragmas und `#line` werden ignoriert
- vordefiniert: `__cplusplus` (201703L), `__FILE__`, `__LINE__`, `__cpp2c__`
- Zeilenfortsetzung mit `\` am Zeilenende

Fehler in eingebundenen Dateien werden mit Dateiname und Zeile der Header-Datei gemeldet.

## Templates

Templates werden wie in C++ durch **Instanziierung** übersetzt. Für jede neue
Argumentkombination wird der Syntaxbaum des Templates kopiert, wobei die Parameter ersetzt
werden. Das Ergebnis ist eine gewöhnliche Klasse oder Funktion.

```cpp
template <typename T, int N = 4>
class Feld {
public:
    void hinzu(const T& x) { if (n_ < N) daten_[n_++] = x; }
    T summe() const;
private:
    T daten_[N];
    int n_ = 0;
};

template <typename T, int N>
T Feld<T, N>::summe() const { T s = T(); for (int i = 0; i < n_; i++) s = s + daten_[i]; return s; }

template <typename T>
T groesster(T a, T b) { return a > b ? a : b; }

Feld<double, 8> f;          // → struct Feld_d_8
groesster(3, 7);            // → groesster_i (T aus den Argumenten abgeleitet)
groesster<double>(1, 2.5);  // explizit: → groesster_d
```

- Klassen- und Funktionstemplates mit Typparametern (`typename`/`class`) und ganzzahligen
  Wertparametern (`int N`), jeweils auch mit Standardwerten
- Deduktion der Template-Argumente aus den Aufrufargumenten, auch durch `T*`, `const T&`
  und Template-IDs hindurch (`template <class T, int N> int laenge(const Feld<T, N>&)`)
- explizite Argumente (`groesster<double>(…)`), verschachtelt (`Liste<Paar<int, int>>`;
  `>>` wird korrekt geteilt)
- Methoden, Konstruktoren und statische Felder ausserhalb der Klasse:
  `template <class T> void Stapel<T>::push(const T& x) { … }`
- Templates als Basisklassen (`class B : public Basis<T>`, `: Basis<T>(x)`), virtuelle
  Methoden in Templates, `friend`-Operatoren in Klassentemplates, Operator-Templates
  (`template <class A, class B> ostream& operator<<(ostream&, const Paar<A, B>&)`)
- Bei gleich guter Übereinstimmung gewinnt eine gewöhnliche Funktion gegen ein Template.
- Wie in C++ werden Methoden einer Template-Klasse **nur übersetzt, wenn sie benutzt
  werden**. `Stapel<Text>` funktioniert also, auch wenn eine unbenutzte Methode für `Text`
  nicht übersetzbar wäre.
- Fehler in einer Instanz nennen sie: `… (bei der Instanziierung von `groesster<Bruch>`)`

### Spezialisierungen

```cpp
template <int N> struct Fak { static const long wert = N * Fak<N - 1>::wert; };
template <>      struct Fak<0> { static const long wert = 1; };          // explizit

template <class T> struct IstZeiger     { static const bool wert = false; };
template <class T> struct IstZeiger<T*> { static const bool wert = true; };   // partiell

template <class T> const char* typname() { return "unbekannt"; }
template <> const char* typname<int>() { return "int"; }                  // Funktion

template <> void Kiste<double>::beschreibe() const { ... }                // nur eine Methode
```

- **explizite Spezialisierungen** von Klassentemplates (`template <> class K<int> { … };`).
  Ihre Methoden werden ausserhalb wie in C++ *ohne* `template <>` definiert
  (`void K<int>::f() { … }`).
- **partielle Spezialisierungen** von Klassentemplates, mit Mustern wie `K<T*>`, `K<T, T>`,
  `K<T, int>`, `K<T, 0>`, `K<Box<T>>`. Passen mehrere, gewinnt wie in C++ die speziellste
  (partielle Ordnung). Sind zwei gleich speziell, gibt es eine Fehlermeldung.
- **explizite Spezialisierungen von Funktionstemplates**, mit Argumenten (`f<int>(…)`) oder
  abgeleitet (`template <> void drucke(const bool& b)`). Wie in C++ nimmt die
  Überladungsauflösung das primäre Template, die Spezialisierung liefert nur den Rumpf.
- **Spezialisierung einzelner Methoden** (`template <> void K<double>::f() { … }`); der Rest
  der Klasse kommt aus dem primären Template.
- **Konstanten zur Übersetzungszeit**: `static const`-Ganzzahlen mit Initialisierer (auch
  rekursiv über andere Instanzen) und globale `const int` dürfen in Template-Argumenten und
  Array-Längen stehen, etwa `Feld<int, Fak<4>::wert>` oder `int puffer[BASIS * 2];`.
  Damit funktioniert klassische Template-Metaprogrammierung. Endlose Rekursion wird erkannt.
- Spezialisierungen müssen wie in C++ vor der ersten Verwendung stehen.

### Variadische Templates

```cpp
void drucke() { cout << endl; }

template <typename T, typename... Rest>
void drucke(const T& erstes, const Rest&... rest) {
    cout << erstes << (sizeof...(rest) > 0 ? ", " : "");
    drucke(rest...);
}

template <typename... Ts>
auto summe(Ts... werte) { return (werte + ... + 0); }          // Fold-Ausdruck

template <typename T, typename... Rest>                         // Tupel durch Rekursion
struct Tupel<T, Rest...> : public Tupel<Rest...> {
    T kopf;
    Tupel(T k, Rest... r) : Tupel<Rest...>(r...), kopf(k) {}
};
```

Jede Instanz bekommt die Parameter einzeln: `drucke(1, 2.5, "x")` wird zur C-Funktion
`drucke_i_P2_d_cp(int *erstes, double *rest__0, char **rest__1)`.

- Typ- und Wert-Packs (`typename... Ts`, `int... Ns`) für Funktions- und Klassentemplates,
  Funktionsparameter-Packs (`Ts... args`, `const Ts&... args`)
- Pack-Expansion mit beliebigem Muster in Argumentlisten, Initialisierungslisten,
  Template-Argumenten, Basisklassen und Initialisierungslisten von Konstruktoren:
  `f(args...)`, `f(g(args)...)`, `int a[] = {args...};`, `Tupel<Rest...>`
- `sizeof...(Ts)` bzw. `sizeof...(args)`, auch als Konstante (`static const int n = sizeof...(Ts);`)
- Fold-Ausdrücke aller vier Formen: `(args + ...)`, `(... && args)`, `(args + ... + 0)`,
  `(std::cout << ... << args)`, auch mit Komma: `((std::cout << args << " "), ...)`.
  Leere Folds mit `&&`, `||` und `,` ergeben `true`, `false` bzw. nichts.
- Deduktion der Packs aus den Aufrufargumenten und durch Template-IDs hindurch
  (`int laenge(const Liste<Ts...>&)`), explizite Pack-Argumente `f<int, double, char>(…)`
- partielle Spezialisierung mit Packs (`Tupel<T, Rest...>`, `Art<int, R...>`) samt
  partieller Ordnung, `Tupel<>` als explizite Spezialisierung, Vorwärtsdeklaration
  `template <typename... Ts> struct Tupel;`
- Bei gleich guter Übereinstimmung hat ein Template ohne Pack Vorrang vor einem variadischen.
- Rückgabetyp `auto` (C++14): Er wird aus der ersten `return`-Anweisung abgeleitet, auch bei
  gewöhnlichen Funktionen.

### Member-Templates

```cpp
class Protokoll {
public:
    template <typename T> void schreibe(const T& wert) { ... }
    void schreibe(bool b) { ... }                     // gewöhnliche Methode hat Vorrang
    template <typename T> static T doppelt(T x) { return x + x; }
};

template <typename T>
class Box {
public:
    template <typename U> Box(const Box<U>& andere);  // umwandelnder Konstruktor
    template <typename U> Box<U> umwandeln() const;
};

template <typename T>
template <typename U>                                 // zwei Köpfe: Klasse und Methode
Box<U> Box<T>::umwandeln() const { return Box<U>(static_cast<U>(wert_)); }

p.schreibe(42);  p.schreibe<int>('A');  Protokoll::doppelt<double>(1.25);  z.template weiter<10>();
```

- Methoden-Templates in gewöhnlichen Klassen und in Klassentemplates, auch `static`, `const`,
  variadisch, mit Rückgabetyp `auto` und als Operator (`template <class U> bool operator==(const Box<U>&)`)
- Konstruktor-Templates; wie in C++ unterdrücken sie den impliziten Standardkonstruktor
- Aufrufe mit Deduktion, mit expliziten Argumenten (`obj.f<int>(…)`, `K::f<int>(…)`, `f<T>(…)`
  im Klassenrumpf, auch vor der Deklaration von `f`) und mit `obj.template f<T>()`
- Definition ausserhalb der Klasse: `template <class U> void K::f(U)` bzw. mit zwei Köpfen
  für Klassentemplates, auch für Konstruktoren (`template <class T> template <class U> K<T>::K(const K<U>&)`)
- Vererbung und Namensverdeckung wie bei gewöhnlichen Methoden; Member-Templates dürfen nicht
  `virtual` sein. Jede Instanz wird nur übersetzt, wenn sie benutzt wird
  (`Box_d_umwandeln_t0_i` für `Box<double>::umwandeln<int>`).

## Verschachtelte Klassen

```cpp
class Bank {
public:
    class Konto {                            // öffentlich: Bank::Konto
    public:
        void zeige() const;
    private:
        long saldo_;
    };
    static const char* waehrung();
private:
    struct Pruefer;                          // privat, nur vorwärts deklariert
};
void Bank::Konto::zeige() const { cout << saldo_ << " " << waehrung(); }

template <typename T> class Liste {
    struct Knoten { T wert; Knoten* naechster; };   // privat
public:
    class Iterator { Knoten* k_; /* … */ };
};
for (typename Liste<T>::Iterator it = l.anfang(); it.gueltig(); it.weiter()) …
```

- `class`/`struct` in Klassen und Klassentemplates, beliebig tief (`Aussen::Mitte::Innen`)
- Vorwärtsdeklaration im Klassenrumpf, Definition später im Rumpf oder ausserhalb
  (`class Bank::Konto { … };`), Methoden und statische Elemente ausserhalb
  (`void Bank::Konto::zeige() const`)
- Zugriffsrechte: verschachtelte Klassen sehen private Elemente der umschliessenden Klasse;
  eine private verschachtelte Klasse darf nur innerhalb ihrer Klasse benutzt werden
- Im Rumpf gelten einfache Namen der umschliessenden Klassen: Typen (`Knoten`), statische
  Methoden und statische Felder (`waehrung()`, `anzahl`)
- Ausdrücke `Bank::Konto(…)`, `new Bank::Konto(…)`, `Bank::Konto::statisch()`
- Bei Klassentemplates gehören die verschachtelten Klassen zur Instanz: `Liste<int>::Iterator`
  wird zu `struct Liste_i_Iterator`; ihre Methoden werden ebenfalls nur bei Bedarf übersetzt.
  `typename` vor `Liste<T>::Iterator` ist erlaubt
- Methoden verschachtelter Klassen eines Klassentemplates müssen im Klassenrumpf stehen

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
- Arrays von Objekten (`Punkt p[3];`, `Punkt q[2] = {Punkt(1, 2)};`, auch als Felder):
  Elemente werden der Reihe nach konstruiert, kopiert, zugewiesen und rückwärts zerstört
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
- `if`, `while`, `do … while`, `for`, `break`, `continue`, `?:` (auch mit Objekten), `auto`,
  `static_cast`, C-Casts
- `std::cout`/`std::cerr` mit `<<` und `std::endl`, `printf`, einige Funktionen aus
  `<cmath>`/`<cstdlib>`
- `using namespace std;` und `std::` werden akzeptiert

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
| `Stapel<int>`                 | eigene Struktur `struct Stapel_i` mit eigenen Methoden       |
| `groesster<double>(…)`        | eigene Funktion `groesster_d`                                |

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

### Mehrere Fehler auf einmal

cpp2c hört nicht beim ersten Fehler auf, sondern meldet alle (höchstens 50) in der
Reihenfolge des Quelltexts und schliesst mit `N Fehler gefunden.`:

```text
fehler: `;` erwartet, gefunden `}`
 --> punkt.cpp:7:31
...
fehler: `)` erwartet, gefunden `{`
  --> punkt.cpp:23:32
...
5 Fehler gefunden.
```

- **Präprozessor und Lexer:** Eine fehlerhafte Direktive wird gemeldet und ihre Zeile
  übersprungen; eine kaputte `#if`/`#elif`-Bedingung gilt als falsch. Jedes `#error` wird
  gemeldet, ohne abzubrechen. Ein fehlerhafter Makroaufruf fällt samt Argumenten weg, ein
  kaputtes Literal bis zum Zeilenende. Ein offenes `#if` am Dateiende wird gemeldet und
  geschlossen. Gibt es hier Fehler, endet die Übersetzung nach dem Präprozessor – ein fehlender
  Header würde im Parser sonst nur Folgefehler („unbekannter Typ“) auslösen. Nur
  `#include`-Endlosschleifen brechen sofort ab.
- **Syntax:** Nach einem Fehler überspringt der Parser den Rest des Konstrukts bis zum nächsten
  `;` bzw. bis hinter den nächsten `{…}`-Block und macht dort weiter – auf oberster Ebene, im
  Klassenrumpf und in jedem Block. Steht der Fehler am Anfang einer Zeile (typisch: vergessenes
  `;` in der Zeile davor), geht es gleich dort weiter.
- **Semantik** wird erst geprüft, wenn die Syntax fehlerfrei ist – ein lückenhafter Syntaxbaum
  würde nur Folgefehler liefern. Gemeldet wird dann pro Anweisung, Funktion und Deklaration.
- **Folgefehler** werden unterdrückt: Scheitert z. B. `K z("x");`, sind spätere Meldungen über
  `z` bis zum Ende des Blocks still; ebenso Meldungen über Klassen und Funktionen, deren
  Deklaration scheiterte. Eine Anweisung endet beim ersten Fehler – in `y + w` mit
  fehlerhaftem `y` wird `w` also erst im nächsten Durchgang geprüft.
- Endlose Template-Rekursion beendet die Übersetzung sofort.

Beispiele: `beispiele/praeprozessorfehler.cpp`, `beispiele/syntaxfehler.cpp` und
`beispiele/fehler.cpp` (Semantik).
In der Programmierschnittstelle ist das ein `CompileErrors` (abgeleitet von `CompileError`,
nach aussen der erste Fehler); `all()` liefert alle.

## Grenzen

Nicht unterstützt: die Standardbibliothek (`std::string`, `std::vector`, …),
Methoden partieller Spezialisierungen ausserhalb der Klasse, Vorwärtsdeklarationen von
Spezialisierungen, mehrere Packs in einem Funktionstemplate, der allgemeine Komma-Operator
(nur in Fold-Ausdrücken), Member-Klassentemplates, Spezialisierungen von Member-Templates,
Methoden verschachtelter Klassen eines Klassentemplates ausserhalb der Klasse,
abhängige Namen von Template-Parametern (`typename T::x`), Mehrfach- und virtuelle Vererbung, `namespace` (ausser
`std`), `enum`, `switch`, Ausnahmen, Lambdas, Move-Semantik (`T&&`), `operator()`,
`++`/`--` als überladene Operatoren, Konvertierungsoperatoren, `new T[n]`, globale Objekte
vom Klassentyp, statische lokale Variablen, `sizeof`.

Die Reihenfolge, in der Funktionsargumente ausgewertet werden, ist in C++ nicht festgelegt.
cpp2c arbeitet von links nach rechts, g++ oft von rechts nach links. Bei Argumenten mit
Seiteneffekten kann die Ausgabe darum abweichen.

## Aufbau

| Datei                     | Aufgabe                                                              |
|---------------------------|----------------------------------------------------------------------|
| `src/lexer.*`             | Tokens mit Zeilenanfang/Leerraum, Literale, Zeilenfortsetzung        |
| `src/preprocessor.*`      | `#include`, Makros, bedingte Übersetzung, `SourceManager`            |
| `src/parser.*`            | rekursiver Abstieg; kennt Klassen-/Templatenamen, um Deklarationen zu erkennen |
| `src/ast.hpp`             | Syntaxbaum                                                           |
| `src/sema.hpp`            | gemeinsame Datenstrukturen der Semantikanalyse                       |
| `src/sema.cpp`            | Klassen, Vererbung, vtable-Aufbau, implizite Elemente, Name-Mangling |
| `src/sema_expr.cpp`       | Namensauflösung, Konvertierungen, Überladungsauflösung, Operatoren   |
| `src/sema_stmt.cpp`       | Anweisungen, Konstruktor-Prolog, Destruktor-Epilog, Referenzen       |
| `src/sema_template.cpp`   | Instanziierung (Kopieren mit Ersetzen, Pack-Expansion, Folds), Deduktion, Spezialisierungen und partielle Ordnung, Konstanten |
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
| `templates.cpp`    | Funktions-/Klassentemplates, Deduktion, `Feld<T, N>`, `Liste<Paar<…>>`  |
| `makros.cpp`       | `#include` eigener Header (`include/`), Makros mit `#`/`##`, `#if`      |
| `spezialisierung.cpp` | explizite und partielle Spezialisierungen, `Fak<N>`/`Fib<N>`, Typeigenschaften |
| `variadisch.cpp`   | Parameterpacks, rekursives `drucke`, Fold-Ausdrücke, `Tupel<Ts...>`, Wert-Packs |
| `member_templates.cpp` | Methoden- und Konstruktor-Templates, Definition mit zwei Köpfen, `obj.template f<N>()` |
| `verschachtelt.cpp` | `Bank::Konto` mit Zugriff auf `Bank`, `Liste<T>::Knoten`/`Iterator`, drei Ebenen |
| `fehler.cpp`      | absichtlich fehlerhaft: sechs Fehler in einem Durchgang, Folgefehler unterdrückt (Ausgabe in `fehler.fehler`) |
| `syntaxfehler.cpp` | absichtlich fehlerhaft: sechs Syntaxfehler, der Parser macht nach jedem weiter (Ausgabe in `syntaxfehler.fehler`) |
| `praeprozessorfehler.cpp` | absichtlich fehlerhaft: 13 Fehler in Direktiven, Makroaufrufen und Literalen (Ausgabe in `praeprozessorfehler.fehler`) |

## Tests

```bash
cmake --build build && ctest --test-dir build --output-on-failure
```

Eine eigene kleine Testumgebung (`tests/test.hpp`), keine externen Abhängigkeiten:

- `unit_tests`: Lexer, Präprozessor (Makros, Hide-Sets, Bedingungen), Parser (Rangfolge,
  Deklaration oder Ausdruck, Templates), Typen, Codegenerierung
- `fehler_tests`: Fehlermeldungen und ihre Positionen
- `integration_tests`: alle Beispiele gegen `*.erwartet` **und gegen g++**
  (`-std=c++17 -fno-elide-constructors`) sowie gezielte Semantiktests, z. B. Reihenfolge
  von Konstruktion und Zerstörung, virtuelle Aufrufe im Konstruktor, Slicing, temporäre
  Objekte, Zuweisung, `continue` mit Objekten im Schleifenrumpf, Templates (Vererbung,
  Deduktion, Objekt-Arrays), Spezialisierungen mit Objekten, Konstanten zur Übersetzungszeit,
  variadische Templates (Überladung, partielle Ordnung, Objekte in Packs), Member-Templates
  (Vererbung, Verdeckung, Konstruktor-Templates)
  und `#include` mit `-I`/`-D`

Einzelne Tests lassen sich über einen Namensteil auswählen, z. B. `./build/integration_tests slicing`.

Der erzeugte C-Code wird in den Tests mit `-Wall -Wextra -Werror` übersetzt. Er kompiliert
mit GCC und Clang ohne Warnungen. cpp2c selbst baut mit g++ und clang++ unter
`-Wall -Wextra -Wpedantic` ohne Warnungen.
