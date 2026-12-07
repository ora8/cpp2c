// A header with a classic include guard.
#ifndef GEOMETRY_H
#define GEOMETRY_H

#include "constants.h"

#define SQUARE(x) ((x) * (x))

template <typename T>
struct Point2 {
    T x, y;
    T distance2() const { return SQUARE(x) + SQUARE(y); }
};

inline double circle_area(double r) { return PI * SQUARE(r); }

#endif
