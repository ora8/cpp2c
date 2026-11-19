// Lexer: zerlegt C++-Quelltext in Tokens.
//
// Der Lexer kennt keine Präprozessor-Direktiven; er liefert `#` und `##` als
// gewöhnliche Tokens und merkt sich pro Token, ob es am Zeilenanfang steht und
// ob Leerraum davor stand. Daraus baut der Präprozessor Direktiven und
// Makros. Zeilenfortsetzungen (`\` am Zeilenende) werden hier entfernt.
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

/// Suffix eines Ganzzahl-Literals.
struct IntSuffix {
    bool is_unsigned = false;
    uint8_t longs = 0;         // 0 = keins, 1 = `l`, 2 = `ll`
    bool non_decimal = false;  // hexadezimal, oktal oder binär geschrieben
    bool operator==(const IntSuffix&) const = default;
};

enum class Kw : uint8_t {  // ein Byte genügt: hält Token und Expr klein
    Class, Struct, Public, Private, Protected, Virtual, Override, Const, Static, Inline,
    Explicit, Friend, Void, Bool, Char, Short, Int, Long, Unsigned, Signed, Float, Double,
    Auto, If, Else, While, Do, For, Break, Continue, Return, New, Delete, Nullptr, This,
    True, False, Operator, Using, Namespace, StaticCast, Default, Template, Typename,
};

enum class P : uint8_t {
    LParen, RParen, LBrace, RBrace, LBracket, RBracket, Semi, Comma, Colon, ColonColon,
    Dot, Arrow, Question, Tilde, Bang, Plus, Minus, Star, Slash, Percent, Amp, Pipe,
    Caret, Shl, Shr, AndAnd, OrOr, Assign, EqEq, Ne, Lt, Le, Gt, Ge, PlusPlus,
    MinusMinus, PlusEq, MinusEq, StarEq, SlashEq, PercentEq, AmpEq, PipeEq, CaretEq,
    ShlEq, ShrEq, Hash, HashHash, Ellipsis,
};

const char* kw_name(Kw k);
const char* p_symbol(P p);

/// C++-Schlüsselwörter, die diese Teilmenge nicht kennt (werden nach dem
/// Präprozessor als Fehler gemeldet).
bool is_unsupported_keyword(std::string_view word);

/// `Other`: einzelnes Zeichen, das in C++ kein Token bilden kann (z. B. `@` oder
/// ein Umlaut). Erst der Parser meldet es – in `#if 0`-Blöcken stört es nicht.
// Art	Bedeutung	Beispiele	belegte Felder
// Int	Ganzzahl-Literal	42, 0x1F, 10u, 5LL	ival (Wert), suf (Suffix wie u/L)
// Float	Gleitkomma-Literal	3.14, 1e-3, 2.5f	fval, fsuf (f-Suffix)
// Char	Zeichenliteral	'a', '\n'	ival (Zeichencode)
// Str	Zeichenkette	"Hallo\n"	text (Bytes mit aufgelösten Escapes)
// Ident	Bezeichner	Konto, saldo_, main, cout	text
// Kw	Schlüsselwort	class, if, return, int, const	kw (Aufzählung Kw::Class usw.)
// P	Satzzeichen oder Operator (punctuator)	;, {, ::, ->, <<=, ..., #	p (Aufzählung P::Semi usw.)
// Other	Zeichen, das kein C++-Token bilden kann	@, $, ä ausserhalb von Strings	text
// Eof	Dateiende	–	–
enum class TokKind : uint8_t { Int, Float, Char, Str, Ident, Kw, P, Other, Eof };

/// Namen der Makros, die beim Erzeugen eines Tokens schon expandiert wurden
/// (verhindert endlose Rekursion).
using HideSet = ref_count_ptr<const std::set<std::string>>;

// Feld	gilt für	Inhalt
// ival	Int, Char	Zahlenwert bzw. Zeichencode. Er ist uint64_t, damit auch 18446744073709551615ull passt.
// suf	Int	Suffix als IntSuffix: is_unsigned (u), longs (0, 1 = l, 2 = ll), non_decimal
// fval, fsuf	Float	Wert als double, und ob ein f-Suffix da war (2.5f → float)
// text	Ident, Str, Other	Name des Bezeichners bzw. Bytes der Zeichenkette mit aufgelösten Escapes ("a\n" → a + Zeilenumbruch)
// kw	Kw	welches Schlüsselwort, z. B. Kw::Class
// p	P	welches Satzzeichen, z. B. P::Semi oder P::ColonColon
// Feld	Zweck
// span	Datei, Zeile und Spalte. Jede Fehlermeldung (--> datei.cpp:13:31) stammt von hier.
// raw	Originale Schreibweise, z. B. 0x1F bei ival = 31 oder "a\n" mit Backslash. Sie wird gebraucht für cpp2c -E, für ## (verklebt die Schreibweisen und lext sie neu), für #arg (macht ein Argument zur Zeichenkette) und für die Prüfung, ob ein Makro „anders definiert“ ist.
// bol	beginning of line: erstes Token einer Zeile. Damit erkennt der Präprozessor Direktiven (# nur am Zeilenanfang), und eine Direktive endet beim nächsten Token mit bol. Die Fehlererholung im Parser setzt nach einem vergessenen ; dort wieder auf.
// space	Vor dem Token stand Leerraum. Wichtig für #define F(x) (Funktionsmakro) gegenüber #define F (x) (Objektmakro, dessen Wert (x) ist) und für eine lesbare Ausgabe von -E.
// Die Felder sind nach Grösse geordnet (erst die 8-Byte-Felder, dann die kleinen),
// damit der Compiler keine Füllbytes einfügen muss: 112 statt 152 Byte pro Token.
struct Token {
    std::string_view text; // Ident, Str (Bytes), Other: View in den Quelltext oder einen StringStore
    std::string_view raw;  // Schreibweise: View in den Quelltext bzw. SourceManager::keep
    uint64_t ival = 0;     // Int, Char
    double fval = 0;       // Float
    HideSet hide;          // Präprozessor
    Span span;
    TokKind kind = TokKind::Eof;
    Kw kw{};
    P p{};
    IntSuffix suf;         // Int
    bool fsuf = false;     // Float mit `f`-Suffix
    bool bol = false;      // erstes Token einer Zeile
    bool space = false;    // Leerraum davor

    bool is_p(P x) const { return kind == TokKind::P && p == x; }
    bool is_kw(Kw k) const { return kind == TokKind::Kw && kw == k; }
    bool is_ident() const { return kind == TokKind::Ident; }
    bool is_ident(std::string_view n) const { return kind == TokKind::Ident && text == n; }
    /// Bezeichner oder Schlüsselwort mit dieser Schreibweise (für Makronamen).
    bool is_word() const { return kind == TokKind::Ident || kind == TokKind::Kw; }
    /// Beschreibung für Fehlermeldungen, z. B. "`;`" oder "Bezeichner `x`".
    std::string describe() const;
};

/// Bewahrt Texte auf, auf die Tokens zeigen, die nicht wörtlich im Quelltext
/// stehen (z. B. Zeichenketten mit aufgelösten Escapes). Die Views bleiben gültig,
/// solange der Store lebt; eine deque, damit beim Hinzufügen nichts umzieht.
class StringStore {
public:
    std::string_view keep(std::string s) {
        strings_.push_back(std::move(s));
        return strings_.back();
    }

private:
    std::deque<std::string> strings_;
};

/// Zerlegt den Quelltext; das letzte Token ist immer `Eof`.
/// `file` wird in alle Positionen eingetragen.
/// Zerlegt `src` in Tokens. Ohne `diag` bricht ein Fehler ab (`CompileError`);
/// mit `diag` wird er dort gesammelt, und es geht hinter der Fehlerstelle weiter.
/// Die Tokens zeigen mit `raw` und `text` in `src` bzw. in `store`: Beide müssen
/// leben, solange die Tokens benutzt werden. Ohne `store` (z. B. in Tests) dient
/// ein Store, der bis zum Programmende lebt.
std::vector<Token> lex(std::string_view src, int file = 0, Diagnostics* diag = nullptr, StringStore* store = nullptr);

}  // namespace cpp2c
