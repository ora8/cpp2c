#include "lexer.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace cpp2c {

namespace {

struct KwEntry {
    std::string_view name;  // Länge zur Compile-Zeit bekannt: Vergleich prüft zuerst die Länge, kein strlen
    Kw kw;
};

constexpr KwEntry KEYWORDS[] = {
    {"class", Kw::Class},       {"struct", Kw::Struct},     {"public", Kw::Public},
    {"private", Kw::Private},   {"protected", Kw::Protected}, {"virtual", Kw::Virtual},
    {"override", Kw::Override}, {"const", Kw::Const},       {"static", Kw::Static},
    {"inline", Kw::Inline},     {"explicit", Kw::Explicit}, {"friend", Kw::Friend},
    {"void", Kw::Void},         {"bool", Kw::Bool},         {"char", Kw::Char},
    {"short", Kw::Short},       {"int", Kw::Int},           {"long", Kw::Long},
    {"unsigned", Kw::Unsigned}, {"signed", Kw::Signed},     {"float", Kw::Float},
    {"double", Kw::Double},     {"auto", Kw::Auto},         {"if", Kw::If},
    {"else", Kw::Else},         {"while", Kw::While},       {"do", Kw::Do},
    {"for", Kw::For},           {"break", Kw::Break},       {"continue", Kw::Continue},
    {"return", Kw::Return},     {"new", Kw::New},           {"delete", Kw::Delete},
    {"nullptr", Kw::Nullptr},   {"this", Kw::This},         {"true", Kw::True},
    {"false", Kw::False},       {"operator", Kw::Operator}, {"using", Kw::Using},
    {"namespace", Kw::Namespace}, {"static_cast", Kw::StaticCast}, {"default", Kw::Default},
    {"template", Kw::Template}, {"typename", Kw::Typename},
};

constexpr std::string_view UNSUPPORTED[] = {
    "enum", "union", "switch", "case", "goto", "try", "catch", "throw", "typedef",
    "dynamic_cast", "reinterpret_cast", "const_cast", "mutable", "volatile", "constexpr",
    "decltype", "sizeof", "final", "noexcept", "extern", "register", "concept", "requires",
};

struct PEntry {
    std::string_view sym;  // wie KwEntry::name: Länge zur Compile-Zeit bekannt
    P p;
};

/// Längste Zeichenfolgen zuerst, damit gierig erkannt wird.
constexpr PEntry PUNCT[] = {
    {"...", P::Ellipsis}, {"<<=", P::ShlEq}, {">>=", P::ShrEq}, {"::", P::ColonColon},
    {"->", P::Arrow}, {"++", P::PlusPlus}, {"--", P::MinusMinus}, {"<<", P::Shl},
    {">>", P::Shr}, {"&&", P::AndAnd}, {"||", P::OrOr}, {"==", P::EqEq}, {"!=", P::Ne},
    {"<=", P::Le}, {">=", P::Ge}, {"+=", P::PlusEq}, {"-=", P::MinusEq},
    {"*=", P::StarEq}, {"/=", P::SlashEq}, {"%=", P::PercentEq}, {"&=", P::AmpEq},
    {"|=", P::PipeEq}, {"^=", P::CaretEq}, {"##", P::HashHash}, {"(", P::LParen},
    {")", P::RParen}, {"{", P::LBrace}, {"}", P::RBrace}, {"[", P::LBracket},
    {"]", P::RBracket}, {";", P::Semi}, {",", P::Comma}, {":", P::Colon}, {".", P::Dot},
    {"?", P::Question}, {"~", P::Tilde}, {"!", P::Bang}, {"+", P::Plus}, {"-", P::Minus},
    {"*", P::Star}, {"/", P::Slash}, {"%", P::Percent}, {"&", P::Amp}, {"|", P::Pipe},
    {"^", P::Caret}, {"=", P::Assign}, {"<", P::Lt}, {">", P::Gt}, {"#", P::Hash},
};

/// Index nach dem ersten Zeichen: Für jedes Zeichen die Positionen der
/// Tabelleneinträge, die damit beginnen, in der Reihenfolge der Tabelle (bei
/// PUNCT also weiterhin die längsten zuerst). Statt alle Einträge zu prüfen,
/// prüft der Lexer nur die wenigen mit passendem Anfang.
struct FirstCharIndex {
    static constexpr size_t MAX = 8;  // höchstens so viele Einträge pro Anfangszeichen
    std::array<std::array<uint8_t, MAX>, 256> at{};
    std::array<uint8_t, 256> count{};
};

template <class Table, class Name>
constexpr FirstCharIndex make_index(const Table& table, Name name) {
    FirstCharIndex ix;
    for (size_t i = 0; i < std::size(table); ++i) {
        auto c = static_cast<unsigned char>(name(table[i])[0]);
        if (ix.count[c] == FirstCharIndex::MAX) throw "FirstCharIndex::MAX zu klein";  // bricht die Übersetzung ab
        ix.at[c][ix.count[c]++] = static_cast<uint8_t>(i);
    }
    return ix;
}

constexpr FirstCharIndex KEYWORD_INDEX = make_index(KEYWORDS, [](const KwEntry& e) { return e.name; });
constexpr FirstCharIndex UNSUPPORTED_INDEX = make_index(UNSUPPORTED, [](std::string_view s) { return s; });
constexpr FirstCharIndex PUNCT_INDEX = make_index(PUNCT, [](const PEntry& e) { return e.sym; });

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_alnum(char c) { return is_digit(c) || is_alpha(c); }

int digit_value(char c, int radix) {
    int v = -1;
    if (is_digit(c)) v = c - '0';
    else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
    return (v >= 0 && v < radix) ? v : -1;
}

class Lexer {
public:
    Lexer(std::string_view src, int file, Diagnostics* diag, StringStore& store)
        : src_(src), file_(file), diag_(diag), store_(store) {}

    std::vector<Token> run() {
        std::vector<Token> tokens;
        // Obergrenze grob geschätzt (ein Token mit Leerraum braucht meist mindestens zwei Zeichen).
        // Reservieren belegt nur Adressraum; Speicher wird erst beim Füllen gebraucht. So
        // muss der Vektor nicht wachsen und dabei kurzzeitig doppelt Platz belegen.
        tokens.reserve(src_.size() / 2 + 16);
        for (;;) {
            try {
                skip_trivia();
            } catch (const CompileError& e) {  // nicht abgeschlossener Kommentar: steht am Dateiende
                if (!diag_) throw;
                diag_->add(e);
            }
            Span span = here();
            // Das Token direkt im Vektor anlegen und füllen: kein Temporärobjekt, das
            // zugewiesen und dann noch einmal verschoben werden muss.
            Token& t = tokens.emplace_back();
            size_t start = pos_;
            if (at_end()) {
                t.span = span;
                t.bol = true;
                return tokens;
            }
            char c = peek();
            try {
                if (is_digit(c) || (c == '.' && is_digit(peek(1)))) {
                    number(t);
                } else if (is_alpha(c) || c == '_') {
                    word(t);
                } else if (c == '"') {
                    t.kind = TokKind::Str;
                    size_t open = pos_;
                    std::string bytes = quoted('"');
                    // Ohne Escapes stehen die Bytes wörtlich im Quelltext: dann genügt eine View.
                    std::string_view inner = src_.substr(open + 1, pos_ - open - 2);
                    t.text = inner == bytes ? inner : store_.keep(std::move(bytes));
                } else if (c == '\'') {
                    std::string bytes = quoted('\'');
                    if (bytes.size() != 1) fail("Zeichenliteral muss genau ein Byte enthalten", span);
                    t.kind = TokKind::Char;
                    t.ival = static_cast<unsigned char>(bytes[0]);
                } else {
                    punct(t);
                }
            } catch (const CompileError& e) {
                if (!diag_) throw;
                diag_->add(e);
                tokens.pop_back();  // halb gefülltes Token verwerfen
                // Weiter hinter der Fehlerstelle; ein kaputtes Literal reicht bis zum Zeilenende
                if (pos_ == start) bump();
                if (c == '"' || c == '\'') {
                    while (!at_end() && peek() != '\n') bump();
                } else {
                    while (!at_end() && (is_alpha(peek()) || is_digit(peek()) || peek() == '_' || peek() == '.')) bump();
                }
                line_start_ = false;
                had_space_ = false;
                continue;
            }
            t.span = span;
            t.raw = src_.substr(start, pos_ - start);  // View, keine Kopie
            t.bol = line_start_;
            t.space = had_space_ || line_start_;
            line_start_ = false;
            had_space_ = false;
        }
    }

private:
    std::string_view src_;
    int file_;
    Diagnostics* diag_;
    StringStore& store_;
    size_t pos_ = 0;
    int line_ = 1;
    int col_ = 1;
    bool line_start_ = true;
    bool had_space_ = false;

    bool at_end() const { return pos_ >= src_.size(); }
    char peek(size_t n = 0) const { return pos_ + n < src_.size() ? src_[pos_ + n] : '\0'; }
    Span here() const { return Span{line_, col_, file_}; }

    char bump() {
        char c = src_[pos_++];
        if (c == '\n') {
            ++line_;
            col_ = 1;
            line_start_ = true;
        } else if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) {
            ++col_;  // UTF-8-Folgebytes zählen nicht als eigene Spalte
        }
        return c;
    }

    /// `\` direkt vor dem Zeilenende verbindet zwei Zeilen.
    bool at_splice() const { return peek() == '\\' && (peek(1) == '\n' || (peek(1) == '\r' && peek(2) == '\n')); }

    void skip_splice() {
        bool keep = line_start_;
        bump();
        if (peek() == '\r') bump();
        bump();
        line_start_ = keep;
    }

    void skip_trivia() {
        for (;;) {
            char c = peek();
            if (at_splice()) {
                skip_splice();
                had_space_ = true;
            } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
                bump();
                had_space_ = true;
            } else if (c == '/' && peek(1) == '/') {
                while (!at_end() && peek() != '\n') {
                    if (at_splice()) skip_splice();
                    else bump();
                }
                had_space_ = true;
            } else if (c == '/' && peek(1) == '*') {
                Span start = here();
                bump();
                bump();
                for (;;) {
                    if (at_end()) fail("nicht abgeschlossener Kommentar", start);
                    if (peek() == '*' && peek(1) == '/') {
                        bump();
                        bump();
                        break;
                    }
                    bump();
                }
                had_space_ = true;
            } else {
                return;
            }
        }
    }

    /// Füllt `t` (schon im Token-Vektor angelegt) statt ein neues Token zurückzugeben.
    void word(Token& t) {
        // Ein Wort enthält nur ASCII-Buchstaben, Ziffern und `_`, also keinen
        // Zeilenumbruch: Position und Spalte direkt weiterzählen statt bump().
        size_t start = pos_;
        while (is_alnum(peek()) || peek() == '_') ++pos_;
        col_ += static_cast<int>(pos_ - start);
        std::string_view s(src_.data() + start, pos_ - start);
        t.kind = TokKind::Ident;
        auto c0 = static_cast<unsigned char>(s[0]);  // ein Wort ist nie leer
        for (size_t i = 0; i < KEYWORD_INDEX.count[c0]; ++i) {
            const KwEntry& k = KEYWORDS[KEYWORD_INDEX.at[c0][i]];
            if (s == k.name) {
                t.kind = TokKind::Kw;
                t.kw = k.kw;
                break;
            }
        }
        t.text = s;  // View in den Quelltext
    }

    /// Füllt `t` (schon im Token-Vektor angelegt) statt ein neues Token zurückzugeben.
    void number(Token& t) {
        Span span = here();
        int radix = 10;
        if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) radix = 16;
        if (peek() == '0' && (peek(1) == 'b' || peek(1) == 'B')) radix = 2;
        if (radix != 10) {
            bump();
            bump();
        }
        std::string text;
        bool is_float = false;
        for (;;) {
            char c = peek();
            if (c == '\'' && digit_value(peek(1), radix) >= 0) {
                bump();
            } else if (digit_value(c, radix) >= 0) {
                text += bump();
            } else if (c == '.' && radix == 10 && !is_float) {
                is_float = true;
                text += bump();
            } else if ((c == 'e' || c == 'E') && radix == 10) {
                is_float = true;
                bump();
                text += 'e';
                if (peek() == '+' || peek() == '-') text += bump();
            } else {
                break;
            }
        }
        if (is_float) {
            t.kind = TokKind::Float;
            if (peek() == 'f' || peek() == 'F') {
                bump();
                t.fsuf = true;
            }
            char* end = nullptr;
            t.fval = std::strtod(text.c_str(), &end);
            if (end != text.c_str() + text.size()) fail("ungültige Gleitkommazahl", span);
            if (!std::isfinite(t.fval)) fail("Gleitkommazahl ist zu gross", span);
            return;
        }
        // Oktalzahlen wie in C: führende 0
        std::string digits = text;
        if (radix == 10 && text.size() > 1 && text[0] == '0') {
            radix = 8;
            digits = text.substr(1);
        }
        if (digits.empty()) fail("Ziffern erwartet", span);
        uint64_t v = 0;
        for (char c : digits) {
            int d = digit_value(c, radix);
            if (d < 0) fail("ungültige Ziffer", span);
            if (v > (UINT64_MAX - static_cast<uint64_t>(d)) / static_cast<uint64_t>(radix)) {
                fail("Zahl ist zu gross", span);
            }
            v = v * static_cast<uint64_t>(radix) + static_cast<uint64_t>(d);
        }
        t.kind = TokKind::Int;
        t.ival = v;
        t.suf.non_decimal = radix != 10;
        for (;;) {
            char c = peek();
            if ((c == 'u' || c == 'U') && !t.suf.is_unsigned) {
                t.suf.is_unsigned = true;
            } else if ((c == 'l' || c == 'L') && t.suf.longs < 2) {
                ++t.suf.longs;
            } else if (is_alnum(c) || c == '_') {
                fail("ungültiges Zahlensuffix", span);
            } else {
                break;
            }
            bump();
        }
    }

    /// Zeichen- oder Zeichenkettenliteral mit C-Escapes; liefert die Bytes.
    std::string quoted(char quote) {
        Span start = here();
        bump();
        std::string out;
        for (;;) {
            if (at_splice()) {
                skip_splice();
                continue;
            }
            if (at_end() || peek() == '\n') fail("nicht abgeschlossenes Literal", start);
            Span esc = here();
            char c = bump();
            if (c == quote) return out;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (at_end()) fail("nicht abgeschlossenes Literal", start);
            char e = bump();
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case '0': out += '\0'; break;
                case 'a': out += '\a'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'v': out += '\v'; break;
                case '\\': out += '\\'; break;
                case '\'': out += '\''; break;
                case '"': out += '"'; break;
                case '?': out += '?'; break;
                case 'x': {
                    unsigned v = 0;
                    int n = 0;
                    while (digit_value(peek(), 16) >= 0) {
                        v = v * 16 + static_cast<unsigned>(digit_value(bump(), 16));
                        ++n;
                        if (v > 255) break;
                    }
                    if (n == 0 || v > 255) fail("ungültige \\x-Sequenz", esc);
                    out += static_cast<char>(v);
                    break;
                }
                default: fail(std::string("unbekannte Escape-Sequenz `\\") + e + "`", esc);
            }
        }
    }

    /// Füllt `t` (schon im Token-Vektor angelegt) statt ein neues Token zurückzugeben.
    void punct(Token& t) {
        Span span = here();
        const auto c = static_cast<unsigned char>(peek());
        for (size_t i = 0; i < PUNCT_INDEX.count[c]; ++i) {
            const auto& [s, p] = PUNCT[PUNCT_INDEX.at[c][i]];
            // compare() kürzt am Dateiende ab, ein zu kurzer Rest passt also nicht.
            if (src_.compare(pos_, s.size(), s) == 0) {
                // Satzzeichen sind ASCII ohne Zeilenumbruch: direkt weiterzählen statt bump().
                pos_ += s.size();
                col_ += static_cast<int>(s.size());
                t.kind = TokKind::P;
                t.p = p;
                return;
            }
        }
        (void)span;
        t.kind = TokKind::Other;
        size_t start = pos_;
        bump();
        while (!at_end() && (static_cast<unsigned char>(peek()) & 0xC0) == 0x80) bump();  // UTF-8
        t.text = src_.substr(start, pos_ - start);
    }
};

}  // namespace

const char* kw_name(Kw k) {
    for (const auto& e : KEYWORDS)
        if (e.kw == k) return e.name.data();  // Literale sind nullterminiert
    return "?";
}

const char* p_symbol(P p) {
    for (const auto& e : PUNCT)
        if (e.p == p) return e.sym.data();  // Literale sind nullterminiert
    return "?";
}

bool is_unsupported_keyword(std::string_view word) {
    if (word.empty()) return false;
    auto c0 = static_cast<unsigned char>(word[0]);
    for (size_t i = 0; i < UNSUPPORTED_INDEX.count[c0]; ++i)
        if (word == UNSUPPORTED[UNSUPPORTED_INDEX.at[c0][i]]) return true;
    return false;
}

std::string Token::describe() const {
    switch (kind) {
        case TokKind::Int: return "Zahl `" + std::to_string(ival) + "`";
        case TokKind::Float: return "Zahl";
        case TokKind::Char: return "Zeichenliteral";
        case TokKind::Str: return "Zeichenkette";
        case TokKind::Other: return "Zeichen `" + std::string(text) + "`";
        case TokKind::Ident: return "Bezeichner `" + std::string(text) + "`";
        case TokKind::Kw: return std::string("`") + kw_name(kw) + "`";
        case TokKind::P: return std::string("`") + p_symbol(p) + "`";
        case TokKind::Eof: return "Dateiende";
    }
    return "?";
}

std::vector<Token> lex(std::string_view src, int file, Diagnostics* diag, StringStore* store) {
    static StringStore fallback;  // ohne eigenen Store, z. B. in Tests
    return Lexer(src, file, diag, store ? *store : fallback).run();
}

}  // namespace cpp2c
