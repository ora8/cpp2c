// Shared by main.cpp and stats.cpp: constexpr functions, a struct and declarations.
#ifndef STATS_HPP
#define STATS_HPP

#include <string>
#include <vector>

namespace stats {

constexpr int square(int x) {
    return x * x;
}

// runs at compile time when used in a constant expression
constexpr int sum_of_squares(int n) {
    int sum = 0;
    for (int i = 1; i <= n; ++i) sum += square(i);
    return sum;
}

constexpr bool is_prime(int n) {
    if (n < 2) return false;
    for (int d = 2; d * d <= n; ++d)
        if (n % d == 0) return false;
    return true;
}

struct Sample {
    char tag;
    double value;
    int count;
};

// a cache line of its own: no two buckets share one
struct alignas(64) Bucket {
    double sum;
    int count;
};

double mean(const std::vector<double>& values);
double spread(const std::vector<double>& values);
void report(const std::string& title, const std::vector<double>& values);
int reports();

}  // namespace stats

#endif
