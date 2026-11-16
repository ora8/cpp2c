// Ein Header mit klassischem Include-Guard.
#ifndef GEOMETRIE_H
#define GEOMETRIE_H

#include "konstanten.h"

#define QUADRAT(x) ((x) * (x))

template <typename T>
struct Punkt2 {
    T x, y;
    T abstand2() const { return QUADRAT(x) + QUADRAT(y); }
};

inline double kreisflaeche(double r) { return PI * QUADRAT(r); }

#endif
