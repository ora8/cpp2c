// Like a real C++ parser, this one must know which identifiers are classes
// in order to distinguish declarations (`Point p(1, 2);`) from expressions.
// Class names are therefore registered as soon as `class X` is read.
// The `std::` prefix is removed before parsing.

#include "parser.hpp"

#include "preprocessor.hpp"
#include "safety.hpp"

#include <deque>
#include <functional>
#include <map>
#include <set>
#include <unordered_set>
#include <utility>

namespace cpp2c {

using namespace ast;

const char* ast::binop_symbol(BinOp op) {
    switch (op) {
        case BinOp::Mul: return "*";
        case BinOp::Div: return "/";
        case BinOp::Rem: return "%";
        case BinOp::Add: return "+";
        case BinOp::Sub: return "-";
        case BinOp::Shl: return "<<";
        case BinOp::Shr: return ">>";
        case BinOp::Lt: return "<";
        case BinOp::Le: return "<=";
        case BinOp::Gt: return ">";
        case BinOp::Ge: return ">=";
        case BinOp::Eq: return "==";
        case BinOp::Ne: return "!=";
        case BinOp::BitAnd: return "&";
        case BinOp::BitXor: return "^";
        case BinOp::BitOr: return "|";
        case BinOp::And: return "&&";
        case BinOp::Or: return "||";
        case BinOp::PtrMem: return ".*";
        case BinOp::PtrMemArrow: return "->*";
    }
    return "?";
}

bool ast::is_comparison(BinOp op) {
    return op == BinOp::Lt || op == BinOp::Le || op == BinOp::Gt || op == BinOp::Ge ||
           op == BinOp::Eq || op == BinOp::Ne;
}

namespace {

bool binop_of(const Token& t, BinOp& op, int& prec) {
    if (t.kind != TokKind::P) return false;
    switch (t.p) {
        case P::OrOr: op = BinOp::Or; prec = 1; return true;
        case P::AndAnd: op = BinOp::And; prec = 2; return true;
        case P::Pipe: op = BinOp::BitOr; prec = 3; return true;
        case P::Caret: op = BinOp::BitXor; prec = 4; return true;
        case P::Amp: op = BinOp::BitAnd; prec = 5; return true;
        case P::EqEq: op = BinOp::Eq; prec = 6; return true;
        case P::Ne: op = BinOp::Ne; prec = 6; return true;
        case P::Lt: op = BinOp::Lt; prec = 7; return true;
        case P::Le: op = BinOp::Le; prec = 7; return true;
        case P::Gt: op = BinOp::Gt; prec = 7; return true;
        case P::Ge: op = BinOp::Ge; prec = 7; return true;
        case P::Shl: op = BinOp::Shl; prec = 8; return true;
        case P::Shr: op = BinOp::Shr; prec = 8; return true;
        case P::Plus: op = BinOp::Add; prec = 9; return true;
        case P::Minus: op = BinOp::Sub; prec = 9; return true;
        case P::Star: op = BinOp::Mul; prec = 10; return true;
        case P::Slash: op = BinOp::Div; prec = 10; return true;
        case P::Percent: op = BinOp::Rem; prec = 10; return true;
        case P::DotStar:
            op = BinOp::PtrMem;
            prec = 11;
            return true;  // binds tighter than `*`
        case P::ArrowStar:
            op = BinOp::PtrMemArrow;
            prec = 11;
            return true;
        default: return false;
    }
}

/// `=` → has_op = false; `op=` → has_op = true and op.
bool assign_op_of(const Token& t, bool& has_op, BinOp& op) {
    if (t.kind != TokKind::P) return false;
    has_op = true;
    switch (t.p) {
        case P::Assign: has_op = false; return true;
        case P::PlusEq: op = BinOp::Add; return true;
        case P::MinusEq: op = BinOp::Sub; return true;
        case P::StarEq: op = BinOp::Mul; return true;
        case P::SlashEq: op = BinOp::Div; return true;
        case P::PercentEq: op = BinOp::Rem; return true;
        case P::AmpEq: op = BinOp::BitAnd; return true;
        case P::PipeEq: op = BinOp::BitOr; return true;
        case P::CaretEq: op = BinOp::BitXor; return true;
        case P::ShlEq: op = BinOp::Shl; return true;
        case P::ShrEq: op = BinOp::Shr; return true;
        default: return false;
    }
}

bool is_type_keyword(const Token& t) {
    if (t.is_ident("size_t")) return true;  // `size_t` = `unsigned long` (LP64), as in <cstddef>
    if (t.is_ident("nullptr_t")) return true;  // the type of `nullptr`
    if (t.kind != TokKind::Kw) return false;
    switch (t.kw) {
        case Kw::Void:
        case Kw::Bool:
        case Kw::Char:
        case Kw::Short:
        case Kw::Int:
        case Kw::Long:
        case Kw::Unsigned:
        case Kw::Signed:
        case Kw::Float:
        case Kw::Double: return true;
        default: return false;
    }
}

ExprP mk(EK kind, Span span) {
    auto e = make_arena_unique<Expr>();
    e->kind = kind;
    e->span = span;
    return e;
}

struct Specifiers {
    bool is_static = false;
    bool is_virtual = false;
    bool is_explicit = false;
    bool is_extern = false;
    bool is_constexpr = false;  // `constexpr` (and `consteval`, `constinit`): `const` for variables
    bool is_mutable = false;
    bool is_thread_local = false;
    std::vector<ref_count_ptr<const Expr>> aligns;  // `alignas(...)`
};

class Parser {
public:
    explicit Parser(std::vector<Token> tokens, std::vector<int> file_tu = {})
        : toks_(std::move(tokens)), file_tu_(std::move(file_tu)) {}

    /// Parses the whole program. Errors are collected (see `diagnostics()`);
    /// after an error parsing continues at the next safe point.
    Program program() {
        Program prog;
        try {
            while (peek().kind != TokKind::Eof) {
                if (eat(P::Semi)) continue;
                attempt([&] { top_item(prog); });
            }
        } catch (const Stop&) {
        } catch (const Diagnostics::LimitReached&) {
        }
        prog.namespaces.insert(namespaces_.begin(), namespaces_.end());
        prog.using_dirs = using_dirs_;
        prog.file_tu = file_tu_;
        for (const auto& [q, a] : aliases_)
            if (std::string owner = q.substr(0, q.rfind("::"));
                a.tparams.empty() && q.find("::") != std::string::npos &&
                (classes_.count(owner) || class_templates_.count(owner))) {
                AType t = a.ty;
                prog.member_types[q] = t;
            }
        for (const auto& [q, c] : class_alias_) {
            AType t = AType::simple(AType::Class);
            t.name = c;
            prog.member_types[q] = t;
        }
        for (const auto& [ns, m] : using_decls_) prog.using_decls[ns].insert(m.begin(), m.end());
        return prog;
    }

    // ----- Namespaces --------------------------------------------------------

    /// `namespace a { ... }`, `namespace a::b { ... }`, `namespace { ... }` (its names belong to
    /// the enclosing namespace: one translation unit needs no internal linkage),
    /// `namespace x = a::b;` (replaced before parsing).
    void namespace_def(Program& prog, bool is_inline = false) {
        Nest nest(*this);
        Span sp = span();
        bump();  // namespace
        std::string q = cur_ns();
        if (int tu = tu_of(sp); tu > 0 && at(P::LBrace)) {  // several source files: private to this one
            q = hidden_ns(q, tu);
            namespaces_.insert(q);
        }
        if (!at(P::LBrace)) {
            std::string n = ident();
            if (eat(P::Assign)) {  // alias: its uses were replaced by the token pass
                while (!at(P::Semi) && peek().kind != TokKind::Eof) bump();
                expect(P::Semi);
                return;
            }
            q = qualify(n);
            for (size_t p = q.find("::"); p != std::string::npos; p = q.find("::", p + 2))
                namespaces_.insert(q.substr(0, p));
            namespaces_.insert(q);
        }
        if (!class_scope_.empty()) fail("a namespace cannot be declared inside a class", sp);
        if (is_inline && q != cur_ns()) {  // `inline namespace v1 { … }`: as `using namespace v1;` around it
            auto& dirs = using_dirs_[cur_ns()];
            if (std::ranges::find(dirs, q) == dirs.end()) dirs.push_back(q);
        }
        expect(P::LBrace);
        struct Pop {
            std::vector<std::string>& s;
            size_t n;
            ~Pop() { s.resize(n); }
        } pop{ns_stack_, ns_stack_.size()};
        if (q != cur_ns()) ns_stack_.push_back(q);
        while (!eat(P::RBrace)) {
            if (peek().kind == TokKind::Eof) fail("`}` missing at the end of the namespace", sp);
            if (eat(P::Semi)) continue;
            attempt([&] { top_item(prog); });
        }
    }

    /// After `using`: `using namespace a;` or `using a::name;` (at namespace scope or in a block;
    /// in a block it applies to the whole enclosing namespace).
    void using_rest() {
        auto is_ns = [&](const std::string& x) { return namespaces_.count(x) > 0; };
        if (eat_kw(Kw::Namespace)) {
            Span sp = span();
            std::string n = ident();
            if (n != "std") {  // the names of `std::` are global in cpp2c
                auto q = resolve(n, is_ns);
                if (!q) fail("unknown namespace `" + n + "`", sp);
                auto& dirs = using_dirs_[cur_ns()];
                if (std::ranges::find(dirs, *q) == dirs.end()) dirs.push_back(*q);
            }
            expect(P::Semi);
            return;
        }
        Span sp = span();
        std::string n = ident();
        if (eat(P::Assign)) return using_alias(n, {}, sp);
        size_t k = n.rfind("::");
        if (k != std::string::npos) {
            std::string simple = n.substr(k + 2);
            auto q = resolve(n.substr(0, k), is_ns);
            if (!q) fail("unknown namespace `" + n.substr(0, k) + "`", sp);
            using_decls_[cur_ns()][simple] = *q + "::" + simple;
            if (classes_.count(*q + "::" + simple)) simple_class_names_.emplace(simple);
        }
        // `using std::cout;`: `std::` names are global anyway
        expect(P::Semi);
    }

    const Diagnostics& diagnostics() const { return diag_; }

private:
    /// an item of the program; the enums of its functions and class templates before it
    void top_item(Program& prog) {
        size_t from = prog.items.size();
        top_item_here(prog);
        for (auto& c : local_classes_) {
            Item it;
            it.kind = IK::Class;
            it.span = c.span;
            it.cls = std::move(c);
            prog.items.push_back(std::move(it));
        }
        local_classes_.clear();
        if (local_enums_.empty()) return;
        std::vector<Item> enums;
        for (auto& d : local_enums_) {
            Item it;
            it.kind = IK::Enum;
            it.span = d->span;
            it.enm = d;
            enums.push_back(std::move(it));
        }
        local_enums_.clear();
        prog.items.insert(prog.items.begin() + static_cast<long>(from),
                          std::make_move_iterator(enums.begin()), std::make_move_iterator(enums.end()));
    }
    void top_item_here(Program& prog) {
        if (int tu = tu_of(span()); tu > 0) tu_ = tu;
        if (peek().is_ident("extern") &&
            peek(1).kind == TokKind::Str) {  // `extern "C"`: linkage is irrelevant here
            bump();
            bump();
            // its functions keep their names in C (not mangled)
            struct MarkC {
                Program& prog;
                size_t from;
                ~MarkC() {
                    for (size_t i = from; i < prog.items.size(); ++i)
                        if (prog.items[i].kind == IK::Function) prog.items[i].func.extern_c = true;
                }
            } mark{prog, prog.items.size()};
            if (!at(P::LBrace)) return top_item(prog);
            Span sp = span();
            bump();
            while (!eat(P::RBrace)) {
                if (peek().kind == TokKind::Eof) fail("`}` missing at the end of `extern \"C\" {`", sp);
                if (eat(P::Semi)) continue;
                attempt([&] { top_item(prog); });
            }
            return;
        }
        if (eat_kw(Kw::Using)) return using_rest();
        if (eat_word("typedef")) return typedef_rest();
        if (at_static_assert()) {
            Item it;
            it.kind = IK::StaticAssert;
            it.span = span();
            ExprP c = static_assert_rest(it.name);
            it.constraint = share(std::move(c));
            it.class_name = cur_ns();
            prog.items.push_back(std::move(it));
            return;
        }
        if (peek().is_kw(Kw::Namespace)) return namespace_def(prog);
        if (peek().is_kw(Kw::Inline) &&
            peek(1).is_kw(Kw::Namespace)) {  // its names are also those of the enclosing one
            bump();
            return namespace_def(prog, true);
        }
        if (at_enum_def()) {
            Item it;
            it.kind = IK::Enum;
            it.span = span();
            it.enm = enum_decl();
            if (it.enm->opaque) {  // its values come later: they take the declaration's place
                if (declared_enums_.count(it.enm->name) && !opaque_enums_.count(it.enm->name)) {
                    opaque_enums_[it.enm->name] = prog.items.size();
                    prog.items.push_back(std::move(it));
                }
                return;
            }
            if (auto o = opaque_enums_.find(it.enm->name); o != opaque_enums_.end()) {
                prog.items[o->second].enm = it.enm;
                opaque_enums_.erase(o);
                return;
            }
            prog.items.push_back(std::move(it));
            return;
        }
        if (peek().is_kw(Kw::Template)) {
            prog.items.push_back(template_decl());
            return;
        }
        if (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct) ||
            (peek().is_ident("union") && peek(1).is_ident())) {
            Item it;
            it.kind = IK::Class;
            it.span = span();
            it.cls = class_decl();
            prog.items.push_back(std::move(it));
            return;
        }
        if (at_guide()) {
            prog.items.push_back(guide_decl());
            return;
        }
        Item it = top_decl();
        abbreviate(it);
        prog.items.push_back(std::move(it));
    }

    /// `Name(...) -> Name<...>;` (optionally `explicit`): a deduction guide of a class template
    bool at_guide() const {
        size_t k = peek().is_kw(Kw::Explicit) ? 1 : 0;
        return is_class_template(peek(k)) && peek(k + 1).is_p(P::LParen);
    }
    Item guide_decl() {
        Item it;
        it.kind = IK::Guide;
        it.span = span();
        eat_kw(Kw::Explicit);
        it.name = template_name();
        it.func.params = params();
        expect(P::Arrow);
        Span rsp = span();
        it.ty = base_type(false).first;
        if (it.ty.kind != AType::TemplateId || it.ty.ctad || it.ty.name != it.name)
            fail("a deduction guide must end in `-> " + it.name + "<...>`", rsp);
        expect(P::Semi);
        return it;
    }

    // ----- Error recovery ----------------------------------------------------

    /// Abort parsing (error at end of file: there is nothing left to save).
    struct Stop {};

    Diagnostics diag_;

    /// Runs `f`. On an error it is collected, the parser state is
    /// reset and input is skipped up to the next safe point.
    template <typename F>
    void attempt(F f) {
        const size_t start = pos_;
        const size_t tparams = tparams_.size();
        const int no_gt = no_gt_;
        try {
            f();
        } catch (const CompileError& e) {
            diag_.add(e);
            // too deep: the enclosing constructs would only fail again
            if (e.msg().find("nested too deeply") != std::string::npos) throw Stop{};
            tparams_.resize(tparams);
            no_gt_ = no_gt;
            if (peek().kind == TokKind::Eof) throw Stop{};
            recover(start);
        }
    }

    /// Skips the rest of the faulty construct: to just after the next
    /// `;`, or to just after a complete `{…}` block on the same level,
    /// or to just before the `}` that closes the enclosing block.
    ///
    /// Exception: if the construct has already consumed tokens and the error is
    /// at the start of a line (typically: a forgotten `;`), parsing continues right there –
    /// except for `else`, which no statement can start with: the `else` branch
    /// belongs to the faulty `if` and is skipped along with it.
    void recover(size_t start) {
        if (pos_ > start && peek().bol && !peek().is_kw(Kw::Else)) return;
        if (pos_ == start) bump();  // force progress
        int parens = 0, braces = 0;
        while (peek().kind != TokKind::Eof) {
            const Token& t = peek();
            if (t.is_p(P::LParen) || t.is_p(P::LBracket)) {
                ++parens;
            } else if (t.is_p(P::RParen) || t.is_p(P::RBracket)) {
                if (parens > 0) --parens;
            } else if (t.is_p(P::LBrace)) {
                ++braces;
            } else if (t.is_p(P::RBrace)) {
                if (braces == 0) return;  // closes the enclosing block
                bump();
                if (--braces == 0 && parens == 0) {
                    eat(P::Semi);
                    return;
                }
                continue;
            } else if (t.is_p(P::Semi) && parens == 0 && braces == 0) {
                bump();
                return;
            }
            bump();
        }
    }

    std::vector<Token> toks_;
    size_t pos_ = 0;
    std::vector<ref_count_ptr<const EnumDecl>> local_enums_;  // of functions and class templates
    /// the functions whose bodies are being parsed (`main()`, `Shape::area()`), for local classes
    struct FnScope {
        std::string name;
        Span span;
    };
    std::vector<FnScope> fn_scopes_;
    std::set<std::string> fn_scope_names_;
    std::vector<ClassDecl> local_classes_;  // of functions: after the item that contains them
    /// `Body` of the function `name` declared at `sp`: its local classes are `name()::C`
    template <typename Body>
    auto in_function(const std::string& name, Span sp, Body body) {
        std::string q =
            !class_scope_.empty() ? class_scope_.back() + "::" + last_component(name) : qualify(name);
        std::string s = q + "()";
        for (int k = 2; fn_scope_names_.count(s); ++k) s = q + "()#" + std::to_string(k);  // overloads
        fn_scope_names_.insert(s);
        fn_scopes_.push_back(FnScope{s, sp});
        struct Pop {
            std::vector<FnScope>& v;
            ~Pop() { v.pop_back(); }
        } pop{fn_scopes_};
        return body();
    }
    std::set<std::string> declared_enums_;                    // `enum class E : int;`, not yet defined
    std::map<std::string, size_t> opaque_enums_;              // … and where in the program
    // Hash sets: for large files with thousands of classes the lookup would otherwise be expensive
    // (every identifier is looked up). The order is not needed anywhere.
    // Transparent hash function: look up directly with a token's string_view,
    // without creating a temporary std::string.
    struct NameHash {
        using is_transparent = void;
        size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
    };
    using NameSet = std::unordered_set<std::string, NameHash, std::equal_to<>>;
    NameSet classes_;                         // qualified names, e.g. `Outer::Inner`
    /// Last component of all class names ever registered (`Inner` for `Outer::Inner`).
    /// Only a pre-filter for lookup_class: never shrinks, so it contains at most too many.
    NameSet simple_class_names_;
    static std::string_view last_part(std::string_view q) {
        size_t p = q.rfind("::");
        return p == std::string_view::npos ? q : q.substr(p + 2);
    }
    std::vector<std::string> class_scope_;    // enclosing classes while parsing
    std::vector<ClassDecl*> class_decls_;     // the class bodies being parsed

    // ----- Type aliases: `typedef T name;`, `using name = T;`, `template <typename T> using name = ...;`
    struct Alias {
        AType ty;
        bool konst = false;
        std::vector<TemplateParam> tparams;  // alias template: parameters, replaced on use
    };
    std::map<std::string, Alias, std::less<>> aliases_;                     // qualified names
    std::map<std::string, std::string> class_base_;  // class (template) → its base, for member types
    std::vector<std::map<std::string, Alias, std::less<>>> local_aliases_;  // in blocks
    int binding_counter_ = 0;  // hidden variables of structured bindings
    std::map<std::string, std::string, std::less<>> class_alias_;           // alias of a class → the class

    // ----- Enumerations -----
    NameSet enums_;  // qualified names
    std::optional<std::string> enum_name(std::string_view n) const {
        return resolve(n, [&](const std::string& q) { return enums_.count(q) > 0; });
    }
    bool is_enum(const Token& t) const { return t.is_ident() && enum_name(t.text).has_value(); }
    /// `enum [class] [Name] [: type] {` or `;`: a definition or declaration (not `enum Color c;`)
    bool at_enum_def() const {
        if (!peek().is_ident("enum")) return false;
        size_t k = 1;
        if (peek(k).is_kw(Kw::Class) || peek(k).is_kw(Kw::Struct)) return true;
        if (peek(k).is_ident()) ++k;
        return peek(k).is_p(P::LBrace) || peek(k).is_p(P::Colon) || (k == 2 && peek(k).is_p(P::Semi));
    }

    /// `enum [class] [Name] [: type] { A, B = v, ... };` (null: only declared, `enum class E : int;`)
    /// `where`: "" outside functions and class templates, else what the enum is in (for messages)
    ref_count_ptr<const EnumDecl> enum_decl(const char* where = "") {
        EnumDecl d;
        d.span = span();
        bump();  // enum
        d.scoped = eat_kw(Kw::Class) || eat_kw(Kw::Struct);
        d.scope = class_scope_.empty() ? cur_ns() : class_scope_.back();
        std::string n;
        if (peek().is_ident()) {
            n = ident();
            d.name = d.scope.empty() ? n : d.scope + "::" + n;
        } else if (d.scoped) {
            error("`enum class` needs a name");
        }
        if (eat(P::Colon)) {
            Span sp = span();
            AType u = base_type(false).first;
            if (u.kind != AType::PrimT || !is_integer(u.prim) || u.prim == Prim::Bool)
                fail("the underlying type of an enum must be an integer type", sp);
            d.underlying = u;
        }
        if (at(P::Semi)) {  // `enum class E : int;`: declared, defined later
            if (n.empty()) error("an enum without a name cannot be declared without its values");
            if (!d.scoped && !d.underlying)
                error(
                    "an `enum` without a fixed underlying type cannot be declared without its values (`enum "
                    "E : int;`)");
            bump();
            if (enums_.count(d.name)) {  // declared again, or after its definition
                d.opaque = true;
                return make_ref_count_ptr<const EnumDecl>(std::move(d));
            }
            enums_.insert(d.name);
            declared_enums_.insert(d.name);
            d.opaque = true;
            return make_ref_count_ptr<const EnumDecl>(std::move(d));
        }
        if (!n.empty()) {
            if (enums_.count(d.name) && !declared_enums_.erase(d.name)) {
                if (*where)
                    fail("enum `" + n + "` is defined more than once (cpp2c declares the enums of " + where +
                             " in the enclosing scope)",
                         d.span);
                fail("enum `" + n + "` is defined more than once", d.span);
            }
            enums_.insert(d.name);
        }
        expect(P::LBrace);
        while (!at(P::RBrace)) {
            std::string item = ident();
            ref_count_ptr<const Expr> v;
            if (eat(P::Assign)) {
                size_t from = pos_;
                v = share(cond());
                if (std::string(where) == "class templates")
                    for (size_t i = from; i < pos_; ++i)
                        for (const auto& scope : tparams_)
                            if (toks_[i].is_ident() && scope.count(std::string(toks_[i].text)))
                                fail("the value of `" + item +
                                         "` depends on a template parameter: not supported in an enum of a "
                                         "class "
                                         "template",
                                     toks_[i].span);
            }
            d.items.emplace_back(std::move(item), std::move(v));
            if (!eat(P::Comma)) break;
        }
        expect(P::RBrace);
        if (peek().is_ident())
            error("declaring variables together with an enum is not supported (`};` expected)");
        expect(P::Semi);
        return make_ref_count_ptr<const EnumDecl>(std::move(d));
    }

    const Alias* find_alias(std::string_view n) const {
        for (auto it = local_aliases_.rbegin(); it != local_aliases_.rend(); ++it)
            if (auto f = it->find(n); f != it->end()) return &f->second;
        auto q = resolve(n, [&](const std::string& x) { return aliases_.count(x) > 0; });
        return q ? &aliases_.find(*q)->second : nullptr;
    }
    bool is_alias(const Token& t) const { return t.is_ident() && find_alias(t.text); }

    /// Declares an alias. An alias of a class is a class name (in all contexts that take one).
    void declare_alias(const std::string& name, Alias a, Span sp) {
        std::string q = class_scope_.empty() ? qualify(name) : class_scope_.back() + "::" + name;
        // in a class body (also of a partial specializatiAngelbird AV PRO SE CFexpress v4 MK2 4TB Typ B on,
        // whose `K::type` is shared with the primary template's): the class's own alias
        if (local_aliases_.empty() && !class_decls_.empty() && !class_scope_.empty() &&
            class_decls_.back()->name == class_scope_.back() && a.tparams.empty())
            class_decls_.back()->member_aliases[name] = a.ty;
        if (a.ty.kind == AType::Class && !a.konst && !a.ty.vol && a.tparams.empty()) {
            if (classes_.count(q) && !class_alias_.count(q)) fail("`" + name + "` is already a class", sp);
            classes_.insert(q);
            simple_class_names_.emplace(name);
            class_alias_[q] = a.ty.name;
            return;
        }
        if (!local_aliases_.empty()) {
            local_aliases_.back()[name] = std::move(a);
            return;
        }
        aliases_[q] = std::move(a);
    }

    /// Replaces the parameters of an alias template in `t` (a value parameter where it is
    /// a template argument by itself, as `B` in `conditional<B, T, F>`).
    /// A parameter pack (`packs`) replaces its expansion `Args...` by all its arguments.
    static AType subst_alias(const AType& t, const std::map<std::string, TemplateArg>& b,
                             const std::map<std::string, std::vector<TemplateArg>>& packs = {}) {
        if (t.kind == AType::TParam && t.len_expr) {  // C++26 `Ts...[i]`
            auto pk = packs.find(t.name);
            if (pk == packs.end()) return t;
            std::function<std::optional<int64_t>(const Expr&)> eval =
                [&](const Expr& e) -> std::optional<int64_t> {
                switch (e.kind) {
                    case EK::Int: return static_cast<int64_t>(e.ival);
                    case EK::SizeofPack:
                        if (auto p = packs.find(e.s1); p != packs.end())
                            return static_cast<int64_t>(p->second.size());
                        return std::nullopt;
                    case EK::Name: {
                        auto it = b.find(e.s1);
                        if (it == b.end() || it->second.is_type || !it->second.value) return std::nullopt;
                        return eval(*it->second.value);
                    }
                    case EK::Binary: {
                        auto l = eval(*e.a), r = eval(*e.b);
                        if (!l || !r) return std::nullopt;
                        if (e.bop == BinOp::Add) return *l + *r;
                        if (e.bop == BinOp::Sub) return *l - *r;
                        if (e.bop == BinOp::Mul) return *l * *r;
                        if (e.bop == BinOp::Div && *r) return *l / *r;
                        return std::nullopt;
                    }
                    default: return std::nullopt;
                }
            };
            std::optional<int64_t> i = eval(*t.len_expr);
            if (!i) fail("the index of `" + t.name + "...[…]` must be a constant", t.len_expr->span);
            if (*i < 0 || static_cast<size_t>(*i) >= pk->second.size() || !pk->second[*i].is_type) {
                fail("index " + std::to_string(*i) + " is out of bounds for the pack `" + t.name + "` of " +
                         std::to_string(pk->second.size()) + " element" + (pk->second.size() == 1 ? "" : "s"),
                     t.len_expr->span);
            }
            return pk->second[*i].type;
        }
        if (t.kind == AType::TParam) {
            auto it = b.find(t.name);
            return it == b.end() || !it->second.is_type ? t : it->second.type;
        }
        AType r = t;
        if (t.inner) r.inner = make_ref_count_ptr<const AType>(subst_alias(*t.inner, b, packs));
        std::vector<TemplateArg> targs;
        for (const auto& x : r.targs) {
            TemplateArg a = x;
            if (a.pack_expand && a.is_type && a.type.kind == AType::TParam) {
                if (auto it = packs.find(a.type.name); it != packs.end()) {
                    targs.insert(targs.end(), it->second.begin(), it->second.end());
                    continue;
                }
            }
            if (a.is_type) {
                a.type = subst_alias(a.type, b, packs);
            } else if (a.value && a.value->kind == EK::Name && !a.value->has_targs) {
                auto it = b.find(a.value->s1);
                if (it != b.end() && !it->second.is_type) a.value = it->second.value;
            }
            targs.push_back(std::move(a));
        }
        r.targs = std::move(targs);
        return r;
    }

    /// After `typedef`: `T name;`, `T *p, a[3];`
    void typedef_rest() {
        Span sp = span();
        auto [base, k0] = base_type(false);
        for (;;) {
            auto [ty, k] = declarator_type(base, k0);
            Span nsp = span();
            if (at(P::LParen)) error("typedefs of function types are not supported (use a function pointer)");
            std::string name = ident();
            ty = array_suffix(ty);
            declare_alias(name, Alias{ty, k, {}}, nsp);
            if (!eat(P::Comma)) break;
        }
        (void)sp;
        expect(P::Semi);
    }

    /// After `using name =`: the type and `;`.
    void using_alias(const std::string& name, std::vector<TemplateParam> tparams, Span sp) {
        auto [base, k0] = base_type(false);
        auto [ty, k] = declarator_type(base, k0);
        no_declarator_name();
        if (at(P::LParen)) ty = function_type(std::move(ty));  // `using Fn = int(int);`
        ty = array_suffix(ty);
        expect(P::Semi);
        declare_alias(name, Alias{ty, k, std::move(tparams)}, sp);
    }
    NameSet class_templates_, fn_templates_, member_templates_;

    // ----- Namespaces: names declared in a namespace are qualified (`test::Case`) -----
    std::vector<std::string> ns_stack_;  // enclosing namespaces, qualified (`a`, `a::b`)
    NameSet concepts_;                   // qualified
    NameSet var_templates_;              // constant variable templates, qualified
    int unnamed_ = 0;                    // unnamed template parameters so far
    // Several source files (see `Program::file_tu`): the source file being parsed
    std::vector<int> file_tu_;
    int tu_ = 0;
    std::set<std::string, std::less<>> extern_names_;  // globals declared `extern`
    int tu_of(Span sp) const {
        return static_cast<size_t>(sp.file) < file_tu_.size() ? file_tu_[static_cast<size_t>(sp.file)] : 0;
    }
    std::set<std::string, std::less<>> namespaces_;
    std::map<std::string, std::vector<std::string>> using_dirs_;
    std::map<std::string, std::map<std::string, std::string, std::less<>>> using_decls_;

    std::string cur_ns() const { return ns_stack_.empty() ? std::string() : ns_stack_.back(); }
    std::string qualify(const std::string& n) const {
        return ns_stack_.empty() ? n : ns_stack_.back() + "::" + n;
    }

    /// Looks up `n` (also `a::n`) as C++ does: in the enclosing classes, then in the enclosing
    /// namespaces from the innermost one outwards, with their `using` declarations and directives.
    template <typename Has>
    std::optional<std::string> resolve(std::string_view n, Has has) const {
        for (auto it = fn_scopes_.rbegin(); it != fn_scopes_.rend(); ++it) {  // local classes
            std::string q = it->name + "::";
            q += n;
            if (has(q)) return q;
        }
        for (auto it = class_scope_.rbegin(); it != class_scope_.rend(); ++it) {
            std::string q = *it + "::";
            q += n;
            if (has(q)) return q;
        }
        // `n` in the namespace `p`: declared there, by `using p2::n;` there, or (`using namespace x;`) in `x`
        auto in = [&](auto& self, const std::string& p, int depth) -> std::optional<std::string> {
            std::string q = p.empty() ? std::string(n) : p + "::" + std::string(n);
            if (has(q)) return q;
            if (auto d = using_decls_.find(p); d != using_decls_.end())
                if (auto a = d->second.find(n); a != d->second.end() && has(a->second)) return a->second;
            if (auto u = using_dirs_.find(p); u != using_dirs_.end() && depth < 8)
                for (const auto& x : u->second)
                    if (auto r = self(self, x, depth + 1)) return r;
            if (tu_ > 0 && depth < 8)
                if (std::string h = hidden_ns(p, tu_); namespaces_.count(h))
                    if (auto r = self(self, h, depth + 1)) return r;
            return std::nullopt;
        };
        std::string p = cur_ns();
        for (;;) {
            if (auto r = in(in, p, 0)) return r;
            if (p.empty()) return std::nullopt;
            size_t k = p.rfind("::");
            p = k == std::string::npos ? std::string() : p.substr(0, k);
        }
    }

    std::optional<std::string> template_class(std::string_view n) const {
        return resolve(n, [&](const std::string& q) { return class_templates_.count(q) > 0; });
    }
    /// Reads the name of a class template (qualified).
    std::string template_name() { return *template_class(bump().text); }

    bool is_template_name(std::string_view n) const {
        return member_templates_.count(n) ||
               resolve(n, [&](const std::string& q) { return fn_templates_.count(q) > 0; }).has_value();
    }

    /// `<` after a function name: template arguments if `(` follows them.
    bool targs_follow() const {
        if (!at(P::Lt)) return false;
        size_t k = skip_angles(0);
        return k && peek(k).is_p(P::LParen);
    }
    std::vector<std::map<std::string, bool, std::less<>>> tparams_;  // name → is a type parameter
    int no_gt_ = 0;  // > 0: `>` ends template arguments instead of comparing
    // Depth of the syntax tree being built (safety.hpp): `nesting_` counts the open recursive
    // constructs (expressions, statements, brace lists …), `chain_` the operators of the open
    // chains `a + b + c` (built in a loop, but just as deep).
    int nesting_ = 0;
    int chain_ = 0;

    [[noreturn]] void too_deep() const {
        error("the program is nested too deeply (more than " + std::to_string(kMaxNesting) + " levels)");
    }

    /// One more level of nesting while it exists.
    struct Nest {
        Parser& p;
        explicit Nest(Parser& parser) : p(parser) {
            if (p.nesting_ + p.chain_ >= kMaxNesting) p.too_deep();
            ++p.nesting_;
        }
        ~Nest() { --p.nesting_; }
        Nest(const Nest&) = delete;
        Nest& operator=(const Nest&) = delete;
    };
    int union_groups_ = 0;  // number of anonymous unions so far

    /// Makes a name a class name for the duration of a block
    /// (injected class name `K` in the body of `template<...> class K`).
    struct Inject {
        NameSet& set;
        std::string name;
        bool added;
        Inject(NameSet& s, std::string n, NameSet* simple = nullptr)
            : set(s), name(std::move(n)), added(s.insert(name).second) {
            if (simple) simple->emplace(last_part(name));
        }
        ~Inject() {
            if (added) set.erase(name);
        }
    };

    bool tparam_kind(const Token& t, bool& is_type) const {
        if (!t.is_ident()) return false;
        for (auto it = tparams_.rbegin(); it != tparams_.rend(); ++it) {
            auto f = it->find(t.text);
            if (f != it->end()) {
                is_type = f->second;
                return true;
            }
        }
        return false;
    }
    bool is_type_param(const Token& t) const {
        bool ty = false;
        return tparam_kind(t, ty) && ty;
    }
    bool is_class_template(const Token& t) const {
        return t.is_ident() && template_class(t.text).has_value();
    }
    std::optional<std::string> concept_of(std::string_view n) const {
        return resolve(n, [&](const std::string& q) { return concepts_.count(q) > 0; });
    }
    bool is_concept(const Token& t) const { return t.is_ident() && concept_of(t.text).has_value(); }
    /// `peek(k)` is `::` after `K<...>` (t = K): is a member type of the class template next?
    bool is_member_type(const Token& t, size_t k) const {
        if (!peek(k).is_p(P::ColonColon) || !peek(k + 1).is_ident()) return false;
        auto q = template_class(t.text);
        return q && has_member_alias(*q, std::string(peek(k + 1).text));
    }
    /// `using m = …;` in the class (template) `cls` or in one of its bases
    bool has_member_alias(std::string cls, const std::string& m) const {
        for (int depth = 0; depth < 64; ++depth) {
            if (aliases_.count(cls + "::" + m)) return true;
            auto b = class_base_.find(cls);
            if (b == class_base_.end()) return false;
            cls = b->second;
        }
        return false;
    }
    static bool is_type_op(const Token& t) {
        static const std::set<std::string_view> ops = {
            "__remove_reference",
            "__remove_cv",
            "__remove_const",
            "__remove_volatile",
            "__remove_cvref",
            "__remove_pointer",
            "__add_pointer",
            "__add_lvalue_reference",
            "__add_rvalue_reference",
            "__add_const",
            "__decay",
            "__conditional",
            "__enable_if",
            "__make_signed",
            "__make_unsigned",
            "__underlying_type",
            "__common_type",
            "__remove_extent",
        };
        return t.is_ident() && ops.count(t.text) > 0;
    }
    /// `Concept auto` or `Concept<args> auto` at peek(0): position of `auto` (0: none).
    size_t constrained_auto() const {
        if (!is_concept(peek())) return 0;
        size_t k = peek(1).is_p(P::Lt) ? skip_angles(1) : 1;
        return k && peek(k).is_kw(Kw::Auto) ? k : 0;
    }

    // ----- Constraints ---------------------------------------------------------

    static ExprP conj(ExprP a, ExprP b) {
        if (!a) return b;
        if (!b) return a;
        ExprP e = mk(EK::Binary, a->span);
        e->bop = BinOp::And;
        e->a = std::move(a);
        e->b = std::move(b);
        return e;
    }

    /// `Concept<T, args...>`: the constraint of `template <Concept<args...> T>` or `Concept<args...> auto`;
    /// for a pack (`template <Concept... Ts>`) `(Concept<Ts> && ...)`.
    static ExprP concept_id(const std::string& name, const std::string& tparam,
                            std::vector<TemplateArg> extra, Span sp, bool pack = false) {
        ExprP e = mk(EK::ConceptId, sp);
        e->s1 = name;
        TemplateArg first;
        first.type = AType::simple(AType::TParam);
        first.type.name = tparam;
        e->targs.push_back(std::move(first));
        for (auto& a : extra) e->targs.push_back(std::move(a));
        e->has_targs = true;
        if (!pack) return e;
        ExprP f = mk(EK::Fold, sp);
        f->ival = 0;  // (pattern && ...)
        f->bop = BinOp::And;
        f->a = std::move(e);
        return f;
    }

    /// After `requires`: a constraint, i.e. primary expressions joined by `&&` and `||`
    /// (`requires Integral<T> && (sizeof(T) > 2)`). Only primary expressions: in
    /// `[]<class T> requires C<T> (T x)` the parameters do not belong to the constraint.
    ExprP requires_clause() {
        int saved = no_gt_;
        no_gt_ = 0;
        auto term = [&] {
            if (at(P::Bang))
                fail("a negation in a requires clause needs parentheses: `requires (!C<T>)`", span());
            return primary();
        };
        auto join = [&](auto next, P tok, BinOp op) {
            ExprP e = next();
            while (at(tok)) {
                ExprP x = mk(EK::Binary, bump().span);
                x->bop = op;
                x->a = std::move(e);
                x->b = next();
                e = std::move(x);
            }
            return e;
        };
        auto conjunction = [&] { return join(term, P::AndAnd, BinOp::And); };
        ExprP e = join(conjunction, P::OrOr, BinOp::Or);
        no_gt_ = saved;
        return e;
    }

    /// A full constraint expression (concept definitions, nested requirements).
    ExprP constraint_expr() {
        int saved = no_gt_;
        no_gt_ = 0;
        ExprP e = binary(1);
        no_gt_ = saved;
        return e;
    }

    /// The constraints of a template header (`template <Concept T> requires ...`).
    ExprP head_constraint(std::vector<ExprP>& param_constraints) {
        ExprP c;
        for (auto& p : param_constraints) c = conj(std::move(c), std::move(p));
        param_constraints.clear();
        if (eat_word("requires")) c = conj(std::move(c), requires_clause());
        return c;
    }

    /// `requires (params) { requirements }` after `requires`.
    ExprP requires_expr(Span sp) {
        RequiresExpr r;
        if (at(P::LParen)) r.params = params();
        expect(P::LBrace);
        while (!eat(P::RBrace)) {
            if (peek().kind == TokKind::Eof) fail("`}` missing at the end of the requires expression", sp);
            Requirement q;
            q.span = span();
            if (peek().is_kw(Kw::Typename)) {
                q.kind = Requirement::Type;
                if (!is_type_param(peek(1))) bump();  // `typename T::x` is read by base_type itself
                q.type = cast_type();
            } else if (eat(P::LBrace)) {
                q.kind = Requirement::Compound;
                q.expr = share(expr());
                expect(P::RBrace);
                skip_noexcept();
                if (eat(P::Arrow)) {
                    Span csp = span();
                    auto c = peek().is_ident() ? concept_of(peek().text) : std::nullopt;
                    if (!c) fail("a concept is expected after `->`, e.g. `-> std::convertible_to<int>`", csp);
                    bump();
                    q.concept_name = *c;
                    if (at(P::Lt)) q.concept_args = template_args();
                }
            } else if (eat_word("requires")) {
                q.kind = Requirement::Nested;
                q.expr = share(constraint_expr());
            } else {
                q.kind = Requirement::Simple;
                q.expr = share(expr());
            }
            expect(P::Semi);
            r.reqs.push_back(std::move(q));
        }
        ExprP e = mk(EK::Requires, sp);
        e->req = make_ref_count_ptr<const RequiresExpr>(std::move(r));
        return e;
    }

    /// `void f(auto x, Number auto y)` is a function template with invented parameters.
    void abbreviate(Item& it) {
        if (it.kind != IK::Function) return;
        int n = 0;
        ExprP cons;
        std::function<AType(const AType&, const ParamDecl&)> fix = [&](const AType& t,
                                                                       const ParamDecl& p) -> AType {
            if (t.kind == AType::Auto) {
                std::string name = "__auto" + std::to_string(++n);
                TemplateParam tp;
                tp.name = name;
                tp.is_type = true;
                tp.is_pack = p.is_pack;
                tp.span = p.span;
                if (!t.name.empty())
                    cons = conj(std::move(cons), concept_id(t.name, name, t.targs, p.span, p.is_pack));
                it.tparams.push_back(std::move(tp));
                AType r = AType::simple(AType::TParam);
                r.name = name;
                r.vol = t.vol;
                return r;
            }
            if ((t.kind == AType::Ptr || t.kind == AType::Ref) && t.inner) {
                AType r = t;
                r.inner = make_ref_count_ptr<const AType>(fix(*t.inner, p));
                return r;
            }
            return t;
        };
        for (auto& p : it.func.params) p.ty = fix(p.ty, p);
        if (n == 0) return;
        it.is_template = true;
        it.func.constraint = conj(std::move(cons), std::move(it.func.constraint));
        fn_templates_.insert(it.func.name.display());
    }

    /// `peek(i)` is `<`: position right after the matching `>` (0 if there are no template arguments).
    size_t skip_angles(size_t i) const {
        int depth = 0, paren = 0;
        for (size_t k = i;; ++k) {
            const Token& t = peek(k);
            if (t.kind == TokKind::Eof) return 0;
            if (t.is_p(P::LParen)) {
                ++paren;
            } else if (t.is_p(P::RParen)) {
                if (paren-- == 0) return 0;
            } else if (paren == 0) {
                if (t.is_p(P::Lt)) ++depth;
                else if (t.is_p(P::Gt) && --depth == 0) return k + 1;
                else if (t.is_p(P::Shr) && (depth -= 2) <= 0) return depth == 0 ? k + 1 : 0;
                else if (t.is_p(P::Semi) || t.is_p(P::LBrace) || t.is_p(P::RBrace)) return 0;
            }
        }
    }

    /// Closing `>` of template arguments; `>>` is split in the process.
    bool close_angle() {
        if (eat(P::Gt)) return true;
        if (at(P::Shr)) {
            Token& t = toks_[pos_];
            t.p = P::Gt;
            t.raw = ">";
            t.span.col += 1;
            return true;
        }
        return false;
    }

    /// At `(` after a declarator name at namespace scope: does a parameter
    /// list follow (a function) or constructor arguments (a variable)?
    bool params_follow() {
        size_t save = pos_;
        bump();
        bool params = at(P::RParen) || at(P::Ellipsis) || looks_like_type();
        pos_ = save;
        return params;
    }

    bool looks_like_type() const {
        const Token& t = peek();
        if (is_class_template(t) && peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            // `K<4>::value` is a value, `K<T>::type` (a member type) a type
            return !(k && peek(k).is_p(P::ColonColon)) || is_member_type(t, k);
        }
        if (t.is_kw(Kw::Typename) || (is_type_op(t) && peek(1).is_p(P::LParen))) return true;
        if (is_enum(t) && peek(1).is_p(P::ColonColon)) return false;  // `Color::Red` is a value
        return is_type_keyword(t) || t.is_kw(Kw::Const) || t.is_ident("volatile") || is_class(t) ||
               is_type_param(t) || is_alias(t) || is_enum(t) || t.is_ident("ostream") ||
               (t.is_ident("decltype") && peek(1).is_p(P::LParen)) || constrained_auto();
    }

    std::vector<TemplateArg> template_args() {
        Nest nest(*this);
        expect(P::Lt);
        std::vector<TemplateArg> out;
        if (close_angle()) return out;
        for (;;) {
            TemplateArg a;
            // `ratio<R::den, R::num>`: without `typename`, `T::x` is a value (as in C++)
            bool dependent_value = is_type_param(peek()) && peek(1).is_p(P::ColonColon);
            if (!dependent_value && looks_like_type()) {
                a.is_type = true;
                auto [base, k0] = base_type(false);
                auto [t, k] = declarator_type(base, k0);
                no_declarator_name();
                a.type = std::move(t);
                // `span<const int>`: a `const` type (for pointers and references `konst` is the target's)
                if (k && a.type.kind != AType::Ptr && a.type.kind != AType::Ref) a.type.konst = true;
                if (at(P::LParen)) a.type = function_type(std::move(a.type));
                else if (at(P::LBracket))
                    a.type = array_suffix(std::move(a.type));  // `decay_t<int[3]>`
            } else {
                a.is_type = false;
                ++no_gt_;
                a.value = share(cond());
                --no_gt_;
            }
            a.pack_expand = eat(P::Ellipsis);
            out.push_back(std::move(a));
            if (close_angle()) return out;
            expect(P::Comma);
        }
    }

    /// Function type `R(Args...)` after its return type, as in `std::function<int(int, int)>`.
    AType function_type(AType ret) {
        expect(P::LParen);
        AType f = AType::simple(AType::Func);
        f.inner = make_ref_count_ptr<const AType>(std::move(ret));
        if (peek().is_kw(Kw::Void) && peek(1).is_p(P::RParen)) bump();
        while (!at(P::RParen)) {
            TemplateArg p;
            p.is_type = true;
            p.type = cast_type();
            p.pack_expand = eat(P::Ellipsis);
            if (peek().is_ident() && !is_type_param(peek())) bump();  // parameter name, as in `int(int x)`
            f.targs.push_back(std::move(p));
            if (!eat(P::Comma)) break;
        }
        expect(P::RParen);
        return f;
    }

    /// Parameters of a template header after `template <` (scope already created).
    /// Returns `true` for `template <>`.
    /// `constraints`: receives `C<T>` for each `template <C T>` (if given; otherwise an error).
    bool template_params(std::vector<TemplateParam>& params, std::vector<ExprP>* constraints = nullptr) {
        bool explicit_spec = close_angle();  // `template<>`
        while (!explicit_spec) {
            TemplateParam p;
            p.span = span();
            std::optional<std::string> cname;
            std::vector<TemplateArg> cargs;
            if (is_concept(peek())) {  // `template <Concept T>`, `template <Concept<U> T>`
                cname = concept_of(bump().text);
                if (at(P::Lt)) cargs = template_args();
                if (!constraints) fail("constrained template parameters are not supported here", p.span);
            }
            if (cname || eat_kw(Kw::Typename) || eat_kw(Kw::Class)) {
                p.is_pack = eat(P::Ellipsis);
                p.is_type = true;
                // unnamed: `template <typename = void>`
                p.name = peek().is_ident() ? ident() : "__unnamed" + std::to_string(++unnamed_);
                tparams_.back()[p.name] = true;
                if (cname)
                    constraints->push_back(concept_id(*cname, p.name, std::move(cargs), p.span, p.is_pack));
                if (eat(P::Assign)) {
                    TemplateArg d;
                    d.type = cast_type();
                    p.def = d;
                }
            } else {
                if (peek().is_ident() && peek(1).is_ident() && !looks_like_type())
                    fail("unknown concept `" + std::string(peek().text) + "`", p.span);
                AType bt = base_type(false).first;
                // `template <typename T, T V>`: the type of an earlier parameter
                if ((bt.kind != AType::PrimT || is_floating(bt.prim)) && bt.kind != AType::Enum &&
                    bt.kind != AType::TypeOp && bt.kind != AType::TParam) {
                    fail("non-type template parameters must be integral", p.span);
                }
                p.is_type = false;
                p.value_type = bt;
                p.is_pack = eat(P::Ellipsis);
                // unnamed: `std::enable_if_t<cond, int> = 0`
                p.name = peek().is_ident() ? ident() : "__unnamed" + std::to_string(++unnamed_);
                tparams_.back()[p.name] = false;
                if (eat(P::Assign)) {
                    TemplateArg d;
                    d.is_type = false;
                    ++no_gt_;
                    d.value = share(cond());
                    --no_gt_;
                    p.def = d;
                }
            }
            for (const auto& q : params)
                if (q.name == p.name) fail("template parameter `" + p.name + "` is duplicated", p.span);
            if (!params.empty() && params.back().is_pack) fail("a parameter pack must be the last template parameter", p.span);
            if (p.is_pack && p.def) fail("a parameter pack cannot have a default value", p.span);
            params.push_back(std::move(p));
            if (close_angle()) break;
            expect(P::Comma);
        }
        return explicit_spec;
    }

    Item template_decl() {
        Span sp = span();
        bump();  // template
        expect(P::Lt);
        std::vector<TemplateParam> params;
        tparams_.emplace_back();
        std::vector<ExprP> param_constraints;
        bool explicit_spec = template_params(params, &param_constraints);
        if (peek().is_ident("concept")) {  // `template <typename T> concept Name = constraint;`
            bump();
            Item it;
            it.kind = IK::Concept;
            it.span = sp;
            if (explicit_spec || !param_constraints.empty())
                fail("a concept cannot be specialized or constrained", sp);
            std::string n = ident();
            it.name = qualify(n);
            concepts_.insert(it.name);
            expect(P::Assign);
            it.constraint = share(constraint_expr());
            expect(P::Semi);
            tparams_.pop_back();
            it.tparams = std::move(params);
            return it;
        }
        ExprP head = head_constraint(param_constraints);
        // second header: member template outside the class
        std::vector<TemplateParam> inner;
        bool nested = false;
        if (peek().is_kw(Kw::Template)) {
            bump();
            expect(P::Lt);
            tparams_.emplace_back();
            if (template_params(inner)) error("explicit specializations of member templates are not supported");
            nested = true;
        }

        Item it;
        if (!nested && at_guide()) {
            it = guide_decl();
            it.func.constraint = std::move(head);  // `requires(...)`: checked when the guide is chosen
            tparams_.pop_back();
            it.is_template = true;
            it.tparams = std::move(params);
            return it;
        }
        if (peek().is_kw(Kw::Using) && !nested) {  // alias template `template <typename T> using V = K<T>;`
            bump();
            Span nsp = span();
            std::string n = ident();
            expect(P::Assign);
            for (size_t i = 0; i + 1 < params.size(); ++i)
                if (params[i].is_pack)
                    fail("only the last parameter of an alias template can be a pack", params[i].span);
            if (explicit_spec) fail("alias templates cannot be specialized", sp);
            using_alias(n, std::move(params), nsp);
            tparams_.pop_back();
            it.kind = IK::Globals;  // nothing to declare
            it.span = sp;
            return it;
        }
        if (nested && (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct))) {
            error("member class templates (nested classes) are not supported");
        }
        if (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct) ||
            (peek().is_ident("union") && peek(1).is_ident())) {
            it.kind = IK::Class;
            it.span = span();
            it.cls = class_decl(true);
            if (explicit_spec && !it.cls.has_spec_args) {
                fail("`template <>` introduces explicit specializations and needs arguments, e.g. `struct " +
                         it.cls.name + "<int>`",
                     sp);
            }
            if (it.cls.forward && it.cls.has_spec_args) fail("forward declarations of specializations are not supported", sp);
        } else {
            if (peek().is_kw(Kw::Template)) error("more than two `template` headers are not supported");
            it = top_decl(true);
            if (it.kind == IK::Globals) {  // a variable template: only constants of integral type
                if (it.globals.size() != 1 || !it.globals[0].konst || it.globals[0].init.kind == Init::None)
                    fail(
                        "only constant variable templates with an initializer are supported "
                        "(`template <typename T> constexpr bool name = ...;`)",
                        sp);
                if (explicit_spec) fail("specializations of variable templates are not supported", sp);
                VarDecl d = std::move(it.globals[0]);
                it.globals.clear();
                it.kind = IK::VarTemplate;
                it.name = d.name;
                it.ty = d.ty;
                it.init = std::move(d.init);
                var_templates_.insert(it.name);
            }
        }
        if (nested) {
            tparams_.pop_back();
            if (it.kind != IK::OutOfLine) fail("two `template` headers are only allowed for member templates outside the class", sp);
            it.member_tparams = std::move(inner);
        }
        tparams_.pop_back();
        it.is_template = true;
        it.tparams = std::move(params);
        if (head) {
            if (it.kind == IK::Function)
                it.func.constraint = conj(std::move(head), std::move(it.func.constraint));
            else if (it.kind == IK::Class)
                it.cls.constraint = std::move(head);
            // out-of-line definitions repeat the constraints of the declaration: already known
        }
        abbreviate(it);
        return it;
    }

    // ----- Helper functions --------------------------------------------------

    const Token& peek(size_t n = 0) const {
        size_t i = pos_ + n;
        return i < toks_.size() ? toks_[i] : toks_.back();
    }
    Span span() const { return peek().span; }
    /// Returns the current token and advances. A reference instead of a
    /// copy: `toks_` never grows during parsing (only close_angle
    /// modifies a token in place), so the reference stays valid.
    const Token& bump() {
        const Token& t = toks_[pos_];
        if (pos_ + 1 < toks_.size()) ++pos_;
        return t;
    }
    bool at(P p) const { return peek().is_p(p); }
    bool eat(P p) {
        if (!at(p)) return false;
        bump();
        return true;
    }
    bool eat_kw(Kw k) {
        if (!peek().is_kw(k)) return false;
        bump();
        return true;
    }
    [[noreturn]] void error(const std::string& msg) const { fail(msg, span()); }
    Span expect(P p) {
        if (!at(p)) error(std::string("`") + p_symbol(p) + "` expected, found " + peek().describe());
        return bump().span;
    }
    std::string ident() {
        if (declarator_name_) return take_declarator_name();
        if (!peek().is_ident()) error("identifier expected, found " + peek().describe());
        return std::string(bump().text);
    }
    /// The name of a function pointer that `declarator_type` read: `f` in `int (*f)(int)`
    std::optional<std::string> declarator_name_;
    std::string take_declarator_name() {
        std::string n = std::move(*declarator_name_);
        declarator_name_.reset();
        return n;
    }
    /// After a type without a name (cast, template argument, `using X =`): no name may follow.
    void no_declarator_name() {
        if (declarator_name_) {
            declarator_name_.reset();
            error("a type without a name is expected here");
        }
    }
    /// Simple name → qualified class name (innermost enclosing class first).
    std::optional<std::string> lookup_class(std::string_view n) const {
        // Pre-filter: if no class (not even a nested one) has this name, `n` is not a
        // class name – without building `Class::n` for every enclosing class.
        if (!simple_class_names_.count(last_part(n))) return std::nullopt;
        auto q = resolve(n, [&](const std::string& q) { return classes_.count(q) > 0; });
        if (q)
            if (auto a = class_alias_.find(*q); a != class_alias_.end()) return a->second;
        return q;
    }

    bool is_class(const Token& t) const { return t.is_ident() && lookup_class(t.text).has_value(); }

    /// `peek(k)` is a class name: position after the longest chain `A::B::C` of classes.
    size_t class_chain(size_t k, std::string* name = nullptr) const {
        std::string q = *lookup_class(peek(k).text);
        ++k;
        while (peek(k).is_p(P::ColonColon) && peek(k + 1).is_ident() && classes_.count(q + "::" + std::string(peek(k + 1).text))) {
            q += "::" + std::string(peek(k + 1).text);
            k += 2;
        }
        if (name) *name = q;
        return k;
    }

    /// Reads a (possibly qualified) class name.
    std::string qualified_class() {
        std::string q;
        size_t k = class_chain(0, &q);
        for (size_t i = 0; i < k; ++i) bump();
        return q;
    }

    static std::string last_component(const std::string& q) {
        size_t p = q.rfind("::");
        return p == std::string::npos ? q : q.substr(p + 2);
    }

    /// Makes a class and all enclosing classes the scope for simple names.
    struct ScopeGuard {
        std::vector<std::string>& stack;
        size_t n;
        ScopeGuard(std::vector<std::string>& s, const std::string& q) : stack(s), n(s.size()) {
            for (size_t p = q.find("::"); p != std::string::npos; p = q.find("::", p + 2)) stack.push_back(q.substr(0, p));
            stack.push_back(q);
        }
        ~ScopeGuard() { stack.resize(n); }
    };

    // ----- Declarations ----------------------------------------------------

    Specifiers specifiers() {
        Specifiers s;
        for (;;) {
            if (eat_kw(Kw::Static)) s.is_static = true;
            else if (eat_kw(Kw::Virtual)) s.is_virtual = true;
            else if (eat_kw(Kw::Explicit))
                s.is_explicit = true;
            else if (eat_word("extern"))
                s.is_extern = true;
            else if (eat_word("thread_local"))
                s.is_thread_local = true;
            else if (eat_word("constexpr") || eat_word("consteval") || eat_word("constinit"))
                s.is_constexpr = true;
            else if (eat_word("mutable"))
                s.is_mutable = true;
            else if (peek().is_ident("alignas"))
                s.aligns.push_back(alignas_spec());
            else if (!eat_kw(Kw::Inline))
                return s;
        }
    }

    /// `alignas(16)`, `alignas(N)` or `alignas(T)`; the type form becomes `alignof(T)`.
    ref_count_ptr<const Expr> alignas_spec() {
        Span sp = span();
        bump();
        expect(P::LParen);
        ExprP e;
        if (looks_like_type()) {
            e = mk(EK::Sizeof, sp);
            e->ival = 1;
            e->flag = true;
            e->set_type(array_suffix(cast_type()));
        } else {
            e = cond();
        }
        if (at(P::Ellipsis)) error("`alignas` with a pack is not supported");
        expect(P::RParen);
        return share(std::move(e));
    }

    /// Contextual keyword spelled as an identifier (`extern`, `final`, ...).
    bool eat_word(std::string_view w) {
        if (!peek().is_ident(w)) return false;
        bump();
        return true;
    }

    Item top_decl(bool in_template = false) {
        Span sp = span();
        // constructor/destructor of a class template: `K<T>::K(...)`, `K<T>::~K()`
        if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            if (k && peek(k).is_p(P::ColonColon) &&
                (peek(k + 1).is_p(P::Tilde) || (peek(k + 1).is_ident(peek().text) && peek(k + 2).is_p(P::LParen)))) {
                Item it;
                it.kind = IK::OutOfLine;
                it.span = sp;
                it.class_name = template_name();
                it.class_targs = template_args();
                expect(P::ColonColon);
                Inject inject(classes_, it.class_name, &simple_class_names_);
                if (eat(P::Tilde)) {
                    if (ident() != it.class_name) error("destructor must be named `~" + it.class_name + "`");
                    it.oo = OOK::Dtor;
                    it.dtor = dtor_rest(false, sp);
                } else {
                    bump();
                    it.oo = OOK::Ctor;
                    it.ctor = ctor_rest(sp);
                }
                return it;
            }
        }
        // constructor/destructor outside the class: `K::K(...)`, `K::~K()`
        std::string qname;
        size_t qk = is_class(peek()) ? class_chain(0, &qname) : 0;
        std::string qlast = last_component(qname);
        if (qk && peek(qk).is_p(P::ColonColon) &&
            (peek(qk + 1).is_p(P::Tilde) || (peek(qk + 1).is_ident(qlast) && peek(qk + 2).is_p(P::LParen)))) {
            Item it;
            it.kind = IK::OutOfLine;
            it.span = sp;
            it.class_name = qualified_class();
            bump();
            ScopeGuard scope(class_scope_, it.class_name);
            if (eat(P::Tilde)) {
                if (ident() != qlast) error("destructor must be named `~" + qlast + "`");
                it.oo = OOK::Dtor;
                it.dtor = dtor_rest(false, sp);
            } else {
                bump();
                it.oo = OOK::Ctor;
                it.ctor = ctor_rest(sp);
            }
            return it;
        }

        Specifiers spec = specifiers();
        if (spec.is_virtual) error("`virtual` is only allowed inside a class");
        if (spec.is_mutable) error("`mutable` is only allowed for fields");
        auto [base, konst0] = base_type(false);
        auto [ty, konst] = declarator_type(base, konst0);

        // `Ret Class::name(...)` or `int Class::field = ...;` (also `Class<T>::`)
        bool tmpl_qual = false;
        if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            tmpl_qual = k && peek(k).is_p(P::ColonColon);
        }
        if ((is_class(peek()) && peek(class_chain(0)).is_p(P::ColonColon)) || tmpl_qual) {
            Item it;
            it.span = sp;
            if (tmpl_qual) {
                it.class_name = template_name();
                it.class_targs = template_args();
            } else {
                it.class_name = qualified_class();
            }
            expect(P::ColonColon);
            if (tmpl_qual && peek().is_ident() && classes_.count(it.class_name + "::" + std::string(peek().text))) {
                error("please define methods of nested classes of a class template inside the class body");
            }
            Inject inject(classes_, it.class_name, &simple_class_names_);
            ScopeGuard scope(class_scope_, it.class_name);
            FnName name = fn_name();
            if (at(P::LParen)) {
                it.kind = IK::OutOfLine;
                it.oo = OOK::Method;
                it.func = func_rest(name, ty, sp);
                it.func.is_static = spec.is_static;
                return it;
            }
            if (name.is_operator) error("`(` expected");
            it.kind = IK::StaticFieldDef;
            it.name = name.name;
            it.ty = array_suffix(ty);
            it.init = init();
            expect(P::Semi);
            return it;
        }

        // several source files: `static` names and `const` globals are private to their file
        struct Pop {
            std::vector<std::string>& s;
            size_t n;
            ~Pop() { s.resize(n); }
        } pop{ns_stack_, ns_stack_.size()};
        if (int tu = tu_of(sp); tu > 0 && class_scope_.empty() && peek().is_ident()) {
            bool konst_var = (konst || spec.is_constexpr) && !spec.is_extern && !peek(1).is_p(P::LParen) &&
                             !extern_names_.count(qualify(std::string(peek().text)));
            if (spec.is_static || konst_var) {
                std::string h = hidden_ns(cur_ns(), tu);
                namespaces_.insert(h);
                ns_stack_.push_back(h);
            }
        }
        FnName name = fn_name();
        const std::string plain = name.name;
        // in a namespace: `test::run_all` (operators stay global: they are found by their argument types)
        if (!name.is_operator) name.name = qualify(name.name);
        bool has_spec_args = false;
        std::vector<TemplateArg> spec_args;
        if (in_template && at(P::Lt) && fn_templates_.count(name.display())) {
            spec_args = template_args();  // explicit specialization `f<int>(...)`
            has_spec_args = true;
        }
        if (in_template) fn_templates_.insert(name.display());
        if (at(P::LParen) && (name.is_operator || has_spec_args || params_follow())) {
            Item it;
            it.kind = IK::Function;
            it.span = sp;
            it.func = func_rest(name, ty, sp);
            it.func.has_spec_args = has_spec_args;
            it.func.spec_args = std::move(spec_args);
            it.func.is_static = spec.is_static;
            it.func.ns = cur_ns();
            if (!spec.aligns.empty()) fail("`alignas` is not allowed for functions", sp);
            if (spec.is_thread_local) fail("`thread_local` is only allowed for variables", sp);
            if (it.func.is_const || it.func.is_override || it.func.is_pure || it.func.is_final) {
                fail("`const`, `override`, `final` and `= 0` are only allowed for methods", sp);
            }
            return it;
        }
        if (name.is_operator) error("`(` expected");
        Item it;
        it.kind = IK::Globals;
        it.span = sp;
        it.globals =
            var_decls_rest(plain, ty, konst || spec.is_constexpr, base, konst0 || spec.is_constexpr, sp);
        for (auto& d : it.globals) {
            d.name = qualify(d.name);
            d.is_extern = spec.is_extern && d.init.kind == Init::None;
            if (spec.is_extern) extern_names_.insert(d.name);
            d.is_static = false;
            d.is_thread_local = spec.is_thread_local;
            d.aligns = spec.aligns;
        }
        return it;
    }

    FnName fn_name() {
        FnName n;
        if (declarator_name_) {
            n.name = take_declarator_name();
            return n;
        }
        if (eat_kw(Kw::Operator)) {
            n.is_operator = true;
            const Token& t = bump();
            if (t.is_p(P::LBracket)) {
                expect(P::RBracket);
                n.name = "[]";
                return n;
            }
            if (t.is_p(P::LParen)) {
                expect(P::RParen);
                n.name = "()";
                return n;
            }
            if (t.kind == TokKind::Str && t.text.empty() && !t.udl.empty()) {  // `operator""ms`
                n.name = "\"\"" + std::string(t.udl);
                return n;
            }
            if (t.kind == TokKind::Str && t.text.empty() && peek().is_ident()) {  // `operator"" ms`
                n.name = "\"\"" + std::string(bump().text);
                return n;
            }
            if (t.kind == TokKind::P) {
                switch (t.p) {
                    case P::Plus: case P::Minus: case P::Star: case P::Slash: case P::Percent:
                    case P::EqEq: case P::Ne: case P::Lt: case P::Le: case P::Gt: case P::Ge:
                    case P::Bang: case P::Assign: case P::PlusEq: case P::MinusEq:
                    case P::StarEq:
                    case P::SlashEq:
                    case P::Pipe:
                    case P::Amp:
                    case P::Caret:
                    case P::Tilde:
                    case P::PipeEq:
                    case P::AmpEq:
                    case P::CaretEq:
                    case P::PercentEq:
                    case P::Shl:
                    case P::Shr:
                    case P::ShlEq:
                    case P::ShrEq:
                    case P::PlusPlus:
                    case P::MinusMinus:
                    case P::Arrow: n.name = p_symbol(t.p); return n;
                    default: break;
                }
            }
            error("operator " + t.describe() + " cannot be overloaded");
        }
        n.name = ident();
        return n;
    }

    // ----- Types -----------------------------------------------------------

    /// `const` and `volatile` in any order.
    void cv(bool& konst, bool& vol) {
        for (;;) {
            if (eat_kw(Kw::Const))
                konst = true;
            else if (eat_word("volatile"))
                vol = true;
            else
                return;
        }
    }

    std::pair<AType, bool> base_type(bool konst) {
        bool vol = false;
        cv(konst, vol);
        AType t;
        const size_t start = pos_;
        // `typename List<T>::Iterator`: the keyword is mere decoration here,
        // because nested classes of instances are resolved anyway.
        bool typename_kw = false;  // `typename K<T>::name` is a type even if `name` is not known yet
        if (peek().is_kw(Kw::Typename) && is_class_template(peek(1)) && peek(2).is_p(P::Lt)) {
            bump();
            typename_kw = true;
        }
        if (peek().is_ident("enum") && is_enum(peek(1))) bump();  // `enum Color c;`
        if (at(P::SpliceOpen) || (peek().is_kw(Kw::Typename) && peek(1).is_p(P::SpliceOpen))) {
            eat_kw(Kw::Typename);  // C++26 `typename [: r :]`: the type that `r` reflects
            bump();
            t = AType::simple(AType::Splice);
            t.len_expr = share(expr());
            expect(P::SpliceClose);
            t.konst = konst;
            t.vol = vol;
            return {t, konst};
        }
        // `typename T::name`: a nested class or member type of a template parameter
        if (peek().is_kw(Kw::Typename) && is_type_param(peek(1)) && peek(2).is_p(P::ColonColon) &&
            peek(3).is_ident()) {
            bump();
            t = AType::simple(AType::TParam);
            t.name = bump().text;
            while (at(P::ColonColon) && peek(1).is_ident()) {
                bump();
                AType n = AType::simple(AType::Nested);
                n.name = bump().text;
                n.inner = make_ref_count_ptr<const AType>(std::move(t));
                t = std::move(n);
            }
            t.konst = konst;
            t.vol = vol;
            return {t, konst};
        }
        const Token& p = peek();
        if (is_type_keyword(p)) {
            t = builtin_type();
        } else if (p.is_kw(Kw::Auto)) {
            bump();
            t = AType::simple(AType::Auto);
        } else if (constrained_auto()) {  // `Concept auto` (a parameter of an abbreviated template)
            t = AType::simple(AType::Auto);
            t.name = *concept_of(bump().text);
            if (at(P::Lt)) t.targs = template_args();
            bump();  // auto
        } else if (is_type_op(p) && peek(1).is_p(P::LParen)) {  // `__remove_reference(T)` (<type_traits>)
            t = AType::simple(AType::TypeOp);
            t.name = bump().text;
            expect(P::LParen);
            int saved = no_gt_;
            no_gt_ = 0;
            do {
                TemplateArg a;
                a.is_type = looks_like_type();
                if (a.is_type)
                    a.type = array_suffix(cast_type());
                else
                    a.value = share(cond());
                t.targs.push_back(std::move(a));
            } while (eat(P::Comma));
            no_gt_ = saved;
            expect(P::RParen);
        } else if (p.is_ident("decltype") && peek(1).is_p(P::LParen)) {
            Span dsp = span();
            bump();
            bump();
            if (eat_kw(Kw::Auto)) {  // `decltype(auto)`: deduced as `decltype(e)` of the initializer
                expect(P::RParen);
                t = AType::simple(AType::Auto);
                t.paren = true;
                cv(konst, vol);
                t.vol = vol;
                (void)dsp;
                return {t, konst};
            }
            t = AType::simple(AType::Decltype);
            if (at(P::LParen)) {  // `decltype((x))`: only if the parentheses enclose the whole operand
                int depth = 0;
                size_t k = 0;
                for (;; ++k) {
                    if (peek(k).kind == TokKind::Eof) break;
                    if (peek(k).is_p(P::LParen))
                        ++depth;
                    else if (peek(k).is_p(P::RParen) && --depth == 0)
                        break;
                }
                t.paren = peek(k + 1).is_p(P::RParen);
            }
            int saved = no_gt_;
            no_gt_ = 0;
            t.len_expr = share(expr());
            no_gt_ = saved;
            expect(P::RParen);
        } else if (is_type_param(p)) {
            t = AType::simple(AType::TParam);
            t.name = bump().text;
            if (at(P::Ellipsis) && peek(1).is_p(P::LBracket)) {  // C++26 `Ts...[i]`
                bump();
                bump();
                int saved = no_gt_;
                no_gt_ = 0;
                t.len_expr = share(assign());
                no_gt_ = saved;
                expect(P::RBracket);
            }
        } else if (is_class_template(p) && peek(1).is_p(P::Lt)) {
            t = AType::simple(AType::TemplateId);
            t.name = template_name();
            t.targs = template_args();
            // `Box<int>::State`: an enum of a class template (the same in all instances)
            if (at(P::ColonColon) && peek(1).is_ident() &&
                enums_.count(t.name + "::" + std::string(peek(1).text))) {
                bump();
                std::string n = t.name + "::" + std::string(bump().text);
                t = AType::simple(AType::Enum);
                t.name = n;
                cv(konst, vol);
                t.vol = vol;
                return {t, konst};
            }
            // `List<T>::Node`: nested class of an instance
            std::string rel;
            while (at(P::ColonColon) && peek(1).is_ident() &&
                   classes_.count(t.name + "::" + (rel.empty() ? "" : rel + "::") + std::string(peek(1).text))) {
                bump();
                rel += (rel.empty() ? "" : "::") + std::string(bump().text);
            }
            // `remove_reference<T>::type`: a member type of an instance
            // (with `typename` also one declared later: `typename Dext<I, R - 1>::type` in `Dext`)
            if (rel.empty() && at(P::ColonColon) && peek(1).is_ident() &&
                (typename_kw || has_member_alias(t.name, std::string(peek(1).text)))) {
                bump();
                rel = bump().text;
            }
            if (!rel.empty()) {
                AType n = AType::simple(AType::Nested);
                n.inner = make_ref_count_ptr<const AType>(t);
                n.name = rel;
                t = n;
            }
        } else if (is_enum(p)) {
            t = AType::simple(AType::Enum);
            t.name = *enum_name(bump().text);
        } else if (is_alias(p)) {
            Alias a = *find_alias(p.text);
            Span asp = span();
            std::string an(bump().text);
            konst = konst || a.konst;
            if (a.tparams.empty()) {
                t = a.ty;
            } else {
                if (!at(P::Lt)) error("alias template `" + an + "` needs template arguments");
                auto args = template_args();
                bool pack = a.tparams.back().is_pack;
                if (args.size() > a.tparams.size() && !pack)
                    fail("wrong number of template arguments for `" + an + "`", asp);
                std::map<std::string, TemplateArg> b;
                std::map<std::string, std::vector<TemplateArg>> packs;
                for (size_t i = 0; i < a.tparams.size(); ++i) {
                    const TemplateParam& tp = a.tparams[i];
                    if (tp.is_pack) {  // `Args...`: all further arguments
                        std::vector<TemplateArg>& rest = packs[tp.name];
                        for (size_t j = i; j < args.size(); ++j) {
                            if (args[j].is_type != tp.is_type)
                                fail("`" + an + "`: argument " + std::to_string(j + 1) + " must be a " +
                                         (tp.is_type ? "type" : "constant"),
                                     asp);
                            rest.push_back(args[j]);
                        }
                        break;
                    }
                    if (i >= args.size()) {
                        if (!tp.def) fail("wrong number of template arguments for `" + an + "`", asp);
                        TemplateArg d = *tp.def;  // a default may use the parameters before it
                        if (d.is_type) d.type = subst_alias(d.type, b);
                        b[tp.name] = d;
                        continue;
                    }
                    if (args[i].is_type != tp.is_type || args[i].pack_expand)
                        fail("`" + an + "`: argument " + std::to_string(i + 1) + " must be a " +
                                 (tp.is_type ? "type" : "constant"),
                             asp);
                    b[tp.name] = args[i];
                }
                t = subst_alias(a.ty, b, packs);
            }
            vol = vol || t.vol;
            // `std::chrono::seconds::period`: a member type of the aliased instance
            if (t.kind == AType::TemplateId && !t.ctad && at(P::ColonColon) && peek(1).is_ident() &&
                aliases_.count(t.name + "::" + std::string(peek(1).text))) {
                bump();
                AType n = AType::simple(AType::Nested);
                n.inner = make_ref_count_ptr<const AType>(t);
                n.name = bump().text;
                t = n;
            }
        } else if (p.is_kw(Kw::Typename)) {
            error("dependent names (`typename T::...`) are not supported");
        } else if (is_class(p)) {
            t = AType::simple(AType::Class);
            t.name = qualified_class();
            // `D::type` with `using type = …;` in a base class of `D`
            if (at(P::ColonColon) && peek(1).is_ident() &&
                !aliases_.count(t.name + "::" + std::string(peek(1).text)) &&
                has_member_alias(t.name, std::string(peek(1).text))) {
                bump();
                AType n = AType::simple(AType::Nested);
                n.inner = make_ref_count_ptr<const AType>(t);
                n.name = bump().text;
                t = n;
            }
        } else if (is_class_template(p)) {
            // `std::pair p(1, 2);`: the arguments are deduced from the initializer (CTAD)
            t = AType::simple(AType::TemplateId);
            t.name = template_name();
            t.ctad = true;
        } else if (p.is_ident("ostream")) {
            bump();
            t = AType::simple(AType::Ostream);
        } else if (p.is_ident("string")) {
            error("`std::string` is not supported (use `const char*`)");
        } else if (p.is_ident()) {
            error("unknown type `" + std::string(p.text) + "`");
        } else {
            error("type expected, found " + p.describe());
        }
        if ((t.kind == AType::Class || t.kind == AType::TemplateId || t.kind == AType::Nested) && at(P::ColonColon) &&
            peek(1).is_ident() && peek(2).is_ident()) {
            std::string outer;
            for (size_t i = start; i < pos_; ++i) {
                if (toks_[i].space && i > start) outer += ' ';
                outer += toks_[i].raw;
            }
            if (t.kind == AType::Class) outer = t.name;
            Span sp = peek(1).span;
            fail("`" + outer + "` has no nested class `" + std::string(peek(1).text) + "`", sp);
        }
        cv(konst, vol);
        t.vol = vol;
        return {t, konst};
    }

    AType builtin_type() {
        Span sp = span();
        bool is_unsigned = false, is_signed = false, is_short = false, has_int = false;
        int longs = 0;
        std::optional<Kw> single;
        if (peek().is_ident("nullptr_t")) {
            bump();
            AType r = AType::simple(AType::Resolved);
            r.resolved = make_ref_count_ptr<const Type>(Type::nullptr_());
            return r;
        }
        while (is_type_keyword(peek())) {
            if (peek().is_ident("size_t")) {
                bump();
                if (is_unsigned || is_signed || is_short || longs || has_int || single)
                    fail("invalid type combination", sp);
                is_unsigned = true;
                longs = 1;
                break;
            }
            Kw k = bump().kw;
            switch (k) {
                case Kw::Unsigned: is_unsigned = true; break;
                case Kw::Signed: is_signed = true; break;
                case Kw::Short: is_short = true; break;
                case Kw::Long: ++longs; break;
                case Kw::Int: has_int = true; break;
                default:
                    if (single) fail("invalid type combination", sp);
                    single = k;
            }
        }
        if (is_unsigned && is_signed) fail("`signed` and `unsigned` at the same time", sp);
        bool mods = is_unsigned || is_signed || is_short || longs > 0;
        auto prim = [](Prim p) {
            AType t = AType::simple(AType::PrimT);
            t.prim = p;
            return t;
        };
        if (single) {
            switch (*single) {
                case Kw::Void:
                    if (!mods && !has_int) return AType::simple(AType::Void);
                    break;
                case Kw::Bool:
                    if (!mods && !has_int) return prim(Prim::Bool);
                    break;
                case Kw::Float:
                    if (!mods && !has_int) return prim(Prim::Float);
                    break;
                case Kw::Double:
                    // `operator""_m(long double)` must take `long double`: there it is `double`
                    if (longs > 0 && !literal_params_) fail("`long double` is not supported", sp);
                    if (longs == 1 && !is_short && !has_int) return prim(Prim::Double);
                    if (!mods && !has_int) return prim(Prim::Double);
                    break;
                case Kw::Char:
                    if (!is_short && longs == 0 && !has_int)
                        return prim(is_unsigned ? Prim::UChar : is_signed ? Prim::SChar : Prim::Char);
                    break;
                default: break;
            }
            fail("invalid type combination", sp);
        }
        if (is_short && longs == 0) return prim(is_unsigned ? Prim::UShort : Prim::Short);
        if (!is_short && longs == 1) return prim(is_unsigned ? Prim::ULong : Prim::Long);
        if (!is_short && longs == 2) return prim(is_unsigned ? Prim::ULLong : Prim::LLong);
        if (!is_short && longs == 0) return prim(is_unsigned ? Prim::UInt : Prim::Int);
        fail("invalid type combination", sp);
    }

    /// `*`, `* const` and `&` after the base type. Returns the type and whether
    /// the declared entity itself is `const`.
    std::pair<AType, bool> declarator_type(AType base, bool konst) {
        AType t = std::move(base);
        bool cur = konst;
        int levels = 0;
        for (;;) {
            if (member_ptr_prefix()) {  // `int S::*pm`
                AType c = member_class();
                t = member_ptr(std::move(t), std::move(c), cur);
                cur = false;
                bool v = false;
                cv(cur, v);
                continue;
            }
            if (!eat(P::Star)) break;
            if (++levels > kMaxPointerLevels)
                error("too many `*` (more than " + std::to_string(kMaxPointerLevels) +
                      " levels of pointers)");
            t = AType::wrap(AType::Ptr, t, cur);
            cur = false;
            cv(cur, t.vol);
        }
        if (eat(P::Amp)) {
            t = AType::wrap(AType::Ref, t, cur);
            cur = false;
        } else if (eat(P::AndAnd)) {  // rvalue reference `T&&`
            t = AType::wrap(AType::Ref, t, cur);
            t.rvalue = true;
            cur = false;
        }
        if (at(P::LParen) && (peek(1).is_p(P::Star) || member_ptr_prefix(1)) && paren_then_params())
            return {pointer_declarator(t), false};
        if (t.kind == AType::Ref && member_ptr_prefix())
            error("there are no pointers to members of reference type (`int& S::*`)");
        return {t, cur};
    }

    /// At `S::*` (also `ns::S::*`, or `T::*` with a template parameter): the position of the `*`
    size_t member_ptr_prefix(size_t k = 0) const {
        const Token& t = peek(k);
        size_t e = 0;
        if (is_class_template(t) && peek(k + 1).is_p(P::Lt)) {  // `Box<int>::*`
            e = skip_angles(k + 1);
            if (!e) return 0;
        } else if (is_class(t))
            e = class_chain(k);
        else if (is_type_param(t))
            e = k + 1;
        else
            return 0;
        return peek(e).is_p(P::ColonColon) && peek(e + 1).is_p(P::Star) ? e + 1 : 0;
    }
    /// Reads `S::*`: the class
    AType member_class() {
        AType c;
        if (is_type_param(peek())) {
            c = AType::simple(AType::TParam);
            c.name = std::string(bump().text);
        } else if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
            c = AType::simple(AType::TemplateId);
            c.name = template_name();
            c.targs = template_args();
        } else {
            c = AType::simple(AType::Class);
            c.name = qualified_class();
        }
        expect(P::ColonColon);
        expect(P::Star);
        return c;
    }
    static AType member_ptr(AType member, AType cls, bool konst) {
        AType m = AType::simple(AType::MemberPtr);
        m.inner = make_ref_count_ptr<const AType>(std::move(member));
        TemplateArg c;
        c.is_type = true;
        c.type = std::move(cls);
        m.targs.push_back(std::move(c));
        m.konst = konst;
        return m;
    }

    /// At `(`: is the matching `)` followed by `(` (as in `(*f)(int)`)?
    bool paren_then_params(size_t from = 0) const {
        int depth = 0;
        for (size_t k = from;; ++k) {
            const Token& t = peek(k);
            if (t.kind == TokKind::Eof) return false;
            if (t.is_p(P::LParen) || t.is_p(P::LBracket)) {
                ++depth;
            } else if (t.is_p(P::RParen) || t.is_p(P::RBracket)) {
                if (--depth == 0) return t.is_p(P::RParen) && peek(k + 1).is_p(P::LParen);
            }
        }
    }

    /// The declarator of a function pointer after its return type `ret`: `(*f)(int)`,
    /// `(*table[4])(int)`, `(*)(int)` (no name, as in a cast) or `(**pp)(int)`. The name is
    /// left for the next `ident()`; an array inside the parentheses is an array of pointers.
    AType pointer_declarator(AType ret) {
        expect(P::LParen);
        std::vector<std::optional<AType>> prefixes;  // `*` (nullopt) or `S::*` (the class)
        for (;;) {
            if (member_ptr_prefix())
                prefixes.emplace_back(member_class());
            else if (eat(P::Star))
                prefixes.emplace_back(std::nullopt);
            else
                break;
            bool c = false, v = false;
            cv(c, v);  // `(* const f)(int)`: a constant pointer (a top-level `const`)
            if (prefixes.size() > static_cast<size_t>(kMaxPointerLevels))
                error("too many `*` (more than " + std::to_string(kMaxPointerLevels) +
                      " levels of pointers)");
        }
        std::optional<std::string> name;
        if (peek().is_ident() && !peek(1).is_p(P::ColonColon)) name = std::string(bump().text);
        AType arr = array_suffix(AType::simple(AType::Void));
        if (at(P::LParen))
            error(
                "a function that returns a function pointer needs a type alias here (`using F = int "
                "(*)(int); F f(…)`)");
        expect(P::RParen);
        AType t = function_type(std::move(ret));
        bool const_method = eat_kw(Kw::Const);  // `int (S::*)(int) const`
        if (at(P::Amp) || at(P::AndAnd))
            error("pointers to methods with `&` or `&&` qualifiers are not supported");
        eat_kw(Kw::Noexcept);
        declarator_name_ = std::move(name);
        if (const_method && (prefixes.empty() || !prefixes.back()))
            error("only a pointer to a method can have `const` after its parameters");
        // the innermost (last) prefix applies first: `int (S::**pp)()` is a pointer to a member pointer
        for (size_t i = prefixes.size(); i-- > 0;) {
            if (prefixes[i])
                t = member_ptr(std::move(t), std::move(*prefixes[i]), std::exchange(const_method, false));
            else
                t = AType::wrap(AType::Ptr, t, false);
        }
        if (arr.kind == AType::Array) {
            arr.inner = make_ref_count_ptr<const AType>(std::move(t));
            return arr;
        }
        return t;
    }

    AType array_suffix(AType ty) {
        if (!eat(P::LBracket)) return ty;
        std::optional<uint64_t> len;
        std::string len_param;
        bool is_ty = false;
        ref_count_ptr<const Expr> len_expr;
        if (peek().kind == TokKind::Int && peek(1).is_p(P::RBracket)) {
            uint64_t v = bump().ival;
            if (v == 0) error("arrays of length 0 are not allowed");
            len = v;
        } else if (tparam_kind(peek(), is_ty) && !is_ty && peek(1).is_p(P::RBracket)) {
            len_param = bump().text;
        } else if (!at(P::RBracket)) {
            len_expr = share(cond());  // constant expression, e.g. `N + 1`
        }
        expect(P::RBracket);
        if (at(P::LBracket)) error("multidimensional arrays are not supported");
        AType a = AType::wrap(AType::Array, ty, false);
        a.vol = ty.vol;
        a.len = len;
        a.len_param = len_param;
        a.len_expr = len_expr;
        return a;
    }

    // ----- Functions -------------------------------------------------------

    std::vector<ParamDecl> params() {
        expect(P::LParen);
        std::vector<ParamDecl> out;
        if (peek().is_kw(Kw::Void) && peek(1).is_p(P::RParen)) bump();
        while (!at(P::RParen)) {
            ParamDecl p;
            p.span = span();
            auto [base, k0] = base_type(false);
            auto [ty, k] = declarator_type(base, k0);
            p.is_pack = eat(P::Ellipsis);
            if (declarator_name_) {
                p.name = take_declarator_name();
                if (ty.kind == AType::Array)
                    ty = AType::wrap(AType::Ptr, *ty.inner, false);  // `int (*fs[3])(int)`
            } else if (at(P::LParen) && peek(1).is_p(P::Star)) {
                error("pointers to arrays are not supported");
            }
            if (at(P::LParen) && peek(1).is_p(P::Amp)) {  // `T (&a)[N]`: reference to an array
                bump();
                bump();
                if (peek().is_ident()) p.name = bump().text;
                expect(P::RParen);
                if (!at(P::LBracket)) error("`[` expected: only references to arrays are supported here");
                ty = AType::wrap(AType::Ref, array_suffix(ty), false);
            } else {
                if (peek().is_ident()) p.name = bump().text;
                AType full = array_suffix(ty);
                if (full.kind == AType::Array) ty = AType::wrap(AType::Ptr, *full.inner, k);
            }
            p.ty = ty;
            p.konst = k;
            if (eat(P::Assign)) p.def = assign_rhs();  // also `Comp comp = {}`
            out.push_back(std::move(p));
            if (!eat(P::Comma)) break;
        }
        expect(P::RParen);
        return out;
    }

    /// Rest of a function starting at `(`: parameters, qualifiers, body.
    /// `noexcept` or `noexcept(expr)` after the parameters: a function that throws anyway is not
    /// terminated, unlike in C++. Only `std::is_nothrow_move_constructible` looks at it (`std::vector`
    /// moves its elements when it grows only if that does not throw): -1 none, 1 `noexcept` or
    /// `noexcept(true)`, 0 `noexcept(false)`, 2 another expression.
    int8_t skip_noexcept() {
        if (!eat_kw(Kw::Noexcept)) return -1;
        if (!at(P::LParen)) return 1;
        if (peek(2).is_p(P::RParen) && (peek(1).is_kw(Kw::True) || peek(1).is_kw(Kw::False))) {
            bool v = peek(1).is_kw(Kw::True);
            bump();
            bump();
            bump();
            return v ? 1 : 0;
        }
        int depth = 0;
        do {
            if (at(P::LParen))
                ++depth;
            else if (at(P::RParen))
                --depth;
            else if (peek().kind == TokKind::Eof)
                error("`)` expected");
            bump();
        } while (depth > 0);
        return 2;
    }

    bool literal_params_ = false;  // in the parameters of `operator""suffix`
    FuncDecl func_rest(FnName name, AType ret, Span sp) {
        struct Restore {
            bool& flag;
            bool old;
            ~Restore() { flag = old; }
        } restore{literal_params_, literal_params_};
        literal_params_ = name.is_operator && name.name.starts_with("\"\"");
        FuncDecl f;
        f.name = std::move(name);
        f.ret = std::move(ret);
        f.span = sp;
        f.params = params();
        f.is_const = eat_kw(Kw::Const);
        if (peek().is_ident("volatile")) error("`volatile` methods are not supported");
        skip_noexcept();
        if (f.ret.kind == AType::Auto && f.ret.name.empty() && eat(P::Arrow))
            f.ret = cast_type();  // `auto f() -> T`
        for (;;) {
            if (eat_kw(Kw::Override))
                f.is_override = true;
            else if (eat_word("final"))
                f.is_final = true;
            else
                break;
        }
        contracts(f.contracts);
        if (eat_word("requires")) f.constraint = requires_clause();
        contracts(f.contracts);
        if (eat(P::Assign)) {
            if (eat_kw(Kw::Delete)) {
                f.is_deleted = true;
                f.delete_reason = delete_reason();
                expect(P::Semi);
                return f;
            }
            const Token& t = bump();
            if (t.kind != TokKind::Int || t.ival != 0) error("only `= 0` and `= delete` are allowed here");
            f.is_pure = true;
        }
        if (eat(P::Semi)) return f;
        if (f.is_pure) error("`;` expected after `= 0`");
        f.body = std::make_unique<Block>(in_function(f.name.display(), sp, [&] { return block(); }));
        return f;
    }

    /// C++26 contracts after a function's declarator: `pre(cond)`, `post(cond)`, `post(r: cond)`.
    void contracts(std::vector<Contract>& out) {
        for (;;) {
            bool post = peek().is_ident("post");
            if (!(post || peek().is_ident("pre")) || !peek(1).is_p(P::LParen)) return;
            Contract c;
            c.post = post;
            c.span = span();
            bump();
            bump();
            if (post && peek().is_ident() && peek(1).is_p(P::Colon)) {
                c.result = std::string(bump().text);
                bump();
            }
            size_t from = pos_;
            c.cond = assign();
            c.text = source_text(from, pos_);
            expect(P::RParen);
            out.push_back(std::move(c));
        }
    }

    /// The tokens `from` … `to` (exclusive) as written (for messages at run time).
    std::string source_text(size_t from, size_t to) const {
        std::string s;
        for (size_t i = from; i < to && i < toks_.size(); ++i) {
            if (i > from && toks_[i].space) s += ' ';
            s += toks_[i].raw.empty() ? toks_[i].text : toks_[i].raw;
        }
        return s;
    }

    CtorDecl ctor_rest(Span sp) {
        CtorDecl c;
        c.span = sp;
        c.params = params();
        c.noexcept_spec = skip_noexcept();
        contracts(c.contracts);
        if (eat_word("requires")) c.constraint = requires_clause();
        contracts(c.contracts);
        if (eat(P::Assign)) {
            if (eat_kw(Kw::Delete)) {
                c.is_deleted = true;
                c.delete_reason = delete_reason();
            } else if (eat_kw(Kw::Default))
                c.is_default = true;
            else
                error("only `= default` and `= delete` are allowed here");
            expect(P::Semi);
            return c;
        }
        if (eat(P::Colon)) {
            do {
                MemInit mi;
                mi.span = span();
                mi.name = ident();
                if (at(P::Lt) && class_templates_.count(mi.name)) template_args();  // `Basis<T>(...)`
                if (at(P::LBrace)) {
                    mi.brace = true;
                    mi.args = brace_list();
                } else {
                    expect(P::LParen);
                    mi.args = call_args();
                }
                c.inits.push_back(std::move(mi));
            } while (eat(P::Comma));
        }
        if (eat(P::Semi)) {
            if (!c.inits.empty()) error("initializer list without a body");
            return c;
        }
        std::string cname = class_scope_.empty() ? std::string("") : last_component(class_scope_.back());
        c.body = std::make_unique<Block>(in_function(cname, sp, [&] { return block(); }));
        return c;
    }

    DtorDecl dtor_rest(bool is_virtual, Span sp) {
        DtorDecl d;
        d.span = sp;
        d.is_virtual = is_virtual;
        expect(P::LParen);
        expect(P::RParen);
        skip_noexcept();
        while (eat_kw(Kw::Override) || eat_word("final"))
            d.is_virtual = true;  // `~D() override`: the base destructor is virtual
        if (eat(P::Assign)) {
            if (!eat_kw(Kw::Default)) error("only `= default` is allowed here");
            expect(P::Semi);
            d.is_default = true;
            return d;
        }
        if (eat(P::Semi)) return d;
        std::string dname =
            "~" + (class_scope_.empty() ? std::string("") : last_component(class_scope_.back()));
        d.body = std::make_unique<Block>(in_function(dname, sp, [&] { return block(); }));
        return d;
    }

    // ----- Classes ---------------------------------------------------------

    /// `outer`: qualified name of the enclosing class (empty at top level).
    ClassDecl class_decl(bool is_template = false, const std::string& outer = "") {
        Nest nest(*this);
        ClassDecl c;
        c.span = span();
        const Token& head = bump();
        c.is_struct = head.is_kw(Kw::Struct);
        c.is_union = head.is_ident("union");
        while (peek().is_ident("alignas")) c.aligns.push_back(alignas_spec());
        c.name = ident();
        if (!outer.empty()) {
            c.name = outer + "::" + c.name;
        } else if (at(P::ColonColon)) {
            // `class Outer::Inner { ... };` – previously declared in `Outer`
            auto first = lookup_class(c.name);
            if (!first) error("`" + c.name + "` is not a known class");
            std::string q = *first;
            while (eat(P::ColonColon)) q += "::" + ident();
            if (!classes_.count(q)) fail("`" + q + "` is not declared in the enclosing class", c.span);
            c.name = q;
        } else if (at(P::Lt) && template_class(c.name)) {
            c.name = *template_class(c.name);  // specialization of a template of an enclosing namespace
        } else {
            c.name = qualify(c.name);
        }
        const std::string simple = last_component(c.name);
        if (at(P::Lt)) {
            if (!class_templates_.count(c.name)) {
                error("`" + c.name + "` is not a known class template – the primary template must come first");
            }
            if (!is_template) error("a specialization needs `template <...>` or `template <>` in front of it");
            c.spec_args = template_args();
            c.has_spec_args = true;
        }
        if (is_template) class_templates_.insert(c.name);
        else {
            classes_.insert(c.name);
            simple_class_names_.emplace(last_part(c.name));
        }
        std::optional<Inject> inject;
        if (is_template) inject.emplace(classes_, c.name, &simple_class_names_);
        if (c.has_spec_args && at(P::Semi)) error("forward declarations of specializations are not supported");
        if (eat(P::Semi)) {
            c.forward = true;
            return c;
        }
        if (peek().is_ident("final") && (peek(1).is_p(P::Colon) || peek(1).is_p(P::LBrace))) {
            bump();
            c.is_final = true;
        }
        Access default_access = c.is_struct || c.is_union ? Access::Public : Access::Private;
        if (c.is_union && at(P::Colon)) error("a union cannot have a base class");
        if (eat(P::Colon)) {
            do {
                BaseSpec b;
                b.access = default_access;
                if (peek().is_kw(Kw::Virtual)) error("virtual inheritance is not supported");
                if (eat_kw(Kw::Public))
                    b.access = Access::Public;
                else if (eat_kw(Kw::Protected))
                    b.access = Access::Protected;
                else if (eat_kw(Kw::Private))
                    b.access = Access::Private;
                if (peek().is_kw(Kw::Virtual)) error("virtual inheritance is not supported");
                b.span = span();
                if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
                    b.type = AType::simple(AType::TemplateId);
                    b.name = template_name();
                    b.type.name = b.name;
                    b.type.targs = template_args();
                } else if (is_type_param(peek())) {  // `struct overloaded : Ts...`
                    b.name = std::string(bump().text);
                    b.type = AType::simple(AType::TParam);
                    b.type.name = b.name;
                } else {
                    if (!is_class(peek()))
                        fail("unknown base class `" + std::string(peek().text) + "`", b.span);
                    b.name = qualified_class();
                    b.type = AType::simple(AType::Class);
                    b.type.name = b.name;
                }
                b.pack_expand = eat(P::Ellipsis);
                if (c.bases.empty()) class_base_[c.name] = b.name;
                c.bases.push_back(std::move(b));
            } while (eat(P::Comma));
        }
        expect(P::LBrace);
        ScopeGuard scope(class_scope_, c.name);
        class_decls_.push_back(&c);
        struct PopDecl {
            std::vector<ClassDecl*>& v;
            ~PopDecl() { v.pop_back(); }
        } pop_decl{class_decls_};
        prescan_member_templates();
        Access access = default_access;
        while (!eat(P::RBrace)) {
            if (peek().kind == TokKind::Eof) error("`}` missing at the end of the class");
            if (peek().is_kw(Kw::Public) || peek().is_kw(Kw::Protected) || peek().is_kw(Kw::Private)) {
                Kw k = bump().kw;
                access = k == Kw::Public ? Access::Public : k == Kw::Protected ? Access::Protected : Access::Private;
                expect(P::Colon);
                continue;
            }
            if (eat(P::Semi)) continue;
            attempt([&] { member(simple, c.name, access, c.members); });
        }
        if (c.is_union) {  // all fields share their storage: one anonymous union
            int group = ++union_groups_;
            for (auto& m : c.members) {
                if (m.kind != MK::Field || m.is_static) continue;
                if (m.union_group) fail("an anonymous union inside a union is not supported", m.span);
                m.union_group = group;
            }
        }
        if (peek().is_ident())
            error("declaring variables together with a class is not supported (`};` expected)");
        expect(P::Semi);
        return c;
    }

    /// Record the names of all member templates in the class body in advance: method bodies
    /// may, as in C++, call member templates that are declared later.
    void prescan_member_templates() {
        int depth = 1;
        for (size_t k = 0; depth > 0 && peek(k).kind != TokKind::Eof; ++k) {
            const Token& t = peek(k);
            if (t.is_p(P::LBrace)) ++depth;
            if (t.is_p(P::RBrace)) --depth;
            if (depth != 1 || !t.is_kw(Kw::Template)) continue;
            for (size_t j = k + 1; peek(j).kind != TokKind::Eof && !peek(j).is_p(P::LBrace) && !peek(j).is_p(P::Semi); ++j) {
                if (peek(j).is_ident() && peek(j + 1).is_p(P::LParen)) {
                    member_templates_.emplace(peek(j).text);
                    break;
                }
            }
        }
    }

    /// C++26 `= delete("reason")`: the reason after `delete`, empty if there is none.
    std::string delete_reason() {
        std::string reason;
        if (!eat(P::LParen)) return reason;
        if (peek().kind != TokKind::Str) error("the reason of `= delete` must be a string literal");
        while (peek().kind == TokKind::Str) reason += bump().text;
        expect(P::RParen);
        return reason;
    }

    bool at_static_assert() const { return peek().is_ident("static_assert") && peek(1).is_p(P::LParen); }

    /// `static_assert(cond, "message");` at peek(0): the condition; the message (with its escapes,
    /// empty if there is none) goes to `msg`.
    ExprP static_assert_rest(std::string& msg) {
        bump();
        expect(P::LParen);
        ExprP c = assign();
        if (eat(P::Comma)) {
            if (peek().kind == TokKind::Str && peek(1).is_p(P::RParen)) {
                while (peek().kind == TokKind::Str) msg += bump().text;
            } else {
                // C++26: a message made by the program (an object with `size()` and `data()`);
                // cpp2c takes the text of one made from a string literal
                Span ms = span();
                ExprP m = assign();
                const Expr* e = m.get();
                while ((e->kind == EK::Construct || e->kind == EK::Call) && e->args.size() == 1)
                    e = e->args[0].get();
                if (e->kind != EK::Str) {
                    fail(
                        "cpp2c supports a `static_assert` message only from a string literal "
                        "(`\"…\"`, `std::string_view(\"…\")`, `\"…\"sv`)",
                        ms);
                }
                msg = e->s1;
            }
        }
        expect(P::RParen);
        expect(P::Semi);
        return c;
    }

    void member(const std::string& cls, const std::string& qual, Access access, std::vector<Member>& out) {
        Span sp = span();
        if (eat_word("typedef")) return typedef_rest();
        if (at_static_assert()) {
            Member m;
            m.kind = MK::StaticAssert;
            m.access = access;
            m.span = sp;
            m.cond = share(static_assert_rest(m.name));
            out.push_back(std::move(m));
            return;
        }
        if (at_enum_def()) {
            if (class_templates_.count(qual)) {
                // the same enum in all instances (`B<int>::K` is `B<double>::K`)
                if (auto d = enum_decl("class templates"); !d->opaque) local_enums_.push_back(d);
                return;
            }
            Member m;
            m.kind = MK::Enum;
            m.access = access;
            m.span = sp;
            m.enm = enum_decl();
            if (m.enm->opaque) error("enums of classes cannot be declared without their values");
            out.push_back(std::move(m));
            return;
        }
        if (peek().is_kw(Kw::Using) && peek(1).is_ident() && peek(2).is_p(P::Assign)) {
            bump();
            std::string n = ident();
            bump();
            return using_alias(n, {}, sp);
        }
        if (eat_kw(Kw::Using)) {  // `using Base::name;`, `using Base::Base;`, `using Ts::operator()...;`
            eat_kw(Kw::Typename);
            Member m;
            m.kind = MK::Using;
            m.access = access;
            m.span = sp;
            if (is_type_param(peek())) {
                m.using_base = AType::simple(AType::TParam);
                m.using_base.name = std::string(bump().text);
            } else if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
                m.using_base = AType::simple(AType::TemplateId);
                m.using_base.name = template_name();
                m.using_base.targs = template_args();
            } else if (is_class(peek())) {
                m.using_base = AType::simple(AType::Class);
                m.using_base.name = qualified_class();
            } else {
                error("`using` in a class needs a base class: `using Base::name;`");
            }
            expect(P::ColonColon);
            m.name = fn_name().display();
            m.pack_expand = eat(P::Ellipsis);
            expect(P::Semi);
            out.push_back(std::move(m));
            return;
        }
        if (peek().is_ident("union") && peek(1).is_p(P::LBrace)) {
            // anonymous union: its fields share their storage
            bump();
            expect(P::LBrace);
            int group = ++union_groups_;
            while (!at(P::RBrace) && peek().kind != TokKind::Eof) {
                size_t before = out.size();
                member(cls, qual, access, out);
                for (size_t k = before; k < out.size(); ++k) {
                    if (out[k].kind != MK::Field || out[k].is_static) {
                        fail("an anonymous union can only contain fields", out[k].span);
                    }
                    out[k].union_group = group;
                }
            }
            expect(P::RBrace);
            if (!at(P::Semi)) error("`;` expected after an anonymous union");
            expect(P::Semi);
            return;
        }
        if (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct) ||
            (peek().is_ident("union") && peek(1).is_ident())) {
            Member m;
            m.kind = MK::Nested;
            m.access = access;
            m.span = sp;
            m.nested = make_ref_count_ptr<ClassDecl>(class_decl(false, qual));
            out.push_back(std::move(m));
            return;
        }
        if (eat_kw(Kw::Template)) {
            expect(P::Lt);
            tparams_.emplace_back();
            std::vector<TemplateParam> tp;
            std::vector<ExprP> param_constraints;
            if (template_params(tp, &param_constraints))
                error("explicit specializations of member templates are not supported");
            ExprP head = head_constraint(param_constraints);
            if (peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct)) {
                error("member class templates (nested classes) are not supported");
            }
            if (peek().is_kw(Kw::Friend)) error("`friend` templates are not supported");
            // make the name known in advance, so that `f<T>(...)` also works in its own body
            for (size_t k = 0; peek(k).kind != TokKind::Eof && !peek(k).is_p(P::LParen); ++k) {
                if (peek(k).is_ident() && peek(k + 1).is_p(P::LParen)) member_templates_.emplace(peek(k).text);
            }
            size_t before = out.size();
            member(cls, qual, access, out);
            tparams_.pop_back();
            if (out.size() != before + 1 || !(out.back().kind == MK::Method || out.back().kind == MK::Ctor)) {
                fail("only methods and constructors can be member templates", sp);
            }
            Member& m = out.back();
            if (m.kind == MK::Method && m.func.is_virtual) fail("member templates cannot be `virtual`", sp);
            if (m.kind == MK::Method) member_templates_.insert(m.func.name.display());
            if (m.kind == MK::Method)
                m.func.constraint = conj(std::move(head), std::move(m.func.constraint));
            else
                m.ctor.constraint = conj(std::move(head), std::move(m.ctor.constraint));
            m.tparams = std::move(tp);
            return;
        }
        if (eat_kw(Kw::Friend)) {
            Member m;
            m.span = sp;
            m.access = access;
            if (eat_kw(Kw::Class) || eat_kw(Kw::Struct)) {
                m.kind = MK::FriendClass;
                m.span = span();
                m.name = ident();
                expect(P::Semi);
            } else {
                auto [base, k0] = base_type(false);
                auto [ty, k] = declarator_type(base, k0);
                (void)k;
                m.kind = MK::FriendFunction;
                m.func = func_rest(fn_name(), ty, sp);
            }
            out.push_back(std::move(m));
            return;
        }
        Specifiers spec = specifiers();
        if (eat(P::Tilde)) {
            if (ident() != cls) error("destructor must be named `~" + cls + "`");
            Member m;
            m.kind = MK::Dtor;
            m.access = access;
            m.span = sp;
            m.dtor = dtor_rest(spec.is_virtual, sp);
            out.push_back(std::move(m));
            return;
        }
        if (peek().is_ident(cls) && peek(1).is_p(P::LParen)) {
            bump();
            if (spec.is_virtual || spec.is_static) error("constructors cannot be `virtual` or `static`");
            Member m;
            m.kind = MK::Ctor;
            m.access = access;
            m.span = sp;
            m.ctor = ctor_rest(sp);
            m.ctor.is_explicit = spec.is_explicit;
            out.push_back(std::move(m));
            return;
        }
        if (peek().is_kw(Kw::Operator) && peek(1).is_kw(Kw::Bool)) {
            // conversion operator `operator bool()`: no return type in front, it returns `bool`
            bump();
            bump();
            FnName name;
            name.is_operator = true;
            name.name = " bool";  // displayed as `operator bool`
            AType b = AType::simple(AType::PrimT);
            b.prim = Prim::Bool;
            Member m;
            m.kind = MK::Method;
            m.access = access;
            m.span = sp;
            m.func = func_rest(name, b, sp);
            if (!m.func.params.empty()) fail("`operator bool` takes no parameters", sp);
            m.func.is_explicit = spec.is_explicit;
            out.push_back(std::move(m));
            return;
        }
        if (peek().is_kw(Kw::Operator) &&
            ((peek(1).kind == TokKind::Kw && (is_type_keyword(peek(1)) || peek(1).kw == Kw::Const)) ||
             (peek(1).is_ident() && !peek(1).is_ident("new") && !peek(1).is_ident("delete")))) {
            // conversion operator `operator T()`, `operator const char*()`: returns that type.
            // All of them are named `operator cast` (one per class, apart from `operator bool`).
            bump();
            auto [cb, ck] = base_type(false);
            auto [cty, ckonst] = declarator_type(cb, ck);
            (void)ckonst;
            FnName name;
            name.is_operator = true;
            name.name = " cast";
            Member m;
            m.kind = MK::Method;
            m.access = access;
            m.span = sp;
            m.func = func_rest(name, cty, sp);
            if (!m.func.params.empty()) fail("a conversion operator takes no parameters", sp);
            m.func.is_explicit = spec.is_explicit;
            out.push_back(std::move(m));
            return;
        }
        auto [base, k0] = base_type(false);
        auto [ty, konst] = declarator_type(base, k0);
        FnName name = fn_name();
        if (at(P::LParen)) {
            Member m;
            m.kind = MK::Method;
            m.access = access;
            m.span = sp;
            m.func = func_rest(name, ty, sp);
            m.func.is_virtual = spec.is_virtual;
            m.func.is_static = spec.is_static;
            m.func.is_explicit = spec.is_explicit;
            if (spec.is_mutable || spec.is_extern || spec.is_thread_local)
                fail("methods cannot be `mutable`, `extern` or `thread_local`", sp);
            if (!spec.aligns.empty()) fail("`alignas` is not allowed for functions", sp);
            if (m.func.is_pure && !m.func.is_virtual) fail("`= 0` only for virtual methods", sp);
            out.push_back(std::move(m));
            return;
        }
        if (name.is_operator) error("`(` expected");
        if (spec.is_virtual) error("fields cannot be `virtual`");
        if (spec.is_mutable && (spec.is_static || konst))
            error("a `mutable` field cannot be `static` or `const`");
        if (spec.is_extern) error("fields cannot be `extern`");
        if (spec.is_thread_local)
            error("`thread_local` fields are not supported (use a `thread_local` global)");
        for (auto& d :
             var_decls_rest(name.name, ty, konst || spec.is_constexpr, base, k0 || spec.is_constexpr, sp)) {
            Member m;
            m.kind = MK::Field;
            m.access = access;
            m.span = d.span;
            m.is_static = spec.is_static;
            d.is_mutable = spec.is_mutable;
            d.aligns = spec.aligns;
            m.decl = std::move(d);
            out.push_back(std::move(m));
        }
    }

    // ----- Declarations ----------------------------------------------------

    /// Remaining declarators starting at the name of the first one: `a = 1, *b, c[3];`
    std::vector<VarDecl> var_decls_rest(std::string first, AType first_ty, bool first_konst,
                                        const AType& base, bool base_konst, Span sp) {
        std::vector<VarDecl> out;
        std::string name = std::move(first);
        AType ty = std::move(first_ty);
        bool konst = first_konst;
        Span dspan = sp;
        for (;;) {
            VarDecl d;
            d.name = name;
            d.ty = array_suffix(ty);
            d.konst = konst;
            d.span = dspan;
            d.init = init();
            out.push_back(std::move(d));
            if (!eat(P::Comma)) break;
            dspan = span();
            auto [t, k] = declarator_type(base, base_konst);
            ty = t;
            konst = k;
            name = ident();
        }
        expect(P::Semi);
        return out;
    }

    Init init() {
        Init i;
        if (eat(P::Assign)) {
            if (at(P::LBrace)) {
                i.kind = Init::Brace;
                i.list = brace_list();
            } else {
                i.kind = Init::Assign;
                i.expr = assign();
            }
        } else if (at(P::LParen)) {
            Span sp = span();
            bump();
            i.kind = Init::Paren;
            i.list = call_args();
            if (i.list.empty()) {
                fail("`T x();` declares a function in C++ – use `T x;` or `T x{};`", sp);
            }
        } else if (at(P::LBrace)) {
            i.kind = Init::Brace;
            i.list = brace_list();
        }
        return i;
    }

    /// List element, possibly as a pack expansion `pattern...`.
    ExprP list_item() {
        ExprP e = assign();
        if (!at(P::Ellipsis)) return e;
        ExprP x = mk(EK::PackExpand, bump().span);
        x->a = std::move(e);
        return x;
    }

    std::vector<ExprP> brace_list() {
        Nest nest(*this);
        expect(P::LBrace);
        std::vector<ExprP> items;
        while (!at(P::RBrace)) {
            if (at(P::LBrace)) {  // `{{"a", 1}, {"b", 2}}`: each inner list initializes an element
                ExprP b = mk(EK::BraceList, span());
                b->args = brace_list();
                items.push_back(std::move(b));
            } else {
                items.push_back(list_item());
            }
            if (!eat(P::Comma)) break;
        }
        expect(P::RBrace);
        return items;
    }

    /// Arguments up to `)` (the opening parenthesis has already been read).
    std::vector<ExprP> call_args() {
        std::vector<ExprP> args;
        while (!at(P::RParen)) {
            if (at(P::LBrace)) {  // `f({1, 2})`: initializes the parameter
                ExprP b = mk(EK::BraceList, span());
                b->args = brace_list();
                args.push_back(std::move(b));
                if (!eat(P::Comma)) break;
                continue;
            }
            args.push_back(list_item());
            if (!eat(P::Comma)) break;
        }
        expect(P::RParen);
        return args;
    }

    // ----- Statements ------------------------------------------------------

    Block block() {
        Block b;
        local_aliases_.emplace_back();
        struct Pop {
            std::vector<std::map<std::string, Alias, std::less<>>>& v;
            ~Pop() { v.pop_back(); }
        } pop{local_aliases_};
        b.span = expect(P::LBrace);
        while (!eat(P::RBrace)) {
            if (peek().kind == TokKind::Eof) error("`}` missing");
            attempt([&] { b.stmts.push_back(stmt()); });
        }
        return b;
    }

    bool is_decl_start() const {
        const Token& t = peek();
        if (t.kind == TokKind::Kw) {
            return is_type_keyword(t) || t.kw == Kw::Const || t.kw == Kw::Auto || t.kw == Kw::Static ||
                   t.kw == Kw::Typename;
        }
        if (t.is_ident("constexpr") || t.is_ident("constinit") || t.is_ident("volatile") ||
            t.is_ident("alignas") || t.is_ident("extern") || t.is_ident("thread_local") ||
            (t.is_ident("decltype") && peek(1).is_p(P::LParen)) || constrained_auto())
            return true;
        auto decl_follows_tok = [](const Token& n) {
            return n.is_ident() || n.is_p(P::Star) || n.is_p(P::Amp) || n.is_p(P::AndAnd) ||
                   n.is_kw(Kw::Const);
        };
        // also `Point (*make)(int)`: a function pointer (not a constructor call)
        auto decl_follows = [&](size_t k) {
            return decl_follows_tok(peek(k)) ||
                   (peek(k).is_p(P::LParen) && (peek(k + 1).is_p(P::Star) || member_ptr_prefix(k + 1)) &&
                    paren_then_params(k));
        };
        // read `A::Unknown x;` as a declaration, so that the message fits
        auto unknown_nested = [&](size_t k) {
            return peek(k).is_p(P::ColonColon) && peek(k + 1).is_ident() && peek(k + 2).is_ident();
        };
        if (is_class(t)) {
            size_t k = class_chain(0);
            return decl_follows(k) || unknown_nested(k);
        }
        if (is_type_param(t)) return decl_follows(1);
        if (is_enum(t)) return decl_follows(1);
        if (t.is_ident("enum")) return is_enum(peek(1));
        if (is_alias(t)) {
            size_t k = peek(1).is_p(P::Lt) ? skip_angles(1) : 1;
            return k && decl_follows(k);
        }
        if (is_class_template(t) && peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            std::string rel(t.text);  // `List<int>::Node k;`
            while (k && peek(k).is_p(P::ColonColon) && peek(k + 1).is_ident() && classes_.count(rel + "::" + std::string(peek(k + 1).text))) {
                rel += "::" + std::string(peek(k + 1).text);
                k += 2;
            }
            if (k && is_member_type(t, k)) k += 2;  // `remove_reference<int>::type x;`
            return k && (decl_follows(k) || unknown_nested(k));
        }
        if (t.is_ident("ostream")) return peek(1).is_p(P::Amp);
        // `Type name` – even for an unknown type, so that the message fits
        if (t.is_ident()) return peek(1).is_ident();
        return false;
    }

    /// `for_init`: in the parentheses of `for`, where `T x : range` starts a range-based loop.
    StmtP decl_stmt(bool for_init = false) {
        Span ssp = span();
        bool maybe_unused = peek().maybe_unused;
        Specifiers spec = specifiers();
        bool is_static = spec.is_static || spec.is_thread_local;  // a `thread_local` local is static
        if (is_static && for_init)
            error(spec.is_thread_local ? "`thread_local` is not allowed here"
                                       : "`static` is not allowed here");
        if (spec.is_virtual || spec.is_explicit || spec.is_mutable)
            fail("this specifier is not allowed here", ssp);
        Span sp = span();
        auto [base, k0] = base_type(false);
        auto [ty, k] = declarator_type(base, k0);
        std::vector<std::pair<std::string, Span>> bindings;
        std::string name;
        if (at(P::LBracket)) {  // structured binding `auto& [a, b] = x;`
            bool is_auto = ty.kind == AType::Auto || (ty.kind == AType::Ref && ty.inner->kind == AType::Auto);
            if (!is_auto) fail("a structured binding must be declared with `auto`", sp);
            if (is_static) fail("a `static` or `thread_local` structured binding is not supported", ssp);
            if (!spec.aligns.empty()) fail("`alignas` is not allowed here", ssp);
            bindings = binding_names();
            name = "__bind" + std::to_string(++binding_counter_);
        } else {
            name = ident();
        }
        if (at(P::Colon)) {
            if (!for_init) error("`:` is only allowed in a range-based `for`");
            if (!spec.aligns.empty()) fail("`alignas` is not allowed here", ssp);
            auto s = make_arena_unique<Stmt>();
            s->kind = SK::ForRange;
            s->span = sp;
            VarDecl d;
            d.name = name;
            d.ty = ty;
            d.konst = k || spec.is_constexpr;  // `template for (constexpr auto m : …)`
            d.maybe_unused = maybe_unused;
            d.bindings = std::move(bindings);
            d.span = sp;
            s->decls.push_back(std::move(d));
            return s;
        }
        auto s = make_arena_unique<Stmt>();
        s->kind = SK::Decl;
        s->span = sp;
        if (!bindings.empty()) {
            VarDecl d;
            d.name = name;
            d.ty = ty;
            d.konst = k || spec.is_constexpr;  // C++26 `constexpr auto [a, b] = …;`
            d.maybe_unused = maybe_unused;
            d.span = sp;
            d.bindings = std::move(bindings);
            d.init = init();
            if (d.init.kind == Init::None) fail("a structured binding needs an initializer", sp);
            if (spec.is_extern) fail("a structured binding cannot be `extern`", ssp);
            expect(P::Semi);
            s->decls.push_back(std::move(d));
            return s;
        }
        s->decls = var_decls_rest(name, ty, k || spec.is_constexpr, base, k0, sp);
        if (spec.is_extern) {  // `extern int x;` in a block: names the global variable
            for (auto& d : s->decls)
                if (d.init.kind != Init::None)
                    fail("an `extern` variable in a block cannot be initialized", d.span);
            s->decls.clear();
            s->kind = SK::Empty;
            return s;
        }
        for (auto& d : s->decls) {
            d.is_static = is_static;
            d.is_thread_local = spec.is_thread_local;
            d.aligns = spec.aligns;
            d.maybe_unused = maybe_unused;
        }
        return s;
    }

    /// `[a, b, c]` of a structured binding (at `[`); attributes after the names are removed.
    std::vector<std::pair<std::string, Span>> binding_names() {
        std::vector<std::pair<std::string, Span>> bindings;
        expect(P::LBracket);
        do {
            Span bsp = span();
            std::string b = ident();
            for (const auto& [other, osp] : bindings)
                if (other == b && b != "_") fail("`" + b + "` appears twice in the structured binding", bsp);
            bindings.emplace_back(b, bsp);
        } while (eat(P::Comma));
        expect(P::RBracket);
        return bindings;
    }

    /// Condition of `if`/`switch` after `(`: `cond`, `T x = v` (the condition is `x`), or with an
    /// init statement `init; cond` (C++17). Returns the declaration or init statement, if any.
    StmtP condition(ExprP& cond) {
        StmtP pre;
        Span sp = span();
        if (is_decl_start()) {
            auto [base, k0] = base_type(false);
            auto [ty, k] = declarator_type(base, k0);
            VarDecl d;
            d.span = sp;
            if (at(P::LBracket)) {  // C++26: `if (auto [a, b] = f())`, the condition is the object
                bool is_auto =
                    ty.kind == AType::Auto || (ty.kind == AType::Ref && ty.inner->kind == AType::Auto);
                if (!is_auto) fail("a structured binding must be declared with `auto`", sp);
                d.bindings = binding_names();
                d.name = "__bind" + std::to_string(++binding_counter_);
                d.ty = ty;
                d.konst = k;
                d.init = init();
                if (d.init.kind == Init::None) fail("a structured binding needs an initializer", sp);
            } else {
                d.name = ident();
                d.ty = ty;
                d.konst = k;
                d.init = init();
            }
            pre = make_arena_unique<Stmt>();
            pre->kind = SK::Decl;
            pre->span = sp;
            if (at(P::Comma)) error("only one variable can be declared in a condition");
            if (!at(P::Semi)) {
                if (d.init.kind == Init::None)
                    error("a variable declared in a condition must be initialized");
                cond = mk(EK::Name, sp);
                cond->s1 = d.name;
                pre->decls.push_back(std::move(d));
                return pre;
            }
            pre->decls.push_back(std::move(d));
        } else if (!at(P::Semi)) {
            ExprP e = expr();
            if (!at(P::Semi)) {
                cond = std::move(e);
                return nullptr;
            }
            pre = make_arena_unique<Stmt>();
            pre->kind = SK::Expr;
            pre->span = sp;
            pre->e = std::move(e);
        } else {
            pre = make_arena_unique<Stmt>();
            pre->kind = SK::Empty;
            pre->span = sp;
        }
        expect(P::Semi);
        if (is_decl_start()) {  // `if (init; T x = v)`
            ExprP inner;
            StmtP d = condition(inner);
            auto b = make_arena_unique<Stmt>();
            b->kind = SK::Block;
            b->span = sp;
            b->block.span = sp;
            b->block.stmts.push_back(std::move(pre));
            b->block.stmts.push_back(std::move(d));
            cond = std::move(inner);
            return b;
        }
        cond = expr();
        return pre;
    }

    /// `{ pre; s }`: the names declared in `pre` live as long as the statement `s`.
    static StmtP with_init(StmtP pre, StmtP s) {
        if (!pre) return s;
        auto b = make_arena_unique<Stmt>();
        b->kind = SK::Block;
        b->span = s->span;
        b->block.span = s->span;
        if (pre->kind == SK::Block) {
            for (auto& x : pre->block.stmts) b->block.stmts.push_back(std::move(x));
        } else {
            b->block.stmts.push_back(std::move(pre));
        }
        b->block.stmts.push_back(std::move(s));
        return b;
    }

    StmtP stmt() {
        Nest nest(*this);
        auto s = make_arena_unique<Stmt>();
        s->span = span();
        if (at(P::LBrace)) {
            s->kind = SK::Block;
            s->block = block();
            return s;
        }
        if (eat(P::Semi)) {
            s->kind = SK::Empty;
            return s;
        }
        if (eat_kw(Kw::Using)) {  // `using namespace a;` / `using a::f;` / `using T = int;`
            using_rest();
            s->kind = SK::Empty;
            return s;
        }
        if (eat_word("typedef")) {
            typedef_rest();
            s->kind = SK::Empty;
            return s;
        }
        if (at_static_assert()) {
            s->kind = SK::StaticAssert;
            s->e = static_assert_rest(s->label);
            return s;
        }
        if (peek().is_ident("contract_assert") && peek(1).is_p(P::LParen)) {  // C++26
            bump();
            bump();
            s->kind = SK::ContractAssert;
            size_t from = pos_;
            s->e = assign();
            s->label = source_text(from, pos_);
            expect(P::RParen);
            expect(P::Semi);
            return s;
        }
        if ((peek().is_kw(Kw::Class) || peek().is_kw(Kw::Struct) || peek().is_ident("union")) &&
            peek(1).is_ident() &&
            (peek(2).is_p(P::LBrace) || peek(2).is_p(P::Colon) || peek(2).is_ident("final"))) {
            // a local class: `main()::P`, declared after the function's item
            if (fn_scopes_.empty()) error("a class cannot be declared here");
            if (classes_.count(fn_scopes_.back().name + "::" + std::string(peek(1).text)))
                fail("class `" + std::string(peek(1).text) +
                         "` is defined twice in this function (cpp2c does not support local classes of the "
                         "same "
                         "name in different blocks of one function)",
                     peek(1).span);
            if (!tparams_.empty())
                error(
                    "classes inside templates (function templates, methods of class templates, generic "
                    "lambdas) are not supported");
            FnScope f = fn_scopes_.back();
            ClassDecl c = class_decl(false, f.name);
            c.is_local = true;
            c.local_fn = f.span;
            local_classes_.push_back(std::move(c));
            s->kind = SK::Empty;
            return s;
        }
        if (at_enum_def()) {
            // declared before the function (in the enclosing namespace or class)
            if (auto d = enum_decl("functions"); !d->opaque) local_enums_.push_back(d);
            s->kind = SK::Empty;
            return s;
        }
        if (eat_kw(Kw::If)) {
            s->kind = SK::If;
            s->flag = eat_word("constexpr");
            expect(P::LParen);
            StmtP pre = condition(s->e);
            expect(P::RParen);
            s->s1 = stmt();
            if (eat_kw(Kw::Else)) s->s2 = stmt();
            return with_init(std::move(pre), std::move(s));
        }
        if (eat_word("switch")) {
            s->kind = SK::Switch;
            expect(P::LParen);
            StmtP pre = condition(s->e);
            expect(P::RParen);
            s->s1 = stmt();
            return with_init(std::move(pre), std::move(s));
        }
        if (eat_word("case")) {
            s->kind = SK::Case;
            s->e = cond();
            expect(P::Colon);
            return s;
        }
        if (peek().is_kw(Kw::Default) && peek(1).is_p(P::Colon)) {
            bump();
            bump();
            s->kind = SK::Case;
            s->flag = true;
            return s;
        }
        if (eat_word("goto")) {
            s->kind = SK::Goto;
            s->label = ident();
            expect(P::Semi);
            return s;
        }
        if (peek().is_ident() && peek(1).is_p(P::Colon)) {  // `label:`
            s->kind = SK::Label;
            s->label = std::string(bump().text);
            bump();
            return s;
        }
        if (eat_kw(Kw::While)) {
            s->kind = SK::While;
            expect(P::LParen);
            s->e = expr();
            expect(P::RParen);
            s->s1 = stmt();
            return s;
        }
        if (eat_kw(Kw::Do)) {
            s->kind = SK::DoWhile;
            s->s1 = stmt();
            if (!eat_kw(Kw::While)) error("`while` expected after `do` body");
            expect(P::LParen);
            s->e = expr();
            expect(P::RParen);
            expect(P::Semi);
            return s;
        }
        if (peek().is_kw(Kw::Template) && peek(1).is_kw(Kw::For)) {  // C++26 expansion statement
            bump();
            StmtP r = stmt();
            if (r->kind != SK::ForRange)
                fail("`template for` needs a range: `template for (auto x : range)`", s->span);
            r->flag = true;
            return r;
        }
        if (eat_kw(Kw::For)) {
            s->kind = SK::For;
            expect(P::LParen);
            if (!eat(P::Semi)) {
                if (is_decl_start()) {
                    s->s1 = decl_stmt(true);
                    if (s->s1->kind == SK::ForRange) {  // `for (T x : range) body`
                        StmtP r = std::move(s->s1);
                        expect(P::Colon);
                        if (at(P::LBrace)) {  // `for (int x : {1, 2, 3})`
                            r->e = mk(EK::BraceList, span());
                            r->e->args = brace_list();
                        } else {
                            r->e = expr();
                        }
                        expect(P::RParen);
                        r->s2 = stmt();
                        return r;
                    }
                } else {
                    auto init = make_arena_unique<Stmt>();
                    init->kind = SK::Expr;
                    init->span = span();
                    init->e = expr();
                    expect(P::Semi);
                    s->s1 = std::move(init);
                }
            }
            if (!at(P::Semi)) s->e = expr();
            expect(P::Semi);
            if (!at(P::RParen)) s->step = expr();
            expect(P::RParen);
            s->s2 = stmt();
            return s;
        }
        if (eat_kw(Kw::Break)) {
            s->kind = SK::Break;
            expect(P::Semi);
            return s;
        }
        if (eat_kw(Kw::Continue)) {
            s->kind = SK::Continue;
            expect(P::Semi);
            return s;
        }
        if (eat_kw(Kw::Try)) {
            s->kind = SK::Try;
            if (!at(P::LBrace)) error("`{` expected after `try`");
            s->block = block();
            if (!peek().is_kw(Kw::Catch)) error("`catch` expected after the `try` block");
            while (peek().is_kw(Kw::Catch)) {
                Catch c;
                c.span = span();
                bump();
                expect(P::LParen);
                if (eat(P::Ellipsis)) {
                    c.all = true;
                } else {
                    auto [base, k0] = base_type(false);
                    auto [t, k] = declarator_type(base, k0);
                    c.param.ty = t;
                    c.param.konst = k;
                    c.param.span = c.span;
                    if (peek().is_ident()) c.param.name = ident();
                }
                expect(P::RParen);
                if (!at(P::LBrace)) error("`{` expected after `catch (...)`");
                c.body = block();
                if (c.all && peek().is_kw(Kw::Catch)) error("`catch (...)` must be the last handler");
                s->catches.push_back(std::move(c));
            }
            return s;
        }
        if (eat_kw(Kw::CoYield)) {  // only as a statement of its own: `co_yield e;`
            s->kind = SK::CoYield;
            s->e = expr();
            expect(P::Semi);
            return s;
        }
        if (eat_kw(Kw::CoReturn)) {
            s->kind = SK::CoReturn;
            if (!at(P::Semi))
                error("`co_return` with a value is not supported (a `std::generator` returns nothing)");
            expect(P::Semi);
            return s;
        }
        if (eat_kw(Kw::Return)) {
            s->kind = SK::Return;
            if (!at(P::Semi)) {
                if (at(P::LBrace)) {  // `return {...};`: kept as the initializer of decls[0]
                    VarDecl d;
                    d.span = span();
                    d.init.kind = Init::Brace;
                    d.init.list = brace_list();
                    s->decls.push_back(std::move(d));
                } else {
                    // `return (x);`: parenthesized as a whole (for `decltype(auto)`: a reference)
                    if (at(P::LParen)) {
                        int depth = 0;
                        size_t k = 0;
                        for (;; ++k) {
                            if (peek(k).kind == TokKind::Eof) break;
                            if (peek(k).is_p(P::LParen))
                                ++depth;
                            else if (peek(k).is_p(P::RParen) && --depth == 0)
                                break;
                        }
                        s->flag = peek(k + 1).is_p(P::Semi);
                    }
                    s->e = expr();
                }
            }
            expect(P::Semi);
            return s;
        }
        if (is_decl_start()) return decl_stmt();
        s->kind = SK::Expr;
        s->e = expr();
        expect(P::Semi);
        return s;
    }

    // ----- Expressions -----------------------------------------------------

    ExprP expr() {
        if (at(P::Comma)) error("expression expected");
        return comma_rest(assign());
    }

    /// `e, b, c`: the comma operator (where a full expression may stand; not in argument lists)
    ExprP comma_rest(ExprP e) {
        while (at(P::Comma)) {
            ExprP c = mk(EK::Comma, bump().span);
            c->a = std::move(e);
            c->b = assign();
            e = std::move(c);
        }
        return e;
    }

    ExprP assign() {
        Nest nest(*this);
        ExprP lhs = cond();
        bool has_op = false;
        BinOp op = BinOp::Add;
        if (!assign_op_of(peek(), has_op, op)) return lhs;
        ExprP e = mk(EK::Assign, bump().span);
        e->has_bop = has_op;
        e->bop = op;
        e->a = std::move(lhs);
        e->b = assign_rhs();
        return e;
    }

    /// right side of an assignment: also `{a, b}` (`obj = {1, 2};` assigns a temporary)
    ExprP assign_rhs() {
        if (!at(P::LBrace)) return assign();
        ExprP b = mk(EK::BraceList, span());
        b->args = brace_list();
        return b;
    }

    ExprP cond() {
        ExprP c = binary(0);
        if (!at(P::Question)) return c;
        ExprP e = mk(EK::Cond, bump().span);
        e->a = std::move(c);
        e->b = assign();
        expect(P::Colon);
        e->c = assign();
        return e;
    }

    ExprP binary(int min_prec) { return binary_rest(unary(), min_prec); }

    /// Continue like `expr()` when the first operand has already been read.
    ExprP expr_from(ExprP first) {
        ExprP c = binary_rest(std::move(first), 0);
        if (at(P::Question)) {
            ExprP e = mk(EK::Cond, bump().span);
            e->a = std::move(c);
            e->b = assign();
            expect(P::Colon);
            e->c = assign();
            c = std::move(e);
        }
        bool has_op = false;
        BinOp op = BinOp::Add;
        if (!assign_op_of(peek(), has_op, op)) return c;
        ExprP e = mk(EK::Assign, bump().span);
        e->has_bop = has_op;
        e->bop = op;
        e->a = std::move(c);
        e->b = assign_rhs();
        return e;
    }

    /// Operator of a fold expression (binary operator or comma).
    bool fold_op(const Token& t, BinOp& op, bool& comma) const {
        int prec;
        comma = t.is_p(P::Comma);
        return comma || binop_of(t, op, prec);
    }

    /// After `(`: fold expression or parenthesized expression.
    ExprP paren_or_fold(Span sp) {
        BinOp op = BinOp::Add;
        bool comma = false;
        auto fold = [&](int kind) {
            ExprP f = mk(EK::Fold, sp);
            f->ival = static_cast<uint64_t>(kind);
            f->bop = op;
            f->flag = comma;
            return f;
        };
        if (eat(P::Ellipsis)) {  // (... op E)
            if (!fold_op(peek(), op, comma)) error("operator of a fold expression expected");
            bump();
            ExprP f = fold(1);
            f->a = unary();
            return f;
        }
        ExprP first = unary();
        if (fold_op(peek(), op, comma) && peek(1).is_p(P::Ellipsis)) {
            bump();
            bump();
            if (at(P::RParen)) {  // (E op ...)
                ExprP f = fold(0);
                f->a = std::move(first);
                return f;
            }
            BinOp op2 = BinOp::Add;
            bool comma2 = false;
            if (!fold_op(peek(), op2, comma2) || op2 != op || comma2 != comma) {
                error("in `(a op ... op b)` both operators must be the same");
            }
            bump();
            ExprP f = fold(2);  // (A op ... op B)
            f->a = std::move(first);
            f->b = unary();
            return f;
        }
        return expr_from(std::move(first));
    }

    ExprP binary_rest(ExprP lhs, int min_prec) {
        BinOp op;
        int prec;
        struct Restore {
            int& v;
            int saved;
            ~Restore() { v = saved; }
        } restore{chain_, chain_};
        while (binop_of(peek(), op, prec) && prec >= min_prec &&
               !(no_gt_ > 0 && (op == BinOp::Gt || op == BinOp::Shr))) {
            if (nesting_ + ++chain_ >= kMaxNesting) too_deep();  // each operator: one level deeper
            ExprP e = mk(EK::Binary, bump().span);
            e->bop = op;
            e->a = std::move(lhs);
            e->b = binary(prec + 1);
            lhs = std::move(e);
        }
        return lhs;
    }

    bool is_cast_start() const {
        if (!at(P::LParen)) return false;
        const Token& t = peek(1);
        if (is_type_keyword(t) || t.is_kw(Kw::Const) || t.is_ident("volatile")) return true;
        if (is_class_template(t) && peek(2).is_p(P::Lt)) {
            size_t k = skip_angles(2);
            return k && (peek(k).is_p(P::RParen) || peek(k).is_p(P::Star) || peek(k).is_p(P::Amp));
        }
        if (is_class(t) || is_type_param(t) || is_alias(t) || is_enum(t)) {
            size_t k = is_class(t) ? class_chain(1) : 2;
            if (is_alias(t) && peek(2).is_p(P::Lt)) k = skip_angles(2);
            if (!k) return false;
            const Token& n = peek(k);
            return n.is_p(P::RParen) || n.is_p(P::Star) || n.is_p(P::Amp);
        }
        return false;
    }

    AType cast_type() {
        auto [base, k0] = base_type(false);
        AType t = declarator_type(base, k0).first;
        no_declarator_name();
        return t;
    }

    ExprP unary() {
        Nest nest(*this);
        Span sp = span();
        std::optional<UnOp> op;
        if (at(P::Minus)) op = UnOp::Neg;
        else if (at(P::Plus)) op = UnOp::Plus;
        else if (at(P::Bang)) op = UnOp::Not;
        else if (at(P::Tilde)) op = UnOp::BitNot;
        else if (at(P::Star)) op = UnOp::Deref;
        else if (at(P::Amp)) op = UnOp::Addr;
        else if (at(P::PlusPlus)) op = UnOp::PreInc;
        else if (at(P::MinusMinus)) op = UnOp::PreDec;
        if (op) {
            bump();
            ExprP e = mk(EK::Unary, sp);
            e->uop = *op;
            e->a = unary();
            return e;
        }
        if (eat_kw(Kw::Throw)) {  // `throw x` / `throw` (rethrow)
            ExprP e = mk(EK::Throw, sp);
            if (!at(P::Semi) && !at(P::RParen) && !at(P::Comma) && !at(P::Colon)) e->a = assign();
            return e;
        }
        if (eat_kw(Kw::New)) {
            ExprP e = mk(EK::New, sp);
            if (eat(P::LParen)) {  // placement `new (address) T(...)`
                e->c = assign();
                expect(P::RParen);
            }
            auto [base, k0] = base_type(false);
            AType t = base;
            bool cur = k0;
            while (eat(P::Star)) {
                t = AType::wrap(AType::Ptr, t, cur);
                cur = false;
            }
            e->set_type(t);
            if (eat(P::LBracket)) {  // `new T[n]`, optionally `new T[n]()` (value-initialized)
                if (e->c) error("placement `new` of arrays is not supported");
                e->b = expr();
                expect(P::RBracket);
                if (eat(P::LParen)) {
                    if (!at(P::RParen)) error("`new T[n](...)` only allows empty parentheses");
                    expect(P::RParen);
                    e->flag = true;
                } else if (at(P::LBrace)) {
                    error("`new T[n]{...}` is not supported");
                }
                return e;
            }
            if (eat(P::LParen)) {
                e->flag = true;
                e->args = call_args();
            } else if (at(P::LBrace)) {
                e->flag = true;
                e->brace = true;
                e->args = brace_list();
            }
            return e;
        }
        if (eat_kw(Kw::Delete)) {
            ExprP e = mk(EK::Delete, sp);
            if (eat(P::LBracket)) {  // `delete[] p`
                expect(P::RBracket);
                e->flag = true;
            }
            e->a = unary();
            return e;
        }
        if (peek().is_ident("alignof") || peek().is_ident("_Alignof")) {  // `alignof(type)`
            bump();
            ExprP e = mk(EK::Sizeof, sp);
            e->ival = 1;
            expect(P::LParen);
            if (!looks_like_type()) error("`alignof` needs a type");
            e->flag = true;
            e->set_type(array_suffix(cast_type()));
            expect(P::RParen);
            return e;
        }
        if (peek().is_ident("sizeof") && !peek(1).is_p(P::Ellipsis)) {
            bump();
            ExprP e = mk(EK::Sizeof, sp);
            if (at(P::LParen)) {
                size_t save = pos_;
                bump();
                if (looks_like_type()) {  // `sizeof(T)`
                    e->flag = true;
                    e->set_type(array_suffix(cast_type()));
                    expect(P::RParen);
                    return e;
                }
                pos_ = save;
            }
            e->a = unary();
            return e;
        }
        if (is_cast_start()) {
            bump();
            ExprP e = mk(EK::Cast, sp);
            e->set_type(cast_type());
            expect(P::RParen);
            e->a = unary();
            return e;
        }
        return postfix();
    }

    ExprP postfix() {
        ExprP e = primary();
        for (;;) {
            Span sp = span();
            ExprP n;
            if (e->kind == EK::Name && !e->has_targs && at(P::Ellipsis) && peek(1).is_p(P::LBracket)) {
                bump();  // C++26 pack indexing `ts...[i]`
                bump();
                n = mk(EK::PackIndex, sp);
                n->a = std::move(e);
                n->b = assign();
                expect(P::RBracket);
            } else if (eat(P::LParen)) {
                n = mk(EK::Call, sp);
                n->a = std::move(e);
                n->args = call_args();
            } else if (eat(P::LBracket)) {
                n = mk(EK::Index, sp);
                n->a = std::move(e);
                if (at(P::LBrace)) {  // `m[{1, 2}]`: initializes the parameter of `operator[]`
                    n->b = mk(EK::BraceList, span());
                    n->b->args = brace_list();
                } else {
                    n->b = assign();
                    // `m[i, j]` (C++23): `operator[]` with several parameters
                    while (eat(P::Comma)) n->args.push_back(assign());
                }
                expect(P::RBracket);
            } else if (at(P::Dot) || at(P::Arrow)) {
                bool arrow = bump().is_p(P::Arrow);
                n = mk(EK::Member, sp);
                n->flag = arrow;
                n->a = std::move(e);
                if (eat(P::SpliceOpen)) {  // C++26 `obj.[: m :]`: the member that `m` reflects
                    n->b = expr();
                    expect(P::SpliceClose);
                    e = std::move(n);
                    continue;
                }
                if (eat(P::Tilde)) {  // explicit destructor call `x.~T()`
                    n->s1 = "~";
                    n->set_type(cast_type());
                    if (!at(P::LParen)) error("`(` expected after a destructor name");
                    e = std::move(n);
                    continue;
                }
                bool forced = eat_kw(Kw::Template);  // `obj.template f<T>()`
                // `d.Base::x`, `p->Base::f()`: the member of that base class
                if (!forced && is_class_template(peek()) && peek(1).is_p(P::Lt)) {
                    size_t save = pos_;
                    AType q = AType::simple(AType::TemplateId);
                    q.name = template_name();
                    q.targs = template_args();
                    if (eat(P::ColonColon)) {
                        n->set_type(std::move(q));
                        n->s2 = "::";
                    } else {
                        pos_ = save;
                    }
                } else if (!forced && is_class(peek()) && peek(1).is_p(P::ColonColon)) {
                    AType q = AType::simple(AType::Class);
                    q.name = qualified_class();
                    expect(P::ColonColon);
                    n->set_type(std::move(q));
                    n->s2 = "::";
                }
                n->s1 = ident();
                if ((forced && at(P::Lt)) || (member_templates_.count(n->s1) && targs_follow())) {
                    n->has_targs = true;
                    n->targs = template_args();
                }
            } else if (eat(P::PlusPlus)) {
                n = mk(EK::Unary, sp);
                n->uop = UnOp::PostInc;
                n->a = std::move(e);
            } else if (eat(P::MinusMinus)) {
                n = mk(EK::Unary, sp);
                n->uop = UnOp::PostDec;
                n->a = std::move(e);
            } else {
                return e;
            }
            e = std::move(n);
        }
    }

    /// The operand of `^^`: a type (`^^int`, `^^const char*`, `^^std::vector<int>`), or the name
    /// of a namespace, variable, function, enumerator or member (`^^Person::age`): an `AType`
    /// `Class` with the qualified name, or `Nested` (`inner::name`) for a member of a type.
    AType reflect_operand() {
        if (looks_like_type() && !(is_enum(peek()) && peek(1).is_p(P::ColonColon))) {
            auto [base, k0] = base_type(false);
            auto [t0, k] = declarator_type(base, k0);
            no_declarator_name();
            AType t = array_suffix(std::move(t0));
            if (k && t.kind != AType::Ptr && t.kind != AType::Ref) t.konst = true;  // `^^const int`
            while (at(P::ColonColon) && peek(1).is_ident()) {
                bump();
                AType n = AType::simple(AType::Nested);
                n.name = bump().text;
                n.inner = make_ref_count_ptr<const AType>(std::move(t));
                t = std::move(n);
            }
            return t;
        }
        AType t = AType::simple(AType::Class);
        eat(P::ColonColon);
        t.name = ident();
        while (at(P::ColonColon) && peek(1).is_ident()) {
            bump();
            t.name += "::" + std::string(bump().text);
        }
        return t;
    }

    /// `[captures] <tparams> (params) mutable -> ret { body }`
    ExprP lambda(Span sp) {
        expect(P::LBracket);
        Lambda l;
        l.span = sp;
        auto list_end = [&](size_t k) { return peek(k).is_p(P::Comma) || peek(k).is_p(P::RBracket); };
        while (!at(P::RBracket)) {
            Capture c;
            c.span = span();
            if (at(P::Assign) && list_end(1)) {
                bump();
                if (!l.captures.empty() || l.def != Lambda::None)
                    error("`=` must come first in the capture list");
                l.def = Lambda::Copy;
            } else if (at(P::Amp) && list_end(1)) {
                bump();
                if (!l.captures.empty() || l.def != Lambda::None)
                    error("`&` must come first in the capture list");
                l.def = Lambda::Ref;
            } else if (eat_kw(Kw::This)) {
                c.is_this = true;
                l.captures.push_back(std::move(c));
            } else if (at(P::Star) && peek(1).is_kw(Kw::This)) {
                error("capturing `*this` is not supported");
            } else {
                c.by_ref = eat(P::Amp);
                c.name = ident();
                if (at(P::Ellipsis)) error("capturing parameter packs is not supported");
                if (eat(P::Assign)) {
                    if (c.by_ref) error("init captures by reference (`&x = ...`) are not supported");
                    c.init = assign();
                } else if (at(P::LParen) || at(P::LBrace)) {
                    error("init captures need `=`: `[x = value]`");
                }
                l.captures.push_back(std::move(c));
            }
            if (!eat(P::Comma)) break;
        }
        expect(P::RBracket);
        int saved = no_gt_;
        no_gt_ = 0;
        bool scope = false;
        if (at(P::Lt)) {
            bump();
            tparams_.emplace_back();
            scope = true;
            std::vector<ExprP> pc;
            if (template_params(l.tparams, &pc)) error("a lambda's template parameter list cannot be empty");
            l.fn.constraint = head_constraint(pc);
        }
        l.fn.name.is_operator = true;
        l.fn.name.name = "()";
        l.fn.span = sp;
        if (at(P::LParen)) l.fn.params = params();
        l.fn.ret = AType::simple(AType::Auto);
        for (;;) {
            if (peek().is_ident("mutable")) {
                bump();
                l.is_mutable = true;
            } else if (peek().is_ident("constexpr")) {
                bump();
            } else if (peek().is_kw(Kw::Noexcept)) {
                skip_noexcept();
            } else {
                break;
            }
        }
        if (eat(P::Arrow)) l.fn.ret = cast_type();
        if (eat_word("requires")) l.fn.constraint = conj(std::move(l.fn.constraint), requires_clause());
        l.fn.is_const = !l.is_mutable;
        l.fn.body = std::make_unique<Block>(block());
        if (scope) tparams_.pop_back();
        no_gt_ = saved;
        ExprP e = mk(EK::Lambda, sp);
        e->lambda = make_ref_count_ptr<const Lambda>(std::move(l));
        return e;
    }

    /// A user-defined literal: a call of `operator""suffix` with the number.
    ExprP literal_call(ExprP number, std::string_view suffix, Span sp) {
        ExprP callee = mk(EK::Name, sp);
        callee->s1 = "operator\"\"" + std::string(suffix);
        ExprP call = mk(EK::Call, sp);
        call->a = std::move(callee);
        call->args.push_back(std::move(number));
        return call;
    }

    ExprP primary() {
        Span sp = span();
        const Token& t = peek();
        if (eat(P::CaretCaret)) {  // C++26 reflection `^^T`, `^^x`, `^^Class::member`
            ExprP e = mk(EK::Reflect, sp);
            e->set_type(reflect_operand());
            return e;
        }
        if (eat(P::SpliceOpen)) {  // C++26 splice `[: r :]`
            ExprP e = mk(EK::Splice, sp);
            e->a = expr();
            expect(P::SpliceClose);
            return e;
        }
        if (peek().is_ident("typeid") && peek(1).is_p(P::LParen)) {  // `typeid(type)` or `typeid(expr)`
            bump();
            ExprP e = mk(EK::Typeid, sp);
            expect(P::LParen);
            if (looks_like_type()) {
                e->flag = true;
                e->set_type(array_suffix(cast_type()));
            } else {
                e->a = expr();
            }
            expect(P::RParen);
            return e;
        }
        switch (t.kind) {
            case TokKind::Int: {
                ExprP e = mk(EK::Int, sp);
                e->ival = t.ival;
                e->suf = t.suf;
                if (!t.udl.empty()) {  // `10ms`: `operator""ms(10ull)`
                    e->suf.is_unsigned = true;
                    e->suf.longs = 2;
                    return literal_call(std::move(e), bump().udl, sp);
                }
                bump();
                return e;
            }
            case TokKind::Float: {
                ExprP e = mk(EK::Float, sp);
                e->fval = t.fval;
                e->flag = t.fsuf;
                if (!t.udl.empty()) return literal_call(std::move(e), bump().udl, sp);
                bump();
                return e;
            }
            case TokKind::Char: {
                ExprP e = mk(EK::Char, sp);
                e->ival = t.ival;
                bump();
                return e;
            }
            case TokKind::Str: {
                ExprP e = mk(EK::Str, sp);
                std::string_view udl;
                while (peek().kind == TokKind::Str) {
                    if (!peek().udl.empty()) {
                        if (!udl.empty() && udl != peek().udl)
                            fail("string literals with different suffixes cannot be joined", peek().span);
                        udl = peek().udl;
                    }
                    e->s1 += bump().text;
                }
                if (!udl.empty()) {  // `"abc"s`: `operator""s("abc", 3)`
                    auto len = static_cast<unsigned long long>(e->s1.size());
                    ExprP call = literal_call(std::move(e), udl, sp);
                    ExprP n = mk(EK::Int, sp);
                    n->ival = len;
                    n->suf.is_unsigned = true;
                    n->suf.longs = 1;
                    call->args.push_back(std::move(n));
                    return call;
                }
                return e;
            }
            default: break;
        }
        if (eat_kw(Kw::True) || (peek().is_kw(Kw::False) && (bump(), true))) {
            ExprP e = mk(EK::Bool, sp);
            e->flag = toks_[pos_ - 1].is_kw(Kw::True);
            return e;
        }
        if (eat_kw(Kw::Nullptr)) return mk(EK::Null, sp);
        if (eat_kw(Kw::This)) return mk(EK::This, sp);
        if (is_concept(t) && peek(1).is_p(P::Lt)) {  // `Concept<T>`: a bool constant
            ExprP e = mk(EK::ConceptId, sp);
            e->s1 = *concept_of(bump().text);
            e->targs = template_args();
            e->has_targs = true;
            return e;
        }
        if (t.is_ident("requires") && (peek(1).is_p(P::LParen) || peek(1).is_p(P::LBrace))) {
            bump();
            return requires_expr(sp);
        }
        if (t.is_ident() && t.text.starts_with("__is_") && peek(1).is_p(P::LParen)) {  // built-in type trait
            ExprP e = mk(EK::Trait, sp);
            e->s1 = bump().text;
            expect(P::LParen);
            do {
                TemplateArg a;
                a.type = cast_type();
                e->targs.push_back(std::move(a));
            } while (eat(P::Comma));
            expect(P::RParen);
            return e;
        }
        if (at(P::LBracket)) return lambda(sp);
        if (eat(P::LParen)) {
            int saved = no_gt_;
            no_gt_ = 0;
            if (at(P::Comma)) error("expression expected");
            ExprP e = paren_or_fold(sp);
            if (e->kind != EK::Fold) e = comma_rest(std::move(e));
            no_gt_ = saved;
            expect(P::RParen);
            return e;
        }
        if (peek().is_ident("sizeof") && peek(1).is_p(P::Ellipsis)) {
            bump();
            bump();
            expect(P::LParen);
            ExprP e = mk(EK::SizeofPack, sp);
            e->s1 = ident();
            expect(P::RParen);
            return e;
        }
        int cast_kind = peek().is_kw(Kw::StaticCast)          ? 0
                        : peek().is_ident("const_cast")       ? 1
                        : peek().is_ident("reinterpret_cast") ? 2
                        : peek().is_ident("dynamic_cast")     ? 3
                                                              : -1;
        if (cast_kind >= 0 && peek(1).is_p(P::Lt)) {
            bump();
            ExprP e = mk(EK::Cast, sp);
            e->ival = static_cast<uint64_t>(cast_kind + 1);  // 0: C-style cast
            expect(P::Lt);
            e->set_type(cast_type());
            expect(P::Gt);
            expect(P::LParen);
            e->a = expr();
            expect(P::RParen);
            return e;
        }
        if (is_type_keyword(peek())) {
            // functional cast `int(x)` or `double{x}`
            ExprP e = mk(EK::Construct, sp);
            e->set_type(builtin_type());
            e->flag = at(P::LBrace);
            if (e->flag) {
                e->args = brace_list();
            } else {
                expect(P::LParen);
                e->args = call_args();
            }
            return e;
        }
        if (is_enum(peek()) && peek(1).is_p(P::ColonColon) && peek(2).is_ident()) {  // `Color::Red`
            ExprP e = mk(EK::Name, sp);
            e->s1 = *enum_name(bump().text);
            bump();
            e->s1 += "::" + std::string(bump().text);
            return e;
        }
        if (is_enum(peek()) && (peek(1).is_p(P::LParen) || peek(1).is_p(P::LBrace))) {  // `Color(2)`
            ExprP e = mk(EK::Construct, sp);
            e->set_type(base_type(false).first);
            e->flag = at(P::LBrace);
            if (e->flag) {
                e->args = brace_list();
            } else {
                expect(P::LParen);
                e->args = call_args();
            }
            return e;
        }
        if (is_alias(peek())) {  // `true_type::value`: a member of the class template instance it names
            size_t k = peek(1).is_p(P::Lt) ? skip_angles(1) : 1;
            if (k && peek(k).is_p(P::ColonColon)) {
                size_t save = pos_;
                AType at = base_type(false).first;
                if (at.kind == AType::TemplateId && eat(P::ColonColon)) {
                    ExprP e = mk(EK::Scoped, sp);
                    e->s1 = at.name;
                    e->set_type(at);
                    e->s2 = fn_name().display();
                    return e;
                }
                pos_ = save;
            }
        }
        if (peek().is_ident("decltype") && peek(1).is_p(P::LParen)) {
            // a type in an expression: `decltype(s)::max()`, `decltype(x)(1)`, `decltype(v){}`
            AType dty = base_type(false).first;
            if (eat(P::ColonColon)) {
                ExprP e = mk(EK::Scoped, sp);
                e->s1 = "decltype";
                e->set_type(dty);
                e->s2 = fn_name().display();
                return e;
            }
            ExprP e = mk(EK::Construct, sp);
            e->set_type(dty);
            e->flag = at(P::LBrace);
            if (e->flag) {
                e->args = brace_list();
            } else {
                expect(P::LParen);
                e->args = call_args();
            }
            return e;
        }
        if (is_alias(peek()) && (peek(1).is_p(P::LParen) || peek(1).is_p(P::LBrace) || peek(1).is_p(P::Lt))) {
            // functional cast or construction through an alias: `Int(x)`, `Vec<int>{1, 2}`
            std::string an(peek().text);
            AType aty = base_type(false).first;
            if (eat(P::ColonColon)) {  // `ratio_divide<A, B>::den`: a static member of the instance
                ExprP e = mk(EK::Scoped, sp);
                e->s1 = an;
                e->set_type(aty);
                e->s2 = fn_name().display();
                return e;
            }
            ExprP e = mk(EK::Construct, sp);
            e->set_type(aty);
            e->flag = at(P::LBrace);
            if (e->flag) {
                e->args = brace_list();
            } else {
                expect(P::LParen);
                e->args = call_args();
            }
            return e;
        }
        if (is_alias(peek()) && peek(1).is_p(P::ColonColon) && find_alias(peek().text)->tparams.empty()) {
            // `using M = ratio_multiply<A, B>; M::num`: a static member of the aliased type
            ExprP e = mk(EK::Scoped, sp);
            AType at = find_alias(peek().text)->ty;
            e->s1 = bump().text;
            e->set_type(at);
            bump();  // ::
            e->s2 = fn_name().display();
            return e;
        }
        if (is_type_param(peek()) && peek(1).is_p(P::ColonColon)) {  // `T::value`: a static member of `T`
            ExprP e = mk(EK::Scoped, sp);
            AType tp = AType::simple(AType::TParam);
            tp.name = bump().text;
            e->s1 = tp.name;
            e->set_type(tp);
            bump();  // ::
            e->s2 = fn_name().display();
            return e;
        }
        if (is_type_param(peek()) || (peek().is_kw(Kw::Typename) && is_type_param(peek(1)))) {
            // `T(x)` or `T{}`, `typename T::value_type{}`
            ExprP e = mk(EK::Construct, sp);
            if (peek().is_kw(Kw::Typename))
                e->set_type(base_type(false).first);
            else
                e->set_type(AType::simple(AType::TParam)).name = bump().text;
            e->flag = at(P::LBrace);
            if (e->flag) {
                e->args = brace_list();
            } else {
                expect(P::LParen);
                e->args = call_args();
            }
            return e;
        }
        if (is_class_template(peek()) && peek(1).is_p(P::LBrace)) {
            // `std::pair{1, 2}`: arguments deduced (CTAD); `std::pair(1, 2)` is a call for the
            // parser, sema finds the class template when no function has that name
            AType tid = AType::simple(AType::TemplateId);
            tid.name = template_name();
            tid.ctad = true;
            ExprP e = mk(EK::Construct, sp);
            e->set_type(tid);
            e->flag = true;
            e->args = brace_list();
            return e;
        }
        if (is_class_template(peek()) && peek(1).is_p(P::Lt)) {
            AType tid = AType::simple(AType::TemplateId);
            tid.name = template_name();
            tid.targs = template_args();
            // `Box<int>::State::Full`: an enum of a class template (the same in all instances)
            if (at(P::ColonColon) && peek(1).is_ident() &&
                enums_.count(tid.name + "::" + std::string(peek(1).text)) && peek(2).is_p(P::ColonColon) &&
                peek(3).is_ident()) {
                bump();
                ExprP e = mk(EK::Name, sp);
                e->s1 = tid.name + "::" + std::string(bump().text);
                bump();
                e->s1 += "::" + std::string(bump().text);
                return e;
            }
            if (eat(P::ColonColon)) {
                ExprP e = mk(EK::Scoped, sp);
                e->s1 = tid.name;
                e->set_type(tid);
                e->s2 = fn_name().display();
                if (member_templates_.count(e->s2) && targs_follow()) {
                    e->has_targs = true;
                    e->targs = template_args();
                }
                return e;
            }
            ExprP e = mk(EK::Construct, sp);
            e->set_type(tid);
            if (at(P::LBrace)) {
                e->flag = true;
                e->args = brace_list();
            } else if (eat(P::LParen)) {
                e->args = call_args();
            } else {
                error("`(`, `{` or `::` expected after `" + tid.name + "<...>`");
            }
            return e;
        }
        if (peek().is_ident() && peek(1).is_p(P::Lt)) {  // `is_same_v<T, U>`
            if (auto v =
                    resolve(peek().text, [&](const std::string& q) { return var_templates_.count(q) > 0; })) {
                bump();
                ExprP e = mk(EK::VarTemplateId, sp);
                e->s1 = *v;
                e->has_targs = true;
                e->targs = template_args();
                return e;
            }
        }
        // `std::forward<T>(x)` is built into cpp2c (sema): no declaration in the library
        if (peek().is_ident() && (is_template_name(peek().text) || peek().text == "forward") &&
            peek(1).is_p(P::Lt)) {
            size_t k = skip_angles(1);
            if (k && peek(k).is_p(P::LParen)) {
                ExprP e = mk(EK::Name, sp);
                e->s1 = bump().text;
                e->has_targs = true;
                e->targs = template_args();
                return e;
            }
        }
        if (is_class(peek())) {
            std::string n = qualified_class();
            if (at(P::ColonColon) && peek(1).is_ident() &&
                enums_.count(n + "::" + std::string(peek(1).text)) && peek(2).is_p(P::ColonColon) &&
                peek(3).is_ident()) {  // `Shape::Kind::Circle`
                bump();
                ExprP e = mk(EK::Name, sp);
                e->s1 = n + "::" + std::string(bump().text);
                bump();
                e->s1 += "::" + std::string(bump().text);
                return e;
            }
            if (eat(P::ColonColon)) {
                ExprP e = mk(EK::Scoped, sp);
                e->s1 = n;
                e->s2 = fn_name().display();
                if (member_templates_.count(e->s2) && targs_follow()) {
                    e->has_targs = true;
                    e->targs = template_args();
                }
                return e;
            }
            ExprP e = mk(EK::Construct, sp);
            e->set_type(AType::simple(AType::Class)).name = n;
            if (at(P::LBrace)) {
                e->flag = true;
                e->args = brace_list();
            } else if (eat(P::LParen)) {
                e->args = call_args();
            } else {
                error("`(`, `{` or `::` expected after the class name `" + n + "`");
            }
            return e;
        }
        if (peek().is_ident()) {
            ExprP e = mk(EK::Name, sp);
            e->s1 = bump().text;
            return e;
        }
        error("expression expected, found " + peek().describe());
    }
};

/// Namespaces: `a::b::name` becomes one identifier token `a::b::name` when `a` and `b` are
/// namespaces (the parser looks it up like a name, relative to the enclosing namespaces);
/// namespace aliases (`namespace x = a::b;`) are replaced by their target; `::name`
/// (the global namespace) becomes `name`.
void merge_namespace_names(std::vector<Token>& raw, std::deque<std::string>& names) {
    std::set<std::string_view, std::less<>> simple;  // names of namespaces (each component)
    std::map<std::string_view, std::string, std::less<>> alias;
    for (size_t i = 0; i + 1 < raw.size(); ++i) {
        if (!raw[i].is_kw(Kw::Namespace)) continue;
        size_t k = i + 1;
        while (raw[k].is_ident()) {
            simple.insert(raw[k].text);
            if (!raw[k + 1].is_p(P::ColonColon)) break;
            k += 2;
        }
        if (raw[i + 1].is_ident() && raw[i + 2].is_p(P::Assign)) {  // alias
            std::string target;
            for (k = i + 3; k < raw.size() && (raw[k].is_ident() || raw[k].is_p(P::ColonColon)); ++k)
                target += raw[k].is_ident() ? std::string(raw[k].text) : "::";
            alias[raw[i + 1].text] = target;
        }
    }
    if (simple.empty()) return;
    size_t out = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
        Token t = std::move(raw[i]);
        // `K::x`, `L<T>::x`, `decltype(k)::x`: a qualified name, not the global namespace
        bool prev_name = out > 0 && (raw[out - 1].is_ident() || raw[out - 1].is_p(P::Gt) ||
                                     raw[out - 1].is_p(P::Shr) || raw[out - 1].is_p(P::RParen));
        if (t.is_p(P::ColonColon) && !prev_name && i + 1 < raw.size() && raw[i + 1].is_ident())
            continue;  // `::x`
        bool after_ns_kw = out > 0 && raw[out - 1].is_kw(Kw::Namespace);
        bool is_alias = !after_ns_kw && alias.count(t.text);
        if (t.is_ident() && (simple.count(t.text) || is_alias) && i + 2 < raw.size() &&
            raw[i + 1].is_p(P::ColonColon) && raw[i + 2].is_ident()) {
            std::string q = is_alias ? alias.find(t.text)->second : std::string(t.text);
            size_t j = i;
            while (j + 2 < raw.size() && raw[j + 1].is_p(P::ColonColon) && raw[j + 2].is_ident() &&
                   (j == i || simple.count(raw[j].text))) {
                q += "::" + std::string(raw[j + 2].text);
                j += 2;
            }
            names.push_back(std::move(q));
            t.text = names.back();
            t.raw = names.back();
            i = j;
        }
        raw[out++] = std::move(t);
    }
    raw.erase(raw.begin() + static_cast<std::ptrdiff_t>(out), raw.end());
}

/// `std::layout_right::mapping<E>` (<mdspan>): cpp2c has no member class templates, so the
/// library declares the mappings as `__layout_right_mapping<E>`, … and the names are replaced.
void rename_layout_mappings(std::vector<Token>& raw) {
    static const std::pair<std::string_view, std::string_view> names[] = {
        {"layout_left", "__layout_left_mapping"},
        {"layout_right", "__layout_right_mapping"},
        {"layout_stride", "__layout_stride_mapping"},
    };
    auto mapping_of = [&](size_t i) -> std::string_view {
        if (!raw[i].is_ident() || i + 2 >= raw.size() || !raw[i + 1].is_p(P::ColonColon) ||
            !raw[i + 2].is_ident("mapping"))
            return {};
        for (const auto& [layout, mapping] : names)
            if (raw[i].text == layout) return mapping;
        return {};
    };
    size_t out = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (std::string_view m = mapping_of(i); !m.empty()) {
            Token t = std::move(raw[i + 2]);
            t.text = m;
            t.raw = m;
            t.span = raw[i].span;
            raw[out++] = std::move(t);
            i += 2;
            continue;
        }
        if (out != i) raw[out] = std::move(raw[i]);
        ++out;
    }
    raw.erase(raw.begin() + static_cast<std::ptrdiff_t>(out), raw.end());
}

}  // namespace

Program parse(std::vector<Token> raw, std::vector<int> file_tu) {
    // Filtering happens in place (`out` <= `i`): a second token list
    // would cost as much memory as the first one for large files.
    size_t out = 0;
    // Tokens that must not occur in the subset: report all of them, then stop –
    // without that the parser would only run into follow-up errors.
    Diagnostics bad;
    auto reject = [&](std::string msg, Span sp) {
        try {
            bad.add(CompileError(std::move(msg), sp));
        } catch (const Diagnostics::LimitReached&) {
        }
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        const Token& t = raw[i];
        if (t.is_ident("std") && i + 1 < raw.size() && raw[i + 1].is_p(P::ColonColon)) {
            ++i;
            continue;
        }
        if (t.is_ident("register")) continue;  // no meaning (removed in C++17; g++ accepts it with a warning)
        // attributes `[[nodiscard]]`, `[[maybe_unused]]`, `[[fallthrough]]`, … (`[[` starts
        // nothing else in C++): removed; `[[maybe_unused]]` marks the token after it
        if (t.is_p(P::LBracket) && i + 1 < raw.size() && raw[i + 1].is_p(P::LBracket)) {
            size_t j = i + 2;
            int depth = 0;
            bool mu = false;
            for (; j < raw.size() && raw[j].kind != TokKind::Eof; ++j) {
                if (raw[j].is_p(P::LBracket) || raw[j].is_p(P::LParen))
                    ++depth;
                else if ((raw[j].is_p(P::RBracket) || raw[j].is_p(P::RParen)) && depth > 0)
                    --depth;
                else if (raw[j].is_p(P::RBracket) && j + 1 < raw.size() && raw[j + 1].is_p(P::RBracket))
                    break;
                if (raw[j].is_ident("maybe_unused") && depth == 0) mu = true;
            }
            if (j >= raw.size() || raw[j].kind == TokKind::Eof) {
                reject("`]]` expected at the end of the attribute", t.span);
                continue;
            }
            if (mu && j + 2 < raw.size()) raw[j + 2].maybe_unused = true;
            i = j + 1;
            continue;
        }
        bool sizeof_pack = t.is_ident("sizeof") && i + 1 < raw.size() && raw[i + 1].is_p(P::Ellipsis);
        if (t.is_ident() && is_unsupported_keyword(t.text) && !sizeof_pack) {
            reject("`" + std::string(t.text) + "` is not supported by this C++ subset", t.span);
        } else if (t.is_p(P::Hash) || t.is_p(P::HashHash)) {
            reject("`#` outside of a preprocessor directive", t.span);
        } else if (t.kind == TokKind::Other) {
            reject("unexpected " + t.describe(), t.span);
        }
        bool eof = t.kind == TokKind::Eof;
        if (out != i) raw[out] = std::move(raw[i]);  // `t` is empty afterwards
        ++out;
        if (eof) break;
    }
    raw.erase(raw.begin() + static_cast<std::ptrdiff_t>(out), raw.end());
    bad.raise_if_any();
    std::deque<std::string> names;  // spellings of merged tokens; outlive the parser
    merge_namespace_names(raw, names);
    rename_layout_mappings(raw);
    if (raw.empty() || raw.back().kind != TokKind::Eof) raw.emplace_back();
    // All Expr and Stmt nodes go into this arena; the program keeps it alive.
    auto arena = std::make_shared<Arena>();
    ArenaScope scope(*arena);
    Parser parser(std::move(raw), std::move(file_tu));
    Program prog = parser.program();
    prog.arena = std::move(arena);
    parser.diagnostics().raise_if_any();
    return prog;
}

Program parse(const std::string& src) {
    SourceManager sm;
    return parse(preprocess(src, PreprocessOptions{}, sm).tokens);
}

}  // namespace cpp2c
