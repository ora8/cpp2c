// rc_ptr: geteilter Besitz mit einfachem, NICHT atomarem Referenzzähler.
//
// Gegenstück zu Rusts `Rc<T>` (std::shared_ptr entspricht eher `Arc<T>`).
// Nicht threadsicher: Ein rc_ptr und alle seine Kopien dürfen nur von einem
// Thread benutzt werden.
//
// Bewusst weggelassen (im Gegensatz zu std::shared_ptr):
//   - weak_ptr, eigene Deleter, Aliasing-Konstruktor
//   - Umwandlung rc_ptr<Abgeleitet> → rc_ptr<Basis>
// Dafür liegen Zähler und Objekt in EINER Allokation (wie bei make_shared),
// und ein rc_ptr ist nur einen Zeiger gross (std::shared_ptr: zwei).
#pragma once

#include <cstddef>
#include <new>
#include <utility>

template <class T>
class rc_ptr {
    struct Block {
        long count;
        T value;
        template <class... A>
        explicit Block(A&&... a) : count(1), value(std::forward<A>(a)...) {}
    };

    Block* b_ = nullptr;

    explicit rc_ptr(Block* b) noexcept : b_(b) {}

    void inc() const noexcept {
        if (b_) ++b_->count;
    }
    void dec() noexcept {
        if (b_ && --b_->count == 0) delete b_;
    }

    template <class U, class... A>
    friend rc_ptr<U> make_rc_ptr(A&&... a);

public:
    rc_ptr() noexcept = default;
    rc_ptr(std::nullptr_t) noexcept {}

    rc_ptr(const rc_ptr& o) noexcept : b_(o.b_) { inc(); }
    rc_ptr(rc_ptr&& o) noexcept : b_(std::exchange(o.b_, nullptr)) {}

    // Kopieren-und-Tauschen: korrekt auch bei Selbstzuweisung (p = p).
    rc_ptr& operator=(rc_ptr o) noexcept {
        swap(o);
        return *this;
    }

    ~rc_ptr() { dec(); }

    void swap(rc_ptr& o) noexcept { std::swap(b_, o.b_); }
    void reset() noexcept { rc_ptr().swap(*this); }

    T* get() const noexcept { return b_ ? &b_->value : nullptr; }
    T& operator*() const noexcept { return b_->value; }
    T* operator->() const noexcept { return &b_->value; }
    explicit operator bool() const noexcept { return b_ != nullptr; }
    long use_count() const noexcept { return b_ ? b_->count : 0; }

    friend bool operator==(const rc_ptr& x, const rc_ptr& y) noexcept { return x.b_ == y.b_; }
    friend bool operator==(const rc_ptr& x, std::nullptr_t) noexcept { return x.b_ == nullptr; }
};

/// Erzeugt das Objekt zusammen mit dem Zähler in einer einzigen Allokation.
template <class T, class... A>
rc_ptr<T> make_rc_ptr(A&&... a) {
    return rc_ptr<T>(new typename rc_ptr<T>::Block(std::forward<A>(a)...));
}
