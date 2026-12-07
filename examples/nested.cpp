// Nested classes: in classes and in class templates.
#include <iostream>
using namespace std;

class Bank {
public:
    class Account {                       // public nested class
    public:
        Account(const char* owner, long balance) : owner_(owner), balance_(balance) { ++count; }
        void show() const;
        long balance() const { return balance_; }
    private:
        const char* owner_;
        long balance_;
        friend class Bank;
    };

    Bank() : n_(0) {}
    void open(const char* owner, long balance) {
        if (n_ < 4) accounts_[n_++] = new Account(owner, balance);
    }
    ~Bank() {
        for (int i = 0; i < n_; i++) delete accounts_[i];
    }
    long sum() const;
    void add_interest(int percent) {
        for (int i = 0; i < n_; i++) accounts_[i]->balance_ += accounts_[i]->balance_ * percent / 100;
    }
    Account* first() { return accounts_[0]; }

    static int count;
    static const char* currency() { return "CHF"; }

private:
    struct Auditor;                     // only forward-declared
    Account* accounts_[4];
    int n_;
};

int Bank::count = 0;

void Bank::Account::show() const {      // method of the nested class
    // nested classes see the static members of the outer class directly
    cout << owner_ << ": " << balance_ << " " << currency() << " (" << count << " accounts)" << endl;
}

long Bank::sum() const {
    long s = 0;
    for (int i = 0; i < n_; i++) s += accounts_[i]->balance();
    return s;
}

// --- Nested classes in a class template: list with iterator
template <typename T>
class List {
    struct Node {                     // private
        T value;
        Node* next;
        Node(T w, Node* n) : value(w), next(n) {}
    };

public:
    class Iterator {
    public:
        Iterator(Node* k) : k_(k) {}
        bool valid() const { return k_ != nullptr; }
        T& value() { return k_->value; }
        void advance() { k_ = k_->next; }
    private:
        Node* k_;
    };

    List() : head_(nullptr), size_(0) {}
    ~List() {
        while (head_) {
            Node* k = head_;
            head_ = head_->next;
            delete k;
        }
    }
    void push_front(T w) {
        head_ = new Node(w, head_);
        size_++;
    }
    Iterator begin() const { return Iterator(head_); }
    int size() const { return size_; }

private:
    Node* head_;
    int size_;
};

template <typename T>
T sum(const List<T>& l) {
    T s = T();
    for (typename List<T>::Iterator it = l.begin(); it.valid(); it.advance()) s = s + it.value();
    return s;
}

struct Outer {
    struct Middle {
        struct Inner {
            int depth() const { return 3; }
        };
        Inner inner;
    };
    Middle middle;
};

int main() {
    Bank b;
    b.open("Anna", 1000);
    b.open("Ben", 250);
    b.add_interest(10);
    b.first()->show();
    cout << "Sum: " << b.sum() << " " << Bank::currency() << ", accounts: " << Bank::count << endl;

    Bank::Account extra("Clara", 42);
    extra.show();

    List<int> numbers;
    for (int i = 1; i <= 4; i++) numbers.push_front(i * i);
    for (List<int>::Iterator it = numbers.begin(); it.valid(); it.advance()) cout << it.value() << " ";
    cout << "(" << numbers.size() << ", sum " << sum(numbers) << ")" << endl;

    List<double> decimals;
    decimals.push_front(1.5);
    decimals.push_front(2.25);
    List<double>::Iterator it = decimals.begin();
    it.value() = 9.75;
    for (; it.valid(); it.advance()) cout << it.value() << " ";
    cout << endl;

    Outer a;
    Outer::Middle::Inner deep;
    cout << a.middle.inner.depth() + deep.depth() << endl;
    return 0;
}
