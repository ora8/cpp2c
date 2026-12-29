// Unit tests for lexer, parser, types and code generation.

#include <stdexcept>

#include "codegen.hpp"
#include "compiler.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "preprocessor.hpp"
#include "ref_count_ptr.hpp"
#include "safety.hpp"
#include "test.hpp"
#include "types.hpp"

using namespace cpp2c;
using namespace cpp2c::ast;

namespace {

bool throws(const std::function<void()>& f) {
    try {
        f();
    } catch (const CompileError&) {
        return true;
    }
    return false;
}

/// Print an expression fully parenthesized.
std::string show(const Expr& e) {
    switch (e.kind) {
        case EK::Int: return std::to_string(e.ival);
        case EK::Name: return e.s1;
        case EK::Binary: return "(" + show(*e.a) + " " + binop_symbol(e.bop) + " " + show(*e.b) + ")";
        case EK::Unary: {
            static const char* names[] = {"Neg", "Plus", "Not", "BitNot", "Deref", "Addr",
                                          "PreInc", "PreDec", "PostInc", "PostDec"};
            return std::string("(") + names[static_cast<int>(e.uop)] + " " + show(*e.a) + ")";
        }
        case EK::Member: return show(*e.a) + (e.flag ? "->" : ".") + e.s1;
        case EK::Call: {
            std::string s = show(*e.a) + "(";
            for (size_t i = 0; i < e.args.size(); ++i) s += (i ? ", " : "") + show(*e.args[i]);
            return s + ")";
        }
        case EK::Assign: return "(" + show(*e.a) + " = " + show(*e.b) + ")";
        default: return "?";
    }
}

std::string expr_of(const std::string& src) {
    Program p = parse("int main() { " + src + "; }");
    const Stmt& s = *p.items.back().func.body->stmts[0];
    return show(*s.e);
}

}  // namespace

// ----- Lexer -----------------------------------------------------------------

TEST(lexer_operators_greedy) {
    auto t = lex("a->b::c <<= ++d");
    CHECK(t[1].is_p(P::Arrow));
    CHECK(t[3].is_p(P::ColonColon));
    CHECK(t[5].is_p(P::ShlEq));
    CHECK(t[6].is_p(P::PlusPlus));
    CHECK(t[7].is_ident("d"));
    CHECK(t[8].kind == TokKind::Eof);
}

TEST(lexer_numbers) {
    auto t = lex("42 0x1F 010 1'000 3.5 2.0f 1e3 7ul");
    CHECK_EQ(t[0].ival, 42u);
    CHECK(!t[0].suf.non_decimal);
    CHECK_EQ(t[1].ival, 31u);
    CHECK(t[1].suf.non_decimal);
    CHECK_EQ(t[2].ival, 8u);
    CHECK_EQ(t[3].ival, 1000u);
    CHECK(t[4].kind == TokKind::Float && t[4].fval == 3.5 && !t[4].fsuf);
    CHECK(t[5].kind == TokKind::Float && t[5].fsuf);
    CHECK(t[6].kind == TokKind::Float && t[6].fval == 1000.0);
    CHECK(t[7].suf.is_unsigned && t[7].suf.longs == 1);
}

TEST(lexer_literals_and_line_start) {
    auto t = lex("#include <iostream>\n'a' '\\n' \"x\\ty\" a##b @");
    CHECK(t[0].is_p(P::Hash) && t[0].bol);
    CHECK(!t[1].bol && !t[1].space);
    CHECK(t[5].kind == TokKind::Char && t[5].ival == 'a' && t[5].bol);
    CHECK(t[6].kind == TokKind::Char && t[6].ival == '\n');
    CHECK(t[7].kind == TokKind::Str && t[7].text == "x\ty" && t[7].raw == "\"x\\ty\"");
    CHECK(t[9].is_p(P::HashHash) && !t[9].space);
    CHECK(t[11].kind == TokKind::Other && t[11].text == "@");
    CHECK(throws([] { lex("/* open"); }));
}

TEST(lexer_raw_strings) {
    auto t = lex("R\"(a \\n \"b\")\" R\"xy(1)\"\n2)xy\" x\nR\"()\"");
    CHECK(t[0].kind == TokKind::Str && t[0].text == "a \\n \"b\"");
    CHECK(t[1].kind == TokKind::Str && t[1].text == "1)\"\n2" && t[1].raw == "R\"xy(1)\"\n2)xy\"");
    CHECK(t[2].is_ident("x") && !t[2].bol && t[2].span.line == 2);  // same line as the end of the literal
    CHECK(t[3].kind == TokKind::Str && t[3].text.empty() && t[3].bol && t[3].span.line == 3);
    CHECK(throws([] { lex("R\"ab(x)a\""); }));
    CHECK(throws([] { lex("R\"a b(x)a b\""); }));
    CHECK_EQ(tokens_to_text(lex("f(R\"(1\n2)\");\ng();")), "f(R\"(1\n2)\");\ng();\n");
}

TEST(lexer_line_continuation) {
    auto t = lex("#define A 1 + \\\n 2\nx");
    CHECK(t[4].raw == "+");
    CHECK(t[5].raw == "2" && !t[5].bol);  // still belongs to the directive
    CHECK(t[6].is_ident("x") && t[6].bol);
}

// ----- Preprocessor ----------------------------------------------------------

namespace {
std::string pp(const std::string& src) {
    std::string out = preprocess_only(src);
    if (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}
}  // namespace

TEST(preprocessor_macros) {
    CHECK_EQ(pp("#define N 3\nint a[N];"), "int a[3];");
    CHECK_EQ(pp("#define SQ(x) ((x)*(x))\nSQ(1+2)"), "((1+2)*(1+2))");
    CHECK_EQ(pp("#define S(x) #x\nS(a + \"b\")"), "\"a + \\\"b\\\"\"");
    CHECK_EQ(pp("#define C(a, b) a##b\nC(x, 1) C(, y)"), "x1 y");
    CHECK_EQ(pp("#define V(fmt, ...) f(fmt, __VA_ARGS__)\nV(1, 2, 3)"), "f(1, 2, 3)");
    // recursion is prevented by hide sets
    CHECK_EQ(pp("#define x x + 1\nx"), "x + 1");
    CHECK_EQ(pp("#define F(a) a\n#define G F(G)\nG"), "G");
    // a function-like macro without parentheses stays as is
    CHECK_EQ(pp("#define F(a) a\nint F;"), "int F;");
    CHECK_EQ(pp("__LINE__\n__LINE__"), "1\n2");
}

TEST(preprocessor_conditions) {
    CHECK_EQ(pp("#if 1 + 1 == 2 && !defined(X)\nyes\n#else\nno\n#endif"), "yes");
    CHECK_EQ(pp("#define X\n#ifdef X\na\n#elif 1\nb\n#endif"), "a");
    CHECK_EQ(pp("#if 0\n#if 1\nx\n#endif\n#elif 2 > 1\ny\n#else\nz\n#endif"), "y");
    CHECK_EQ(pp("#if UNKNOWN\na\n#endif\nb"), "b");
    CHECK_EQ(pp("#if 0 && 1 / 0\n#endif\nok"), "ok");  // no error in the unevaluated part
    CHECK_EQ(pp("#if __cplusplus >= 201103L\nmodern\n#endif"), "modern");
    CHECK(throws([] { pp("#if 1\nx"); }));
    CHECK(throws([] { pp("#else"); }));
    CHECK(throws([] { pp("#error stop"); }));
}

TEST(lexer_positions_count_characters) {
    auto t = lex("// ä\n  \"ö\" x");
    CHECK(t[0].span == (Span{2, 3}));
    CHECK(t[1].span == (Span{2, 7}));
}

// ----- Parser ----------------------------------------------------------------

TEST(parser_precedence_as_in_cpp) {
    CHECK_EQ(expr_of("a + b * c"), "(a + (b * c))");
    CHECK_EQ(expr_of("a & b == c"), "(a & (b == c))");  // `==` binds more tightly than `&`
    CHECK_EQ(expr_of("cout << a + 1 << b"), "((cout << (a + 1)) << b)");
    CHECK_EQ(expr_of("x = y = 3"), "(x = (y = 3))");
    CHECK_EQ(expr_of("p->f(1).g"), "p->f(1).g");
    CHECK_EQ(expr_of("-*p++"), "(Neg (Deref (PostInc p)))");
}

TEST(parser_declaration_or_expression) {
    Program p = parse(
        "class P { public: P(int a) {} };"
        "int main() { P p(1); P* q = nullptr; P(2); int a = 1, *b, c[3]; }");
    const auto& stmts = p.items.back().func.body->stmts;
    CHECK(stmts[0]->kind == SK::Decl);
    CHECK(stmts[1]->kind == SK::Decl);
    CHECK(stmts[2]->kind == SK::Expr);
    CHECK_EQ(stmts[3]->decls.size(), 3u);
    CHECK(stmts[3]->decls[1].ty.kind == AType::Ptr);
    CHECK(stmts[3]->decls[2].ty.kind == AType::Array && stmts[3]->decls[2].ty.len == 3u);
}

TEST(parser_class_with_everything) {
    Program p = parse(R"(
        class Shape {
        public:
            Shape(int x) : x_(x) {}
            virtual ~Shape() {}
            virtual double area() const = 0;
            static int count;
            bool operator==(const Shape& o) const { return x_ == o.x_; }
            friend ostream& operator<<(ostream& os, const Shape& f);
        protected:
            int x_ = 0;
        };
        int Shape::count = 0;
        double Shape::area() const { return 0; })");
    CHECK_EQ(p.items[0].cls.members.size(), 7u);
    CHECK(p.items[1].kind == IK::StaticFieldDef);
    CHECK(p.items[2].kind == IK::OutOfLine);
}

TEST(parser_std_prefix_is_removed) { CHECK_EQ(expr_of("std::cout << std::endl"), "(cout << endl)"); }

TEST(parser_templates) {
    Program p = parse(R"(
        template <typename T, int N = 3> class Array { T d[N]; public: T& at(int i) { return d[i]; } };
        template <typename T> T largest(T a, T b) { return a > b ? a : b; }
        template <typename T, int N> T& Array<T, N>::at2(int i) { return d[i]; }
        int main() { Array<Array<int, 2>> f; int x = largest<int>(1, 2); bool b = 1 > 2; return x; })");
    CHECK(p.items[0].is_template && p.items[0].kind == IK::Class);
    CHECK_EQ(p.items[0].tparams.size(), 2u);
    CHECK(!p.items[0].tparams[1].is_type && p.items[0].tparams[1].def.has_value());
    CHECK(p.items[1].is_template && p.items[1].kind == IK::Function);
    CHECK(p.items[2].kind == IK::OutOfLine && p.items[2].class_name == "Array");
    const auto& stmts = p.items[3].func.body->stmts;
    // `>>` was split into two `>`
    CHECK(stmts[0]->decls[0].ty.kind == AType::TemplateId);
    CHECK(stmts[0]->decls[0].ty.targs[0].type.kind == AType::TemplateId);
    CHECK(stmts[1]->decls[0].init.expr->kind == EK::Call);
    CHECK(stmts[1]->decls[0].init.expr->a->has_targs);
    CHECK(stmts[2]->decls[0].init.expr->kind == EK::Binary);  // `1 > 2` is a comparison
}

TEST(parser_variadic) {
    Program p = parse(R"(
        template <typename T, typename... Rest> void f(const T& a, const Rest&... r) { g(r...); h(k(r)...); }
        template <int... Ns> struct S { static const int n = sizeof...(Ns); };
        template <typename... Ts> int s(Ts... x) { return (x + ... + 0) + (... * x) + (x, ...); })");
    const Item& f = p.items[0];
    CHECK(f.tparams[1].is_pack && !f.tparams[0].is_pack);
    CHECK(f.func.params[1].is_pack);
    const auto& calls = f.func.body->stmts;
    CHECK(calls[0]->e->args[0]->kind == EK::PackExpand);
    CHECK(calls[1]->e->args[0]->kind == EK::PackExpand && calls[1]->e->args[0]->a->kind == EK::Call);
    CHECK(p.items[1].tparams[0].is_pack && !p.items[1].tparams[0].is_type);
    CHECK(p.items[1].cls.members[0].decl.init.expr->kind == EK::SizeofPack);
    const Expr& r = *p.items[2].func.body->stmts[0]->e;  // ((x + ... + 0) + (... * x)) + (x, ...)
    CHECK(r.kind == EK::Binary && r.b->kind == EK::Fold && r.b->flag && r.b->ival == 0);
    CHECK(r.a->a->kind == EK::Fold && r.a->a->ival == 2);
    CHECK(r.a->b->kind == EK::Fold && r.a->b->ival == 1);
}

TEST(parser_member_templates) {
    Program p = parse(R"(
        struct A {
            template <typename T> void f(T x) { g<T>(x); }
            template <typename T> void g(T x) {}
            template <typename U> A(U u);
        };
        template <typename U> A::A(U u) {}
        template <typename T> struct B { template <typename U> B<U> conv() const; };
        template <typename T> template <typename U> B<U> B<T>::conv() const { return B<U>(); }
        int main() { A a(1); a.f<int>(2); a.template g<char>('c'); bool k = a.x < 3; })");
    const ClassDecl& a = p.items[0].cls;
    CHECK_EQ(a.members[0].tparams.size(), 1u);
    CHECK(a.members[2].kind == MK::Ctor && a.members[2].tparams.size() == 1);
    // `g<T>(x)` in the body of f, although g is declared only afterwards
    CHECK(a.members[0].func.body->stmts[0]->e->a->has_targs);
    CHECK(p.items[1].kind == IK::OutOfLine && p.items[1].oo == OOK::Ctor && p.items[1].is_template);
    CHECK(p.items[3].kind == IK::OutOfLine && p.items[3].member_tparams.size() == 1 && p.items[3].tparams.size() == 1);
    const auto& m = p.items[4].func.body->stmts;
    CHECK(m[1]->e->a->kind == EK::Member && m[1]->e->a->has_targs);
    CHECK(m[2]->e->a->has_targs);
    CHECK(m[3]->decls[0].init.expr->kind == EK::Binary);  // `a.x < 3` remains a comparison
}

TEST(parser_nested_classes) {
    Program p = parse(R"(
        class A { public: class B; struct C { struct D { int x; }; D d; }; private: int y; };
        class A::B { public: void f(); };
        void A::B::f() {}
        template <typename T> struct L { struct K { T w; }; K* head; };
        int main() { A::C::D d; L<int>::K k; A::B* b = new A::B(); })");
    const ClassDecl& a = p.items[0].cls;
    CHECK(a.members[0].kind == MK::Nested && a.members[0].nested->forward);
    CHECK_EQ(a.members[0].nested->name, "A::B");
    CHECK_EQ(a.members[1].nested->name, "A::C");
    CHECK_EQ(a.members[1].nested->members[0].nested->name, "A::C::D");
    CHECK_EQ(p.items[1].cls.name, "A::B");
    CHECK(!p.items[1].cls.forward);
    const auto& m = p.items[4].func.body->stmts;
    CHECK(m[0]->decls[0].ty.kind == AType::Class && m[0]->decls[0].ty.name == "A::C::D");
    CHECK(m[1]->decls[0].ty.kind == AType::Nested && m[1]->decls[0].ty.name == "K");
    CHECK(m[1]->decls[0].ty.inner->kind == AType::TemplateId);
}

TEST(parser_errors) {
    CHECK(throws([] { parse("int main() { int x = 1, 2; }"); }));
    CHECK(throws([] { parse("class A {}; int main() { A a(); }"); }));
    CHECK(throws([] { parse("int main() { std::string s; }"); }));
}

// ----- Types -----------------------------------------------------------------

TEST(types_arithmetic_conversions) {
    CHECK(common(Prim::Char, Prim::Short) == Prim::Int);
    CHECK(common(Prim::Int, Prim::UInt) == Prim::UInt);
    CHECK(common(Prim::Long, Prim::UInt) == Prim::Long);
    // LP64: long long cannot represent all unsigned long values
    CHECK(common(Prim::LLong, Prim::ULong) == Prim::ULLong);
    CHECK(common(Prim::Int, Prim::Float) == Prim::Float);
    CHECK(promotes_to(Prim::Char, Prim::Int));
    CHECK(!promotes_to(Prim::Int, Prim::Long));
    CHECK(Type::ptr(Type::of(Prim::Int), true) == Type::ptr(Type::of(Prim::Int), true));
    CHECK(!(Type::ptr(Type::of(Prim::Int), true) == Type::ptr(Type::of(Prim::Int), false)));
}

// ----- Code generation ---------------------------------------------------------

TEST(codegen_literals) {
    CHECK_EQ(c_string("a\"b\n??"), "\"a\\\"b\\n?\\?\"");
    CHECK_EQ(c_string("ä\x01"), "\"ä\\001\"");
    CHECK_EQ(c_char('\''), "'\\''");
    CHECK_EQ(c_char(0), "'\\000'");
}

TEST(safety_wrap_arithmetic) {
    const int64_t min = INT64_MIN, max = INT64_MAX;
    CHECK(wrap_add(max, 1) == min);
    CHECK(wrap_sub(min, 1) == max);
    CHECK(wrap_mul(max, 2) == -2);
    CHECK(wrap_neg(min) == min);
    CHECK(wrap_div(min, -1) == min);
    CHECK(wrap_rem(min, -1) == 0);
    CHECK(wrap_div(-7, 2) == -3);
    CHECK(wrap_rem(-7, 2) == -1);
    CHECK(wrap_shl(-1, 63) == min);
    CHECK(wrap_shl(1, 64) == 1);  // the count is taken modulo 64, as before
}

TEST(safety_big_stack) {
    // the result and exceptions come back from the thread
    int v = 0;
    run_on_big_stack([&] { v = 42; });
    CHECK(v == 42);
    bool caught = false;
    try {
        run_on_big_stack([] { fail("inside", Span{3, 4, 0}); });
    } catch (const CompileError& e) {
        caught = e.msg() == "inside" && e.span().line == 3;
    }
    CHECK(caught);
    // deep recursion ends with an error, not a crash
    std::function<int(int)> down = [&](int n) {
        check_stack(Span{});
        volatile char pad[256] = {};
        return n == 0 ? pad[0] : down(n - 1) + pad[1];
    };
    std::string msg;
    try {
        run_on_big_stack([&] { down(100'000'000); });
    } catch (const CompileError& e) {
        msg = e.msg();
    }
    CHECK(msg.find("nested too deeply") != std::string::npos);
    check_stack(Span{});  // outside of run_on_big_stack: no check
}

// ----- ref_count_ptr ------------------------------------------------------------------

namespace {
/// counts its destructions
struct Tracked {
    int* destroyed;
    int value;
    ~Tracked() { ++*destroyed; }
};
int freed_by_function = 0;
void free_int(int* p) {
    ++freed_by_function;
    delete p;
}
/// a deleter whose copy throws (moving does not): the control block cannot be made
struct CopyThrows {
    int* calls;
    CopyThrows(int* c) : calls(c) {}
    CopyThrows(CopyThrows&& o) noexcept : calls(o.calls) {}
    CopyThrows(const CopyThrows&) { throw std::runtime_error("copy"); }
    void operator()(int* p) const {
        ++*calls;
        delete p;
    }
};
struct ListNode {
    int value;
    ref_count_ptr<ListNode> next;
};
}  // namespace

TEST(ref_count_ptr_make_one_pointer) {
    CHECK_EQ(sizeof(ref_count_ptr<int>), sizeof(void*));
    int destroyed = 0;
    {
        auto a = make_ref_count_ptr<Tracked>(Tracked{&destroyed, 7});
        destroyed = 0;  // the temporary moved from
        auto b = a;
        CHECK_EQ(a.use_count(), 2L);
        CHECK_EQ(b->value, 7);
        CHECK(a == b);
        a.reset();
        CHECK_EQ(destroyed, 0);
        CHECK_EQ(b.use_count(), 1L);
    }
    CHECK_EQ(destroyed, 1);
}

TEST(ref_count_ptr_custom_deleter_once_at_last_copy) {
    int calls = 0;
    int* seen = nullptr;
    int* raw = new int(42);
    {
        ref_count_ptr<int> a(raw, [&calls, &seen](int* p) {
            ++calls;
            seen = p;
            delete p;
        });
        CHECK_EQ(*a, 42);
        CHECK_EQ(a.get(), raw);
        ref_count_ptr<int> b = a;
        ref_count_ptr<int> c = std::move(b);
        CHECK(!b);
        CHECK_EQ(a.use_count(), 2L);
        a = nullptr;
        CHECK_EQ(calls, 0);
    }
    CHECK_EQ(calls, 1);
    CHECK_EQ(seen, raw);
}

TEST(ref_count_ptr_function_pointer_and_default_delete) {
    freed_by_function = 0;
    { ref_count_ptr<int> p(new int(1), &free_int); }
    CHECK_EQ(freed_by_function, 1);
    int destroyed = 0;
    {
        ref_count_ptr<Tracked> t(new Tracked{&destroyed, 3});  // `delete p`
        CHECK_EQ(t->value, 3);
    }
    CHECK_EQ(destroyed, 1);
}

TEST(ref_count_ptr_null_with_deleter) {
    int calls = 0;
    int* seen = reinterpret_cast<int*>(1);
    {
        ref_count_ptr<int> p(static_cast<int*>(nullptr), [&](int* q) {
            ++calls;
            seen = q;
        });
        CHECK(!p);
        CHECK(p == nullptr);
        CHECK_EQ(p.use_count(), 1L);  // a control block all the same, as std::shared_ptr
    }
    CHECK_EQ(calls, 1);  // also called for a null pointer
    CHECK(seen == nullptr);
}

TEST(ref_count_ptr_reset_with_deleter) {
    int first = 0, second = 0;
    ref_count_ptr<int> p(new int(1), [&](int* q) {
        ++first;
        delete q;
    });
    p.reset(new int(2), [&](int* q) {
        ++second;
        delete q;
    });
    CHECK_EQ(first, 1);
    CHECK_EQ(second, 0);
    CHECK_EQ(*p, 2);
    p.reset(new int(3));
    CHECK_EQ(second, 1);
    CHECK_EQ(*p, 3);
}

TEST(ref_count_ptr_block_failure_calls_deleter) {
    int calls = 0;
    bool thrown = false;
    try {
        ref_count_ptr<int> p(new int(5), CopyThrows(&calls));
    } catch (const std::runtime_error&) {
        thrown = true;
    }
    CHECK(thrown);
    CHECK_EQ(calls, 1);  // the object was not leaked
}

TEST(ref_count_ptr_list_mixed_blocks) {
    int freed = 0;
    auto del = [&freed](ListNode* n) {
        ++freed;
        delete n;
    };
    // a list of nodes from both kinds of control block; `p = p->next` releases the old head
    ref_count_ptr<ListNode> head(new ListNode{1, make_ref_count_ptr<ListNode>(ListNode{2, nullptr})}, del);
    head->next->next = ref_count_ptr<ListNode>(new ListNode{3, nullptr}, del);
    int sum = 0;
    for (ref_count_ptr<ListNode> p = head; p; p = p->next) sum += p->value;
    CHECK_EQ(sum, 6);
    head = head->next;  // frees node 1
    CHECK_EQ(freed, 1);
    CHECK_EQ(head->value, 2);
    head = nullptr;  // frees nodes 2 (inline) and 3
    CHECK_EQ(freed, 2);
}

// ----- Names in C: as g++ mangles them (Itanium C++ ABI) -----------------------------

TEST(codegen_itanium_names) {
    // all of them checked against `nm` of the object file g++ 15 makes from the program
    const std::string c = compile(R"(#include <vector>
extern "C" { int plain_c(int x) { return x; } }
namespace ns { int g(int a, double b) { return a + (int)b; } struct P { int x; int get() const { return x; }
    static int count; }; int P::count = 3; int var = 4; }
struct Shape { virtual ~Shape() {} virtual int area() const { return 0; } };
template <typename T> struct Cache { T v{}; void put(const T& x) { v = x; }
    bool operator==(const Cache& o) const { return v == o.v; } };
template <typename T> T twice(T x) { return x + x; }
template <typename T> void ptrs(T* a, const T* b, Cache<T>& c) {}
template <typename... Ts> int count(Ts... xs) { return sizeof...(xs); }
template <typename T> auto deduced(T x) { return x; }
template <int N> int nval() { return N; }
template <typename T> T* first(T (&a)[3]) { return a; }
template <typename F> int apply(F f) { return f(2); }
struct V { int a; V(int x) : a(x) {} V& operator=(const V& o) { a = o.a; return *this; }
    V operator+(const V& o) const { return V(a + o.a); } explicit operator bool() const { return a != 0; } };
int sum(const std::vector<int>& v) { return (int)v.size(); }
int statics() { static int n = 0; return ++n; }
int main() {
    ns::P p{1}; int r = p.get() + ns::g(1, 2.0) + ns::P::count + ns::var + plain_c(1);
    Shape s; r += s.area();
    Cache<int> c; c.put(3); r += (c == c); r += twice(2); int i = 0; ptrs(&i, &i, c);
    r += count(1, 2.0, 'c') + deduced(3) + nval<-2>() + statics();
    int arr[3] = {1, 2, 3}; r += *first(arr);
    V v(1), w(2); V x = v + w; x = v; r += (bool)x;
    std::vector<int> vec{1}; r += sum(vec);
    r += apply([](int y) { return y * y; });
    auto gen = [](auto y) { return y + 1; }; r += gen(1);
    return r;
})");
    for (const char* name :
         {"plain_c(", "int main(", "_ZN2ns1gEid", "_ZNK2ns1P3getEv", "_ZN2ns1P5countE", "_ZN2ns3varE",
          "_ZNK5Shape4areaEv", "_ZN5ShapeD1Ev", "_ZTV5Shape", "_ZN5CacheIiE3putERKi", "_ZNK5CacheIiEeqERKS0_",
          "_Z5twiceIiET_S0_", "_Z4ptrsIiEvPT_PKS0_R5CacheIS0_E", "_Z5countIJidcEEiDpT_", "_Z7deducedIiEDaT_",
          "_Z4nvalILin2EEiv", "_Z5firstIiEPT_RA3_S0_", "_ZN1VC1Ei", "_ZN1VaSERKS_", "_ZNK1VplERKS_",
          "_ZNK1VcvbEv", "_Z3sumRKSt6vectorIiE", "_ZZ7staticsvE1n", "_Z5applyIZ4mainEUliE_EiT_",
          "_ZZ4mainENKUliE_clEi", "_ZZ4mainENKUlT_E_clIiEEDaS_", "struct _Z5CacheIiE"}) {
        if (c.find(name) == std::string::npos) throw test::Failure{std::string("  missing: ") + name};
    }
}

TEST(codegen_function_pointers) {
    // C declarations of function pointers and the names g++ gives (checked with `nm`)
    const std::string c = compile(R"(int twice(int x) { return 2 * x; }
int add(int a, int b) { return a + b; }
using UnaryOp = int (*)(int);
UnaryOp pick(char c) { return c == 't' ? twice : nullptr; }
int apply(UnaryOp f, int v) { return f(v); }
template <typename R, typename A> R call_with(R (*f)(A), A a) { return f(a); }
template <typename R, typename... A> R run(R (*f)(A...), A... a) { return f(a...); }
template <typename F> int call_generic(F f) { return f(10); }
int main() {
    int (*table[2])(int) = {twice, [](int x) { return x + 1; }};
    int (*g)(int, int) = add;
    return apply(twice, 1) + pick('t')(2) + table[1](3) + call_with(twice, 4) + run(add, 1, 2) + call_generic(twice) + g(1, 2);
})");
    for (const char* text :
         {"int (*table[2])(int)", "int (*g)(int, int) = _Z3addii", "int (*_Z4pickc(char c))(int)",
          "_Z5applyPFiiEi", "_Z9call_withIiiET_PFS0_T0_ES1_", "_Z3runIiJiiEET_PFS0_DpT0_ES2_",
          "_Z12call_genericIPFiiEEiT_", "_ZZ4mainENUliE_4_FUNEi"}) {
        if (c.find(text) == std::string::npos) throw test::Failure{std::string("  missing: ") + text};
    }
}

TEST_MAIN
