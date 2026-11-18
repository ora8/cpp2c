// ref_count_ptr: geteilter Besitz mit einfachem, NICHT atomarem Referenzzähler.
//
// Gegenstück zu Rusts `Rc<T>` (std::shared_ptr entspricht eher `Arc<T>`).
// Nicht threadsicher: Ein ref_count_ptr und alle seine Kopien dürfen nur
// von einem Thread benutzt werden.
//
// Bewusst weggelassen (im Gegensatz zu std::shared_ptr):
//   - weak_ptr, eigene Deleter, Aliasing-Konstruktor
//   - Umwandlung ref_count_ptr<Abgeleitet> → ref_count_ptr<Basis>
// Dafür liegen Zähler und Objekt in EINER Allokation (wie bei make_shared),
// und ein ref_count_ptr ist nur einen Zeiger gross (std::shared_ptr: zwei).
//
// T darf bei der Deklaration unvollständig sein (`struct X { ref_count_ptr<X> next; }`),
// erst Erzeugen und Zerstören brauchen den vollständigen Typ.
#pragma once

#include <cstddef>
#include <new>
#include <utility>

namespace cpp2c {

template <class T>
class ref_count_ptr {
    struct Block {
        long count;
        T value;
        template <class... A>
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
    // Erst umhängen, dann das alte Objekt freigeben: Dessen Destruktor darf
    // so auch die Quelle der Zuweisung zerstören (`p = p->next`).
    void replace(Block* n) noexcept { release(std::exchange(b_, n)); }

    template <class U, class... A>
    friend ref_count_ptr<U> make_ref_count_ptr(A&&... a);

public:
    ref_count_ptr() noexcept = default;
    ref_count_ptr(std::nullptr_t) noexcept {}

    ref_count_ptr(const ref_count_ptr& o) noexcept : b_(o.b_) { inc(); }
    ref_count_ptr(ref_count_ptr&& o) noexcept : b_(std::exchange(o.b_, nullptr)) {}

    // Korrekt auch bei Selbstzuweisung (p = p, p = std::move(p)).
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

/// Erzeugt das Objekt zusammen mit dem Zähler in einer einzigen Allokation.
template <class T, class... A>
ref_count_ptr<T> make_ref_count_ptr(A&&... a) {
    return ref_count_ptr<T>(new typename ref_count_ptr<T>::Block(std::forward<A>(a)...));
}

}  // namespace cpp2c
