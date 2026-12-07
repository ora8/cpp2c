// std::string and std::vector – both are ordinary C++ classes in cpp2c's own library (lib/),
// which cpp2c translates like user code: vector<int> becomes `struct vector_i`.
#include <iostream>
#include <string>
#include <vector>

struct Book {
    std::string title;
    int year = 0;
};

std::string shout(const std::string& s) {
    std::string r;
    for (char c : s) r += (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    return r + "!";
}

double average(const std::vector<int>& v) {
    if (v.empty()) return 0;
    long sum = 0;
    for (int x : v) sum += x;
    return (double)sum / v.size();
}

int main() {
    // strings: construction from literals, +, +=, comparison, search
    std::string name = "cpp2c";
    std::string hello = "Hello, " + name;
    hello += '!';
    std::cout << hello << " (" << hello.size() << " characters)\n";
    std::cout << shout("translate me") << "\n";
    std::cout << hello.substr(7, 5) << " at " << hello.find("cpp") << ", "
              << (hello.find('?') == std::string::npos ? "no" : "a") << " question mark\n";
    std::cout << (std::string("apple") < std::string("banana")) << (name == "cpp2c") << "\n";

    // vectors: brace list, push_back, range-based for, index, erase/insert
    std::vector<int> primes = {2, 3, 5, 7};
    primes.push_back(11);
    for (int& p : primes) p = p * 10;
    primes.erase(primes.begin());
    primes.insert(primes.begin(), 1);
    for (size_t i = 0; i < primes.size(); ++i) std::cout << primes[i] << (i + 1 < primes.size() ? " " : "\n");
    std::cout << "average " << average(primes) << "\n";

    // vector of objects with a string inside: copies are deep
    std::vector<Book> shelf;
    Book b;
    b.title = "The C Programming Language";
    b.year = 1978;
    shelf.push_back(b);
    b.title = "The C++ Programming Language";
    b.year = 1985;
    shelf.push_back(b);
    std::vector<Book> copy = shelf;
    copy[0].title = "changed";
    for (const auto& book : shelf) std::cout << book.year << ": " << book.title << "\n";

    // vector of vectors
    std::vector<std::vector<std::string>> table(2, std::vector<std::string>(3, "-"));
    table[1][2] = "x";
    for (const auto& row : table) {
        for (const auto& cell : row) std::cout << cell;
        std::cout << "\n";
    }
    std::cout << std::to_string(-42) + "/" + std::to_string(2026) << "\n";
    return 0;
}
