// Präprozessor: #include, Makros, bedingte Übersetzung.
#include <iostream>
#include "include/geometrie.h"
#include "include/konstanten.h"   // #pragma once: wird übersprungen
#include "include/geometrie.h"    // Include-Guard: wird übersprungen

#define DEBUG 1
#define STR(x) #x
#define XSTR(x) STR(x)
#define VERBINDE(a, b) a##b
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define LOG(...) std::cout << "[log] " << __VA_ARGS__ << std::endl
#define ZEIGE(ausdruck) std::cout << #ausdruck << " = " << (ausdruck) << std::endl

#if VERSION_MAJOR > 1 && defined(PI)
#define NEU "neue Version"
#elif VERSION_MAJOR == 1
#define NEU "alte Version"
#else
#error unbekannte Version
#endif

#ifndef NICHT_DEFINIERT
#define STANDARD 42
#endif

#if 0
Das hier wird komplett überlesen, auch "ungültiger Code" wie class {{{
#endif

int VERBINDE(zaehler, _a) = 5;   // wird zu zaehler_a

int main() {
    ZEIGE(QUADRAT(3 + 1));
    ZEIGE(MAX(7, 3 * 3));
    ZEIGE(kreisflaeche(2));
    std::cout << "Version " << XSTR(VERSION_MAJOR) "." XSTR(VERSION_MINOR) << " (" << NEU << ")" << std::endl;
    std::cout << "STR(PI) = " << STR(PI) << ", XSTR(PI) = " << XSTR(PI) << std::endl;
    std::cout << "zaehler_a = " << zaehler_a << ", STANDARD = " << STANDARD << std::endl;

    Punkt2<int> p{3, 4};
    ZEIGE(p.abstand2());

#if DEBUG
    LOG("Zeile " << __LINE__ << ", " << 1 + 2 << " Dinge");
#else
    LOG("kein Debug");
#endif

#undef DEBUG
#ifdef DEBUG
    std::cout << "DEBUG ist noch definiert" << std::endl;
#else
    std::cout << "DEBUG ist weg" << std::endl;
#endif
    return 0;
}
