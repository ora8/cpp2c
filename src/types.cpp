#include "types.hpp"

#include <unordered_map>

namespace cpp2c {

TypeP Type::node(Type inner) {
    // Share only leaves: types with their own `inner` (pointer to pointer …) are rare.
    if (inner.inner || inner.konst || inner.len != 0) return make_ref_count_ptr<const Type>(std::move(inner));
    // key from kind, base type and class; a ClassId fits into the upper bits.
    // (an enumeration's id takes the place of the class: both are 0 otherwise)
    uint64_t key = static_cast<uint64_t>(inner.kind) | (static_cast<uint64_t>(inner.prim) << 8) |
                   (static_cast<uint64_t>(inner.cls + inner.enm) << 16);
    if (inner.cls >= (uint64_t(1) << 48)) return make_ref_count_ptr<const Type>(std::move(inner));
    thread_local std::unordered_map<uint64_t, TypeP> leaves;
    TypeP& p = leaves[key];
    if (!p) p = make_ref_count_ptr<const Type>(std::move(inner));
    return p;
}

const char* prim_name(Prim p) {
    switch (p) {
        case Prim::Bool: return "bool";
        case Prim::Char: return "char";
        case Prim::SChar: return "signed char";
        case Prim::UChar: return "unsigned char";
        case Prim::Short: return "short";
        case Prim::UShort: return "unsigned short";
        case Prim::Int: return "int";
        case Prim::UInt: return "unsigned int";
        case Prim::Long: return "long";
        case Prim::ULong: return "unsigned long";
        case Prim::LLong: return "long long";
        case Prim::ULLong: return "unsigned long long";
        case Prim::Float: return "float";
        case Prim::Double: return "double";
    }
    return "?";
}

bool is_floating(Prim p) { return p == Prim::Float || p == Prim::Double; }

bool is_unsigned(Prim p) {
    switch (p) {
        case Prim::Bool:
        case Prim::UChar:
        case Prim::UShort:
        case Prim::UInt:
        case Prim::ULong:
        case Prim::ULLong: return true;
        default: return false;
    }
}

namespace {
int rank(Prim p) {
    switch (p) {
        case Prim::Bool: return 0;
        case Prim::Char:
        case Prim::SChar:
        case Prim::UChar: return 1;
        case Prim::Short:
        case Prim::UShort: return 2;
        case Prim::Int:
        case Prim::UInt: return 3;
        case Prim::Long:
        case Prim::ULong: return 4;
        case Prim::LLong:
        case Prim::ULLong: return 5;
        case Prim::Float: return 6;
        case Prim::Double: return 7;
    }
    return 0;
}

Prim to_unsigned(Prim p) {
    switch (p) {
        case Prim::Int: return Prim::UInt;
        case Prim::Long: return Prim::ULong;
        case Prim::LLong: return Prim::ULLong;
        default: return p;
    }
}
}  // namespace

int prim_bits(Prim p) {
    switch (rank(p)) {
        case 0:
        case 1: return 8;
        case 2: return 16;
        case 3: return 32;
        case 6: return 32;
        default: return 64;
    }
}

Prim promote(Prim p) { return rank(p) < rank(Prim::Int) ? Prim::Int : p; }

Prim common(Prim a, Prim b) {
    if (a == Prim::Double || b == Prim::Double) return Prim::Double;
    if (a == Prim::Float || b == Prim::Float) return Prim::Float;
    a = promote(a);
    b = promote(b);
    if (a == b) return a;
    if (is_unsigned(a) == is_unsigned(b)) return rank(a) >= rank(b) ? a : b;
    Prim u = is_unsigned(a) ? a : b;
    Prim s = is_unsigned(a) ? b : a;
    if (rank(u) >= rank(s)) return u;
    if (prim_bits(s) > prim_bits(u)) return s;
    return to_unsigned(s);
}

bool promotes_to(Prim from, Prim to) {
    return (is_integer(from) && rank(from) < rank(Prim::Int) && to == Prim::Int) ||
           (from == Prim::Float && to == Prim::Double);
}

bool Type::operator==(const Type& o) const {
    if (kind != o.kind) return false;
    switch (kind) {
        case TypeKind::Prim: return prim == o.prim && enm == o.enm;
        case TypeKind::Class: return cls == o.cls;
        case TypeKind::Ptr: return konst == o.konst && *inner == *o.inner;
        case TypeKind::Ref: return konst == o.konst && rvalue == o.rvalue && *inner == *o.inner;
        case TypeKind::Array: return len == o.len && *inner == *o.inner;
        case TypeKind::Func: return *inner == *o.inner && *params == *o.params;
        case TypeKind::Member: return cls == o.cls && konst == o.konst && *inner == *o.inner;
        default: return true;
    }
}

}  // namespace cpp2c
