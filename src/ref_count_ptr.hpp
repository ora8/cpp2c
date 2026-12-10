// ref_count_ptr: shared ownership with a simple, NON-atomic reference count.
//
// Counterpart to Rust's `Rc<T>` (std::shared_ptr corresponds more to `Arc<T>`).
// Not thread-safe: a ref_count_ptr and all its copies may only be used
// by one thread.
//
// Deliberately omitted (compared to std::shared_ptr):
//   - weak_ptr, custom deleters, aliasing constructor
//   - conversion ref_count_ptr<Derived> → ref_count_ptr<Base>
// In exchange, counter and object live in ONE allocation (as with make_shared),
// and a ref_count_ptr is only one pointer in size (std::shared_ptr: two).
//
// T may be incomplete at declaration (`struct X { ref_count_ptr<X> next; }`),
// only creation and destruction need the complete type.
#pragma once

#include <cstddef>
#include <new>
#include <utility>

namespace cpp2c {

template <typename T>
class ref_count_ptr {
    struct Block {
        long count;
        T value;
        template <typename... A>
        explicit Block(A&&... a) : count(1), value(std::forward<A>(a)...) {}
    };

    Block* b_ = nullptr;

    explicit ref_count_ptr(Block* b) noexcept : b_(b) {}

    void inc() const noexcept {
        if (b_) ++b_->count;
    }
    void dec() noexcept { release(b_); }
    static void release(Block* b) noexcept {
        if (b && --b->count == 0) delete b;
    }
    // Rewire first, then release the old object: its destructor may thus
    // also destroy the source of the assignment (`p = p->next`).
    void replace(Block* n) noexcept { release(std::exchange(b_, n)); }

    template <typename U, typename... A>
    friend ref_count_ptr<U> make_ref_count_ptr(A&&... a);

public:
    ref_count_ptr() noexcept = default;
    ref_count_ptr(std::nullptr_t) noexcept {}

    ref_count_ptr(const ref_count_ptr& o) noexcept : b_(o.b_) { inc(); }
    ref_count_ptr(ref_count_ptr&& o) noexcept : b_(std::exchange(o.b_, nullptr)) {}

    // Correct also for self-assignment (p = p, p = std::move(p)).
    ref_count_ptr& operator=(const ref_count_ptr& o) noexcept {
        o.inc();
        replace(o.b_);
        return *this;
    }
    ref_count_ptr& operator=(ref_count_ptr&& o) noexcept {
        replace(std::exchange(o.b_, nullptr));
        return *this;
    }

    ~ref_count_ptr() { dec(); }

    void swap(ref_count_ptr& o) noexcept { std::swap(b_, o.b_); }
    void reset() noexcept { ref_count_ptr().swap(*this); }

    T* get() const noexcept { return b_ ? &b_->value : nullptr; }
    T& operator*() const noexcept { return b_->value; }
    T* operator->() const noexcept { return &b_->value; }
    explicit operator bool() const noexcept { return b_ != nullptr; }
    long use_count() const noexcept { return b_ ? b_->count : 0; }

    friend bool operator==(const ref_count_ptr& x, const ref_count_ptr& y) noexcept { return x.b_ == y.b_; }
    friend bool operator==(const ref_count_ptr& x, std::nullptr_t) noexcept { return x.b_ == nullptr; }
};

/// Creates the object together with the counter in a single allocation.
template <typename T, typename... A>
ref_count_ptr<T> make_ref_count_ptr(A&&... a) {
    return ref_count_ptr<T>(new typename ref_count_ptr<T>::Block(std::forward<A>(a)...));
}

}  // namespace cpp2c
