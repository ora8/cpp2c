// Encapsulation, overloading, default arguments, references, static members.
#include <iostream>
using namespace std;

class Account {
public:
    Account(const char* owner, long initial_balance = 0)
        : owner_(owner), balance_(initial_balance), number_(++next_number_) {}

    bool withdraw(long amount) {
        if (amount <= 0 || amount > balance_) {
            return false;
        }
        balance_ -= amount;
        return true;
    }
    void deposit(long amount) { balance_ += amount; }
    void deposit(int francs, int cents) { balance_ += francs * 100 + cents; }

    long balance() const { return balance_; }
    int number() const { return number_; }
    const char* owner() const { return owner_; }

    static int count() { return next_number_; }

    friend void transfer(Account& from, Account& to, long amount);

private:
    const char* owner_;
    long balance_;
    int number_;
    static int next_number_;
};

int Account::next_number_ = 0;

void transfer(Account& from, Account& to, long amount) {
    if (from.withdraw(amount)) {
        to.balance_ += amount;
    }
}

void show(const Account& a) {
    cout << "Account " << a.number() << " (" << a.owner() << "): "
         << a.balance() / 100 << "." << a.balance() % 100 / 10 << a.balance() % 10 << " CHF" << endl;
}

void double_it(int& x) { x *= 2; }

int main() {
    Account anna("Anna", 10000);
    Account ben("Ben");
    ben.deposit(25, 50);
    ben.deposit(1000L);
    show(anna);
    show(ben);
    transfer(anna, ben, 2575);
    cout << "After transfer:" << endl;
    show(anna);
    show(ben);
    cout << "Withdraw 1 million: " << (anna.withdraw(100000000) ? "ok" : "declined") << endl;
    cout << "Accounts opened: " << Account::count() << endl;

    int number = 21;
    double_it(number);
    int& ref = number;
    ref += 1;
    cout << "number = " << number << endl;

    Account* pointer = &anna;
    pointer->deposit(1);
    cout << "Anna now: " << pointer->balance() << " cents" << endl;
    return 0;
}
