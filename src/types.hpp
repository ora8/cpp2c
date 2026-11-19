// Typen nach der Namensauflösung, mit den Konvertierungsregeln von C++.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "ref_count_ptr.hpp"

namespace cpp2c {

/// Index in die Klassentabelle der Semantikanalyse.
using ClassId = std::size_t;

/// Eingebaute arithmetische Typen (Datenmodell LP64 wie unter Linux x86-64).
enum class Prim : uint8_t {
    Bool, Char, SChar, UChar, Short, UShort, Int, UInt, Long, ULong, LLong, ULLong, Float, Double,
};

const char* prim_name(Prim p);
bool is_floating(Prim p);
inline bool is_integer(Prim p) { return !is_floating(p); }
bool is_unsigned(Prim p);
int prim_bits(Prim p);
/// Ganzzahl-Promotion: alles unterhalb von `int` wird `int`.
Prim promote(Prim p);
/// Übliche arithmetische Konvertierungen.
Prim common(Prim a, Prim b);
/// Ist `from → to` eine Promotion (und keine allgemeine Konvertierung)?
bool promotes_to(Prim from, Prim to);

enum class TypeKind { Void, Prim, Class, Ptr, Ref, Array, Ostream, NullPtr };

struct Type;
using TypeP = ref_count_ptr<const Type>;

/// Unveränderlicher Typwert; Zeiger/Referenzen/Arrays teilen ihren Zieltyp.
struct Type {
    TypeKind kind = TypeKind::Void;
    Prim prim = Prim::Int;  // Prim
    ClassId cls = 0;        // Class
    TypeP inner;            // Ptr, Ref, Array
    bool konst = false;     // Ptr/Ref: Ziel ist `const`
    uint64_t len = 0;       // Array (0 = unbekannt)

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
    /// Knoten für `inner`. Einfache Typen (ohne eigenes `inner`, z. B. `int` oder
    /// eine Klasse) werden geteilt statt jedes Mal neu angelegt: Zeiger- und
    /// Referenztypen entstehen in Sema sehr oft (etwa für jedes `this`).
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
    bool is_pointer() const { return kind == TypeKind::Ptr || kind == TypeKind::NullPtr; }
    bool is_scalar() const { return is_arith() || is_pointer(); }
    bool is_class() const { return kind == TypeKind::Class; }
    bool is_prim(Prim p) const { return kind == TypeKind::Prim && prim == p; }
    const Type& elem() const { return *inner; }
    /// `T&` → `T`, sonst unverändert.
    const Type& unref() const { return kind == TypeKind::Ref ? *inner : *this; }
};

}  // namespace cpp2c
