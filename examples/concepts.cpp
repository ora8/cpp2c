// C++20 concepts: own concepts with `requires` expressions, constrained function and class
// templates, overloads where the most constrained one wins, abbreviated templates,
// constrained lambdas and packs, and concepts as `bool` constants in `if constexpr`.
#include <concepts>
#include <iostream>
#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>

// ----- Own concepts ---------------------------------------------------------------------

template <typename T>
concept Number = std::integral<T> || std::floating_point<T>;

/// Anything with `size()`, `begin()` and `end()` and a member type `value_type`.
template <typename C>
concept Container = requires(const C& c) {
    typename C::value_type;
    { c.size() } -> std::convertible_to<size_t>;
    c.begin();
    c.end();
};

/// A container whose elements can be added up.
template <typename C>
concept NumberContainer = Container<C> && Number<typename C::value_type>;

/// Something with a name, such as the shapes below.
template <typename T>
concept Named = requires(const T& x) {
    { x.name() } -> std::same_as<std::string>;
};

/// A shape is named and has an area.
template <typename T>
concept Shape = Named<T> && requires(const T& s) {
    { s.area() } -> std::floating_point;
};

// ----- Constrained functions ------------------------------------------------------------

template <Number T>
T square(T x) {
    return x * x;
}

template <typename C>
    requires NumberContainer<C>
typename C::value_type total(const C& c) {
    typename C::value_type sum = 0;
    for (const auto& x : c) sum += x;
    return sum;
}

// The most constrained overload wins: `NumberContainer` subsumes `Container`.
template <Container C>
std::string describe(const C& c) {
    return "a container of " + std::to_string(c.size()) + " elements";
}
template <NumberContainer C>
std::string describe(const C& c) {
    return "numbers adding up to " + std::to_string(total(c));
}

// Overloads by concept: `signed_integral` subsumes `integral`.
template <typename T>
std::string kind(T) {
    return "something else";
}
template <std::integral T>
std::string kind(T) {
    return "an unsigned integer";
}
template <std::signed_integral T>
std::string kind(T) {
    return "a signed integer";
}
template <std::floating_point T>
std::string kind(T) {
    return "a floating point number";
}

// Abbreviated function template: `Shape auto` is a template parameter of its own.
void report(const Shape auto& s) {
    std::cout << s.name() << ": area " << s.area() << "\n";
}

// A constrained pack: every argument must be a number.
template <Number... Ts>
double average(Ts... xs) {
    return (0.0 + ... + xs) / sizeof...(xs);
}

// A concept as a `bool` constant
template <typename T>
std::string show(const T& x) {
    if constexpr (Number<T>)
        return std::to_string(x);
    else if constexpr (Named<T>)
        return "<" + x.name() + ">";
    else
        return "?";
}

// ----- A constrained class template -----------------------------------------------------

template <Shape S>
class Gallery {
public:
    void add(const S& s) { items_.push_back(s); }
    double area() const {
        double sum = 0;
        for (const S& s : items_) sum += s.area();
        return sum;
    }
    size_t size() const { return items_.size(); }

private:
    std::vector<S> items_;
};

struct Circle {
    double r;
    std::string name() const { return "circle"; }
    double area() const { return 3.14159 * r * r; }
};

struct Square {
    double side;
    std::string name() const { return "square"; }
    double area() const { return side * side; }
};

struct Label {
    std::string text;
    std::string name() const { return text; }  // named, but no area: not a shape
};

static_assert(Shape<Circle> && Shape<Square>);
static_assert(Named<Label> && !Shape<Label>);
static_assert(Container<std::list<int>> && !Container<int>);
static_assert(NumberContainer<std::set<double>> && !NumberContainer<std::vector<std::string>>);

int main() {
    std::cout << square(7) << " " << square(1.5) << "\n";

    std::list<int> primes{2, 3, 5, 7, 11};
    std::set<double> weights{0.5, 1.25, 2.0};
    std::vector<std::string> names{"Ann", "Bob"};
    std::map<std::string, int> ages{{"Ann", 31}};
    std::cout << "primes: " << describe(primes) << "\n";
    std::cout << "weights: " << describe(weights) << "\n";
    std::cout << "names: " << describe(names) << "\n";
    std::cout << "ages: " << describe(ages) << "\n";

    std::cout << "42 is " << kind(42) << ", 42u is " << kind(42u) << ", 4.2 is " << kind(4.2)
              << ", \"42\" is " << kind("42") << "\n";

    report(Circle{1.0});
    report(Square{2.5});
    std::cout << "average " << average(1, 2.5, 4L) << "\n";
    std::cout << show(12) << " " << show(Label{"note"}) << " " << show(names) << "\n";

    Gallery<Square> gallery;
    gallery.add(Square{1});
    gallery.add(Square{3});
    std::cout << gallery.size() << " squares, area " << gallery.area() << "\n";

    // constrained lambdas
    auto twice = [](std::integral auto x) { return 2 * x; };
    auto biggest = []<Container C>(const C& c)
        requires std::totally_ordered<typename C::value_type>
    {
        auto best = *c.begin();
        for (const auto& x : c)
            if (best < x) best = x;
        return best;
    };
    std::cout << twice(21) << " " << biggest(primes) << " " << biggest(names) << "\n";
    return 0;
}
