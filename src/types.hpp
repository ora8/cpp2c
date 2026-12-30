// Types after name resolution, with the conversion rules of C++.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "ref_count_ptr.hpp"

namespace cpp2c {

/// Index into the class table of the semantic analysis.
using ClassId = std::size_t;

/// Built-in arithmetic types (LP64 data model as on Linux x86-64).
enum class Prim : uint8_t {
    Bool, Char, SChar, UChar, Short, UShort, Int, UInt, Long, ULong, LLong, ULLong, Float, Double,
};

const char* prim_name(Prim p);
bool is_floating(Prim p);
inline bool is_integer(Prim p) { return !is_floating(p); }
bool is_unsigned(Prim p);
int prim_bits(Prim p);
/// Integer promotion: everything below `int` becomes `int`.
Prim promote(Prim p);
/// Usual arithmetic conversions.
Prim common(Prim a, Prim b);
/// Is `from → to` a promotion (and not a general conversion)?
bool promotes_to(Prim from, Prim to);

enum class TypeKind { Void, Prim, Class, Ptr, Ref, Array, Ostream, NullPtr, Func, Member };

struct Type;
using TypeP = ref_count_ptr<const Type>;

/// Immutable type value; pointers/references/arrays share their target type.
struct Type {
    TypeKind kind = TypeKind::Void;
    Prim prim = Prim::Int;  // Prim
    ClassId cls = 0;        // Class; Member: the class of the member
    TypeP inner;            // Ptr, Ref, Array; Func: return type; Member: the member's type
    ref_count_ptr<const std::vector<Type>> params;  // Func: parameter types
    bool konst = false;     // Ptr/Ref: target is `const`; Member: a `const` method or member
    bool rvalue = false;    // Ref: rvalue reference `T&&`
    uint64_t len = 0;       // Array (0 = unknown)
    uint32_t enm = 0;       // Prim: an enumeration (index + 1) with the underlying type `prim`; 0 = none

    static Type void_() { return Type{}; }
    static Type of(Prim p) {
        Type t;
        t.kind = TypeKind::Prim;
        t.prim = p;
        return t;
    }
    static Type class_(ClassId c) {
        Type t;
        t.kind = TypeKind::Class;
        t.cls = c;
        return t;
    }
    /// Node for `inner`. Simple types (without their own `inner`, e.g. `int` or
    /// a class) are shared instead of being created anew each time: pointer and
    /// reference types are created very often in Sema (e.g. for every `this`).
    static TypeP node(Type inner);

    static Type ptr(Type inner, bool konst) {
        Type t;
        t.kind = TypeKind::Ptr;
        t.inner = node(std::move(inner));
        t.konst = konst;
        return t;
    }
    static Type ref(Type inner, bool konst) {
        Type t = ptr(std::move(inner), konst);
        t.kind = TypeKind::Ref;
        return t;
    }
    static Type rref(Type inner, bool konst) {
        Type t = ref(std::move(inner), konst);
        t.rvalue = true;
        return t;
    }
    static Type array(Type inner, uint64_t len) {
        Type t;
        t.kind = TypeKind::Array;
        t.inner = node(std::move(inner));
        t.len = len;
        return t;
    }
    static Type ostream() {
        Type t;
        t.kind = TypeKind::Ostream;
        return t;
    }
    /// Function type `R(Args...)`: a template argument (`std::function<int(int)>`) or what a
    /// function pointer points to (`int (*)(int)`); there are no objects of it.
    static Type func(Type ret, std::vector<Type> params) {
        Type t;
        t.kind = TypeKind::Func;
        t.inner = node(std::move(ret));
        t.params = make_ref_count_ptr<const std::vector<Type>>(std::move(params));
        return t;
    }
    /// Pointer to a member `T C::*`; to a method if `t` is a function type (`int (C::*)(int)`)
    static Type member(ClassId c, Type t, bool konst) {
        Type m;
        m.kind = TypeKind::Member;
        m.cls = c;
        m.inner = node(std::move(t));
        m.konst = konst;
        return m;
    }
    static Type nullptr_() {
        Type t;
        t.kind = TypeKind::NullPtr;
        return t;
    }

    bool operator==(const Type& o) const;

    bool is(TypeKind k) const { return kind == k; }
    bool is_void() const { return kind == TypeKind::Void; }
    bool is_arith() const { return kind == TypeKind::Prim; }
    bool is_integer() const { return kind == TypeKind::Prim && cpp2c::is_integer(prim); }
    bool is_char_like() const {  // `char`, `signed char`, `unsigned char` (arrays of them take a string)
        return kind == TypeKind::Prim && enm == 0 &&
               (prim == Prim::Char || prim == Prim::SChar || prim == Prim::UChar);
    }
    bool is_pointer() const { return kind == TypeKind::Ptr || kind == TypeKind::NullPtr; }
    bool is_scalar() const { return is_arith() || is_pointer() || kind == TypeKind::Member; }
    /// A pointer to a data member (an offset; -1: null) or to a method
    bool is_member_ptr() const { return kind == TypeKind::Member; }
    bool is_method_ptr() const { return kind == TypeKind::Member && inner->kind == TypeKind::Func; }
    bool is_class() const { return kind == TypeKind::Class; }
    /// A function pointer `R (*)(Args...)`
    bool is_fn_ptr() const { return kind == TypeKind::Ptr && inner->kind == TypeKind::Func; }
    bool is_prim(Prim p) const { return kind == TypeKind::Prim && prim == p && enm == 0; }
    bool is_enum() const { return kind == TypeKind::Prim && enm != 0; }
    /// An enumeration as its underlying type.
    Type underlying() const {
        Type t = *this;
        t.enm = 0;
        return t;
    }
    const Type& elem() const { return *inner; }
    /// `T&` → `T`, otherwise unchanged.
    const Type& unref() const { return kind == TypeKind::Ref ? *inner : *this; }
};

}  // namespace cpp2c
