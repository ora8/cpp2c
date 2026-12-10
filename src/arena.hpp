// Arena allocator for the nodes of the AST and TIR.
//
// A compiler run creates hundreds of thousands of small nodes and frees them all
// together. Instead of managing every node individually with new/delete,
// the arena bumps a pointer through large blocks and frees the blocks
// at the end. The destructors of the nodes (strings, vectors inside them) run
// when the arena is torn down, in reverse order of creation.
//
// New nodes go into the *current* arena (`current_arena()`), which is set by an
// `ArenaScope`: parse() for the AST, Sema::run for the TIR and the AST nodes
// created during template instantiation. Without a scope there is a
// fallback arena that lives until the end of the program.
//
// Ownership:
//   arena_unique<T>  like std::unique_ptr, but the deleter does nothing: the
//                    arena owns the node. Moves work as usual.
//   arena_ptr<T>     simple, copyable pointer without reference count
//                    (for shared TIR nodes).
// Whoever holds such a pointer must keep the arena (`std::shared_ptr<Arena>`)
// alive – `ast::Program` and `TProgram` do that.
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
        // Destructors in reverse order, then free the blocks.
        for (Dtor* d = dtors_; d; d = d->prev) d->destroy(d->object);
        for (Block* b = blocks_; b;) {
            Block* prev = b->prev;
            ::operator delete(b);
            b = prev;
        }
    }

    /// Creates a T in the arena.
    template <typename T, typename... A>
    T* make(A&&... args) {
        if constexpr (std::is_trivially_destructible_v<T>) {
            return ::new (allocate(sizeof(T), alignof(T))) T(std::forward<A>(args)...);
        } else {
            // The entry for the destructor list sits directly in front of the object.
            constexpr size_t align = alignof(T) > alignof(Dtor) ? alignof(T) : alignof(Dtor);
            constexpr size_t offset = (sizeof(Dtor) + align - 1) / align * align;
            char* p = static_cast<char*>(allocate(offset + sizeof(T), align));
            T* obj = ::new (p + offset) T(std::forward<A>(args)...);  // if it throws, there is no entry
            dtors_ = ::new (p + offset - sizeof(Dtor)) Dtor{dtors_, obj, [](void* o) { static_cast<T*>(o)->~T(); }};
            return obj;
        }
    }

    /// Allocated memory in bytes (for measurements).
    size_t bytes() const { return bytes_; }

private:
    struct Block {
        Block* prev;
        size_t size;  // usable size behind the header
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

/// The arena that new nodes go into.
inline Arena*& current_arena_slot() {
    thread_local Arena* current = nullptr;
    return current;
}
inline Arena& current_arena() {
    if (Arena* a = current_arena_slot()) return *a;
    static Arena fallback;  // without an ArenaScope, e.g. in tests: lives until the end of the program
    return fallback;
}

/// Sets the current arena for the duration of the scope.
class ArenaScope {
public:
    explicit ArenaScope(Arena& a) : prev_(std::exchange(current_arena_slot(), &a)) {}
    ~ArenaScope() { current_arena_slot() = prev_; }
    ArenaScope(const ArenaScope&) = delete;
    ArenaScope& operator=(const ArenaScope&) = delete;

private:
    Arena* prev_;
};

/// Deleter that does nothing: the arena frees the node.
struct ArenaDelete {
    template <typename T>
    void operator()(T*) const noexcept {}
};

template <typename T>
using arena_unique = std::unique_ptr<T, ArenaDelete>;

template <typename T, typename... A>
arena_unique<T> make_arena_unique(A&&... args) {
    return arena_unique<T>(current_arena().make<T>(std::forward<A>(args)...));
}

/// Copyable, non-owning pointer to a node in the arena.
template <typename T>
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

template <typename T, typename... A>
arena_ptr<T> make_arena_ptr(A&&... args) {
    return arena_ptr<T>(current_arena().make<T>(std::forward<A>(args)...));
}

}  // namespace cpp2c
