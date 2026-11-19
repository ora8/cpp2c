// Arena-Allokator für die Knoten von AST und TIR.
//
// Ein Compilerlauf legt hunderttausende kleine Knoten an und gibt sie alle
// zusammen wieder frei. Statt jeden Knoten einzeln mit new/delete zu verwalten,
// schiebt die Arena einen Zeiger durch grosse Blöcke weiter und gibt am Ende
// die Blöcke frei. Die Destruktoren der Knoten (Strings, Vektoren darin) laufen
// beim Abbau der Arena in umgekehrter Reihenfolge der Erzeugung.
//
// Neue Knoten landen in der *aktuellen* Arena (`current_arena()`), die ein
// `ArenaScope` setzt: parse() für den AST, Sema::run für TIR und die bei der
// Template-Instanziierung erzeugten AST-Knoten. Ohne Scope gibt es eine
// Rückfall-Arena, die bis zum Programmende lebt.
//
// Besitz:
//   arena_unique<T>  wie std::unique_ptr, aber der Deleter tut nichts: Den
//                    Knoten besitzt die Arena. Verschieben wie gewohnt.
//   arena_ptr<T>     einfacher, kopierbarer Zeiger ohne Referenzzähler
//                    (für geteilte TIR-Knoten).
// Wer einen solchen Zeiger hält, muss die Arena (`std::shared_ptr<Arena>`)
// am Leben halten – das tun `ast::Program` und `TProgram`.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace cpp2c {

class Arena {
public:
    Arena() = default;
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;
    ~Arena() {
        // Destruktoren in umgekehrter Reihenfolge, danach die Blöcke freigeben.
        for (Dtor* d = dtors_; d; d = d->prev) d->destroy(d->object);
        for (Block* b = blocks_; b;) {
            Block* prev = b->prev;
            ::operator delete(b);
            b = prev;
        }
    }

    /// Legt ein T in der Arena an.
    template <class T, class... A>
    T* make(A&&... args) {
        if constexpr (std::is_trivially_destructible_v<T>) {
            return ::new (allocate(sizeof(T), alignof(T))) T(std::forward<A>(args)...);
        } else {
            // Der Eintrag für die Destruktorliste liegt direkt vor dem Objekt.
            constexpr size_t align = alignof(T) > alignof(Dtor) ? alignof(T) : alignof(Dtor);
            constexpr size_t offset = (sizeof(Dtor) + align - 1) / align * align;
            char* p = static_cast<char*>(allocate(offset + sizeof(T), align));
            T* obj = ::new (p + offset) T(std::forward<A>(args)...);  // wirft es, gibt es keinen Eintrag
            dtors_ = ::new (p + offset - sizeof(Dtor)) Dtor{dtors_, obj, [](void* o) { static_cast<T*>(o)->~T(); }};
            return obj;
        }
    }

    /// Belegter Speicher in Byte (für Messungen).
    size_t bytes() const { return bytes_; }

private:
    struct Block {
        Block* prev;
        size_t size;  // nutzbare Grösse hinter dem Kopf
    };
    struct Dtor {
        Dtor* prev;
        void* object;
        void (*destroy)(void*);
    };
    static constexpr size_t BLOCK = 64 * 1024;

    Block* blocks_ = nullptr;
    Dtor* dtors_ = nullptr;
    char* cur_ = nullptr;
    char* end_ = nullptr;
    size_t bytes_ = 0;

    void* allocate(size_t n, size_t align) {
        char* p = align_up(cur_, align);
        if (!cur_ || p + n > end_) {
            grow(n + align);
            p = align_up(cur_, align);
        }
        cur_ = p + n;
        bytes_ += n;
        return p;
    }

    void grow(size_t at_least) {
        size_t size = at_least > BLOCK ? at_least : BLOCK;
        auto* b = static_cast<Block*>(::operator new(sizeof(Block) + size));
        b->prev = blocks_;
        b->size = size;
        blocks_ = b;
        cur_ = reinterpret_cast<char*>(b + 1);
        end_ = cur_ + size;
    }

    static char* align_up(char* p, size_t align) {
        auto v = reinterpret_cast<std::uintptr_t>(p);
        return reinterpret_cast<char*>((v + align - 1) & ~(std::uintptr_t(align) - 1));
    }
};

/// Die Arena, in die neue Knoten kommen.
inline Arena*& current_arena_slot() {
    thread_local Arena* current = nullptr;
    return current;
}
inline Arena& current_arena() {
    if (Arena* a = current_arena_slot()) return *a;
    static Arena fallback;  // ohne ArenaScope, z. B. in Tests: lebt bis Programmende
    return fallback;
}

/// Setzt für die Dauer des Gültigkeitsbereichs die aktuelle Arena.
class ArenaScope {
public:
    explicit ArenaScope(Arena& a) : prev_(std::exchange(current_arena_slot(), &a)) {}
    ~ArenaScope() { current_arena_slot() = prev_; }
    ArenaScope(const ArenaScope&) = delete;
    ArenaScope& operator=(const ArenaScope&) = delete;

private:
    Arena* prev_;
};

/// Deleter, der nichts tut: Den Knoten gibt die Arena frei.
struct ArenaDelete {
    template <class T>
    void operator()(T*) const noexcept {}
};

template <class T>
using arena_unique = std::unique_ptr<T, ArenaDelete>;

template <class T, class... A>
arena_unique<T> make_arena_unique(A&&... args) {
    return arena_unique<T>(current_arena().make<T>(std::forward<A>(args)...));
}

/// Kopierbarer, nicht besitzender Zeiger auf einen Knoten in der Arena.
template <class T>
class arena_ptr {
public:
    arena_ptr() noexcept = default;
    arena_ptr(std::nullptr_t) noexcept {}
    explicit arena_ptr(T* p) noexcept : p_(p) {}

    T& operator*() const noexcept { return *p_; }
    T* operator->() const noexcept { return p_; }
    T* get() const noexcept { return p_; }
    explicit operator bool() const noexcept { return p_ != nullptr; }
    void reset() noexcept { p_ = nullptr; }

    friend bool operator==(const arena_ptr& x, const arena_ptr& y) noexcept { return x.p_ == y.p_; }
    friend bool operator==(const arena_ptr& x, std::nullptr_t) noexcept { return x.p_ == nullptr; }

private:
    T* p_ = nullptr;
};

template <class T, class... A>
arena_ptr<T> make_arena_ptr(A&&... args) {
    return arena_ptr<T>(current_arena().make<T>(std::forward<A>(args)...));
}

}  // namespace cpp2c
