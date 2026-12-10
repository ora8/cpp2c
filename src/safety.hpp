// Protection against hostile input.
//
// cpp2c may be given source files it cannot trust. Whatever they contain, the compiler must
// end with a result or an error message: it must not crash, run forever or use up the memory.
// The dangers and the defenses:
//
//   deep nesting      `((((…))))`, `{{{{…}}}}`, `- - - … x`, `a + a + … + a`: the parser counts
//                     the nesting (kMaxNesting); the compiler runs on a thread with a large
//                     stack (kStackBytes), and the recursive functions check the stack that is
//                     left (check_stack) – an error instead of a stack overflow.
//   endless templates `f<T>` instantiating `f<T*>`, `W<T>` using `W<W<T>>`: at most
//                     kMaxInstantiationDepth nested instantiations (as g++'s `-ftemplate-depth`)
//                     and kMaxFunctions functions in total.
//   macro bombs       `#define A1 A0 A0` … `A40`: at most kMaxTokens tokens after preprocessing.
//   big files         sources and headers of at most kMaxSourceBytes; only regular files
//                     (not `/dev/zero` or a pipe).
//   constant overflow `INT64_MIN / -1`, `INT64_MAX + 1` in `static_assert` or `#if`: computed
//                     with wrap-around (wrap_*) instead of undefined behavior in the compiler.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

#include "error.hpp"

namespace cpp2c {

inline constexpr size_t kMaxSourceBytes = size_t{64} << 20;  // one source file or header
inline constexpr size_t kMaxTokens = 4'000'000;              // after preprocessing
inline constexpr int kMaxNesting = 2'000;                    // levels of nested syntax
inline constexpr int kMaxPointerLevels = 256;                // `int***…`
inline constexpr int kMaxInstantiationDepth = 900;           // as `-ftemplate-depth` of g++
inline constexpr size_t kMaxFunctions = 1'000'000;           // functions incl. template instances
inline constexpr size_t kStackBytes = size_t{1} << 30;       // stack of the compiler thread
inline constexpr size_t kStackReserve = size_t{64} << 20;    // left unused by check_stack

/// Runs `f` on a thread with a stack of kStackBytes and waits for it. Exceptions of `f` are
/// passed on. Inside, check_stack() is active.
void run_on_big_stack(const std::function<void()>& f);

/// Error "nested too deeply" when the stack of run_on_big_stack is almost used up. Outside
/// of run_on_big_stack it does nothing.
void check_stack(Span span);

/// Integer arithmetic with wrap-around (two's complement), as the C code does it at run time,
/// without undefined behavior in the compiler.
inline int64_t wrap_add(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b));
}
inline int64_t wrap_sub(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b));
}
inline int64_t wrap_mul(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
}
inline int64_t wrap_neg(int64_t a) {
    return static_cast<int64_t>(uint64_t{0} - static_cast<uint64_t>(a));
}
inline int64_t wrap_shl(int64_t a, int64_t n) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) << (n & 63));
}
/// `a / b` and `a % b` for `b != 0`; `INT64_MIN / -1` wraps to `INT64_MIN`.
inline int64_t wrap_div(int64_t a, int64_t b) {
    return b == -1 ? wrap_neg(a) : a / b;
}
inline int64_t wrap_rem(int64_t a, int64_t b) {
    return b == -1 ? 0 : a % b;
}

}  // namespace cpp2c
