// Templates: function and class templates, deduction, value parameters.
#include <iostream>
using namespace std;

template <typename T>
T largest(T a, T b) {
    return a > b ? a : b;
}

template <typename T>
void swap_values(T& a, T& b) {
    T tmp = a;
    a = b;
    b = tmp;
}

template <typename T, int N>
class Array {
public:
    Array() : count_(0) {}
    void add(const T& x) {
        if (count_ < N) data_[count_++] = x;
    }
    T& operator[](int i) { return data_[i]; }
    int size() const { return count_; }
    int capacity() const { return N; }
    T sum() const;
private:
    T data_[N];
    int count_;
};

template <typename T, int N>
T Array<T, N>::sum() const {
    T s = T();
    for (int i = 0; i < count_; i++) s = s + data_[i];
    return s;
}

template <typename A, typename B = A>
struct Pair {
    A first;
    B second;
    Pair(A a, B b) : first(a), second(b) {}
    Pair<B, A> swapped() const { return Pair<B, A>(second, first); }
};

template <typename A, typename B>
ostream& operator<<(ostream& os, const Pair<A, B>& p) {
    return os << "(" << p.first << ", " << p.second << ")";
}

class Fraction {
public:
    Fraction(int n = 0, int d = 1) : num_(n), den_(d) {}
    Fraction operator+(const Fraction& o) const { return Fraction(num_ * o.den_ + o.num_ * den_, den_ * o.den_); }
    bool operator>(const Fraction& o) const { return num_ * o.den_ > o.num_ * den_; }
    friend ostream& operator<<(ostream& os, const Fraction& b) { return os << b.num_ << "/" << b.den_; }
private:
    int num_, den_;
};

template <typename T>
class Node {
public:
    T value;
    Node<T>* next;
    Node(T w, Node* n) : value(w), next(n) {}
};

template <typename T>
class List {
public:
    List() : head_(nullptr), count_(0) { created++; }
    ~List() {
        while (head_) {
            Node<T>* k = head_;
            head_ = head_->next;
            delete k;
        }
    }
    void push_front(T w) {
        head_ = new Node<T>(w, head_);
        count_++;
    }
    void show() const {
        for (Node<T>* k = head_; k; k = k->next) cout << k->value << " ";
        cout << "(" << count_ << " elements)" << endl;
    }
    static int created;
private:
    Node<T>* head_;
    int count_;
};

template <typename T>
int List<T>::created = 0;

int square(int x) { return x * x; }
template <typename T> T square(T x) { return x * x; }

int main() {
    cout << largest(3, 7) << " " << largest(2.5, 1.5) << " " << largest<double>(1, 2.5) << endl;
    cout << largest(Fraction(1, 2), Fraction(2, 3)) << endl;

    int a = 1, b = 2;
    swap_values(a, b);
    cout << "a = " << a << ", b = " << b << endl;

    Array<int, 5> f;
    for (int i = 1; i <= 7; i++) f.add(i * 10);
    f[0] = 1;
    cout << "Array: " << f.size() << "/" << f.capacity() << ", sum " << f.sum() << endl;

    Array<Fraction, 3> fractions;
    fractions.add(Fraction(1, 2));
    fractions.add(Fraction(1, 3));
    cout << "Sum of fractions " << fractions.sum() << endl;

    Pair<int, double> p(1, 2.5);
    Pair<char> same('x', 'y');
    cout << p << " " << p.swapped() << " " << same << endl;

    List<int> numbers;
    numbers.push_front(3);
    numbers.push_front(2);
    numbers.push_front(1);
    numbers.show();
    List<Pair<int, int>> pairs;
    pairs.push_front(Pair<int, int>(4, 5));
    pairs.show();
    cout << "Lists<int>: " << List<int>::created << ", Lists<Pair>: " << List<Pair<int, int>>::created << endl;

    cout << square(5) << " " << square(1.5) << " " << square<int>(3) << endl;
    return 0;
}
