// Lexer: zerlegt C++-Quelltext in Tokens.
//
// `#include`-Zeilen werden überlesen (die Standardbibliothek ist eingebaut),
// andere Präprozessor-Direktiven werden abgelehnt.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "error.hpp"

namespace cpp2c {

/// Suffix eines Ganzzahl-Literals.
struct IntSuffix {
    bool is_unsigned = false;
    int longs = 0;             // 0 = keins, 1 = `l`, 2 = `ll`
    bool non_decimal = false;  // hexadezimal, oktal oder binär geschrieben
    bool operator==(const IntSuffix&) const = default;
};

enum class Kw {
    Class, Struct, Public, Private, Protected, Virtual, Override, Const, Static, Inline,
    Explicit, Friend, Void, Bool, Char, Short, Int, Long, Unsigned, Signed, Float, Double,
    Auto, If, Else, While, Do, For, Break, Continue, Return, New, Delete, Nullptr, This,
    True, False, Operator, Using, Namespace, StaticCast, Default,
};

enum class P {
    LParen, RParen, LBrace, RBrace, LBracket, RBracket, Semi, Comma, Colon, ColonColon,
    Dot, Arrow, Question, Tilde, Bang, Plus, Minus, Star, Slash, Percent, Amp, Pipe,
    Caret, Shl, Shr, AndAnd, OrOr, Assign, EqEq, Ne, Lt, Le, Gt, Ge, PlusPlus,
    MinusMinus, PlusEq, MinusEq, StarEq, SlashEq, PercentEq, AmpEq, PipeEq, CaretEq,
    ShlEq, ShrEq,
};

const char* kw_name(Kw k);
const char* p_symbol(P p);

enum class TokKind { Int, Float, Char, Str, Ident, Kw, P, Eof };

struct Token {
    TokKind kind = TokKind::Eof;
    uint64_t ival = 0;     // Int, Char
    IntSuffix suf;         // Int
    double fval = 0;       // Float
    bool fsuf = false;     // Float mit `f`-Suffix
    std::string text;      // Ident, Str (Bytes)
    Kw kw{};
    P p{};
    Span span;

    bool is_p(P x) const { return kind == TokKind::P && p == x; }
    bool is_kw(Kw k) const { return kind == TokKind::Kw && kw == k; }
    bool is_ident() const { return kind == TokKind::Ident; }
    bool is_ident(std::string_view n) const { return kind == TokKind::Ident && text == n; }
    /// Beschreibung für Fehlermeldungen, z. B. "`;`" oder "Bezeichner `x`".
    std::string describe() const;
};

/// Zerlegt den Quelltext; das letzte Token ist immer `Eof`.
std::vector<Token> lex(const std::string& src);

}  // namespace cpp2c
