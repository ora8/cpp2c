// Preprocessor: #include, macros, conditional compilation.
#include <iostream>
#include "include/geometry.h"
#include "include/constants.h"   // #pragma once: is skipped
#include "include/geometry.h"    // include guard: is skipped

#define DEBUG 1
#define STR(x) #x
#define XSTR(x) STR(x)
#define CONCAT(a, b) a##b
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define LOG(...) std::cout << "[log] " << __VA_ARGS__ << std::endl
#define SHOW(expression) std::cout << #expression << " = " << (expression) << std::endl

#if VERSION_MAJOR > 1 && defined(PI)
#define NEW "new version"
#elif VERSION_MAJOR == 1
#define NEW "old version"
#else
#error unknown version
#endif

#ifndef NOT_DEFINED
#define DEFAULT 42
#endif

#if 0
All of this is skipped entirely, even "invalid code" like class {{{
#endif

int CONCAT(counter, _a) = 5;   // becomes counter_a

int main() {
    SHOW(SQUARE(3 + 1));
    SHOW(MAX(7, 3 * 3));
    SHOW(circle_area(2));
    std::cout << "Version " << XSTR(VERSION_MAJOR) "." XSTR(VERSION_MINOR) << " (" << NEW << ")" << std::endl;
    std::cout << "STR(PI) = " << STR(PI) << ", XSTR(PI) = " << XSTR(PI) << std::endl;
    std::cout << "counter_a = " << counter_a << ", DEFAULT = " << DEFAULT << std::endl;

    Point2<int> p{3, 4};
    SHOW(p.distance2());

#if DEBUG
    LOG("Line " << __LINE__ << ", " << 1 + 2 << " things");
#else
    LOG("no debug");
#endif

#undef DEBUG
#ifdef DEBUG
    std::cout << "DEBUG is still defined" << std::endl;
#else
    std::cout << "DEBUG is gone" << std::endl;
#endif
    return 0;
}
