// The statistics: prints its own lines with std::cout.
#include "stats.hpp"

#include <iostream>

namespace {
int report_count = 0;  // private to this file (main.cpp has a variable of the same name)

double largest(const std::vector<double>& values) {
    double m = values[0];
    for (double v : values)
        if (v > m) m = v;
    return m;
}
}  // namespace

namespace stats {

double mean(const std::vector<double>& values) {
    double sum = 0;
    for (double v : values) sum += v;
    return values.empty() ? 0 : sum / values.size();
}

double spread(const std::vector<double>& values) {
    double smallest = values[0];
    for (double v : values)
        if (v < smallest) smallest = v;
    return largest(values) - smallest;
}

void report(const std::string& title, const std::vector<double>& values) {
    ++report_count;
    std::cout << "[stats.cpp] report " << report_count << ": " << title << "\n";
    std::cout << "  values: " << values.size() << ", mean: " << mean(values)
              << ", largest: " << largest(values) << ", spread: " << spread(values) << "\n";
}

int reports() {
    return report_count;
}

}  // namespace stats
