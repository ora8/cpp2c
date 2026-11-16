#include "lexer.hpp"

#include <cmath>
#include <cstdlib>
#include <utility>

namespace cpp2c {

namespace {

struct KwEntry {
  const char *name;
  Kw kw;
};

constexpr KwEntry KEYWORDS[] = {
    {"class", Kw::Class},
    {"struct", Kw::Struct},
    {"public", Kw::Public},
    {"private", Kw::Private},
    {"protected", Kw::Protected},
    {"virtual", Kw::Virtual},
    {"override", Kw::Override},
    {"const", Kw::Const},
    {"static", Kw::Static},
    {"inline", Kw::Inline},
    {"explicit", Kw::Explicit},
    {"friend", Kw::Friend},
    {"void", Kw::Void},
    {"bool", Kw::Bool},
    {"char", Kw::Char},
    {"short", Kw::Short},
    {"int", Kw::Int},
    {"long", Kw::Long},
    {"unsigned", Kw::Unsigned},
    {"signed", Kw::Signed},
    {"float", Kw::Float},
    {"double", Kw::Double},
    {"auto", Kw::Auto},
    {"if", Kw::If},
    {"else", Kw::Else},
    {"while", Kw::While},
    {"do", Kw::Do},
    {"for", Kw::For},
    {"break", Kw::Break},
    {"continue", Kw::Continue},
    {"return", Kw::Return},
    {"new", Kw::New},
    {"delete", Kw::Delete},
    {"nullptr", Kw::Nullptr},
    {"this", Kw::This},
    {"true", Kw::True},
    {"false", Kw::False},
    {"operator", Kw::Operator},
    {"using", Kw::Using},
    {"namespace", Kw::Namespace},
    {"static_cast", Kw::StaticCast},
    {"default", Kw::Default},
};

/// C++-Schlüsselwörter, die diese Teilmenge nicht kennt.
constexpr const char *UNSUPPORTED[] = {
    "template",
    "typename",
    "enum",
    "union",
    "switch",
    "case",
    "goto",
    "try",
    "catch",
    "throw",
    "typedef",
    "dynamic_cast",
    "reinterpret_cast",
    "const_cast",
    "mutable",
    "volatile",
    "constexpr",
    "decltype",
    "sizeof",
    "final",
    "noexcept",
    "extern",
    "register",
};

struct PEntry {
  const char *sym;
  P p;
};

/// Längste Zeichenfolgen zuerst, damit gierig erkannt wird.
constexpr PEntry PUNCT[] = {
    {"<<=", P::ShlEq},    {">>=", P::ShrEq},   {"::", P::ColonColon},
    {"->", P::Arrow},     {"++", P::PlusPlus}, {"--", P::MinusMinus},
    {"<<", P::Shl},       {">>", P::Shr},      {"&&", P::AndAnd},
    {"||", P::OrOr},      {"==", P::EqEq},     {"!=", P::Ne},
    {"<=", P::Le},        {">=", P::Ge},       {"+=", P::PlusEq},
    {"-=", P::MinusEq},   {"*=", P::StarEq},   {"/=", P::SlashEq},
    {"%=", P::PercentEq}, {"&=", P::AmpEq},    {"|=", P::PipeEq},
    {"^=", P::CaretEq},   {"(", P::LParen},    {")", P::RParen},
    {"{", P::LBrace},     {"}", P::RBrace},    {"[", P::LBracket},
    {"]", P::RBracket},   {";", P::Semi},      {",", P::Comma},
    {":", P::Colon},      {".", P::Dot},       {"?", P::Question},
    {"~", P::Tilde},      {"!", P::Bang},      {"+", P::Plus},
    {"-", P::Minus},      {"*", P::Star},      {"/", P::Slash},
    {"%", P::Percent},    {"&", P::Amp},       {"|", P::Pipe},
    {"^", P::Caret},      {"=", P::Assign},    {"<", P::Lt},
    {">", P::Gt},
};

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool is_alnum(char c) { return is_digit(c) || is_alpha(c); }

int digit_value(char c, int radix) {
  int v = -1;
  if (is_digit(c))
    v = c - '0';
  else if (c >= 'a' && c <= 'f')
    v = c - 'a' + 10;
  else if (c >= 'A' && c <= 'F')
    v = c - 'A' + 10;
  return (v >= 0 && v < radix) ? v : -1;
}

class Lexer {
public:
  explicit Lexer(const std::string &src) : src_(src) {}

  std::vector<Token> run() {
    std::vector<Token> tokens;
    for (;;) {
      skip_trivia();
      Span span = here();
      if (at_end()) {
        Token t;
        t.span = span;
        tokens.push_back(t);
        return tokens;
      }
      char c = peek();
      if (c == '#' && line_start_) {
        directive();
        continue;
      }
      line_start_ = false;
      Token t;
      if (is_digit(c) || (c == '.' && is_digit(peek(1)))) {
        t = number();
      } else if (is_alpha(c) || c == '_') {
        t = word(span);
      } else if (c == '"') {
        t.kind = TokKind::Str;
        t.text = quoted('"');
      } else if (c == '\'') {
        std::string bytes = quoted('\'');
        if (bytes.size() != 1)
          fail("Zeichenliteral muss genau ein Byte enthalten", span);
        t.kind = TokKind::Char;
        t.ival = static_cast<unsigned char>(bytes[0]);
      } else {
        t = punct();
      }
      t.span = span;
      tokens.push_back(std::move(t));
    }
  }

private:
  const std::string &src_;
  size_t pos_ = 0;
  int line_ = 1;
  int col_ = 1;
  bool line_start_ = true;

  bool at_end() const { return pos_ >= src_.size(); }
  char peek(size_t n = 0) const {
    return pos_ + n < src_.size() ? src_[pos_ + n] : '\0';
  }
  Span here() const { return Span{line_, col_}; }

  char bump() {
    char c = src_[pos_++];
    if (c == '\n') {
      ++line_;
      col_ = 1;
      line_start_ = true;
    } else if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) {
      ++col_; // UTF-8-Folgebytes zählen nicht als eigene Spalte
    }
    return c;
  }

  void skip_trivia() {
    for (;;) {
      char c = peek();
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
          c == '\v') {
        bump();
      } else if (c == '/' && peek(1) == '/') {
        while (!at_end() && peek() != '\n')
          bump();
      } else if (c == '/' && peek(1) == '*') {
        Span start = here();
        bump();
        bump();
        for (;;) {
          if (at_end())
            fail("nicht abgeschlossener Kommentar", start);
          if (peek() == '*' && peek(1) == '/') {
            bump();
            bump();
            break;
          }
          bump();
        }
      } else {
        return;
      }
    }
  }

  void directive() {
    Span span = here();
    std::string text;
    while (!at_end() && peek() != '\n')
      text += bump();
    size_t i = 1;
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
      ++i;
    if (text.compare(i, 7, "include") != 0) {
      fail("Präprozessor-Direktive `" + text +
               "` wird nicht unterstützt (nur #include)",
           span);
    }
  }

  Token word(Span span) {
    std::string s;
    while (is_alnum(peek()) || peek() == '_')
      s += bump();
    Token t;
    for (const auto &k : KEYWORDS) {
      if (s == k.name) {
        t.kind = TokKind::Kw;
        t.kw = k.kw;
        return t;
      }
    }
    for (const char *u : UNSUPPORTED) {
      if (s == u)
        fail("`" + s + "` wird von dieser C++-Teilmenge nicht unterstützt",
             span);
    }
    t.kind = TokKind::Ident;
    t.text = std::move(s);
    return t;
  }

  Token number() {
    Span span = here();
    int radix = 10;
    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X'))
      radix = 16;
    if (peek() == '0' && (peek(1) == 'b' || peek(1) == 'B'))
      radix = 2;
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
        if (peek() == '+' || peek() == '-')
          text += bump();
      } else {
        break;
      }
    }
    Token t;
    if (is_float) {
      t.kind = TokKind::Float;
      if (peek() == 'f' || peek() == 'F') {
        bump();
        t.fsuf = true;
      }
      char *end = nullptr;
      t.fval = std::strtod(text.c_str(), &end);
      if (end != text.c_str() + text.size())
        fail("ungültige Gleitkommazahl", span);
      if (!std::isfinite(t.fval))
        fail("Gleitkommazahl ist zu gross", span);
      return t;
    }
    // Oktalzahlen wie in C: führende 0
    std::string digits = text;
    if (radix == 10 && text.size() > 1 && text[0] == '0') {
      radix = 8;
      digits = text.substr(1);
    }
    if (digits.empty())
      fail("Ziffern erwartet", span);
    uint64_t v = 0;
    for (char c : digits) {
      int d = digit_value(c, radix);
      if (d < 0)
        fail("ungültige Ziffer", span);
      if (v > (UINT64_MAX - static_cast<uint64_t>(d)) /
                  static_cast<uint64_t>(radix)) {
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
    return t;
  }

  /// Zeichen- oder Zeichenkettenliteral mit C-Escapes; liefert die Bytes.
  std::string quoted(char quote) {
    Span start = here();
    bump();
    std::string out;
    for (;;) {
      if (at_end() || peek() == '\n')
        fail("nicht abgeschlossenes Literal", start);
      Span esc = here();
      char c = bump();
      if (c == quote)
        return out;
      if (c != '\\') {
        out += c;
        continue;
      }
      if (at_end())
        fail("nicht abgeschlossenes Literal", start);
      char e = bump();
      switch (e) {
      case 'n':
        out += '\n';
        break;
      case 't':
        out += '\t';
        break;
      case 'r':
        out += '\r';
        break;
      case '0':
        out += '\0';
        break;
      case 'a':
        out += '\a';
        break;
      case 'b':
        out += '\b';
        break;
      case 'f':
        out += '\f';
        break;
      case 'v':
        out += '\v';
        break;
      case '\\':
        out += '\\';
        break;
      case '\'':
        out += '\'';
        break;
      case '"':
        out += '"';
        break;
      case '?':
        out += '?';
        break;
      case 'x': {
        unsigned v = 0;
        int n = 0;
        while (digit_value(peek(), 16) >= 0) {
          v = v * 16 + static_cast<unsigned>(digit_value(bump(), 16));
          ++n;
          if (v > 255)
            break;
        }
        if (n == 0 || v > 255)
          fail("ungültige \\x-Sequenz", esc);
        out += static_cast<char>(v);
        break;
      }
      default:
        fail(std::string("unbekannte Escape-Sequenz `\\") + e + "`", esc);
      }
    }
  }

  Token punct() {
    Span span = here();
    for (const auto &[sym, p] : PUNCT) {
      std::string_view s(sym);
      bool match = true;
      for (size_t i = 0; i < s.size(); ++i) {
        if (peek(i) != s[i]) {
          match = false;
          break;
        }
      }
      if (match) {
        for (size_t i = 0; i < s.size(); ++i)
          bump();
        Token t;
        t.kind = TokKind::P;
        t.p = p;
        return t;
      }
    }
    unsigned char c = static_cast<unsigned char>(peek());
    if (c >= 0x80)
      fail("unerwartetes Zeichen (nur ASCII ausserhalb von Literalen)", span);
    fail(std::string("unerwartetes Zeichen `") + static_cast<char>(c) + "`",
         span);
  }
};

} // namespace

const char *kw_name(Kw k) {
  for (const auto &e : KEYWORDS)
    if (e.kw == k)
      return e.name;
  return "?";
}

const char *p_symbol(P p) {
  for (const auto &e : PUNCT)
    if (e.p == p)
      return e.sym;
  return "?";
}

std::string Token::describe() const {
  switch (kind) {
  case TokKind::Int:
    return "Zahl `" + std::to_string(ival) + "`";
  case TokKind::Float:
    return "Zahl";
  case TokKind::Char:
    return "Zeichenliteral";
  case TokKind::Str:
    return "Zeichenkette";
  case TokKind::Ident:
    return "Bezeichner `" + text + "`";
  case TokKind::Kw:
    return std::string("`") + kw_name(kw) + "`";
  case TokKind::P:
    return std::string("`") + p_symbol(p) + "`";
  case TokKind::Eof:
    return "Dateiende";
  }
  return "?";
}

std::vector<Token> lex(const std::string &src) { return Lexer(src).run(); }

} // namespace cpp2c
