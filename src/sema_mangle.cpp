// C names as in the Itanium C++ ABI: functions, methods, classes, static fields and variables in
// namespaces get the names g++ gives their symbols (`_Z1fi`, `_ZN5CacheIiE3getEv`,
// `_ZSt4swapIiEvRT_S1_`), so that `c++filt` shows them as C++ and debuggers find them.
//
// <mangled-name> ::= _Z <name> [<return type>] <parameter types>
// <name>         ::= [St] <unqualified-name> [<template-args>]            (unscoped)
//                  | N [K] <prefix>... <unqualified-name> [<template-args>] E  (nested)
//
// A name or type that occurs a second time is replaced by a back reference (`S_`, `S0_`, …):
// the "substitutions", numbered in the order in which their mangling ends. Builtin types (`i`)
// are not counted, `const int` (`Ki`) is. In a function template, a parameter written with a
// template parameter is mangled with it (`T_`, `RKT_`, `DpT_` for a pack), as g++ does.
//
// Library classes are declared in the global namespace in cpp2c; they are mangled as in `std`.
// Where cpp2c's library differs from libstdc++ (no allocator parameter, no `__cxx11`), the names
// differ, too. Lambdas get `UlvE_` names at their namespace (g++ uses the enclosing function).

#include <algorithm>
#include <functional>

#include "sema.hpp"

namespace cpp2c::sema {

using namespace ast;

namespace {

std::string source_name(const std::string& id) {
    return std::to_string(id.size()) + id;
}

/// `S_`, `S0_`, `S1_` … `SA_` (base 36)
std::string seq_id(size_t n) {
    if (n == 0) return "S_";
    std::string d;
    for (size_t k = n - 1;; k /= 36) {
        d.insert(d.begin(), "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[k % 36]);
        if (k < 36) break;
    }
    return "S" + d + "_";
}

/// the `i`-th template parameter: `T_`, `T0_`, `T1_` …
std::string tparam_ref(size_t i) {
    return i == 0 ? "T_" : "T" + std::to_string(i - 1) + "_";
}

/// The last part of a qualified name (`::` inside `<…>` does not count), without template arguments.
std::string last_component(const std::string& q) {
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i + 1 < q.size(); ++i) {
        if (q[i] == '<')
            ++depth;
        else if (q[i] == '>')
            --depth;
        else if (depth == 0 && q[i] == ':' && q[i + 1] == ':')
            start = ++i + 1;
    }
    std::string r = q.substr(start);
    if (auto p = r.find('<'); p != std::string::npos) r.resize(p);
    return r;
}

std::vector<std::string> split_ns(const std::string& ns) {
    std::vector<std::string> out;
    for (size_t p = 0; p < ns.size();) {
        size_t e = ns.find("::", p);
        if (e == std::string::npos) e = ns.size();
        out.push_back(ns.substr(p, e - p));
        p = e + 2;
    }
    return out;
}

std::string builtin(Prim p) {
    switch (p) {
        case Prim::Bool: return "b";
        case Prim::Char: return "c";
        case Prim::SChar: return "a";
        case Prim::UChar: return "h";
        case Prim::Short: return "s";
        case Prim::UShort: return "t";
        case Prim::Int: return "i";
        case Prim::UInt: return "j";
        case Prim::Long: return "l";
        case Prim::ULong: return "m";
        case Prim::LLong: return "x";
        case Prim::ULLong: return "y";
        case Prim::Float: return "f";
        case Prim::Double: return "d";
    }
    return "i";
}

/// `operator+` → `pl`; empty for an unknown one
std::string operator_code(const std::string& sym, bool unary) {
    if (unary) {
        if (sym == "+") return "ps";
        if (sym == "-") return "ng";
        if (sym == "*") return "de";
        if (sym == "&") return "ad";
    }
    static const std::pair<const char*, const char*> codes[] = {
        {"new", "nw"}, {"new[]", "na"}, {"delete", "dl"}, {"delete[]", "da"}, {"+", "pl"},  {"-", "mi"},
        {"*", "ml"},   {"/", "dv"},     {"%", "rm"},      {"&", "an"},        {"|", "or"},  {"^", "eo"},
        {"=", "aS"},   {"+=", "pL"},    {"-=", "mI"},     {"*=", "mL"},       {"/=", "dV"}, {"%=", "rM"},
        {"&=", "aN"},  {"|=", "oR"},    {"^=", "eO"},     {"<<", "ls"},       {">>", "rs"}, {"<<=", "lS"},
        {">>=", "rS"}, {"==", "eq"},    {"!=", "ne"},     {"<", "lt"},        {">", "gt"},  {"<=", "le"},
        {">=", "ge"},  {"<=>", "ss"},   {"!", "nt"},      {"&&", "aa"},       {"||", "oo"}, {"++", "pp"},
        {"--", "mm"},  {",", "cm"},     {"->*", "pm"},    {"->", "pt"},       {"()", "cl"}, {"[]", "ix"},
        {"~", "co"},
    };
    for (const auto& [s, c] : codes)
        if (sym == s) return c;
    return "";
}

}  // namespace

struct Sema::Mangler {
    Sema& s;
    std::vector<std::string> subs;  // keys of the substitution candidates, in order
    /// the function template being mangled: its own parameters (`T_` …)
    const std::vector<TemplateParam>* tparams = nullptr;

    explicit Mangler(Sema& sema) : s(sema) {}

    // ----- substitutions -----

    bool lookup(const std::string& key, std::string& out) const {
        for (size_t i = 0; i < subs.size(); ++i) {
            if (subs[i] == key) {
                out += seq_id(i);
                return true;
            }
        }
        return false;
    }
    void add(const std::string& key) { subs.push_back(key); }

    /// One part of a name: a namespace, a class, a template name, template arguments, the entity's
    /// own name. `add`: a substitution candidate (with `key`); `is_name`: not template arguments.
    struct Step {
        std::string key;
        std::function<std::string()> piece;
        bool add = true;
        bool is_name = true;
        bool local = false;  // `Z<function>E` of a local entity: in front of `N`
    };

    /// `[St] a [I…E]` or `N [K] … E`; the longest prefix seen before becomes a back reference.
    std::string path(const std::vector<Step>& steps, bool std_root, const std::string& cv = "") {
        std::string out;
        if (steps.back().add && lookup(steps.back().key, out)) return out;  // the whole name again
        size_t names = std::ranges::count_if(steps, [](const Step& st) { return st.is_name; });
        bool nested = names > 1 || !cv.empty();
        size_t start = 0;
        std::string back;
        for (size_t i = steps.size(); i-- > 0;) {
            if (steps[i].add && lookup(steps[i].key, back)) {
                start = i + 1;
                break;
            }
        }
        if (start == 0 && steps[0].local) out += steps[start++].piece();
        if (nested) out += "N" + cv;
        out += back;
        if (start == 0 && std_root) out += "St";
        for (size_t i = start; i < steps.size(); ++i) {
            out += steps[i].piece();
            if (steps[i].add) add(steps[i].key);
        }
        if (nested) out += "E";
        return out;
    }

    // ----- names -----

    void ns_steps(const std::string& ns, bool std_root, std::vector<Step>& out) {
        std::string key = std_root ? "std" : "";
        for (const auto& part : split_ns(ns)) {
            key += "::" + part;
            out.push_back(Step{"N" + key, [part] { return source_name(part); }});
        }
    }

    bool class_in_std(const Class& c) const {
        if (c.tmpl) {
            if (auto it = s.class_templates_.find(*c.tmpl); it != s.class_templates_.end())
                return s.in_library(it->second.decl->span);
        }
        return s.in_library(c.span);
    }

    /// the steps of a class's name, its namespace or enclosing classes first
    void class_steps(ClassId id, std::vector<Step>& out, bool& std_root) {
        const Class& c = s.classes_[id];
        std::string key = "C" + std::to_string(id);
        std::string scope;
        if (c.outer) {
            class_steps(*c.outer, out, std_root);
            scope = "C" + std::to_string(*c.outer);
        } else {
            std_root = class_in_std(c);
            ns_steps(c.ns, std_root, out);
            scope = (std_root ? "std::" : "::") + c.ns;
        }
        if (c.is_closure) {
            if (std::string local = local_prefix(id); !local.empty()) {
                out.clear();  // instead of the namespace
                std_root = false;
                out.push_back(Step{"", [local] { return local; }, false, false, true});
            }
            out.push_back(Step{key, [this, id] { return closure_name(id); }});
        } else if (c.tmpl) {
            std::string uq = last_component(*c.tmpl);
            out.push_back(Step{"TP" + scope + "::" + uq, [uq] { return source_name(uq); }});
            out.push_back(Step{key,
                               [this, id] { return template_args(s.classes_[id].targs, class_params(id)); },
                               true, false});
        } else {
            if (c.lambda_fn) {  // a local class (`main()::P`): `Z4mainE1P`
                if (std::string local = local_prefix(id); !local.empty()) {
                    out.clear();
                    std_root = false;
                    out.push_back(Step{"", [local] { return local; }, false, false, true});
                }
            }
            std::string uq = last_component(c.name);
            out.push_back(Step{key, [uq] { return source_name(uq); }});
        }
    }

    const std::vector<TemplateParam>* class_params(ClassId id) const {
        const Class& c = s.classes_[id];
        if (!c.tmpl) return nullptr;
        auto it = s.class_templates_.find(*c.tmpl);
        return it == s.class_templates_.end() ? nullptr : it->second.params;
    }

    /// the parameters of a lambda's `operator()`: `i`, `T_` for `auto`, `v` for none
    std::string closure_sig(ClassId id) {
        const Class& c = s.classes_[id];
        std::string params;
        for (FnId m : c.methods) {
            const Func& f = s.funcs_[m];
            if (f.name != "operator()") continue;
            for (const auto& p : f.params) params += type(param_type(p.ty));
            break;
        }
        for (const auto& mt : c.member_templates) {  // a generic lambda: `auto` parameters
            if (!params.empty() || mt.name != "operator()" || !mt.func) continue;
            for (size_t i = 0; i < mt.func->params.size(); ++i) {
                std::string key = "T" + std::to_string(i);
                if (!lookup(key, params)) {
                    params += tparam_ref(i);
                    add(key);
                }
            }
        }
        return params.empty() ? "v" : params;
    }

    /// `Ul<parameters>E[<n>]_`: the closure type of a lambda
    std::string closure_name(ClassId id) {
        int n = s.classes_[id].lambda_index;
        return "Ul" + closure_sig(id) + "E" + (n > 0 ? std::to_string(n - 1) : "") + "_";
    }

    /// `Z<encoding of the function>E`: a lambda is local to the function that contains it
    std::string local_prefix(ClassId id) const {
        const auto& fn = s.classes_[id].lambda_fn;
        if (!fn) return "";
        const std::string& n = s.funcs_[*fn].c_name;
        if (n.empty()) return "";
        return "Z" + (n.starts_with("_Z") ? n.substr(2) : source_name(n)) + "E";
    }

    /// `I…E`; `params`: the template's parameters (the type of a value whose type is not known)
    std::string template_args(const std::vector<TemplateValue>& vals,
                              const std::vector<TemplateParam>* params = nullptr) {
        std::string o = "I";
        for (size_t i = 0; i < vals.size(); ++i)
            o += template_arg(vals[i], params && i < params->size() ? &(*params)[i] : nullptr);
        return o + "E";
    }

    std::string template_arg(const TemplateValue& v, const TemplateParam* p = nullptr) {
        if (v.is_pack) {
            std::string o = "J";
            for (const auto& e : v.elems) o += template_arg(e, p);
            return o + "E";
        }
        if (v.is_type) return v.konst ? cv_type(v.type) : type(v.type);
        Type t = v.type;
        if (t.is_void() && p) {  // the value's type is not kept for `int` and the like
            if (p->value_type.kind == AType::PrimT) {
                t = Type::of(p->value_type.prim);
            } else {
                try {
                    t = s.value_type(*p);
                } catch (const CompileError&) {
                }
            }
        }
        if (t.is_void()) t = Type::of(Prim::Int);
        if (t.is_prim(Prim::Bool)) return v.value ? "Lb1E" : "Lb0E";
        bool uns = t.is(TypeKind::Prim) && !t.enm && is_unsigned(t.prim);
        std::string num = uns           ? std::to_string(static_cast<uint64_t>(v.value))
                          : v.value < 0 ? "n" + std::to_string(-static_cast<uint64_t>(v.value))
                                        : std::to_string(v.value);
        return "L" + type(t) + num + "E";
    }

    // ----- types -----

    static Type param_type(const Type& t) {  // arrays and functions as parameters: pointers
        if (t.is(TypeKind::Array)) return Type::ptr(t.elem(), false);
        if (t.is(TypeKind::Func)) return Type::ptr(t, false);
        return t;
    }

    std::string tkey(const Type& t) const {
        switch (t.kind) {
            case TypeKind::Void: return "v";
            case TypeKind::Prim: return t.enm ? "E" + std::to_string(t.enm) : builtin(t.prim);
            case TypeKind::Class: return "C" + std::to_string(t.cls);
            case TypeKind::Ptr: return std::string("P") + (t.konst ? "K" : "") + tkey(t.elem());
            case TypeKind::Ref:
                return std::string(t.rvalue ? "O" : "R") + (t.konst ? "K" : "") + tkey(t.elem());
            case TypeKind::Array: return "A" + std::to_string(t.len) + "_" + tkey(t.elem());
            case TypeKind::Ostream: return "So";
            case TypeKind::NullPtr: return "Dn";
            case TypeKind::Member: return "M" + std::to_string(t.cls) + (t.konst ? "K" : "") + tkey(*t.inner);
            case TypeKind::Func: {
                std::string k = "F" + tkey(*t.inner);
                for (const auto& p : *t.params) k += tkey(p);
                return k + "E";
            }
        }
        return "?";
    }

    std::string type(const Type& t) {
        switch (t.kind) {
            case TypeKind::Void: return "v";
            case TypeKind::Ostream: return "So";  // `std::ostream`: an abbreviation, not counted
            case TypeKind::NullPtr: return "Dn";
            case TypeKind::Prim: return t.enm ? enum_type(t.enm) : builtin(t.prim);
            case TypeKind::Class: {
                std::vector<Step> steps;
                bool std_root = false;
                class_steps(t.cls, steps, std_root);
                return path(steps, std_root);
            }
            default: break;
        }
        std::string key = tkey(t), o;
        if (lookup(key, o)) return o;
        switch (t.kind) {
            case TypeKind::Ptr: o = "P" + pointee(t); break;
            case TypeKind::Ref: o = (t.rvalue ? "O" : "R") + pointee(t); break;
            case TypeKind::Array: o = "A" + std::to_string(t.len) + "_" + type(t.elem()); break;
            case TypeKind::Member:  // `M1SKFivE` for `int (S::*)() const`
                o = "M" + type(Type::class_(t.cls)) + (t.konst ? cv_type(*t.inner) : type(*t.inner));
                break;
            case TypeKind::Func: {
                o = "F" + type(*t.inner);
                for (const auto& p : *t.params) o += type(param_type(p));
                if (t.params->empty()) o += "v";
                o += "E";
                break;
            }
            default: break;
        }
        add(key);
        return o;
    }

    std::string pointee(const Type& t) { return t.konst ? cv_type(t.elem()) : type(t.elem()); }

    /// `const T`: `K` and `T`, a candidate of its own
    std::string cv_type(const Type& t) {
        std::string key = "K" + tkey(t), o;
        if (lookup(key, o)) return o;
        o = "K" + type(t);
        add(key);
        return o;
    }

    std::string enum_type(uint32_t enm) {
        const EnumInfo& e = s.enums_[enm - 1];
        std::vector<Step> steps;
        bool std_root = false;
        size_t p = e.name.rfind("::");
        if (p != std::string::npos) {
            std::string scope = e.name.substr(0, p);
            if (auto c = s.class_ids_.find(scope); c != s.class_ids_.end()) {
                class_steps(c->second, steps, std_root);
            } else {
                std_root = s.in_library(e.span);
                ns_steps(scope, std_root, steps);
            }
        } else {
            std_root = s.in_library(e.span);
        }
        std::string uq = e.name.find('(') != std::string::npos ? "" : last_component(e.name);
        steps.push_back(Step{"E" + std::to_string(enm),
                             [uq] { return uq.empty() ? std::string("Ut_") : source_name(uq); }});
        return path(steps, std_root);
    }

    // ----- types as written in a function template (`T_`, `RKT_`) -----

    std::optional<size_t> own_index(const std::string& name) const {
        if (!tparams) return std::nullopt;
        for (size_t i = 0; i < tparams->size(); ++i)
            if ((*tparams)[i].name == name) return i;
        return std::nullopt;
    }

    bool names_tparam(const ref_count_ptr<const Expr>& e) const {
        return e && e->kind == EK::Name && own_index(e->s1);
    }

    bool depends(const AType& a) const {
        switch (a.kind) {
            case AType::TParam: return own_index(a.name).has_value();
            case AType::Ptr:
            case AType::Ref:
            case AType::Array: return a.inner && depends(*a.inner);
            case AType::Func:  // `R (*)(A)`
            case AType::MemberPtr:  // `T C::*` (the class in targs)
                if (a.inner && depends(*a.inner)) return true;
                return std::ranges::any_of(
                    a.targs, [&](const TemplateArg& t) { return t.is_type && depends(t.type); });
            case AType::TemplateId:
                for (const auto& t : a.targs) {
                    if (t.pack_expand) return false;  // as the concrete type
                    if (t.is_type ? depends(t.type) : names_tparam(t.value)) return true;
                }
                return false;
            default: return false;
        }
    }

    std::string dkey(const AType& a, const Type* ct) const {
        if (!depends(a)) return ct ? tkey(*ct) : "v";
        switch (a.kind) {
            case AType::TParam: return "T" + std::to_string(*own_index(a.name));
            case AType::Ptr: return std::string("DP") + (a.konst ? "K" : "") + dkey(*a.inner, inner_of(ct));
            case AType::Ref:
                return std::string(a.rvalue ? "DO" : "DR") + (a.konst ? "K" : "") +
                       dkey(*a.inner, inner_of(ct));
            case AType::Array: return "DA" + array_len(a, ct) + "_" + dkey(*a.inner, inner_of(ct));
            case AType::MemberPtr: {
                Type c = ct && ct->is_member_ptr() ? Type::class_(ct->cls) : Type{};
                const Type* m = ct && ct->is_member_ptr() ? ct->inner.get() : nullptr;
                return "DM" + dkey(a.targs.at(0).type, m ? &c : nullptr) + (a.konst ? "K" : "") +
                       dkey(*a.inner, m);
            }
            case AType::Func: {
                std::string k = "DF" + dkey(*a.inner, ct ? ct->inner.get() : nullptr);
                for (size_t i = 0; i < a.targs.size(); ++i)
                    k += std::string(",") + (a.targs[i].pack_expand ? "Dp" : "") +
                         dkey(a.targs[i].type, func_param(ct, i));
                return k + "E";
            }
            default: {  // TemplateId
                std::string k = "DI" + (ct ? tkey(*ct) : std::string("?"));
                for (size_t i = 0; i < a.targs.size(); ++i) {
                    const TemplateArg& t = a.targs[i];
                    const TemplateValue* v = targ_of(ct, i);
                    k += "," + (t.is_type               ? dkey(t.type, v && v->is_type ? &v->type : nullptr)
                                : names_tparam(t.value) ? "T" + std::to_string(*own_index(t.value->s1))
                                                        : std::to_string(v ? v->value : 0));
                }
                return k;
            }
        }
    }

    static const Type* func_param(const Type* ct, size_t i) {
        return ct && ct->is(TypeKind::Func) && i < ct->params->size() ? &(*ct->params)[i] : nullptr;
    }
    static const Type* inner_of(const Type* ct) {
        return ct && (ct->is(TypeKind::Ptr) || ct->is(TypeKind::Ref) || ct->is(TypeKind::Array))
                   ? ct->inner.get()
                   : nullptr;
    }
    /// the length of an array as written (`T a[3]`), else of the instance's array
    static std::string array_len(const AType& a, const Type* ct) {
        if (a.len) return std::to_string(*a.len);
        return ct && ct->is(TypeKind::Array) ? std::to_string(ct->len) : "";
    }
    const TemplateValue* targ_of(const Type* ct, size_t i) const {
        if (!ct || !ct->is_class()) return nullptr;
        const auto& targs = s.classes_[ct->cls].targs;
        return i < targs.size() ? &targs[i] : nullptr;
    }

    /// the type `a` as written in the template; `ct` is the type in the instance (for the parts
    /// that do not depend on the template's parameters)
    std::string dependent(const AType& a, const Type* ct) {
        if (!depends(a)) return ct ? type(*ct) : "v";
        if (a.kind == AType::TemplateId && !(ct && ct->is_class() && s.classes_[ct->cls].tmpl &&
                                             s.classes_[ct->cls].targs.size() >= a.targs.size()))
            return ct ? type(*ct) : "v";
        std::string key = dkey(a, ct), o;
        if (lookup(key, o)) return o;
        switch (a.kind) {
            case AType::TParam: o = tparam_ref(*own_index(a.name)); break;
            case AType::Ptr: o = "P" + dependent_pointee(a, inner_of(ct)); break;
            case AType::Ref: o = (a.rvalue ? "O" : "R") + dependent_pointee(a, inner_of(ct)); break;
            case AType::Array: o = "A" + array_len(a, ct) + "_" + dependent(*a.inner, inner_of(ct)); break;
            case AType::MemberPtr: {  // `MT_T0_` for `R T::*`, `MT_KFivE` for `int (T::*)() const`
                Type c = ct && ct->is_member_ptr() ? Type::class_(ct->cls) : Type{};
                const Type* m = ct && ct->is_member_ptr() ? ct->inner.get() : nullptr;
                o = "M" + dependent(a.targs.at(0).type, m ? &c : nullptr) + dependent_pointee(a, m);
                break;
            }
            case AType::Func: {  // `PFS0_T0_E` for `R (*)(A)`
                o = "F" + dependent(*a.inner, ct ? ct->inner.get() : nullptr);
                for (size_t i = 0; i < a.targs.size(); ++i) {
                    const TemplateArg& t = a.targs[i];
                    if (t.pack_expand)
                        o += pack_expansion(t.type, nullptr);
                    else
                        o += dependent(t.type, func_param(ct, i));
                }
                if (a.targs.empty()) o += "v";
                o += "E";
                break;
            }
            default: {  // `X<T>`: the template's name, then the arguments as written
                std::vector<Step> steps;
                bool std_root = false;
                class_steps(ct->cls, steps, std_root);
                steps.back() = Step{key,
                                    [this, &a, ct] {
                                        const auto& vals = s.classes_[ct->cls].targs;
                                        std::string args = "I";
                                        for (size_t i = 0; i < vals.size(); ++i) {
                                            if (i >= a.targs.size()) {
                                                args += template_arg(vals[i]);
                                                continue;
                                            }
                                            const TemplateArg& t = a.targs[i];
                                            if (t.is_type)
                                                args += vals[i].is_type ? dependent(t.type, &vals[i].type)
                                                                        : template_arg(vals[i]);
                                            else if (names_tparam(t.value))
                                                args += "X" + tparam_ref(*own_index(t.value->s1)) + "E";
                                            else
                                                args += template_arg(vals[i]);
                                        }
                                        return args + "E";
                                    },
                                    false, false};
                o = path(steps, std_root);
                break;
            }
        }
        add(key);
        return o;
    }

    /// `Dp` and the pattern of a pack expansion (`Args...`): a substitution candidate of its own
    std::string pack_expansion(const AType& a, const Type* ct) {
        std::string key = "Dp" + dkey(a, ct), o;
        if (lookup(key, o)) return o;
        o = "Dp" + dependent(a, ct);
        add(key);
        return o;
    }

    std::string dependent_pointee(const AType& a, const Type* inner) {
        if (!a.konst) return dependent(*a.inner, inner);
        std::string key = "K" + dkey(*a.inner, inner), o;
        if (lookup(key, o)) return o;
        o = "K" + dependent(*a.inner, inner);
        add(key);
        return o;
    }

    // ----- functions -----

    /// the unqualified name: `3get`, `C1`, `D1`, `pl`, `cvi`, `li3_km`
    std::string unqualified(const Func& f) {
        if (f.kind == FnKind::Ctor) return "C1";
        if (f.kind == FnKind::Dtor) return "D1";
        size_t op = f.name.find("operator");
        if (op == std::string::npos) return source_name(last_component(f.name));
        std::string sym = f.name.substr(op + 8);
        if (sym == " bool") return "cvb";
        if (sym == " cast") return "cv" + type(f.ret);
        if (sym.starts_with("\"\"")) return "li" + source_name(sym.substr(2));
        bool unary = f.cls ? f.params.empty() : f.params.size() == 1;
        std::string code = operator_code(sym, unary);
        return code.empty() ? source_name("operator_" + op_word(sym, unary)) : code;
    }

    std::string function(const Func& f) {
        tparams = f.tparams;
        std::vector<Step> steps;
        bool std_root = false;
        if (f.cls) {
            class_steps(*f.cls, steps, std_root);
        } else {
            std_root = s.in_library(f.span);
            ns_steps(f.ns, std_root, steps);
        }
        bool tmpl = f.tparams != nullptr;
        std::string scope = steps.empty() ? (std_root ? "std" : "") : steps.back().key;
        steps.push_back(Step{"FT" + scope + "::" + f.name, [this, &f] { return unqualified(f); }, tmpl});
        if (tmpl)
            steps.push_back(Step{"", [this, &f] { return template_args(f.targs, f.tparams); }, false, false});
        std::string o = "_Z" + path(steps, std_root, f.cls && f.is_const ? "K" : "");
        // a template's instance: the return type, too (not of constructors and conversions)
        bool conversion = f.name.find("operator ") != std::string::npos;
        if (tmpl && (f.kind == FnKind::Free || f.kind == FnKind::Method) && !conversion) {
            if (f.auto_ret)
                o += f.auto_ref == 2 ? "RKDa" : f.auto_ref == 1 ? "RDa" : "Da";
            else if (f.tmpl_ret)
                o += dependent(*f.tmpl_ret, &f.ret);
            else
                o += type(f.ret);
        }
        std::string params;
        if (tmpl && f.tmpl_params) {
            size_t packs =
                std::ranges::count_if(*f.tmpl_params, [](const ParamDecl& p) { return p.is_pack; });
            size_t fixed = f.tmpl_params->size() - packs;
            size_t pack_len = f.params.size() >= fixed && packs ? (f.params.size() - fixed) / packs : 0;
            size_t j = 0;
            for (const ParamDecl& p : *f.tmpl_params) {
                if (p.is_pack) {
                    params +=
                        pack_expansion(p.ty, pack_len && j < f.params.size() ? &f.params[j].ty : nullptr);
                    j += pack_len;
                } else if (j < f.params.size()) {
                    params += dependent(p.ty, &f.params[j].ty);
                    ++j;
                }
            }
        } else {
            for (const auto& p : f.params) params += type(param_type(p.ty));
        }
        return o + (params.empty() ? "v" : params);
    }
};

void Sema::name_function(FnId id) {
    Func& f = funcs_[id];
    if (!f.c_name.empty()) return;
    std::string n;
    if (f.name == "main" && !f.cls && f.ns.empty())
        n = "main";
    else if (f.extern_c)
        n = c_safe(last_component(f.name));
    else
        n = Mangler(*this).function(f);
    while (!fn_c_names_.insert(n).second) n += "_";  // the same name twice: cannot happen in C++
    funcs_[id].c_name = n;
}

void Sema::name_closure(ClassId id) {
    Class& c = classes_[id];
    c.lambda_fn = cx_.fid;
    std::string fn = cx_.fid ? funcs_[*cx_.fid].c_name : "";
    c.lambda_index = lambda_numbers_[{fn, Mangler(*this).closure_sig(id)}]++;
    classes_[id].c_name = mangled_class(id);
}

std::string Sema::mangled_class(ClassId c) {
    Mangler m(*this);
    return "_Z" + m.type(Type::class_(c));
}

std::string Sema::mangled_typeinfo(const Type& t) {
    Mangler m(*this);
    return "_ZTI" + m.type(t);
}

std::string Sema::mangled_data(const std::string& name, std::optional<ClassId> cls, Span span,
                               const std::vector<TemplateValue>* targs) {
    std::string uq = last_component(name);
    size_t p = name.rfind("::");
    std::string ns = cls || p == std::string::npos ? "" : name.substr(0, p);
    bool std_root = !cls && in_library(span);
    if (!cls && ns.empty() && !std_root && !targs) return c_safe(name);  // a global variable: as in C
    Mangler m(*this);
    std::vector<Mangler::Step> steps;
    if (cls)
        m.class_steps(*cls, steps, std_root);
    else
        m.ns_steps(ns, std_root, steps);
    steps.push_back(Mangler::Step{"V" + name, [uq] { return source_name(uq); }, targs != nullptr});
    if (targs)
        steps.push_back(Mangler::Step{"", [&m, targs] { return m.template_args(*targs); }, false, false});
    return "_Z" + m.path(steps, std_root);
}

}  // namespace cpp2c::sema
