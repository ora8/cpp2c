// A program of two source files: translate both into one C file with
//   ./build/cpp2c examples/two_files/main.cpp examples/two_files/stats.cpp --run
#include <iostream>
#include <string>
#include <vector>

#include "stats.hpp"

// evaluated at compile time: the C code only contains the results
static_assert(stats::sum_of_squares(3) == 14, "1 + 4 + 9");
static_assert(stats::is_prime(97) && !stats::is_prime(91));
static_assert(alignof(stats::Sample) == alignof(double));
static_assert(alignof(stats::Bucket) == 64 && sizeof(stats::Bucket) == 64);

constexpr int table_size = stats::sum_of_squares(4);  // 30
int table[table_size];

namespace {
int report_count = 100;  // a different variable than the one in stats.cpp

int primes_below(int limit) {
    int n = 0;
    for (int i = 0; i < limit; ++i)
        if (stats::is_prime(i)) ++n;
    return n;
}
}  // namespace

int main() {
    std::cout << "[main.cpp] table has " << sizeof(table) / sizeof(table[0]) << " entries\n";
    std::cout << "[main.cpp] Sample: size " << sizeof(stats::Sample) << ", alignment "
              << alignof(stats::Sample) << "\n";
    alignas(32) char buffer[8] = {};
    stats::Bucket buckets[2]{};
    std::cout << "[main.cpp] Bucket: size " << sizeof(stats::Bucket) << ", alignment "
              << alignof(stats::Bucket) << ", two buckets take " << sizeof(buckets)
              << " bytes, buffer: " << sizeof(buffer) << " bytes\n";

    std::vector<double> temperatures{12.5, 14.0, 9.5, 17.25};
    stats::report("temperatures", temperatures);
    std::vector<double> prices{3.5, 2.25, 8.0};
    stats::report("prices", prices);

    char squares[stats::square(3)];  // an array length from a constexpr function
    std::cout << "[main.cpp] " << sizeof(squares) << " squares, " << primes_below(50) << " primes below 50, "
              << stats::reports() << " reports (main's own counter: " << report_count << ")\n";
    return 0;
}
