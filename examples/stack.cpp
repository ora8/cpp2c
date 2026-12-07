// A stack with a fixed array, operator overloading and copies.
#include <cstdio>

class Stack {
public:
    Stack() : size_(0) {}
    bool empty() const { return size_ == 0; }
    int size() const { return size_; }
    void push(int value) {
        if (size_ < 16) {
            data_[size_++] = value;
        }
    }
    int pop() { return data_[--size_]; }
    int top() const { return data_[size_ - 1]; }
    int operator[](int i) const { return data_[i]; }
    Stack& operator+=(int value) {
        push(value);
        return *this;
    }
private:
    int data_[16];
    int size_;
};

void print(const char* title, const Stack& s) {
    printf("%s [", title);
    for (int i = 0; i < s.size(); i++) {
        printf(i == 0 ? "%d" : ", %d", s[i]);
    }
    printf("]\n");
}

int main() {
    Stack s;
    for (int i = 1; i <= 5; ++i) {
        s.push(i * i);
    }
    s += 100;
    (s += 200) += 300;
    print("s", s);

    Stack copy = s;
    copy.pop();
    copy.pop();
    print("copy", copy);
    print("s unchanged", s);

    Stack assigned;
    assigned = copy;
    int sum = 0;
    while (!assigned.empty()) {
        sum += assigned.pop();
    }
    printf("Sum of the copy: %d\n", sum);
    return 0;
}
