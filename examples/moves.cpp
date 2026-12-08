// Move semantics: rvalue references, std::move, move constructor and move assignment
#include <iostream>
#include <string>
#include <utility>

class Buffer {
public:
    explicit Buffer(int n) : data_(new int[n]), n_(n) {
        for (int i = 0; i < n; ++i) data_[i] = i;
        std::cout << "make " << n << "\n";
    }
    Buffer(const Buffer& o) : data_(new int[o.n_]), n_(o.n_) {
        for (int i = 0; i < n_; ++i) data_[i] = o.data_[i];
        std::cout << "copy " << n_ << "\n";
    }
    Buffer(Buffer&& o) : data_(o.data_), n_(o.n_) {
        o.data_ = nullptr;
        o.n_ = 0;
        std::cout << "move " << n_ << "\n";
    }
    Buffer& operator=(const Buffer& o) {
        std::cout << "copy-assign\n";
        if (this != &o) {
            Buffer tmp(o);
            swap(tmp);
        }
        return *this;
    }
    Buffer& operator=(Buffer&& o) {
        std::cout << "move-assign\n";
        swap(o);
        return *this;
    }
    ~Buffer() { delete[] data_; }
    void swap(Buffer& o) {
        int* d = data_;
        data_ = o.data_;
        o.data_ = d;
        int n = n_;
        n_ = o.n_;
        o.n_ = n;
    }
    int size() const { return n_; }

private:
    int* data_;
    int n_;
};

struct Pair {  // implicit move members
    Buffer a;
    std::string name;
};

Buffer make(int n) {
    Buffer b(n);
    return b;
}

void take(Buffer b) {
    std::cout << "took " << b.size() << "\n";
}
int len(const Buffer& b) {
    return b.size();
}
int len(Buffer&& b) {
    return 100 + b.size();
}

int main() {
    Buffer x(3);
    Buffer y = std::move(x);
    std::cout << x.size() << " " << y.size() << "\n";
    Buffer z(y);
    z = std::move(y);
    z = Buffer(5);
    take(std::move(z));
    std::cout << len(z) << " " << len(Buffer(2)) << " " << len(std::move(z)) << "\n";
    Buffer m = make(4);
    Pair p{Buffer(6), "six"};
    Pair q = std::move(p);
    std::cout << q.a.size() << " " << p.a.size() << " " << q.name << "\n";
    int i = 5;
    int&& r = std::move(i);
    r += 1;
    std::cout << i << "\n";
}
