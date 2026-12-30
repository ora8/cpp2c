// Lexer: splits C++ source text into tokens.
//
// The lexer knows nothing about preprocessor directives; it delivers `#` and `##` as
// ordinary tokens and records for each token whether it is at the start of a line and
// whether whitespace preceded it. From this the preprocessor builds directives and
// macros. Line continuations (`\` at the end of a line) are removed here.
#pragma once

#include <cstdint>
#include <deque>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "error.hpp"
#include "ref_count_ptr.hpp"

namespace cpp2c {

/// Suffix of an integer literal.
struct IntSuffix {
    bool is_unsigned = false;
    uint8_t longs = 0;         // 0 = none, 1 = `l`, 2 = `ll`
    bool non_decimal = false;  // written in hexadecimal, octal or binary
    bool operator==(const IntSuffix&) const = default;
};

enum class Kw : uint8_t {  // one byte is enough: keeps Token and Expr small
    Class,
    Struct,
    Public,
    Private,
    Protected,
    Virtual,
    Override,
    Const,
    Static,
    Inline,
    Explicit,
    Friend,
    Void,
    Bool,
    Char,
    Short,
    Int,
    Long,
    Unsigned,
    Signed,
    Float,
    Double,
    Auto,
    If,
    Else,
    While,
    Do,
    For,
    Break,
    Continue,
    Return,
    New,
    Delete,
    Nullptr,
    This,
    True,
    False,
    Operator,
    Using,
    Namespace,
    StaticCast,
    Default,
    Template,
    Typename,
    Try,
    Catch,
    Throw,
    Noexcept,
    CoYield,   // `co_yield` (coroutines of `std::generator`)
    CoReturn,  // `co_return`
};

enum class P : uint8_t {
    LParen,
    RParen,
    LBrace,
    RBrace,
    LBracket,
    RBracket,
    Semi,
    Comma,
    Colon,
    ColonColon,
    Dot,
    Arrow,
    Question,
    Tilde,
    Bang,
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Amp,
    Pipe,
    Caret,
    Shl,
    Shr,
    AndAnd,
    OrOr,
    Assign,
    EqEq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
    PlusPlus,
    MinusMinus,
    PlusEq,
    MinusEq,
    StarEq,
    SlashEq,
    PercentEq,
    AmpEq,
    PipeEq,
    CaretEq,
    ShlEq,
    ShrEq,
    Hash,
    HashHash,
    Ellipsis,
    DotStar,
    ArrowStar,
    CaretCaret,   // C++26 reflection `^^x`
    SpliceOpen,   // `[:` of a splice `[: r :]`
    SpliceClose,  // `:]`
};

const char* kw_name(Kw k);
const char* p_symbol(P p);

/// C++ keywords that this subset does not support (reported as errors after
/// preprocessing).
bool is_unsupported_keyword(std::string_view word);

/// `Other`: a single character that cannot form a token in C++ (e.g. `@` or
/// an umlaut). Only the parser reports it – in `#if 0` blocks it does no harm.
// Kind	Meaning	Examples	Fields used
// Int	integer literal	42, 0x1F, 10u, 5LL	ival (value), suf (suffix such as u/L)
// Float	floating-point literal	3.14, 1e-3, 2.5f	fval, fsuf (f suffix)
// Char	character literal	'a', '\n'	ival (character code)
// Str	string literal	"Hello\n"	text (bytes with escapes resolved)
// Ident	identifier	Account, balance_, main, cout	text
// Kw	keyword	class, if, return, int, const	kw (enum Kw::Class etc.)
// P	punctuator or operator	;, {, ::, ->, <<=, ..., #	p (enum P::Semi etc.)
// Other	character that cannot form a C++ token	@, $, ä outside of strings	text
// Eof	end of file	–	–
enum class TokKind : uint8_t { Int, Float, Char, Str, Ident, Kw, P, Other, Eof };

/// Names of the macros that were already expanded when this token was produced
/// (prevents endless recursion).
using HideSet = ref_count_ptr<const std::set<std::string>>;

// Field	applies to	Content
// ival	Int, Char	numeric value or character code. It is uint64_t so that 18446744073709551615ull fits as well.
// suf	Int	suffix as IntSuffix: is_unsigned (u), longs (0, 1 = l, 2 = ll), non_decimal
// fval, fsuf	Float	value as double, and whether there was an f suffix (2.5f → float)
// text	Ident, Str, Other	name of the identifier or bytes of the string with escapes resolved ("a\n" → a + newline)
// kw	Kw	which keyword, e.g. Kw::Class
// p	P	which punctuator, e.g. P::Semi or P::ColonColon
// Field	Purpose
// span	file, line and column. Every error message (--> file.cpp:13:31) comes from here.
// raw	original spelling, e.g. 0x1F for ival = 31 or "a\n" with backslash. It is needed for cpp2c -E, for ## (pastes the spellings together and re-lexes them), for #arg (turns an argument into a string) and for checking whether a macro is "defined differently".
// bol	beginning of line: first token of a line. With it the preprocessor recognizes directives (# only at the start of a line), and a directive ends at the next token with bol. Error recovery in the parser resumes there after a forgotten ;.
// space	whitespace preceded the token. Important for #define F(x) (function-like macro) versus #define F (x) (object-like macro whose value is (x)) and for readable -E output.
// The fields are ordered by size (8-byte fields first, then the small ones),
// so the compiler does not need to insert padding: 112 instead of 152 bytes per token.
struct Token {
    std::string_view text; // Ident, Str (bytes), Other: view into the source text or a StringStore
    std::string_view raw;  // spelling: view into the source text or SourceManager::keep
    uint64_t ival = 0;     // Int, Char
    double fval = 0;       // Float
    HideSet hide;          // preprocessor
    Span span;
    TokKind kind = TokKind::Eof;
    Kw kw{};
    P p{};
    IntSuffix suf;         // Int
    bool fsuf = false;     // Float with `f` suffix
    std::string_view udl;  // Int, Float: the suffix of a user-defined literal (`10ms`, `5_km`)
    bool bol = false;      // first token of a line
    bool space = false;    // whitespace before it
    bool maybe_unused = false;  // follows `[[maybe_unused]]` (the attribute itself is removed)

    bool is_p(P x) const { return kind == TokKind::P && p == x; }
    bool is_kw(Kw k) const { return kind == TokKind::Kw && kw == k; }
    bool is_ident() const { return kind == TokKind::Ident; }
    bool is_ident(std::string_view n) const { return kind == TokKind::Ident && text == n; }
    /// Identifier or keyword with this spelling (for macro names).
    bool is_word() const { return kind == TokKind::Ident || kind == TokKind::Kw; }
    /// Description for error messages, e.g. "`;`" or "identifier `x`".
    std::string describe() const;
};

/// Keeps texts that tokens point to but which do not appear verbatim in the source
/// (e.g. strings with resolved escapes). The views stay valid as long as
/// the store lives; a deque, so that nothing moves when adding.
class StringStore {
public:
    std::string_view keep(std::string s) {
        strings_.push_back(std::move(s));
        return strings_.back();
    }

private:
    std::deque<std::string> strings_;
};

/// Splits the source text; the last token is always `Eof`.
/// `file` is recorded in all positions.
/// Splits `src` into tokens. Without `diag` an error aborts (`CompileError`);
/// with `diag` it is collected there and lexing continues after the error.
/// With `raw` and `text` the tokens point into `src` or into `store`: both must
/// live as long as the tokens are used. Without `store` (e.g. in tests) a store
/// that lives until the end of the program is used.
std::vector<Token> lex(std::string_view src, int file = 0, Diagnostics* diag = nullptr, StringStore* store = nullptr);

}  // namespace cpp2c
