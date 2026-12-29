// ref_count_ptr: shared ownership with a simple, NON-atomic reference count.
//
// Counterpart to Rust's `Rc<T>` (std::shared_ptr corresponds more to `Arc<T>`).
// Not thread-safe: a ref_count_ptr and all its copies may only be used
// by one thread.
//
// Two ways to create one:
//   - make_ref_count_ptr<T>(args...): counter and object in ONE allocation
//     (as with make_shared) – the usual way;
//   - ref_count_ptr<T>(p, deleter): takes over an existing object; when the last
//     copy goes away, `deleter(p)` is called (`ref_count_ptr<T>(p)`: `delete p`).
//     The deleter may be any callable: a lambda (also with captures), a function
//     pointer, a function object. As with std::shared_ptr, it is also called for a
//     null `p`, and if the control block cannot be created, `deleter(p)` is called
//     before the exception propagates.
//
// Either way a ref_count_ptr is only one pointer in size (std::shared_ptr: two):
// every control block starts with a header (counter, object pointer and a destroy
// function chosen when the block is created), so copying and releasing need not
// know which kind of block they hold.
//
// Deliberately omitted (compared to std::shared_ptr):
//   - weak_ptr, aliasing constructor, get_deleter
//   - conversion ref_count_ptr<Derived> → ref_count_ptr<Base>
//
// T may be incomplete at declaration (`struct X { ref_count_ptr<X> next; }`) and
// at destruction (the destroy function was made where the object was created);
// only creation needs the complete type.
#pragma once

#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

namespace cpp2c {

template <typename T>
class ref_count_ptr {
    /// the start of every control block
    struct Header {
        long count;
        T* ptr;                             // the object
        void (*destroy)(Header*) noexcept;  // destroys the object and frees the block
    };
    /// make_ref_count_ptr: the object lives in the block
    struct Inline : Header {
        T value;
        template <typename... A>
        explicit Inline(A&&... a) : Header{1, nullptr, &destroy_inline}, value(std::forward<A>(a)...) {
            this->ptr = &value;
        }
        static void destroy_inline(Header* h) noexcept { delete static_cast<Inline*>(h); }
    };
    /// taken over with a deleter: the block holds (a copy of) the deleter
    template <typename D>
    struct Adopted : Header {
        D deleter;
        Adopted(T* p, const D& d) : Header{1, p, &destroy_adopted}, deleter(d) {}
        static void destroy_adopted(Header* h) noexcept {
            auto* a = static_cast<Adopted*>(h);
            a->deleter(a->ptr);
            delete a;
        }
    };

    Header* b_ = nullptr;

    explicit ref_count_ptr(Header* b) noexcept : b_(b) {}

    void inc() const noexcept {
        if (b_) ++b_->count;
    }
    void dec() noexcept { release(b_); }
    static void release(Header* b) noexcept {
        if (b && --b->count == 0) b->destroy(b);
    }
    // Rewire first, then release the old object: its destructor may thus
    // also destroy the source of the assignment (`p = p->next`).
    void replace(Header* n) noexcept { release(std::exchange(b_, n)); }

    template <typename U, typename... A>
    friend ref_count_ptr<U> make_ref_count_ptr(A&&... a);

public:
    ref_count_ptr() noexcept = default;
    ref_count_ptr(std::nullptr_t) noexcept {}

    /// takes over `p`; the last copy calls `deleter(p)` (also for a null `p`)
    template <typename D>
    ref_count_ptr(T* p, D deleter) {
        static_assert(std::is_invocable_v<D&, T*>, "the deleter must be callable with a `T*`");
        try {
            b_ = new Adopted<D>(p, deleter);
        } catch (...) {
            deleter(p);  // as std::shared_ptr: the object is not leaked
            throw;
        }
    }
    /// takes over `p`; the last copy deletes it with `delete p`
    explicit ref_count_ptr(T* p) : ref_count_ptr(p, [](T* q) { delete q; }) {}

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
    /// takes over `p` (with `deleter`) instead of the current object
    template <typename D>
    void reset(T* p, D deleter) {
        ref_count_ptr(p, std::move(deleter)).swap(*this);
    }
    void reset(T* p) { ref_count_ptr(p).swap(*this); }

    T* get() const noexcept { return b_ ? b_->ptr : nullptr; }
    T& operator*() const noexcept { return *b_->ptr; }
    T* operator->() const noexcept { return b_->ptr; }
    /// false also for a taken-over null `p` (as std::shared_ptr)
    explicit operator bool() const noexcept { return get() != nullptr; }
    long use_count() const noexcept { return b_ ? b_->count : 0; }

    /// the same object (as std::shared_ptr: compares `get()`)
    friend bool operator==(const ref_count_ptr& x, const ref_count_ptr& y) noexcept {
        return x.get() == y.get();
    }
    friend bool operator==(const ref_count_ptr& x, std::nullptr_t) noexcept { return x.get() == nullptr; }
};

/// Creates the object together with the counter in a single allocation.
template <typename T, typename... A>
ref_count_ptr<T> make_ref_count_ptr(A&&... a) {
    using P = ref_count_ptr<T>;
    return P(static_cast<typename P::Header*>(new typename P::Inline(std::forward<A>(a)...)));
}

}  // namespace cpp2c
