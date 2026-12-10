// Counting words with `std::unordered_map`, sorting them with `std::map` and `std::set`,
// finding repeats with `std::unordered_set`, grouping with `std::multimap` and
// `std::unordered_multimap`, and reading the pairs with structured bindings.
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

int main() {
    std::string text =
        "the quick brown fox jumps over the lazy dog the dog sleeps and the fox runs over the hill";

    // count every word; the order of an unordered_map is the same as with g++
    std::unordered_map<std::string, int> count;
    std::istringstream in(text);
    std::string word;
    while (in >> word) ++count[word];
    std::cout << count.size() << " different words in " << count.bucket_count() << " buckets:";
    for (const auto& [w, n] : count) std::cout << " " << w;
    std::cout << "\n";

    // the same words sorted, and grouped by how often they occur
    std::map<std::string, int> sorted;
    for (const auto& [w, n] : count) sorted[w] = n;
    std::map<int, std::set<std::string>, std::greater<int>> by_count;
    for (const auto& [w, n] : sorted) by_count[n].insert(w);
    for (const auto& [n, words] : by_count) {
        std::cout << n << "x:";
        for (const auto& w : words) std::cout << " " << w;
        std::cout << "\n";
    }

    // the first word after "l" in alphabetical order
    auto it = sorted.lower_bound("l");
    std::cout << "after l: " << it->first << " (" << it->second << ")\n";

    // remove the short words
    for (auto i = sorted.begin(); i != sorted.end();) {
        if (i->first.size() <= 3)
            i = sorted.erase(i);
        else
            ++i;
    }
    std::cout << "long words:";
    for (const auto& [w, n] : sorted) std::cout << " " << w;
    std::cout << "\n";

    // the words in the order in which they are repeated for the first time
    std::unordered_set<std::string> seen, repeated;
    std::istringstream again(text);
    std::cout << "repeated:";
    while (again >> word) {
        if (!seen.insert(word).second && repeated.insert(word).second) std::cout << " " << word;
    }
    std::cout << " (" << seen.size() << " seen)\n";

    // all words by their length, equal lengths in the order of the text
    std::multimap<size_t, std::string> by_length;
    std::istringstream third(text);
    while (third >> word) by_length.emplace(word.size(), word);
    auto [from, to] = by_length.equal_range(5);
    std::cout << by_length.count(5) << " words of 5 letters:";
    for (auto i = from; i != to; ++i) std::cout << " " << i->second;
    std::cout << "\n";

    // where each word occurs: equal keys follow each other, in the order libstdc++ gives them
    std::unordered_multimap<std::string, int> positions;
    std::istringstream fourth(text);
    for (int pos = 0; fourth >> word; ++pos) positions.emplace(word, pos);
    std::cout << "\"the\" at";
    for (auto [i, last] = positions.equal_range("the"); i != last; ++i) std::cout << " " << i->second;
    std::cout << ", \"fox\" " << positions.count("fox") << " times\n";

    std::set<std::pair<int, std::string>> ranking;
    for (const auto& [w, n] : count) ranking.insert(std::make_pair(-n, w));
    auto [first, inserted] = ranking.insert(std::make_pair(-5, std::string("the")));
    std::cout << "most frequent: " << first->second << ", inserted again: " << inserted << "\n";
    return 0;
}
