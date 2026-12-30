// Semantics, part 1: declarations, classes, vtables, implicit members,
// C names and assembling the result.

#include <algorithm>
#include <functional>
#include <unordered_set>

#include "codegen.hpp"
#include "sema.hpp"

namespace cpp2c {

TProgram analyze(const ast::Program& program, std::vector<bool> library, std::vector<std::string> paths,
                 int contract_semantic) {
    sema::Sema s;
    s.library_files = std::move(library);
    s.file_paths = std::move(paths);
    s.contract_semantic = contract_semantic;
    TProgram p = s.run(program);
    p.contract_semantic = contract_semantic;
    return p;
}

namespace sema {

namespace {

/// Names that are already taken in the generated C code (keywords of C,
/// functions and macros from stdio.h, stdlib.h, string.h, math.h, ctype.h, errno.h, and the
/// POSIX functions that `_POSIX_C_SOURCE` makes visible).
constexpr std::string_view C_RESERVED[] = {
    // string_view: comparison without strlen
    "restrict", "_Bool",    "_Noreturn", "NULL",    "EOF",     "stdin",    "stdout",         "stderr",
    "errno",    "assert",   "printf",    "fprintf", "sprintf", "snprintf", "puts",           "fputs",
    "putchar",  "fputc",    "getchar",   "fflush",  "fopen",   "fclose",   "remove",         "rename",
    "malloc",   "calloc",   "realloc",   "free",    "exit",    "abort",    "atoi",           "atol",
    "atof",     "abs",      "labs",      "div",     "rand",    "srand",    "qsort",          "system",
    "getenv",   "memset",   "memcpy",    "memcmp",  "strlen",  "strcpy",   "strcmp",         "sqrt",
    "pow",      "sin",      "cos",       "tan",     "exp",     "log",      "log10",          "floor",
    "ceil",     "fabs",     "fmod",      "round",   "trunc",   "fmin",     "fmax",           "main",
    "this",     "signed",   "unsigned",  "inline",  "getline", "getdelim", "open_memstream", "fmemopen",
    "fileno",   "popen",    "pclose",    "dprintf", "strdup",  "strndup",  "stpcpy",         "strtol",
    "strtoul",  "strtod",   "ERANGE",    "EDOM",    "isspace", "isdigit",  "isalpha",        "isalnum",
    "isupper",  "islower",  "isprint",   "ispunct", "toupper", "tolower",  "isblank",        "iscntrl",
    "isgraph",  "isxdigit",
};

bool starts_with(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }

}  // namespace

std::string c_flat(const std::string& name) {
    std::string out;
    for (size_t i = 0; i < name.size(); ++i) {
        if (name.compare(i, 2, "::") == 0) {
            out += '_';
            ++i;
        } else {
            out += name[i];
        }
    }
    return out;
}

std::string Sema::ns_of(const std::string& q) const {
    std::string p = q;
    for (;;) {
        size_t k = p.rfind("::");
        if (k == std::string::npos) return "";
        p = p.substr(0, k);
        if (namespaces_.count(p)) return p;
    }
}

std::string Sema::find_ns(const std::string& n) const {
    return find_in_ns(n, [&](const std::string& q) {
        return globals_.count(q) || free_fns_.count(q) || fn_templates_.count(q);
    });
}

std::string Sema::find_in_ns(const std::string& n, const std::function<bool(const std::string&)>& has) const {
    // `n` in the namespace `p`: declared there, by `using p2::n;` there, or (`using namespace x;`) in `x`
    std::function<std::optional<std::string>(const std::string&, int)> in =
        [&](const std::string& p, int depth) -> std::optional<std::string> {
        std::string q = p.empty() ? n : p + "::" + n;
        if (has(q)) return q;
        if (auto d = using_decls_.find(p); d != using_decls_.end())
            if (auto a = d->second.find(n); a != d->second.end() && has(a->second)) return a->second;
        if (auto u = using_dirs_.find(p); u != using_dirs_.end() && depth < 8)
            for (const auto& x : u->second)
                if (auto r = in(x, depth + 1)) return r;
        if (cx_.tu > 0 && depth < 8)
            if (std::string h = ast::hidden_ns(p, cx_.tu); namespaces_.count(h))
                if (auto r = in(h, depth + 1)) return r;
        return std::nullopt;
    };
    std::string p = cx_.ns;
    for (;;) {
        if (auto r = in(p, 0)) return *r;
        if (p.empty()) return n;
        size_t k = p.rfind("::");
        p = k == std::string::npos ? "" : p.substr(0, k);
    }
}

std::string c_safe(const std::string& name) {
    if (name.find("::") != std::string::npos) return c_flat(name);
    // hash set instead of linear search: c_safe runs for every local name and every field.
    static const std::unordered_set<std::string_view> reserved_names(std::begin(C_RESERVED), std::end(C_RESERVED));
    bool reserved = reserved_names.count(name) > 0;
    if (reserved || (!name.empty() && name[0] == '_')) return name + "_";
    return name;
}

std::string op_word(const std::string& sym, bool unary) {
    if (sym.starts_with("\"\"")) return "lit" + (sym[2] == '_' ? sym.substr(2) : "_" + sym.substr(2));
    if (unary && sym == "-") return "neg";
    if (unary && sym == "+") return "pos";
    if (sym == "++") return unary ? "inc" : "postinc";  // `operator++()` / `operator++(int)`
    if (sym == "--") return unary ? "dec" : "postdec";
    static const std::pair<const char*, const char*> words[] = {
        {"+", "add"},          {"-", "sub"},         {"*", "mul"},         {"/", "div"},
        {"%", "mod"},          {"==", "eq"},         {"!=", "ne"},         {"<", "lt"},
        {"<=", "le"},          {">", "gt"},          {">=", "ge"},         {"!", "not"},
        {"=", "assign"},       {"+=", "add_assign"}, {"-=", "sub_assign"}, {"*=", "mul_assign"},
        {"/=", "div_assign"},  {"[]", "index"},      {"<<", "shl"},        {">>", "shr"},
        {" bool", "bool"},     {" cast", "cast"},    {"()", "call"},       {"|", "or"},
        {"&", "and"},          {"^", "xor"},         {"~", "compl"},       {"|=", "or_assign"},
        {"&=", "and_assign"},  {"^=", "xor_assign"}, {"%=", "mod_assign"}, {"<<=", "shl_assign"},
        {">>=", "shr_assign"},
    };
    for (const auto& [s, w] : words)
        if (sym == s) return w;
    return "op";
}

// ----- Entry point ---------------------------------------------------------------

TProgram Sema::run(const ast::Program& program) {
    // TIR nodes and the AST nodes created during instantiation go into
    // this arena; the result keeps it alive.
    auto arena = std::make_shared<Arena>();
    ArenaScope scope(*arena);
    add_builtins();
    namespaces_ = program.namespaces;
    using_dirs_ = program.using_dirs;
    file_tu_ = program.file_tu;
    member_types_ = &program.member_types;
    using_decls_ = program.using_decls;
    for (const auto& item : program.items) {
        // top-level classes, also those of namespaces (`test::Case`); not nested ones (`Outer::Inner`)
        const std::string& n = item.cls.name;
        if (item.kind == ast::IK::Class && !item.is_template && !class_ids_.count(n) &&
            (n.find("::") == std::string::npos || namespaces_.count(n.substr(0, n.rfind("::"))) ||
             item.cls.is_local)) {
            class_ids_[n] = classes_.size();
            Class c;
            c.name = n;
            c.key = n;
            c.ns = ns_of(n);
            c.span = item.cls.span;
            classes_.push_back(std::move(c));
            classes_.back().c_name = mangled_class(classes_.size() - 1);
        }
    }
    TProgram prog;
    try {
        for (const auto& item : program.items)
            if (!guarded([&] { declare_item(item); })) poison_item(item);
        finish_declarations();
        prog = check_all();
    } catch (const Diagnostics::LimitReached&) {
    } catch (const Diagnostics::Fatal&) {
    }
    diag_.raise_if_any();
    prog.arena = std::move(arena);
    return prog;
}

void Sema::report(const CompileError& e) {
    for (const auto& name : poisoned_)
        if (e.msg().find("`" + name + "`") != std::string::npos) return;
    for (const auto& name : failed_classes_) {
        if (e.msg().find("`" + name + "`") != std::string::npos &&
            std::ranges::none_of(instance_failures_,
                                 [&](const std::string& m) { return e.msg().starts_with(m); }))
            return;
    }
    if (!err_context_.empty() && e.msg().find(err_context_) == std::string::npos) {
        diag_.add(CompileError(e.msg() + " (" + err_context_ + ")", e.span()));
    } else {
        diag_.add(e);
    }
    // endless recursion: every instance already created would trigger it again
    if (e.msg().find("nested too deeply") != std::string::npos) throw Diagnostics::Fatal{};
}

void Sema::poison_item(const ast::Item& item) {
    switch (item.kind) {
        case ast::IK::Class: poisoned_.insert(item.cls.name); break;
        case ast::IK::Function: poisoned_.insert(item.func.name.display()); break;
        case ast::IK::Globals:
            for (const auto& g : item.globals) poisoned_.insert(g.name);
            break;
        case ast::IK::StaticFieldDef: poisoned_.insert(item.name); break;
        case ast::IK::Enum: poisoned_.insert(item.enm->name); break;
        case ast::IK::VarTemplate: poisoned_.insert(item.name); break;
        case ast::IK::OutOfLine:
        case ast::IK::StaticAssert:
        case ast::IK::Guide:
        case ast::IK::Concept: break;
    }
}

void Sema::add_builtins() {
    Type cstr = Type::ptr(Type::of(Prim::Char), true);
    Type d = Type::of(Prim::Double);
    Type i = Type::of(Prim::Int);
    struct B {
        const char* name;
        std::vector<Type> params;
        Type ret;
        bool variadic;
    };
    std::vector<B> list = {
        {"printf", {cstr}, i, true},
        {"snprintf", {Type::ptr(Type::of(Prim::Char), false), Type::of(Prim::ULong), cstr}, i, true},
        {"puts", {cstr}, i, false},
        {"putchar", {i}, i, false},
        {"abs", {i}, i, false},
        // <cctype> (C's <ctype.h>)
        {"isalnum", {i}, i, false},
        {"isalpha", {i}, i, false},
        {"isblank", {i}, i, false},
        {"iscntrl", {i}, i, false},
        {"isdigit", {i}, i, false},
        {"isgraph", {i}, i, false},
        {"islower", {i}, i, false},
        {"isprint", {i}, i, false},
        {"ispunct", {i}, i, false},
        {"isspace", {i}, i, false},
        {"isupper", {i}, i, false},
        {"isxdigit", {i}, i, false},
        {"tolower", {i}, i, false},
        {"toupper", {i}, i, false},
        {"sqrt", {d}, d, false},
        {"pow", {d, d}, d, false},
        {"fabs", {d}, d, false},
        {"floor", {d}, d, false},
        {"log", {d}, d, false},
        {"exp", {d}, d, false},
        {"logf", {Type::of(Prim::Float)}, Type::of(Prim::Float), false},  // <random> (`std::log(float)`)
        {"sqrtf", {Type::of(Prim::Float)}, Type::of(Prim::Float), false},
        {"cpp_random_device", {}, Type::of(Prim::UInt), false},  // <random>
        // storage without objects (`std::vector`: elements are constructed in it one by one)
        {"cpp_raw_alloc", {Type::of(Prim::ULong)}, Type::ptr(Type::void_(), false), false},
        {"cpp_raw_free", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"ceil", {d}, d, false},
        {"rand", {}, i, false},
        {"srand", {Type::of(Prim::UInt)}, Type::void_(), false},
        {"exit", {i}, Type::void_(), false},
        {"abort", {}, Type::void_(), false},
        {"strlen", {cstr}, Type::of(Prim::ULong), false},
        // GCC's, also in C; constants at compile time (`numeric_limits<double>::infinity()`)
        {"__builtin_huge_val", {}, d, false},
        {"__builtin_huge_valf", {}, Type::of(Prim::Float), false},
        {"__builtin_inf", {}, d, false},
        {"__builtin_inff", {}, Type::of(Prim::Float), false},
        {"__builtin_nan", {cstr}, d, false},
        {"__builtin_nanf", {cstr}, Type::of(Prim::Float), false},
        {"__builtin_nans", {cstr}, d, false},
        {"cpp_clock_ns", {Type::of(Prim::Bool)}, Type::of(Prim::Long), false},  // <chrono>
        // <thread>, <mutex>, <condition_variable> (THREADS in codegen.cpp)
        {"cpp_thread_start", {Type::ptr(Type::void_(), false)}, Type::of(Prim::ULong), false},
        {"cpp_thread_self", {}, Type::of(Prim::ULong), false},
        {"cpp_thread_join", {Type::of(Prim::ULong)}, Type::void_(), false},
        {"cpp_thread_detach", {Type::of(Prim::ULong)}, Type::void_(), false},
        {"cpp_thread_yield", {}, Type::void_(), false},
        {"cpp_thread_cpus", {}, Type::of(Prim::UInt), false},
        {"cpp_sleep_ns", {Type::of(Prim::Long)}, Type::void_(), false},
        {"cpp_terminate_running", {}, Type::void_(), false},
        {"cpp_mutex_new", {Type::of(Prim::Bool)}, Type::ptr(Type::void_(), false), false},
        {"cpp_mutex_free", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_mutex_lock", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_mutex_trylock", {Type::ptr(Type::void_(), false)}, Type::of(Prim::Bool), false},
        {"cpp_mutex_unlock", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_once_lock", {}, Type::void_(), false},
        {"cpp_once_unlock", {}, Type::void_(), false},
        {"cpp_cond_new", {}, Type::ptr(Type::void_(), false), false},
        {"cpp_cond_free", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_cond_signal", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_cond_broadcast", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_rwlock_new", {}, Type::ptr(Type::void_(), false), false},
        {"cpp_rwlock_free", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_rwlock_lock", {Type::ptr(Type::void_(), false), Type::of(Prim::Bool)}, Type::void_(), false},
        {"cpp_rwlock_unlock", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_rwlock_trylock",
         {Type::ptr(Type::void_(), false), Type::of(Prim::Bool), Type::of(Prim::Long)},
         Type::of(Prim::Bool),
         false},
        {"cpp_cond_wait",
         {Type::ptr(Type::void_(), false), Type::ptr(Type::void_(), false), Type::of(Prim::Long)},
         Type::of(Prim::Bool),
         false},
        {"__builtin_nansf", {cstr}, Type::of(Prim::Float), false},
        // std::exception_ptr (EXCEPTIONS in codegen.cpp)
        {"cpp_eptr_current", {}, Type::ptr(Type::void_(), false), false},
        {"cpp_eptr_ref", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_eptr_unref", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
        {"cpp_eptr_rethrow", {Type::ptr(Type::void_(), false)}, Type::void_(), false},
    };
    // runtime of the string streams (lib/sstream), see the C prelude in codegen.cpp
    Type vp = Type::ptr(Type::void_(), false);
    Type b = Type::of(Prim::Bool);
    Type sizep = Type::ptr(Type::of(Prim::ULong), false);
    std::vector<B> streams = {
        {"cpp_ss_new", {cstr}, vp, false},
        {"cpp_ss_new_stdin", {}, vp, false},
        {"cpp_ss_free", {vp}, Type::void_(), false},
        {"cpp_ss_stream", {vp}, Type::ostream(), false},
        {"cpp_ss_str", {vp}, cstr, false},
        {"cpp_ss_set", {vp, cstr}, Type::void_(), false},
        {"cpp_ss_fail", {vp}, b, false},
        {"cpp_ss_eof", {vp}, b, false},
        {"cpp_ss_clear", {vp}, Type::void_(), false},
        {"cpp_ss_read_long", {vp, Type::ptr(Type::of(Prim::Long), false)}, b, false},
        {"cpp_ss_read_ulong", {vp, sizep}, b, false},
        {"cpp_ss_read_double", {vp, Type::ptr(d, false)}, b, false},
        {"cpp_ss_read_char", {vp, Type::ptr(Type::of(Prim::Char), false)}, b, false},
        {"cpp_ss_read_word", {vp, sizep, sizep}, b, false},
        {"cpp_ss_read_line", {vp, sizep, sizep}, b, false},
    };
    list.insert(list.end(), streams.begin(), streams.end());
    // formatting of one value for <format>/<print> (lib/format)
    Type os = Type::ref(Type::ostream(), false);
    Type ul = Type::of(Prim::ULong);
    std::vector<B> fmt = {
        {"cpp_fmt_str", {os, cstr, ul, cstr}, Type::void_(), false},
        {"cpp_fmt_long", {os, cstr, ul, Type::of(Prim::Long)}, Type::void_(), false},
        {"cpp_fmt_ulong", {os, cstr, ul, ul}, Type::void_(), false},
        {"cpp_fmt_char", {os, cstr, ul, Type::of(Prim::Char)}, Type::void_(), false},
        {"cpp_fmt_bool", {os, cstr, ul, b}, Type::void_(), false},
        {"cpp_fmt_double", {os, cstr, ul, d}, Type::void_(), false},
        {"cpp_fmt_fail", {cstr}, Type::void_(), false},
        {"cpp_os_addr", {os}, vp, false},
        {"cpp_os_flush", {os}, Type::void_(), false},
        {"cpp_os_tie", {os}, Type::void_(), false},
        // the format of a stream: manipulators (`std::hex`, `std::setw(5)`) and `os.precision(3)`
        {"cpp_io_setf", {os, Type::of(Prim::UInt), Type::of(Prim::UInt)}, os, false},
        {"cpp_io_setbase", {os, i}, os, false},
        {"cpp_io_setw", {os, Type::of(Prim::Long)}, os, false},
        {"cpp_io_setprecision", {os, Type::of(Prim::Long)}, os, false},
        {"cpp_io_setfill", {os, Type::of(Prim::Char)}, os, false},
        {"cpp_io_width", {os, Type::of(Prim::Long), b}, Type::of(Prim::Long), false},
        {"cpp_io_precision", {os, Type::of(Prim::Long), b}, Type::of(Prim::Long), false},
        {"cpp_io_fill", {os, Type::of(Prim::Char), b}, Type::of(Prim::Char), false},
        {"cpp_io_write", {os, cstr, ul}, os, false},  // `std::string`, `std::string_view`
        {"cpp_io_putc", {os, Type::of(Prim::Char)}, os, false},
        // <charconv>: floating point numbers
        {"cpp_to_chars_fp",
         {Type::ptr(Type::of(Prim::Char), false), Type::ptr(Type::of(Prim::Char), false), d, i, i, b},
         Type::ptr(Type::of(Prim::Char), false),
         false},
        {"cpp_from_chars_fp", {cstr, cstr, Type::ptr(d, false), i, Type::ptr(i, false), b}, cstr, false},
        // <generator>: the frame of a coroutine
        {"cpp_co_resume", {vp}, Type::void_(), false},
        {"cpp_co_done", {vp}, b, false},
        {"cpp_co_value", {vp}, vp, false},
        {"cpp_co_destroy", {vp}, Type::void_(), false},
    };
    list.insert(list.end(), fmt.begin(), fmt.end());
    for (auto& b : list) {
        Func f;
        f.name = b.name;
        f.c_name = b.name;
        for (auto& t : b.params) {
            Param p;
            p.ty = t;
            f.params.push_back(p);
        }
        f.ret = b.ret;
        f.builtin = true;
        f.variadic = b.variadic;
        free_fns_[b.name].push_back(add_func(std::move(f)));
    }
}

// ----- Types -----------------------------------------------------------------

namespace {

bool has_decltype(const ast::AType& t) {
    if (t.kind == ast::AType::Decltype) return true;
    if (t.inner && has_decltype(*t.inner)) return true;
    for (const auto& a : t.targs)
        if (a.is_type && has_decltype(a.type)) return true;
    return false;
}

}  // namespace

void Sema::note_unevaluated(const ast::Expr& x) {
    if (x.kind == ast::EK::Name)
        if (const Local* l = lookup_local(x.s1)) unevaluated_names_.insert(l->c_name);
    for (const auto* c : {x.a.get(), x.b.get(), x.c.get()})
        if (c) note_unevaluated(*c);
    for (const auto& a : x.args) note_unevaluated(*a);
}

void Sema::note_unevaluated(const ast::Stmt& s) {
    for (const auto& d : s.decls) {
        if (d.init.expr) note_unevaluated(*d.init.expr);
        for (const auto& a : d.init.list) note_unevaluated(*a);
    }
    for (const auto* e : {s.e.get(), s.step.get()})
        if (e) note_unevaluated(*e);
    for (const auto* c : {s.s1.get(), s.s2.get()})
        if (c) note_unevaluated(*c);
    for (const auto& b : s.block.stmts) note_unevaluated(*b);
    for (const auto& c : s.catches)
        for (const auto& b : c.body.stmts) note_unevaluated(*b);
}

Type Sema::decltype_type(const ast::AType& t, Span span) {
    return decltype_of(*t.len_expr, t.paren, span);
}

/// `decltype(e)` (`paren`: `decltype((e))`); also for `decltype(auto)`
Type Sema::decltype_of(const ast::Expr& e, bool paren, Span span) {
    // tentative: the expression is not evaluated, its code is not used
    Ctx saved = cx_;
    struct Restore {
        Ctx& ref;
        Ctx& saved;
        ~Restore() { ref = std::move(saved); }
    } restore{cx_, saved};
    if (!paren && e.kind == ast::EK::Name && !e.has_targs) {  // `decltype(x)`: the declared type
        if (const Local* l = lookup_local(e.s1)) {
            unevaluated_names_.insert(l->c_name);
            if (l->is_rref) return Type::rref(l->ty, l->konst);
            if (l->is_ref) return Type::ref(l->ty, l->konst);
            return l->ty;
        }
    }
    note_unevaluated(e);  // the names it uses are not evaluated: in C they may become unused
    TExprP v = expr(e);
    if (v->ty.is(TypeKind::Ostream)) return v->ty;
    if (!paren && (e.kind == ast::EK::Name || e.kind == ast::EK::Member)) return v->ty;
    if (v->xvalue) return Type::rref(v->ty, v->konst);
    if (v->lvalue) return Type::ref(v->ty, v->konst);
    (void)span;
    return v->ty;
}

Type Sema::ret_type(const ast::FuncDecl& f, const std::vector<Param>& params) {
    if (!has_decltype(f.ret)) return resolve_type(f.ret, f.span);
    // `auto f(T a) -> decltype(a + 1)`: the parameters are visible
    Ctx saved = cx_;
    struct Restore {
        Ctx& ref;
        Ctx& saved;
        ~Restore() { ref = std::move(saved); }
    } restore{cx_, saved};
    cx_.scopes.emplace_back();
    for (const auto& p : params) {
        if (!p.name) continue;
        if (p.ty.is(TypeKind::Ref))
            declare_local(*p.name, p.ty.elem(), p.ty.konst, LocalMode::Deref, p.span, true, p.ty.rvalue);
        else
            declare_local(*p.name, p.ty, p.konst, p.ty.is_class() ? LocalMode::Deref : LocalMode::Direct,
                          p.span);
    }
    return resolve_type(f.ret, f.span);
}

Type Sema::resolve_type(const ast::AType& t, Span span) {
    check_stack(span);
    switch (t.kind) {
        case ast::AType::Void: return Type::void_();
        case ast::AType::PrimT: return Type::of(t.prim);
        case ast::AType::Enum: {
            auto it = enum_ids_.find(t.name);
            if (it == enum_ids_.end()) fail("unknown enum `" + t.name + "`", span);
            Type e = Type::of(enums_[it->second - 1].underlying);
            e.enm = it->second;
            return e;
        }
        case ast::AType::Ostream: return Type::ostream();
        case ast::AType::Auto: fail("`auto` is not allowed here", span);
        case ast::AType::Decltype: return decltype_type(t, span);
        case ast::AType::Splice: {  // C++26 `typename [: r :]`
            const Refl& r = refl_of(const_num(*t.len_expr), span);
            if (r.kind != Refl::TypeK && r.kind != Refl::BaseK)
                fail("`typename [: r :]` needs a reflection of a type, not of `" + refl_display(r) + "`",
                     span);
            Type ty = r.ty;
            if (t.konst) ty.konst = true;
            return ty;
        }
        case ast::AType::TypeOp: return type_op(t, span);
        case ast::AType::Class: {
            auto it = class_ids_.find(t.name);
            if (it == class_ids_.end()) fail("unknown class `" + t.name + "`", span);
            const Class& c = classes_[it->second];
            // private nested class used from outside?
            if (c.outer && c.member_access != Access::Public && cx_.fid) {
                check_access(*c.outer, c.member_access, t.name.substr(t.name.rfind("::") + 2), span);
            }
            return Type::class_(it->second);
        }
        case ast::AType::Nested: {
            Type outer = resolve_type(*t.inner, span);
            if (!outer.is_class())
                fail("`" + type_name(outer) + "` has no member type `" + t.name + "`", span);
            ClassId o = outer.cls;
            auto it = class_ids_.find(classes_[o].key + "::" + t.name);
            if (it == class_ids_.end()) return member_type(o, t.name, span);
            return Type::class_(it->second);
        }
        case ast::AType::TemplateId: {
            if (t.ctad) {  // `X x(args);`: deduced before (see `deduce_class`)
                if (auto it = ctad_types_.find(&t); it != ctad_types_.end()) return it->second;
                fail("class template `" + t.name + "` needs template arguments here, e.g. `" + t.name +
                         "<int>`",
                     span);
            }
            return Type::class_(instantiate_class(t.name, t.targs, span));
        }
        case ast::AType::Resolved: return *t.resolved;
        case ast::AType::TParam: fail("template parameter `" + t.name + "` outside of an instantiation", span);
        case ast::AType::Ptr: {
            Type it = resolve_type(*t.inner, span);
            if (it.is(TypeKind::Ref)) fail("pointers to references do not exist", span);
            if (it.is(TypeKind::Func)) return Type::ptr(it, false);  // `int (*)(int)`
            return Type::ptr(it, t.konst);
        }
        case ast::AType::Ref: {
            Type it = resolve_type(*t.inner, span);
            // reference collapsing (`T&&` with `T = int&` in a template): `int&`
            if (it.is(TypeKind::Ref)) return t.rvalue ? it : Type::ref(it.elem(), it.konst);
            if (it.is_void() || it.is(TypeKind::Func)) fail("invalid reference type", span);
            return t.rvalue ? Type::rref(it, t.konst) : Type::ref(it, t.konst);
        }
        case ast::AType::MemberPtr: {  // `int S::*`, `int (S::*)(int) const`
            Type c = resolve_type(t.targs.at(0).type, span);
            if (!c.is_class())
                fail("`" + type_name(c) + "` is not a class: it has no members to point to", span);
            Type m = resolve_type(*t.inner, span);
            if (m.is(TypeKind::Ref) || m.is_void())
                fail("`" + type_name(m) + "` cannot be the type of a member", span);
            return Type::member(c.cls, std::move(m), t.konst);
        }
        case ast::AType::Func: {
            Type ret = resolve_type(*t.inner, span);
            std::vector<Type> ps;
            for (const auto& a : t.targs) {
                if (!a.is_type) fail("parameter type expected", span);
                if (a.pack_expand) fail("`...` in a function type outside of a template", span);
                Type p = resolve_type(a.type, span);
                if (p.is_void()) fail("a parameter cannot have the type `void`", span);
                ps.push_back(std::move(p));
            }
            if (ret.is(TypeKind::Array) || ret.is(TypeKind::Func)) fail("invalid return type", span);
            return Type::func(std::move(ret), std::move(ps));
        }
        case ast::AType::Array: {
            Type it = resolve_type(*t.inner, span);
            if (!it.is_scalar() && !it.is_class()) fail("arrays are only allowed of numbers, pointers and objects", span);
            uint64_t len = t.len.value_or(0);
            if (t.len_expr) {
                int64_t n = const_value(*t.len_expr);
                if (n <= 0) fail("array length must be positive (is " + std::to_string(n) + ")", span);
                len = static_cast<uint64_t>(n);
            }
            // as in C: no object larger than PTRDIFF_MAX bytes (`sizeof` would overflow)
            uint64_t bytes = 0;
            if (__builtin_mul_overflow(len, std::max<uint64_t>(size_align(it).first, 1), &bytes) ||
                bytes > static_cast<uint64_t>(INT64_MAX)) {
                fail("the array is too large (" + std::to_string(len) + " elements of `" + type_name(it) +
                         "`)",
                     span);
            }
            return Type::array(it, len);
        }
    }
    fail("unknown type", span);
}

/// Function types only serve as template arguments; objects cannot have them.
Type Sema::object_type(Type t, Span span) const {
    if (t.is(TypeKind::Func)) {
        fail("`" + type_name(t) + "` is a function type; it can only be used as a template argument", span);
    }
    return t;
}

/// `enum E : T { A, B = v };`: the enumerators are constants of type `E`. Without a fixed
/// underlying type, it is `int`, or a larger type that holds all values (as with g++).
void Sema::declare_enum(const ast::EnumDecl& d) {
    bool fixed = d.scoped || d.underlying;
    Prim u = d.underlying ? resolve_type(*d.underlying, d.span).prim : Prim::Int;
    auto id = static_cast<uint32_t>(enums_.size() + 1);
    enums_.push_back(EnumInfo{d.name.empty() ? "(anonymous enum)" : d.name, u, d.scoped, fixed, d.span, {}});
    if (!d.name.empty()) enum_ids_[d.name] = id;
    std::string saved = enum_scope_;
    enum_scope_ = d.scoped ? d.name : d.scope;
    struct Restore {
        std::string& s;
        std::string v;
        ~Restore() { s = v; }
    } restore{enum_scope_, saved};
    std::vector<std::string> keys;
    int64_t next = 0;
    bool all_int = true, all_uint = true;
    for (const auto& [n, v] : d.items) {
        int64_t value = v ? const_value(*v) : next;
        next = value + 1;
        all_int = all_int && value >= INT32_MIN && value <= INT32_MAX;
        all_uint = all_uint && value >= 0 && value <= static_cast<int64_t>(UINT32_MAX);
        if (fixed) {
            int bits = prim_bits(u);
            bool ok = is_unsigned(u) ? value >= 0 && (bits >= 64 || value < (int64_t(1) << bits))
                                     : bits >= 64 || (value >= -(int64_t(1) << (bits - 1)) &&
                                                      value < (int64_t(1) << (bits - 1)));
            if (!ok) fail("the value of `" + n + "` does not fit into `" + prim_name(u) + "`", d.span);
        }
        Type t = Type::of(u);
        t.enm = id;
        std::vector<std::string> names;
        if (!d.scoped) names.push_back(d.scope.empty() ? n : d.scope + "::" + n);
        if (!d.name.empty()) names.push_back(d.name + "::" + n);
        for (const auto& k : names) {
            if (enum_consts_.count(k) || globals_.count(k))
                fail("`" + n + "` is declared more than once", d.span);
            enum_consts_[k] = EnumConst{t, value};
            keys.push_back(k);
        }
        if (!names.empty()) enums_[id - 1].items.emplace_back(n, names.back());
    }
    if (!fixed && !all_int) {
        u = all_uint ? Prim::UInt : Prim::Long;
        enums_[id - 1].underlying = u;
        for (const auto& k : keys) enum_consts_[k].ty.prim = u;
    }
}

const Sema::EnumConst* Sema::find_enum_const(const std::string& n) const {
    auto get = [&](const std::string& k) -> const EnumConst* {
        auto it = enum_consts_.find(k);
        return it == enum_consts_.end() ? nullptr : &it->second;
    };
    if (const EnumConst* c = get(n)) return c;  // fully qualified
    if (!enum_scope_.empty())
        if (const EnumConst* c = get(enum_scope_ + "::" + n)) return c;
    // members of the class (and its bases and enclosing classes); in a lambda those of the method's class
    std::optional<ClassId> cls = cx_.cls;
    if (cls && *cls < classes_.size() && classes_[*cls].is_closure) cls = classes_[*cls].lambda_scope;
    for (auto o = cls; o; o = classes_[*o].outer) {
        for (ClassId c : self_and_bases(*o))
            if (const EnumConst* e = get(classes_[c].key + "::" + n)) return e;
    }
    return get(find_in_ns(n, [&](const std::string& q) { return enum_consts_.count(q) > 0; }));
}

std::string Sema::type_name(const Type& t) const {
    switch (t.kind) {
        case TypeKind::Void: return "void";
        case TypeKind::Prim: return t.enm ? enums_[t.enm - 1].name : prim_name(t.prim);
        case TypeKind::Class: return classes_[t.cls].name;
        case TypeKind::Ptr:
            if (t.inner->is(TypeKind::Func)) {  // `int (*)(int)`
                std::string s = type_name(*t.inner->inner) + " (*)(";
                for (size_t i = 0; i < t.inner->params->size(); ++i)
                    s += (i ? ", " : "") + type_name((*t.inner->params)[i]);
                return s + ")";
            }
            return (t.konst ? "const " : "") + type_name(*t.inner) + "*";
        case TypeKind::Ref: return (t.konst ? "const " : "") + type_name(*t.inner) + (t.rvalue ? "&&" : "&");
        case TypeKind::Array: return type_name(*t.inner) + "[" + std::to_string(t.len) + "]";
        case TypeKind::Ostream: return "std::ostream";
        case TypeKind::NullPtr: return "std::nullptr_t";
        case TypeKind::Member: {  // `int S::*`, `int (S::*)(int) const`
            const std::string& c = classes_[t.cls].name;
            if (!t.inner->is(TypeKind::Func))
                return (t.konst ? "const " : "") + type_name(*t.inner) + " " + c + "::*";
            std::string s = type_name(*t.inner->inner) + " (" + c + "::*)(";
            for (size_t i = 0; i < t.inner->params->size(); ++i)
                s += (i ? ", " : "") + type_name((*t.inner->params)[i]);
            return s + ")" + (t.konst ? " const" : "");
        }
        case TypeKind::Func: {
            std::string s = type_name(*t.inner) + "(";
            for (size_t i = 0; i < t.params->size(); ++i) s += (i ? ", " : "") + type_name((*t.params)[i]);
            return s + ")";
        }
    }
    return "?";
}

void Sema::require_complete(const Type& t, Span span) const {
    if (t.is_class() && !classes_[t.cls].defined) {
        fail("class `" + classes_[t.cls].name + "` is still incomplete at this point", span);
    }
}

std::vector<std::pair<std::string, ClassId>> Sema::direct_bases(ClassId c) const {
    std::vector<std::pair<std::string, ClassId>> out;
    const Class& k = classes_[c];
    if (k.decl_bases.empty()) {
        if (k.base) out.emplace_back("_base", *k.base);
        return out;
    }
    for (ClassId b : k.decl_bases) {
        if (k.base == b) {
            out.emplace_back("_base", b);
            continue;
        }
        auto it = std::ranges::find(k.more_bases, b);
        out.emplace_back("_base" + std::to_string(it - k.more_bases.begin() + 1), b);
    }
    return out;
}

void Sema::vtable_groups(ClassId c, const std::string& prefix,
                         std::vector<std::pair<std::string, ClassId>>& out) const {
    for (const auto& [seg, b] : direct_bases(c)) {
        std::string p = prefix.empty() ? seg : prefix + "." + seg;
        if (seg != "_base" && classes_[b].polymorphic) out.emplace_back(p, b);
        vtable_groups(b, p, out);
    }
}

void Sema::all_base_paths(ClassId d, ClassId b, const std::string& prefix,
                          std::vector<std::string>& out) const {
    if (d == b) {
        out.push_back(prefix);
        return;
    }
    for (const auto& [seg, k] : direct_bases(d))
        all_base_paths(k, b, prefix.empty() ? seg : prefix + "." + seg, out);
}

std::optional<std::string> Sema::base_path(ClassId d, ClassId b, bool* ambiguous) const {
    // single inheritance (the common case): along the first bases
    if (classes_[d].more_bases.empty()) {
        std::string path;
        ClassId c = d;
        for (;;) {
            if (c == b) {
                if (!path.empty()) path.pop_back();  // last dot
                return path;
            }
            if (!classes_[c].base) break;
            c = *classes_[c].base;
            path += "_base.";
            if (!classes_[c].more_bases.empty()) {
                // further bases deeper down: search all paths
                std::vector<std::string> all;
                all_base_paths(d, b, "", all);
                if (all.size() == 1) return all[0];
                if (ambiguous) *ambiguous = all.size() > 1;
                return std::nullopt;
            }
        }
        return std::nullopt;
    }
    std::vector<std::string> all;
    all_base_paths(d, b, "", all);
    if (all.size() == 1) return all[0];
    if (ambiguous) *ambiguous = all.size() > 1;
    return std::nullopt;
}

std::string Sema::base_path_or_fail(ClassId d, ClassId b, Span span) const {
    bool amb = false;
    auto p = base_path(d, b, &amb);
    if (!p) {
        if (amb)
            fail("`" + classes_[b].name + "` is an ambiguous base of `" + classes_[d].name +
                     "` (it occurs more than once)",
                 span);
        fail("`" + classes_[d].name + "` is not derived from `" + classes_[b].name + "`", span);
    }
    return *p;
}

std::vector<Param> Sema::resolve_params(const std::vector<ast::ParamDecl>& params) {
    std::vector<Param> out;
    for (const auto& p : params) {
        Param q;
        q.ty = object_type(resolve_type(p.ty, p.span), p.span);
        if (q.ty.is_void()) fail("parameter of type `void`", p.span);
        if (p.name) {
            for (const auto& o : out)
                if (o.name == p.name) fail("parameter `" + *p.name + "` is duplicated", p.span);
        }
        q.name = p.name;
        q.konst = p.konst;
        q.def = p.def.get();
        q.span = p.span;
        out.push_back(std::move(q));
    }
    return out;
}

FnId Sema::add_func(Func f) {
    if (funcs_.size() >= kMaxFunctions) {
        fail("too many functions (more than " + std::to_string(kMaxFunctions) +
                 ", with the template instances; endless instantiation?)",
             f.span);
    }
    funcs_.push_back(std::move(f));
    return funcs_.size() - 1;
}

// ----- Declarations ------------------------------------------------------------

void Sema::declare_item(const ast::Item& item) {
    cx_.tu = tu_of(item.span);  // names private to the item's source file are visible
    if (item.is_template) return declare_template_item(item);
    // member template of a template instance, defined outside (copy with the class parameters substituted)
    if (!item.member_tparams.empty()) {
        return attach_member_template_def(class_ids_.at(item.class_name), item, item.member_tparams);
    }
    // method of an explicit specialization, defined outside: `void K<int>::f() {...}`
    if ((item.kind == ast::IK::OutOfLine || item.kind == ast::IK::StaticFieldDef) &&
        class_templates_.count(item.class_name)) {
        ClassId id = instantiate_class(item.class_name, item.class_targs, item.span);
        if (!classes_[id].explicit_spec) {
            fail("`" + classes_[id].name + "` is not an explicit specialization – the definition needs `template <...>`",
                 item.span);
        }
        apply_member_spec(item, id);
        return;
    }
    switch (item.kind) {
        case ast::IK::Class: declare_class(item.cls); return;
        case ast::IK::Enum: declare_enum(*item.enm); return;
        case ast::IK::Concept: {
            if (concepts_.count(item.name))
                fail("concept `" + item.name + "` is defined more than once", item.span);
            concepts_[item.name] =
                ConceptInfo{&item.tparams, item.constraint.get(), ns_of(item.name), item.span};
            return;
        }
        case ast::IK::VarTemplate: declare_template_item(item); return;
        case ast::IK::Guide: guides_[item.name].push_back(&item); return;
        case ast::IK::StaticAssert:
            static_asserts_.push_back(
                {item.constraint.get(), &item.name, item.class_name, std::nullopt, item.span});
            return;
        case ast::IK::Function: declare_free(item.func); return;
        case ast::IK::OutOfLine: attach_out_of_line(item); return;
        case ast::IK::StaticFieldDef: {
            ClassId cid = class_ids_.at(item.class_name);
            Type t = resolve_type(item.ty, item.span);
            StaticInfo* st = nullptr;
            for (auto& s : classes_[cid].statics)
                if (s.name == item.name) st = &s;
            if (!st) fail("`" + item.class_name + "` has no static field `" + item.name + "`", item.span);
            if (st->defined) fail("`" + item.class_name + "::" + item.name + "` is defined more than once", item.span);
            if (!(st->ty == t)) {
                fail("type of `" + item.class_name + "::" + item.name + "` does not match the declaration", item.span);
            }
            st->defined = true;
            st->init = item.init.kind == ast::Init::None ? nullptr : &item.init;
            st->order = definitions_++;
            return;
        }
        case ast::IK::Globals:
            for (const auto& d : item.globals) {
                enter_ns(ns_of(d.name), d.span);  // `int table[size];` sees the names of its namespace
                Type ty = object_type(resolve_type(d.ty, d.span), d.span);
                // `extern int x;`: only a declaration; the definition follows (names in function bodies
                // are resolved after all declarations)
                if (d.is_extern) continue;
                // `Command table[] = {{…}, {…}};`: the length from the initializer list
                if (ty.is(TypeKind::Array) && ty.len == 0) {
                    const ast::Expr* str = d.init.kind == ast::Init::Assign ? d.init.expr.get() : nullptr;
                    if (str && str->kind == ast::EK::Str &&
                        ty.elem().is_char_like()) {  // `char s[] = "abc";`
                        ty = Type::array(ty.elem(), str->s1.size() + 1);
                    } else {
                        if (d.init.kind != ast::Init::Brace || d.init.list.empty())
                            fail("array without a length needs an initializer list", d.span);
                        ty = Type::array(ty.elem(), d.init.list.size());
                    }
                }
                const bool object_array = ty.is(TypeKind::Array) && ty.elem().is_class();
                if (d.is_thread_local && (ty.is_class() || object_array))
                    fail(
                        "`thread_local` is only supported for numbers, pointers and arrays of numbers, not "
                        "for `" +
                            type_name(ty) + "`",
                        d.span);
                if (ty.is_class() || object_array) {
                    // global object (or array of objects): constructed at the start of `main`,
                    // destroyed at its end
                    const Type& ct = object_array ? ty.elem() : ty;
                    require_complete(ct, d.span);
                    require_concrete(ct.cls, d.span);
                } else if (!(ty.is_scalar() || (ty.is(TypeKind::Array) && ty.elem().is_scalar()))) {
                    fail("global variables are only allowed for numbers, pointers, objects and arrays",
                         d.span);
                }
                if (globals_.count(d.name)) fail("`" + d.name + "` is defined more than once", d.span);
                globals_[d.name] = GlobalVar{
                    mangled_data(d.name, std::nullopt, d.span), ty, d.konst, &d.init, d.span, definitions_++};
                // as in C++, every object is constructed, even an unused one, but not those of the library
                auto file = static_cast<size_t>(d.span.file);
                globals_[d.name].used = !(file < library_files.size() && library_files[file]);
                globals_[d.name].vol = d.ty.vol;
                globals_[d.name].tls = d.is_thread_local;
                globals_[d.name].align = explicit_align(d.aligns, size_align(ty).second, d.span);
                global_order_.push_back(d.name);
            }
            return;
    }
}

FnId Sema::declare_free(const ast::FuncDecl& f) {
    std::string name = f.name.display();
    std::vector<Param> params = resolve_params(f.params);
    int ar = auto_return(f.ret);
    bool auto_ret = ar != 0;
    Type ret = auto_ret ? Type::void_() : object_type(ret_type(f, params), f.span);
    if (ret.is(TypeKind::Array)) fail("functions cannot return arrays", f.span);
    // `static` (internal linkage) changes nothing in a program of one translation unit
    if (f.name.is_operator) {
        const std::string& op = f.name.name;
        bool ok = op.starts_with("\"\"")     ? params.size() == 1 || params.size() == 2  // literal
                  : (op == "!" || op == "~") ? params.size() == 1
                  : (op == "-" || op == "+" || op == "*") ? (params.size() == 1 || params.size() == 2)
                  : (op == "=" || op == "[]")             ? false
                  : (op == "++" || op == "--")  // `operator++(T&)` / `operator++(T&, int)`
                      ? params.size() == 1 || (params.size() == 2 && params[1].ty.is_prim(Prim::Int))
                      : params.size() == 2;
        if (!ok) fail("`operator" + op + "` has the wrong number of parameters as a free function", f.span);
        bool has_class = std::ranges::any_of(params, [](const Param& p) {
            return p.ty.unref().is_class() || p.ty.unref().is(TypeKind::Ostream) || p.ty.unref().is_enum();
        });
        if (!has_class && !op.starts_with("\"\""))
            fail("an overloaded operator needs a class or enum parameter", f.span);
    }
    if (name == "main") {
        Type argv = Type::ptr(Type::ptr(Type::of(Prim::Char), false), false);
        bool ok_params = params.empty() ||
                         (params.size() == 2 && params[0].ty == Type::of(Prim::Int) && params[1].ty == argv);
        if (!(ret == Type::of(Prim::Int)) || !ok_params) {
            fail("`main` must be `int main()` or `int main(int, char**)`", f.span);
        }
    }
    std::vector<Type> types;
    for (const auto& p : params) types.push_back(p.ty);
    auto& entry = free_fns_[name];
    entry.erase(std::remove_if(entry.begin(), entry.end(), [&](FnId id) { return funcs_[id].builtin; }),
                entry.end());
    for (FnId existing : entry) {
        Func& e = funcs_[existing];
        if (e.param_types() != types) continue;
        e.extern_c = e.extern_c || f.extern_c;
        if (!(e.ret == ret)) fail("`" + name + "` was declared with a different return type", f.span);
        if (f.body) {
            if (e.body) fail("`" + name + "` is defined more than once", f.span);
            e.body = Body{nullptr, f.body.get()};
            if (!f.contracts.empty()) e.contracts = &f.contracts;
            // The definition's parameter names are the ones the body uses.
            for (size_t i = 0; i < params.size(); ++i) {
                e.params[i].name = params[i].name;
                e.params[i].konst = params[i].konst;
                e.params[i].span = params[i].span;
            }
            e.span = f.span;
        }
        bool new_defaults = std::ranges::any_of(params, [](const Param& p) { return p.def; });
        if (new_defaults) {
            bool old_defaults = std::ranges::any_of(e.params, [](const Param& p) { return p.def; });
            if (old_defaults) fail("default arguments may only be given once", f.span);
            for (size_t i = 0; i < params.size(); ++i) e.params[i].def = params[i].def;
        }
        return existing;
    }
    if (name == "main" && !entry.empty()) fail("`main` cannot be overloaded", f.span);
    Func func;
    func.name = name;
    func.kind = FnKind::Free;
    func.span = f.span;
    func.params = std::move(params);
    func.ret = ret;
    func.auto_ret = auto_ret;
    func.auto_ref = static_cast<uint8_t>(ar > 1 ? ar - 1 : 0);
    func.ns = f.ns;
    func.extern_c = f.extern_c;
    func.is_deleted = f.is_deleted;
    func.delete_reason = f.delete_reason;
    if (f.body) func.body = Body{nullptr, f.body.get()};
    if (!f.contracts.empty()) func.contracts = &f.contracts;
    FnId id = add_func(std::move(func));
    free_fns_[name].push_back(id);
    if (declarations_done_) name_late_free(id);  // e.g. `friend` in a late template instance
    return id;
}

ClassId Sema::register_nested(ClassId outer, const ast::ClassDecl& decl, Access access) {
    auto it = class_ids_.find(decl.name);
    if (it != class_ids_.end()) return it->second;  // already forward-declared
    const std::string simple = decl.name.substr(decl.name.rfind("::") + 2);
    Class c;
    c.name = classes_[outer].name + "::" + simple;
    c.key = decl.name;
    c.outer = outer;
    c.ns = classes_[outer].ns;
    c.member_access = access;
    c.span = decl.span;
    ClassId id = classes_.size();
    classes_.push_back(std::move(c));
    classes_[id].c_name = mangled_class(id);
    class_ids_[decl.name] = id;
    return id;
}

bool Sema::is_nested_in(std::optional<ClassId> inner, ClassId outer) const {
    for (auto c = inner; c; c = classes_[*c].outer)
        if (*c == outer) return true;
    return false;
}

uint64_t Sema::explicit_align(const std::vector<ref_count_ptr<const ast::Expr>>& aligns, uint64_t natural,
                              Span span) {
    uint64_t a = 0;
    for (const auto& e : aligns) {
        int64_t v = const_value(*e);
        if (v == 0) continue;  // `alignas(0)` is ignored
        if (v < 0 || (v & (v - 1)) != 0)
            fail("requested alignment `" + std::to_string(v) + "` is not a power of 2", e->span);
        a = std::max(a, static_cast<uint64_t>(v));
    }
    (void)span;
    return a > natural ? a : 0;
}

void Sema::declare_class(const ast::ClassDecl& decl) {
    ClassId id = class_ids_.at(decl.name);
    if (decl.forward) return;
    if (decl.is_local) {  // `_ZZ4mainE1P`: local to the function, which is declared already
        for (FnId f = 0; f < funcs_.size(); ++f)
            if (funcs_[f].span == decl.local_fn ||
                (funcs_[f].def_span && *funcs_[f].def_span == decl.local_fn)) {
                classes_[id].lambda_fn = f;
                break;
            }
        classes_[id].local = true;  // named once that function is (`finish_declarations`)
    }
    // An instantiation may be triggered in the middle of a function; the
    // declaration of the class does not belong to that function's context, though.
    struct CtxGuard {
        Ctx& ref;
        Ctx saved;
        ~CtxGuard() { ref = std::move(saved); }
    } guard{cx_, std::move(cx_)};
    cx_ = Ctx{};
    enter_ns(classes_[id].ns, classes_[id].span);
    if (classes_[id].defined) fail("class `" + decl.name + "` is defined more than once", decl.span);
    for (const ast::BaseSpec& b : decl.bases) {
        if (b.access != Access::Public) {
            fail("only `public` inheritance is supported (`class B : public A`)", b.span);
        }
        Type bt = resolve_type(b.type, b.span);
        if (!bt.is_class()) fail("`" + type_name(bt) + "` is not a class and cannot be a base class", b.span);
        ClassId bid = bt.cls;
        if (bid == id || !classes_[bid].defined) {
            fail("base class `" + classes_[bid].name + "` is incomplete at this point", b.span);
        }
        if (classes_[bid].is_final) {
            fail("`" + classes_[bid].name + "` is `final` and cannot be a base class", b.span);
        }
        if (classes_[bid].is_union) fail("a union cannot be a base class", b.span);
        if (std::ranges::contains(classes_[id].decl_bases, bid))
            fail("`" + classes_[bid].name + "` is a direct base class more than once", b.span);
        classes_[id].decl_bases.push_back(bid);
    }
    if (!classes_[id].decl_bases.empty()) {
        // the first polymorphic base is at the start of the object (its vtable pointer is the
        // class's own, as in g++); the others follow in declaration order
        Class& k = classes_[id];
        auto prim = std::ranges::find_if(k.decl_bases, [&](ClassId b) { return classes_[b].polymorphic; });
        k.base = prim != k.decl_bases.end() ? *prim : k.decl_bases[0];
        for (ClassId b : k.decl_bases)
            if (b != *k.base) k.more_bases.push_back(b);
    }
    classes_[id].span = decl.span;
    classes_[id].is_final = decl.is_final;
    classes_[id].is_union = decl.is_union;
    // Enums and nested classes first: fields and methods of the outer class may use them.
    for (const auto& m : decl.members)
        if (m.kind == ast::MK::Enum) declare_enum(*m.enm);
    for (const auto& m : decl.members)
        if (m.kind == ast::MK::Nested) register_nested(id, *m.nested, m.access);
    for (const auto& m : decl.members)
        if (m.kind == ast::MK::Nested && !m.nested->forward) declare_class(*m.nested);
    for (const auto& m : decl.members) {
        if (!m.tparams.empty()) {
            MemberTemplate mt;
            mt.is_ctor = m.kind == ast::MK::Ctor;
            mt.name = mt.is_ctor ? short_name(id) : m.func.name.display();
            mt.access = m.access;
            mt.func = mt.is_ctor ? nullptr : &m.func;
            mt.ctor = mt.is_ctor ? &m.ctor : nullptr;
            mt.params = &m.tparams;
            if (!mt.is_ctor && m.func.is_static && m.func.is_const) fail("static methods cannot be `const`", m.span);
            if (mt.is_ctor) classes_[id].has_user_ctor = true;  // suppresses the implicit default constructor
            classes_[id].member_templates.push_back(std::move(mt));
            continue;
        }
        switch (m.kind) {
            case ast::MK::Nested: break;  // already declared above
            case ast::MK::Enum: break;    // already declared above
            case ast::MK::StaticAssert:
                static_asserts_.push_back({m.cond.get(), &m.name, classes_[id].ns, id, m.span});
                break;
            case ast::MK::Field:
                declare_field(id, m.decl, m.is_static, m.access);
                if (m.union_group) union_field(id, m.union_group, m.span);
                break;
            case ast::MK::Method: {
                FnId fid = declare_method(id, m.func, m.access);
                classes_[id].methods.push_back(fid);
                break;
            }
            case ast::MK::Ctor: declare_ctor(id, m.ctor, m.access); break;
            case ast::MK::Dtor: {
                if (classes_[id].dtor) fail("more than one destructor", m.dtor.span);
                Func f;
                f.name = "~" + short_name(id);
                f.kind = FnKind::Dtor;
                f.cls = id;
                f.self_class = id;
                f.span = m.dtor.span;
                f.is_virtual = m.dtor.is_virtual;
                f.access = m.access;
                if (m.dtor.is_default) f.implicit = Implicit::Dtor;
                else if (m.dtor.body) f.body = Body{nullptr, m.dtor.body.get()};
                classes_[id].dtor = add_func(std::move(f));
                break;
            }
            case ast::MK::FriendFunction:
                classes_[id].friends.push_back(m.func.name.display());
                declare_free(m.func);
                break;
            case ast::MK::FriendClass: classes_[id].friend_classes.push_back(m.name); break;
            case ast::MK::Using: break;  // below: the class's own constructors hide inherited ones
        }
    }
    for (const auto& m : decl.members)
        if (m.kind == ast::MK::Using) using_member(id, m);
    add_implicit_members(id);
    build_vtable(id);
    classes_[id].align = explicit_align(decl.aligns, size_align(Type::class_(id)).second, decl.span);
    compute_traits(id);
    classes_[id].defined = true;
    class_order_.push_back(id);
}

/// The field just declared belongs to an anonymous union. It is never constructed, copied or
/// destroyed automatically: a constructor may initialize it, otherwise the class manages it with
/// placement `new (&m) T(...)` and `m.~T()` (as `std::optional` does).
void Sema::union_field(ClassId id, int group, Span span) {
    FieldInfo& f = classes_[id].fields.back();
    Type t = f.ty;
    while (t.is(TypeKind::Array)) t = t.elem();
    if (f.is_ref || f.ty.is(TypeKind::Ostream) || (f.ty.is(TypeKind::Array) && t.is_class())) {
        fail("`" + f.name + "`: members of a union must be numbers, pointers, arrays of them or objects",
             span);
    }
    if (f.init) fail("members of a union cannot have a default initializer", span);
    f.union_group = group;
}

void Sema::declare_field(ClassId id, const ast::VarDecl& v, bool is_static, Access access) {
    Type ty = object_type(resolve_type(v.ty, v.span), v.span);
    bool is_ref = false;
    if (ty.is_void() || ty.is(TypeKind::Ostream)) fail("invalid field type", v.span);
    if (ty.is(TypeKind::Ref)) {
        // stored as a pointer in C; `std::ostream&` is a `FILE *` anyway
        if (is_static) fail("static reference fields are not supported", v.span);
        if (v.init.kind != ast::Init::None) {
            fail("reference fields must be initialized in the constructor or by an aggregate initializer",
                 v.span);
        }
        if (ty.elem().is(TypeKind::Ostream)) {
            ty = Type::ostream();
        } else {
            ty = Type::ptr(ty.elem(), ty.konst);
            is_ref = true;
        }
    }
    if (ty.is(TypeKind::Array) && ty.len == 0) fail("array field needs a length", v.span);
    Class& c = classes_[id];
    int same = 0;  // C++26: fields named `_` may be declared more than once
    for (const auto& f : c.fields)
        if (f.name == v.name && (v.name != "_" || is_static))
            fail("field `" + v.name + "` is declared more than once", v.span);
        else if (f.name == v.name)
            ++same;
    for (const auto& f : c.statics)
        if (f.name == v.name) fail("field `" + v.name + "` is declared more than once", v.span);
    const ast::Init* init = v.init.kind == ast::Init::None ? nullptr : &v.init;
    if (is_static) {
        // objects and arrays of objects too (`static Registry instance;`): constructed with the
        // global objects; their class may still be incomplete here (`static S instance;` in `S`)
        const Type& et = ty.is(TypeKind::Array) ? ty.elem() : ty;
        if (!ty.is_scalar() && !(ty.is(TypeKind::Array) && et.is_scalar()) && !et.is_class())
            fail("static fields are only allowed for numbers, pointers, objects and arrays of them", v.span);
        StaticInfo s;
        s.name = v.name;
        s.c_name = mangled_data(v.name, id, v.span);
        s.ty = ty;
        s.konst = v.konst;
        s.access = access;
        s.init = init;
        s.defined = init != nullptr;
        s.span = v.span;
        s.order = definitions_++;
        s.align = v.aligns.empty() ? 0 : explicit_align(v.aligns, size_align(ty).second, v.span);
        c.statics.push_back(std::move(s));
        return;
    }
    const Type& base_ty = ty.is(TypeKind::Array) ? ty.elem() : ty;
    if (base_ty == Type::class_(id)) fail("a class cannot contain itself as a field", v.span);
    require_complete(base_ty, v.span);
    FieldInfo f;
    f.name = v.name;
    f.c_name = same ? "_ph" + std::to_string(same) : c_safe(v.name);
    f.ty = ty;
    f.is_ref = is_ref;
    f.konst = v.konst || (v.ty.kind == ast::AType::Resolved && v.ty.konst);  // `T v;` with `T = const K`
    f.is_mutable = v.is_mutable;
    f.access = access;
    f.init = init;
    f.span = v.span;
    f.vol = v.ty.vol;
    f.align = explicit_align(v.aligns, size_align(ty).second, v.span);
    c.fields.push_back(std::move(f));
}

FnId Sema::declare_method(ClassId id, const ast::FuncDecl& f, Access access) {
    std::string name = f.name.display();
    std::vector<Param> params = resolve_params(f.params);
    int ar = auto_return(f.ret);
    bool auto_ret = ar != 0;
    Type ret = auto_ret ? Type::void_() : object_type(ret_type(f, params), f.span);
    if (ret.is(TypeKind::Array)) fail("methods cannot return arrays", f.span);
    if (f.is_static && (f.is_virtual || f.is_const)) {
        fail("static methods cannot be `virtual` or `const`", f.span);
    }
    if (f.name.is_operator) {
        const std::string& op = f.name.name;
        bool ok = op == "()" || op == "[]" ? !(op == "[]" && params.empty())  // `[]`: several since C++23
                  : (op == "!" || op == "~" || op == " bool" || op == " cast" || op == "->") ? params.empty()
                  : (op == "-" || op == "+" || op == "*") ? params.size() <= 1
                  : (op == "++" || op == "--")  // prefix `operator++()`, postfix `operator++(int)`
                      ? params.empty() || (params.size() == 1 && params[0].ty.is_prim(Prim::Int))
                      : params.size() == 1;
        if (!ok || f.is_static)
            fail("`operator" + op + "` has the wrong number of parameters as a method", f.span);
    }
    std::vector<Type> types;
    for (const auto& p : params) types.push_back(p.ty);
    for (FnId m : classes_[id].methods) {
        const Func& g = funcs_[m];
        if (g.name == name && g.param_types() == types && g.is_const == f.is_const) {
            fail("`" + name + "` is declared more than once", f.span);
        }
    }
    for (const auto& x : classes_[id].fields)
        if (x.name == name) fail("`" + name + "` is already a field", f.span);
    Func func;
    func.name = name;
    func.kind = FnKind::Method;
    func.cls = id;
    func.self_class = id;
    func.span = f.span;
    func.params = std::move(params);
    func.ret = ret;
    func.auto_ret = auto_ret;
    func.auto_ref = static_cast<uint8_t>(ar > 1 ? ar - 1 : 0);
    func.is_static = f.is_static;
    func.is_const = f.is_const;
    func.is_virtual = f.is_virtual;
    func.is_pure = f.is_pure;
    func.is_deleted = f.is_deleted;
    func.delete_reason = f.delete_reason;
    func.is_explicit = f.is_explicit;
    func.is_override = f.is_override;
    func.is_final = f.is_final;
    func.access = access;
    if (f.body) func.body = Body{nullptr, f.body.get()};
    if (!f.contracts.empty()) func.contracts = &f.contracts;
    return add_func(std::move(func));
}

void Sema::declare_ctor(ClassId id, const ast::CtorDecl& c, Access access) {
    std::vector<Param> params = resolve_params(c.params);
    std::vector<Type> types;
    for (const auto& p : params) types.push_back(p.ty);
    for (FnId f : classes_[id].ctors) {
        if (funcs_[f].param_types() == types) fail("constructor with these parameters is declared more than once", c.span);
    }
    bool is_copy = types.size() == 1 && types[0].is(TypeKind::Ref) && !types[0].rvalue &&
                   types[0].elem() == Type::class_(id);
    bool is_move = types.size() == 1 && types[0].is(TypeKind::Ref) && types[0].rvalue &&
                   types[0].elem() == Type::class_(id);
    if (types.size() == 1 && types[0] == Type::class_(id)) {
        fail("copy constructor must take a reference: `T(const T&)`", c.span);
    }
    bool is_default = std::ranges::all_of(params, [](const Param& p) { return p.def; });
    Func f;
    f.name = classes_[id].name;
    f.kind = FnKind::Ctor;
    f.cls = id;
    f.self_class = id;
    f.span = c.span;
    f.is_explicit = c.is_explicit;
    f.noexcept_spec = c.noexcept_spec;
    f.is_deleted = c.is_deleted;
    f.delete_reason = c.delete_reason;
    f.params = std::move(params);
    f.access = access;
    if (c.is_default) {
        if (types.empty()) f.implicit = Implicit::DefaultCtor;
        else if (is_copy) f.implicit = Implicit::CopyCtor;
        else if (is_move)
            f.implicit = Implicit::MoveCtor;
        else
            fail("`= default` only for default, copy and move constructors", c.span);
    } else if (c.body) {
        f.body = Body{&c.inits, c.body.get()};
        if (!c.contracts.empty()) f.contracts = &c.contracts;
    }
    FnId fid = add_func(std::move(f));
    Class& cls = classes_[id];
    cls.ctors.push_back(fid);
    cls.has_user_ctor = true;
    if (is_copy) cls.copy_ctor = fid;
    if (is_move) cls.move_ctor = fid;
    if (is_default) cls.default_ctor = fid;
}

/// The copy constructor (`assign` = false) or copy assignment of class `c` is deleted.
bool Sema::copy_deleted(ClassId c, bool assign) const {
    const Class& k = classes_[c];
    if (!assign) return k.copy_ctor && funcs_[*k.copy_ctor].is_deleted;
    for (FnId m : k.methods) {
        const Func& f = funcs_[m];
        if (f.name == "operator=" && f.params.size() == 1 && !f.params[0].ty.rvalue &&
            f.params[0].ty.unref() == Type::class_(c))
            return f.is_deleted;
    }
    return false;
}

void Sema::add_implicit_members(ClassId id) {
    // As in C++, an implicit copy member is deleted if the one of a base class or of a
    // field is deleted (e.g. `ostringstream` cannot be copied because `stringstream` cannot).
    auto parts_deleted = [&](bool assign) {
        const Class& c = classes_[id];
        for (const auto& [seg, b] : direct_bases(id))
            if (copy_deleted(b, assign)) return true;
        for (const FieldInfo& f : c.fields) {
            Type t = f.ty;
            while (t.is(TypeKind::Array)) t = t.elem();
            if (t.is_class() && copy_deleted(t.cls, assign)) return true;
            if (assign && f.is_ref) return true;  // a reference cannot be re-seated
            // a union member that cannot simply be copied bytewise: the class must copy it itself
            if (f.union_group && t.is_class() &&
                !(assign ? classes_[t.cls].trivial_assign : classes_[t.cls].trivial_copy))
                return true;
        }
        return false;
    };
    const std::string name = classes_[id].name;
    const Span span = classes_[id].span;
    Type self_ref = Type::ref(Type::class_(id), true);
    auto other = [&](const Type& ty) {
        Param p;
        p.name = "other";
        p.ty = ty;
        p.konst = true;
        p.span = span;
        return p;
    };
    auto base_func = [&](std::string n, FnKind k) {
        Func f;
        f.name = std::move(n);
        f.kind = k;
        f.cls = id;
        f.self_class = id;
        f.span = span;
        return f;
    };
    if (!classes_[id].has_user_ctor) {
        Func f = base_func(name, FnKind::Ctor);
        f.implicit = Implicit::DefaultCtor;
        // also deleted with a union member that has its own constructor: which member would it construct?
        // and with a base or member without a default constructor (as in C++)
        auto no_default = [&](ClassId k) {
            const auto& d = classes_[k].default_ctor;
            return !d || funcs_[*d].is_deleted;
        };
        f.is_deleted =
            std::ranges::any_of(
                classes_[id].fields,
                [&](const FieldInfo& x) {
                    Type t = x.ty;
                    while (t.is(TypeKind::Array)) t = t.elem();
                    return x.is_ref ||
                           (x.union_group && x.ty.is_class() && !classes_[x.ty.cls].trivial_default) ||
                           (!x.union_group && !x.init && t.is_class() && no_default(t.cls));
                }) ||
            std::ranges::any_of(direct_bases(id), [&](const auto& b) { return no_default(b.second); });
        FnId fid = add_func(std::move(f));
        classes_[id].ctors.push_back(fid);
        classes_[id].default_ctor = fid;
    }
    // What the class declares itself decides which members C++ generates.
    const bool user_copy = classes_[id].copy_ctor.has_value();
    const bool user_dtor = classes_[id].dtor.has_value();
    bool user_copy_assign = false;
    for (FnId m : classes_[id].methods) {
        const Func& f = funcs_[m];
        if (f.name != "operator=" || f.params.size() != 1 || f.params[0].ty.unref() != Type::class_(id))
            continue;
        if (f.params[0].ty.rvalue)
            classes_[id].move_assign = m;
        else
            user_copy_assign = true;
    }
    // a declared move constructor or move assignment deletes the implicit copy members
    const bool user_move = classes_[id].move_ctor || classes_[id].move_assign;
    if (!classes_[id].copy_ctor) {
        Func f = base_func(name, FnKind::Ctor);
        f.implicit = Implicit::CopyCtor;
        f.params = {other(self_ref)};
        f.is_deleted = parts_deleted(false) || user_move;
        f.lazy = true;  // only translated when an object is copied (see require_copyable)
        FnId fid = add_func(std::move(f));
        classes_[id].ctors.push_back(fid);
        classes_[id].copy_ctor = fid;
    }
    if (!classes_[id].dtor) {
        Func f = base_func("~" + short_name(id), FnKind::Dtor);
        f.implicit = Implicit::Dtor;
        classes_[id].dtor = add_func(std::move(f));
    }
    if (!user_copy_assign) {
        Func f = base_func("operator=", FnKind::Method);
        f.implicit = Implicit::Assign;
        f.params = {other(self_ref)};
        f.is_deleted = parts_deleted(true) || user_move;
        f.lazy = true;  // only translated when an object is assigned (see assign_class)
        f.ret = Type::ref(Type::class_(id), false);
        FnId fid = add_func(std::move(f));
        classes_[id].methods.push_back(fid);
        classes_[id].assign = fid;
    }
    // Implicit move members (member-wise moves), as in C++ only without declared copy members,
    // destructor or move members. They are only generated if a part can really be moved
    // (otherwise moving is copying) and every part can be moved or copied.
    const Class& c = classes_[id];
    if (user_copy || user_copy_assign || user_dtor || user_move) return;
    if (std::ranges::any_of(c.fields, [](const FieldInfo& f) { return f.union_group > 0 || f.is_ref; }))
        return;
    std::vector<ClassId> parts;
    for (const auto& [seg, b] : direct_bases(id)) parts.push_back(b);
    for (const FieldInfo& f : c.fields) {
        Type t = f.ty;
        while (t.is(TypeKind::Array)) t = t.elem();
        if (t.is_class()) parts.push_back(t.cls);
    }
    auto movable = [&](bool assign) {
        bool any = false;
        for (ClassId p : parts) {
            const auto& m = assign ? classes_[p].move_assign : classes_[p].move_ctor;
            if (m && !funcs_[*m].is_deleted)
                any = true;
            else if (copy_deleted(p, assign))
                return false;
        }
        return any;
    };
    Type self_rref = Type::rref(Type::class_(id), false);
    auto moved_from = [&] {
        Param p = other(self_rref);
        p.konst = false;
        return p;
    };
    if (movable(false)) {
        Func f = base_func(name, FnKind::Ctor);
        f.implicit = Implicit::MoveCtor;
        f.params = {moved_from()};
        FnId fid = add_func(std::move(f));
        classes_[id].ctors.push_back(fid);
        classes_[id].move_ctor = fid;
    }
    if (movable(true)) {
        Func f = base_func("operator=", FnKind::Method);
        f.implicit = Implicit::MoveAssign;
        f.params = {moved_from()};
        f.ret = Type::ref(Type::class_(id), false);
        FnId fid = add_func(std::move(f));
        classes_[id].methods.push_back(fid);
        classes_[id].move_assign = fid;
    }
}

namespace {
std::string slot_field_name(const std::vector<Slot>& vt, const std::string& base) {
    std::string name = base;
    int i = 2;
    auto taken = [&](const std::string& n) {
        return std::ranges::any_of(vt, [&](const Slot& s) { return s.field == n; });
    };
    while (taken(name)) name = base + "_" + std::to_string(i++);
    return name;
}
}  // namespace

void Sema::build_vtable(ClassId id) {
    std::vector<Slot> vt;
    if (classes_[id].base) vt = classes_[*classes_[id].base].vtable;
    std::vector<std::pair<std::string, ClassId>> groups;
    vtable_groups(id, "", groups);
    // a slot of a further base that `f` overrides (then `f` gets a slot of the class's own as well)
    auto in_groups = [&](const Func& f, std::vector<Type>& types) -> const Slot* {
        for (const auto& [p, g] : groups)
            for (const Slot& s : classes_[g].vtable)
                if (!s.is_dtor && s.name == f.name && s.params == types && s.is_const == f.is_const)
                    return &s;
        return nullptr;
    };
    for (FnId fid : std::vector<FnId>(classes_[id].methods)) {
        Func f = funcs_[fid];
        if (f.is_static || f.implicit) continue;
        std::vector<Type> types = f.param_types();
        std::optional<size_t> found;
        for (size_t i = 0; i < vt.size(); ++i) {
            if (!vt[i].is_dtor && vt[i].name == f.name && vt[i].params == types && vt[i].is_const == f.is_const) {
                found = i;
                break;
            }
        }
        // the slots of the further bases that `f` overrides as well
        for (const auto& [p, g] : groups)
            for (const Slot& s : classes_[g].vtable)
                if (!s.is_dtor && s.name == f.name && s.params == types && s.is_const == f.is_const) {
                    if (!(s.ret == f.ret))
                        fail("`" + f.name + "` overrides a virtual method with a different return type",
                             f.span);
                    if (s.is_final) fail("`" + f.name + "` overrides a `final` method", f.span);
                }
        const Slot* other = found ? nullptr : in_groups(f, types);
        if (other) {
            funcs_[fid].is_virtual = true;
            f.is_virtual = true;
        }
        if (found) {
            size_t i = *found;
            if (!(vt[i].ret == f.ret)) {
                fail("`" + f.name + "` overrides a virtual method with a different return type", f.span);
            }
            if (vt[i].is_final) fail("`" + f.name + "` overrides a `final` method", f.span);
            vt[i].is_final = f.is_final;
            vt[i].imp = f.is_pure ? std::nullopt : std::optional<FnId>(fid);
            Func& g = funcs_[fid];
            g.is_virtual = true;
            g.slot = i;
            g.self_class = vt[i].introducer;
        } else if (f.is_virtual) {
            std::string base = starts_with(f.name, "operator")
                                   ? "op_" + op_word(f.name.substr(8), f.params.empty())
                                   : c_safe(f.name);
            Slot s;
            s.name = f.name;
            s.params = types;
            s.is_const = f.is_const;
            s.ret = f.ret;
            s.introducer = id;
            s.is_final = f.is_final;
            if (!f.is_pure) s.imp = fid;
            s.field = slot_field_name(vt, base);
            vt.push_back(std::move(s));
            funcs_[fid].slot = vt.size() - 1;
        } else if (f.is_override) {
            fail("`" + f.name + "` is marked `override` but does not override a virtual method", f.span);
        } else if (f.is_final) {
            fail("`" + f.name + "` is marked `final` but is not virtual", f.span);
        }
    }
    FnId dtor = *classes_[id].dtor;
    auto dslot = std::ranges::find_if(vt, [](const Slot& s) { return s.is_dtor; });
    // a virtual destructor of a further base: the class's destructor is virtual as well
    if (dslot == vt.end() && std::ranges::any_of(groups, [&](const auto& g) {
            return std::ranges::any_of(classes_[g.second].vtable, [](const Slot& s) { return s.is_dtor; });
        }))
        funcs_[dtor].is_virtual = true;
    if (dslot != vt.end()) {
        dslot->imp = dtor;
        Func& d = funcs_[dtor];
        d.is_virtual = true;
        d.slot = static_cast<size_t>(dslot - vt.begin());
        d.self_class = dslot->introducer;
    } else if (funcs_[dtor].is_virtual) {
        Slot s;
        s.name = "~" + classes_[id].name;
        s.ret = Type::void_();
        s.introducer = id;
        s.imp = dtor;
        s.field = slot_field_name(vt, "_dtor");
        s.is_dtor = true;
        vt.push_back(std::move(s));
        funcs_[dtor].slot = vt.size() - 1;
    }
    bool polymorphic = !vt.empty();
    bool base_poly = classes_[id].base && classes_[*classes_[id].base].polymorphic;
    Class& c = classes_[id];
    c.is_abstract = std::ranges::any_of(vt, [](const Slot& s) { return !s.imp; });
    c.polymorphic = polymorphic;
    c.owns_vptr = polymorphic && !base_poly;
    c.vtable = std::move(vt);
    // the vtables of the further polymorphic bases, with the final overriders: along the path
    // to the base, the class nearest to the object that declares the method
    c.vgroups.clear();
    for (const auto& [path, g] : groups) {
        VGroup vg;
        vg.path = path;
        vg.cls = g;
        std::vector<std::pair<std::string, ClassId>> on_path{{"", id}};
        for (size_t i = 0; (i = path.find('.', i)) != std::string::npos; ++i) {
            std::string pre = path.substr(0, i);
            on_path.emplace_back(pre, class_at(id, pre));
        }
        for (const Slot& s : classes_[g].vtable) {
            VGroup::Entry e{s.imp, path};
            for (const auto& [pre, k] : on_path) {
                std::optional<FnId> hit;
                if (s.is_dtor) {
                    if (funcs_[*classes_[k].dtor].is_virtual) hit = *classes_[k].dtor;
                } else {
                    for (FnId m : classes_[k].methods) {
                        const Func& f = funcs_[m];
                        if (f.is_virtual && !f.is_static && f.name == s.name && f.param_types() == s.params &&
                            f.is_const == s.is_const)
                            hit = m;
                    }
                }
                if (hit) {
                    e.imp = funcs_[*hit].is_pure ? std::nullopt : hit;
                    e.at = pre;
                    break;
                }
            }
            vg.entries.push_back(std::move(e));
        }
        classes_[id].vgroups.push_back(std::move(vg));
    }
    if (std::ranges::any_of(classes_[id].vgroups, [](const VGroup& g) {
            return std::ranges::any_of(g.entries, [](const auto& e) { return !e.imp; });
        }))
        classes_[id].is_abstract = true;
}

void Sema::using_member(ClassId id, const ast::Member& m) {
    Type bt = resolve_type(m.using_base, m.span);
    if (!bt.is_class() || !is_derived(id, bt.cls) || bt.cls == id)
        fail("`using " + type_name(bt) + "::" + m.name + ";` needs a base class of `" + classes_[id].name +
                 "`",
             m.span);
    ClassId b = bt.cls;
    if (m.name == short_name(b)) {  // `using Base::Base;`: the constructors of the base
        inherit_ctors(id, b, m.access, m.span);
        return;
    }
    bool has = find_methods(b, m.name).has_value() || std::ranges::any_of(self_and_bases(b), [&](ClassId k) {
                   return std::ranges::any_of(classes_[k].member_templates, [&](const MemberTemplate& t) {
                       return !t.is_ctor && t.name == m.name;
                   });
               });
    if (!has) {
        ClassId owner;
        FieldInfo f;
        std::string path;
        if (find_field(b, m.name, owner, f, path, m.span))
            fail("`using` of the field `" + m.name + "` is not supported (only of methods)", m.span);
        fail("`" + classes_[b].name + "` has no member `" + m.name + "`", m.span);
    }
    classes_[id].using_members[m.name].push_back(b);
}

/// `using Base::Base;`: a constructor of the class for each one of the base (with default
/// arguments: one for each number of arguments), which passes its arguments on to the base.
void Sema::inherit_ctors(ClassId id, ClassId base, Access access, Span span) {
    bool had_user_ctor = classes_[id].has_user_ctor;
    for (FnId bc : std::vector<FnId>(classes_[base].ctors)) {
        const Func f = funcs_[bc];
        if (f.is_deleted || f.implicit) continue;
        bool copy_or_move = f.params.size() == 1 && f.params[0].ty.is(TypeKind::Ref) &&
                            f.params[0].ty.elem() == Type::class_(base);
        if (copy_or_move) continue;  // not inherited, as in C++
        size_t required = 0;
        while (required < f.params.size() && !f.params[required].def) ++required;
        for (size_t n = std::max<size_t>(required, 1); n <= f.params.size(); ++n) {
            ast::CtorDecl& d = inherited_ctors_.emplace_back();
            d.span = span;
            d.is_explicit = f.is_explicit;
            ast::MemInit mi;
            mi.name = short_name(base);
            mi.span = span;
            for (size_t i = 0; i < n; ++i) {
                ast::ParamDecl p;
                p.name = "__arg" + std::to_string(i);
                p.ty = ast::AType::simple(ast::AType::Resolved);
                p.ty.resolved = make_ref_count_ptr<const Type>(f.params[i].ty);
                p.konst = f.params[i].konst;
                p.span = span;
                d.params.push_back(std::move(p));
                auto a = make_arena_unique<ast::Expr>();
                a->kind = ast::EK::Name;
                a->span = span;
                a->s1 = "__arg" + std::to_string(i);
                if (f.params[i].ty.is(TypeKind::Ref) &&
                    f.params[i].ty.rvalue) {  // `T&&`: passed on as an rvalue
                    auto mv = make_arena_unique<ast::Expr>();
                    mv->kind = ast::EK::Call;
                    mv->span = span;
                    auto callee = make_arena_unique<ast::Expr>();
                    callee->kind = ast::EK::Name;
                    callee->span = span;
                    callee->s1 = "std::move";
                    mv->a = std::move(callee);
                    mv->args.push_back(std::move(a));
                    a = std::move(mv);
                }
                mi.args.push_back(std::move(a));
            }
            d.inits.push_back(std::move(mi));
            d.body = std::make_unique<ast::Block>();
            // a constructor of the class itself with the same parameters hides the inherited one
            std::vector<Type> types;
            for (size_t i = 0; i < n; ++i) types.push_back(f.params[i].ty);
            if (std::ranges::any_of(classes_[id].ctors,
                                    [&](FnId c) { return funcs_[c].param_types() == types; }))
                continue;
            declare_ctor(id, d, access == Access::Private ? f.access : f.access);
        }
    }
    classes_[id].has_user_ctor = had_user_ctor;  // the implicit default constructor stays
}

ClassId Sema::class_at(ClassId c, const std::string& path) const {
    size_t i = 0;
    while (i < path.size()) {
        size_t e = path.find('.', i);
        std::string seg = path.substr(i, e == std::string::npos ? std::string::npos : e - i);
        for (const auto& [s, b] : direct_bases(c))
            if (s == seg) c = b;
        if (e == std::string::npos) break;
        i = e + 1;
    }
    return c;
}

void Sema::compute_traits(ClassId id) {
    const Class& c = classes_[id];
    std::vector<ClassId> parts;
    for (const auto& [seg, b] : direct_bases(id)) parts.push_back(b);
    for (const auto& f : c.fields) {
        if (f.union_group) continue;  // never constructed, copied or destroyed automatically
        if (f.ty.is_class()) parts.push_back(f.ty.cls);
        if (f.ty.is(TypeKind::Array) && f.ty.elem().is_class()) parts.push_back(f.ty.elem().cls);
    }
    auto all = [&](bool Class::* flag) {
        return std::ranges::all_of(parts, [&](ClassId p) { return classes_[p].*flag; });
    };
    auto implicit = [&](std::optional<FnId> f, Implicit k) { return f && funcs_[*f].implicit == k; };
    bool dtor_virtual = c.dtor && funcs_[*c.dtor].is_virtual;
    bool no_field_inits = std::ranges::all_of(c.fields, [](const FieldInfo& f) { return !f.init; });
    bool all_public =
        std::ranges::all_of(c.fields, [](const FieldInfo& f) { return f.access == Access::Public; });
    bool trivial_dtor = implicit(c.dtor, Implicit::Dtor) && !dtor_virtual && all(&Class::trivial_dtor);
    bool trivial_copy = implicit(c.copy_ctor, Implicit::CopyCtor) && !c.polymorphic && all(&Class::trivial_copy);
    bool trivial_default = implicit(c.default_ctor, Implicit::DefaultCtor) && !c.polymorphic && no_field_inits &&
                           all(&Class::trivial_default);
    bool trivial_assign = c.assign.has_value() && !c.polymorphic && all(&Class::trivial_assign);
    bool aggregate =
        !c.has_user_ctor && !c.polymorphic && all_public &&
        (c.is_union || std::ranges::none_of(c.fields, [](const FieldInfo& f) { return f.union_group > 0; }));
    Class& m = classes_[id];
    m.trivial_dtor = trivial_dtor;
    m.trivial_copy = trivial_copy;
    m.trivial_default = trivial_default;
    m.trivial_assign = trivial_assign;
    m.aggregate = aggregate;
}

void Sema::attach_out_of_line(const ast::Item& item, bool replace) {
    const std::string& cname = item.class_name;
    ClassId id = class_ids_.at(cname);
    Span span = item.span;
    if (!classes_[id].defined) fail("class `" + cname + "` is not defined yet", span);
    auto copy_names = [](std::vector<Param>& to, const std::vector<Param>& from) {
        for (size_t i = 0; i < to.size() && i < from.size(); ++i) to[i].name = from[i].name;
    };
    switch (item.oo) {
        case ast::OOK::Method: {
            const ast::FuncDecl& f = item.func;
            if (f.is_static || f.is_virtual) fail("`static`/`virtual` belong only in the class definition", span);
            std::string name = f.name.display();
            std::vector<Param> params = resolve_params(f.params);
            for (const auto& p : params)
                if (p.def) fail("default arguments belong in the declaration inside the class", span);
            std::vector<Type> types;
            for (const auto& p : params) types.push_back(p.ty);
            Type ret = resolve_type(f.ret, span);
            std::optional<FnId> found;
            for (FnId m : classes_[id].methods) {
                const Func& g = funcs_[m];
                if (g.name == name && g.param_types() == types && g.is_const == f.is_const && !g.implicit) found = m;
            }
            if (!found) fail("no matching declaration of `" + cname + "::" + name + "` in the class", span);
            Func& g = funcs_[*found];
            if (!(g.ret == ret)) fail("return type of `" + cname + "::" + name + "` differs from the declaration", span);
            if ((g.body && !replace) || g.is_pure) fail("`" + cname + "::" + name + "` is already defined", span);
            copy_names(g.params, params);
            g.def_span = span;
            if (f.body) g.body = Body{nullptr, f.body.get()};
            if (!f.contracts.empty()) g.contracts = &f.contracts;
            return;
        }
        case ast::OOK::Ctor: {
            std::vector<Param> params = resolve_params(item.ctor.params);
            std::vector<Type> types;
            for (const auto& p : params) types.push_back(p.ty);
            std::optional<FnId> found;
            for (FnId f : classes_[id].ctors)
                if (funcs_[f].param_types() == types && !funcs_[f].implicit) found = f;
            if (!found) fail("no matching constructor declared in `" + cname + "`", span);
            Func& g = funcs_[*found];
            if (g.body && !replace) fail("constructor is already defined", span);
            if (!item.ctor.body) fail("constructor without a body", span);
            copy_names(g.params, params);
            g.def_span = span;
            g.body = Body{&item.ctor.inits, item.ctor.body.get()};
            if (!item.ctor.contracts.empty()) g.contracts = &item.ctor.contracts;
            return;
        }
        case ast::OOK::Dtor: {
            Func& g = funcs_[*classes_[id].dtor];
            if (g.implicit) fail("`~" + cname + "` is not declared in the class", span);
            if (g.body && !replace) fail("destructor is already defined", span);
            g.def_span = span;
            if (item.dtor.body) g.body = Body{nullptr, item.dtor.body.get()};
            return;
        }
    }
}

// ----- C names -------------------------------------------------------------------

std::string Sema::type_code(const Type& t) const {
    switch (t.kind) {
        case TypeKind::Void: return "v";
        case TypeKind::Prim:
            if (t.enm) return "e" + c_flat(enums_[t.enm - 1].name);
            switch (t.prim) {
                case Prim::Bool: return "b";
                case Prim::Char: return "c";
                case Prim::SChar: return "sc";
                case Prim::UChar: return "uc";
                case Prim::Short: return "s";
                case Prim::UShort: return "us";
                case Prim::Int: return "i";
                case Prim::UInt: return "u";
                case Prim::Long: return "l";
                case Prim::ULong: return "ul";
                case Prim::LLong: return "ll";
                case Prim::ULLong: return "ull";
                case Prim::Float: return "f";
                case Prim::Double: return "d";
            }
            return "?";
        case TypeKind::Class: return classes_[t.cls].c_name;
        case TypeKind::Ptr: return (t.konst ? "c" : "") + type_code(*t.inner) + "p";
        case TypeKind::Ref: return (t.konst ? "c" : "") + type_code(*t.inner) + (t.rvalue ? "rr" : "r");
        case TypeKind::Array: return type_code(*t.inner) + "a";
        case TypeKind::Ostream: return "os";
        case TypeKind::NullPtr: return "n";
        case TypeKind::Member:
            return "M" + classes_[t.cls].c_name + (t.konst ? "c" : "") + type_code(*t.inner);
        case TypeKind::Func: {
            std::string s = "F" + type_code(*t.inner);
            for (const auto& p : *t.params) s += "_" + type_code(p);
            return s + "E";
        }
    }
    return "?";
}

void Sema::finish_declarations() {
    // a local class is named after its function (`_ZZ4mainE5Point`), that one after its class
    std::function<void(ClassId)> name_local = [&](ClassId id) {
        Class& c = classes_[id];
        if (!c.local || !c.lambda_fn || c.local_named) return;
        c.local_named = true;
        if (auto owner = funcs_[*c.lambda_fn].cls) name_local(*owner);
        guarded([&] { name_function(*c.lambda_fn); });
        classes_[id].c_name = mangled_class(id);
    };
    for (ClassId id = 0; id < classes_.size(); ++id) name_local(id);
    for (ClassId id = 0; id < classes_.size(); ++id) {
        if (!classes_[id].defined) continue;
        guarded([&] {
            name_class(id);
            check_class_complete(id);
        });
    }
    std::vector<FnId> free;
    for (const auto& [n, ids] : free_fns_)
        for (FnId f : ids)
            if (!funcs_[f].builtin) free.push_back(f);
    for (FnId f : free) name_function(f);
    // A missing `main` is left to the C linker: files without one (a library) can be translated, too.
    declarations_done_ = true;
}

// ----- Result --------------------------------------------------------------------

TProgram Sema::check_all() {
    TProgram prog;
    // Work list: template methods are only translated once another
    // body uses them. Static constants can also create new instances when
    // evaluated (`Factorial<N - 1>::value`) – so repeat until
    // nothing new is added.
    std::vector<bool> done;
    size_t classes_done = 0;
    bool globals_done = false;
    for (bool progress = true; progress;) {
        progress = false;
        // `static_assert` in namespaces and classes (class instances add more)
        for (; static_asserts_done_ < static_asserts_.size(); ++static_asserts_done_) {
            progress = true;
            const PendingAssert a = static_asserts_[static_asserts_done_];
            cx_ = Ctx{};
            enter_ns(a.ns, a.span);
            cx_.cls = a.cls;
            guarded([&] {
                try {
                    check_static_assert(*a.cond, *a.msg, a.span);
                } catch (const CompileError& e) {
                    if (!a.cls || !classes_[*a.cls].tmpl) throw;
                    throw CompileError(e.msg() + " (in the instantiation of `" + classes_[*a.cls].name + "`)",
                                       e.span());
                }
            });
        }
        for (FnId fid = 0; fid < funcs_.size(); ++fid) {
            done.resize(funcs_.size(), false);
            if (done[fid]) continue;
            const Func& f = funcs_[fid];
            if (f.builtin || f.is_deleted || (f.is_pure && !f.body) || (f.lazy && !f.used)) continue;
            if (meta_info_cls_ &&
                (is_meta_type(f.ret) || std::any_of(f.params.begin(), f.params.end(),
                                                    [&](const Param& p) { return is_meta_type(p.ty); })))
                continue;  // C++26: takes or returns reflections, only evaluated at compile time
            bool needed;
            if (!f.implicit) {
                needed = f.body.has_value();
            } else {
                const Class& c = classes_[*f.cls];
                switch (*f.implicit) {
                    case Implicit::DefaultCtor: needed = !c.trivial_default; break;
                    case Implicit::CopyCtor: needed = !c.trivial_copy; break;
                    case Implicit::Assign: needed = !c.trivial_assign; break;
                    case Implicit::Dtor: needed = !c.trivial_dtor; break;
                    case Implicit::MoveCtor:
                    case Implicit::MoveAssign: needed = true; break;
                    default: needed = false;
                }
            }
            if (!needed) continue;
            done[fid] = true;
            progress = true;
            err_context_ = f.context;
            guarded([&] {
                auto pre = prechecked_.find(fid);
                if (pre != prechecked_.end()) prog.functions.push_back(pre->second);
                else prog.functions.push_back(check_function(fid));
            });
            err_context_.clear();
        }
        // global variables and static fields
        cx_ = Ctx{};
        if (!globals_done) {
            globals_done = true;
            progress = true;
            for (const auto& name : global_order_) {
                const GlobalVar g = globals_.at(name);
                if (g.is_object()) continue;  // objects: below, once they are used
                enter_ns(ns_of(name), g.span);
                guarded([&] {
                    prog.globals.push_back(TGlobal{
                        g.c_name, g.ty, constant_init(g.ty, g.init, g.konst, g.span), g.vol, g.align, g.tls});
                });
            }
        }
        for (; classes_done < classes_.size(); ++classes_done) {
            progress = true;
            std::vector<StaticInfo> statics = classes_[classes_done].statics;
            for (const auto& st : statics) {
                cx_ = Ctx{};  // the initializer sees the names of the class
                cx_.cls = classes_done;
                enter_ns(classes_[classes_done].ns, st.span);
                guarded([&] {
                    const Type& et = st.ty.is(TypeKind::Array) ? st.ty.elem() : st.ty;
                    if (et.is_class()) {          // an object: constructed before `main`, as a global one
                        if (!st.defined) return;  // declared only (as in C++: unusable then)
                        std::vector<TStmt> init, destroy;
                        construct_object(st.c_name, st.ty, st.init, st.span, init, destroy);
                        global_objects_.emplace_back(st.order, std::move(init), std::move(destroy));
                        prog.globals.push_back(TGlobal{st.c_name, st.ty, nullptr, false, st.align});
                        return;
                    }
                    TExprP init = st.init ? constant_init(st.ty, st.init, st.konst, st.span) : nullptr;
                    prog.globals.push_back(TGlobal{st.c_name, st.ty, init, false, st.align});
                });
            }
        }
        // global objects that are used: their construction may use further functions
        for (const auto& name : global_order_) {
            GlobalVar& g = globals_.at(name);
            if (!g.is_object() || !g.used || g.prepared) continue;
            g.prepared = true;
            progress = true;
            cx_ = Ctx{};
            enter_ns(ns_of(name), g.span);
            guarded([&] {
                std::vector<TStmt> init, destroy;
                global_object(name, init, destroy);
                global_objects_.emplace_back(g.order, std::move(init), std::move(destroy));
                prog.globals.push_back(TGlobal{g.c_name, g.ty, nullptr, g.vol, g.align});
            });
        }
    }
    if (!global_objects_.empty()) {
        // as in C++: constructed in the order of definition before `main` runs, destroyed in reverse order
        std::ranges::sort(global_objects_, {}, [](const auto& t) { return std::get<0>(t); });
        for (auto& f : prog.functions) {
            if (!f.is_main) continue;
            std::vector<TStmt> body, epilogue;
            for (auto& [order, init, destroy] : global_objects_)
                body.insert(body.end(), init.begin(), init.end());
            body.insert(body.end(), f.body.begin(), f.body.end());
            epilogue = f.epilogue;
            for (auto it = global_objects_.rbegin(); it != global_objects_.rend(); ++it) {
                const auto& destroy = std::get<2>(*it);
                epilogue.insert(epilogue.end(), destroy.begin(), destroy.end());
            }
            f.body = std::move(body);
            f.epilogue = std::move(epilogue);
        }
    }
    prog.globals.insert(prog.globals.end(), static_globals_.begin(), static_globals_.end());
    if (static_objects_) {
        prog.statics = true;
        // destroyed before the global objects (which were constructed before them)
        TStmt run;  // `cpp_statics_run();`
        run.kind = TSK::Expr;
        run.e = mk_text(TKind::Lit, "cpp_statics_run()", Type::void_());
        for (auto& f : prog.functions)
            if (f.is_main) f.epilogue.insert(f.epilogue.begin(), run);
    }
    for (ClassId id = 0; id < classes_.size(); ++id) prog.classes.push_back(layout(id));
    prog.class_order = class_order_;
    prog.exceptions = exceptions_;
    prog.coroutines = coroutines_;
    if (auto t = free_fns_.find("__thread_run"); t != free_fns_.end() && !t->second.empty())
        prog.thread_entry = funcs_[t->second[0]].c_name;
    prog.dyncasts = dyncasts_;
    for (const Class& c : classes_) prog.multi = prog.multi || !c.vgroups.empty();
    prog.io_format = io_format_;
    prog.exc_types = exc_types_;
    if (type_info_class_) {
        prog.type_info_class = type_info_class_;
        prog.typeids = typeids_;
        prog.rtti = !typeids_.empty();
        if (prog.rtti) {  // every vtable points to the `type_info` of its class
            for (ClassId id = 0; id < classes_.size(); ++id)
                if (prog.classes[id].vtable) prog.classes[id].type_info = type_info_object(Type::class_(id));
            auto t = free_fns_.find("__throw_bad_typeid");
            if (t == free_fns_.end() || t->second.empty())
                throw CompileError("`<typeinfo>` lacks `__throw_bad_typeid`", {});
            prog.bad_typeid = funcs_[t->second[0]].c_name;
        }
        prog.type_infos = type_infos_;
    }
    return prog;
}

TExprP Sema::constant_init(const Type& ty, const ast::Init* init, bool konst, Span span) {
    const ast::Expr* e = nullptr;
    if (!init || init->kind == ast::Init::None) {
        if (konst) fail("`const` variable must be initialized", span);
        return nullptr;
    }
    if (ty.is(TypeKind::Array)) {  // `const unsigned char data[] = {72, 105};` (also from `#embed`)
        const Type el = ty.elem();
        if (init->kind == ast::Init::Assign && init->expr->kind == ast::EK::Str && el.is_char_like()) {
            if (init->expr->s1.size() + 1 > ty.len)
                fail("the string is too long for `" + type_name(ty) + "`", init->expr->span);
            return mk_text(TKind::Lit, c_string(init->expr->s1), ty);
        }
        if (init->kind != ast::Init::Brace) fail("an array is initialized with a list `{…}`", span);
        if (!el.is_arith())
            fail("global arrays of `" + type_name(el) + "` with an initializer are not supported", span);
        if (init->list.size() > ty.len) fail("too many initializers for `" + type_name(ty) + "`", span);
        std::string text = "{";
        for (size_t i = 0; i < init->list.size(); ++i) {
            ConstNum v = const_convert(const_num(*init->list[i]), el);
            text += (i ? ", " : "") + const_text(v, el, init->list[i]->span);
        }
        text += init->list.empty() ? "0}" : "}";
        return mk_text(TKind::Lit, text, ty);
    }
    if (init->kind == ast::Init::Assign) e = init->expr.get();
    else if (init->list.size() == 1) e = init->list[0].get();
    else fail("global variables need a single constant value", span);
    if (ty.is_integer() || (ty.is_arith() && konst)) {
        // compile-time constant, e.g. `static const int value = N * Factorial<N - 1>::value;`,
        // `int size = fib(7);` or `constexpr double r = root(2.0);` (a function call cannot
        // initialize a global in C)
        bool constant = true;
        ConstNum v;
        try {
            v = const_convert(const_num(*e), ty);
        } catch (const CompileError& err) {
            const std::string& m = err.msg();
            if (m.find("nested too deeply") != std::string::npos ||
                m.find("at compile time") != std::string::npos ||
                m.find("division by zero") != std::string::npos ||
                m.find("not a finite number") != std::string::npos)
                throw;
            constant = false;
        }
        if (constant) return mk_text(TKind::Lit, const_text(v, ty, span), ty);
    }
    TExprP te = convert(expr(*e), ty, e->span);
    /// Is the (converted) initializer made of literals and arithmetic only?
    struct IsConst : TExprVisitor<bool> {
        bool texpr_lit(const TExprP&) { return true; }
        bool texpr_var(const TExprP& x) { return x->fid && x->ty.is_fn_ptr(); }  // a function's address
        bool texpr_unary(const TExprP& x) { return visit_texpr(x->a); }
        bool texpr_cast(const TExprP& x) { return visit_texpr(x->a); }
        bool texpr_binary(const TExprP& x) { return visit_texpr(x->a) && visit_texpr(x->b); }
        bool texpr_default(const TExprP&) { return false; }
    };
    if (!IsConst{}.visit_texpr(te)) fail("a constant expression is required here", e->span);
    return te;
}

Type Sema::lower_param(const Type& t) const {
    if (t.is(TypeKind::Ref)) {
        if (t.elem().is(TypeKind::Ostream)) return Type::ostream();
        return Type::ptr(t.elem(), false);
    }
    if (t.is_class()) return Type::ptr(t, false);
    return t;
}

Type Sema::lower_ret(const Type& t) const {
    if (t.is(TypeKind::Ref)) {
        if (t.elem().is(TypeKind::Ostream)) return Type::ostream();
        return Type::ptr(t.elem(), false);
    }
    if (t.is_class()) return Type::void_();
    return t;
}

ClassLayout Sema::layout(ClassId id) const {
    const Class& c = classes_[id];
    ClassLayout l;
    l.name = c.c_name;
    l.base = c.base;
    l.more_bases = c.more_bases;
    for (const VGroup& g : c.vgroups) {
        ClassLayout::VGroup lg;
        lg.path = g.path;
        lg.cls = g.cls;
        for (const auto& e : g.entries) {
            ClassLayout::VGroup::Entry le;
            if (e.imp) {
                le.imp = funcs_[*e.imp].c_name;
                le.self = funcs_[*e.imp].self_class.value_or(class_at(id, e.at));
            }
            le.at = e.at;
            lg.entries.push_back(std::move(le));
        }
        l.vgroups.push_back(std::move(lg));
    }
    l.owns_vptr = c.owns_vptr;
    for (const auto& f : c.fields) {
        l.fields.emplace_back(f.vol ? "volatile " + f.c_name : f.c_name, f.ty);
        l.union_groups.push_back(f.union_group);
        l.field_aligns.push_back(f.align);
    }
    l.align = c.align;
    if (c.polymorphic) {
        std::vector<VSlot> slots;
        for (const auto& s : c.vtable) {
            VSlot v;
            v.field = s.field;
            v.ret = lower_ret(s.ret);
            if (s.ret.is_class()) v.params.push_back(Type::ptr(s.ret, false));
            for (const auto& p : s.params) v.params.push_back(lower_param(p));
            v.self_class = s.introducer;
            if (s.imp) v.imp = funcs_[*s.imp].c_name;
            slots.push_back(std::move(v));
        }
        l.vtable = std::move(slots);
    }
    if (!c.trivial_copy && c.copy_ctor) l.copy = funcs_[*c.copy_ctor].c_name;
    if (!c.trivial_assign && c.assign) l.assign = funcs_[*c.assign].c_name;
    if (!c.trivial_assign) {
        l.assign_any = l.assign;
        for (FnId m : c.methods) {
            const Func& f = funcs_[m];
            if (!f.implicit && f.name == "operator=" && f.params.size() == 1 &&
                f.params[0].ty.is(TypeKind::Ref) && !f.params[0].ty.rvalue &&
                f.params[0].ty.elem() == Type::class_(id)) {
                l.assign_any = f.c_name;
            }
        }
    }
    if (!c.trivial_dtor && c.dtor) {
        const Func& f = funcs_[*c.dtor];
        l.dtor = std::make_pair(f.c_name, f.self_class.value_or(id));
    }
    return l;
}

}  // namespace sema
}  // namespace cpp2c
