#include "preprocessor.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>

namespace cpp2c {

namespace fs = std::filesystem;

namespace {

/// Standard-Header, die überlesen werden (die Bibliothek ist eingebaut).
const char* const SYSTEM_HEADERS[] = {
    "iostream", "cstdio", "cstdlib", "cmath", "cstring", "cstdint", "cstddef", "climits",
    "stdio.h",  "stdlib.h", "math.h", "string.h", "stdint.h", "stddef.h", "limits.h", "ostream",
    "istream",  "iomanip", "utility", "algorithm", "cassert", "assert.h",
};

bool is_system_header(const std::string& name) {
    for (const char* h : SYSTEM_HEADERS)
        if (name == h) return true;
    return false;
}

struct Macro {
    bool function_like = false;
    std::vector<std::string> params;
    bool variadic = false;
    std::vector<Token> body;
    Span span;
};

struct Cond {
    bool active;       // wird dieser Zweig gerade übernommen?
    bool taken;        // wurde schon ein Zweig übernommen?
    bool seen_else;
    bool parent_active;
    Span span;
};

struct Frame {
    int file;
    size_t cond_depth;
    fs::path dir;
};

HideSet with_name(const HideSet& hs, const std::string& name) {
    std::set<std::string> s = hs ? *hs : std::set<std::string>{};
    s.insert(name);
    return make_ref_count_ptr<const std::set<std::string>>(std::move(s));
}

HideSet merge(const HideSet& a, const HideSet& b) {
    if (!a) return b;
    if (!b) return a;
    std::set<std::string> s = *a;
    s.insert(b->begin(), b->end());
    return make_ref_count_ptr<const std::set<std::string>>(std::move(s));
}

/// Platzhalter für leere Argumente neben `##`.
Token placemarker() {
    Token t;
    t.kind = TokKind::Eof;
    t.text = "<placemarker>";
    return t;
}

bool is_placemarker(const Token& t) { return t.kind == TokKind::Eof && t.text == "<placemarker>"; }

std::string spelling(const std::vector<Token>& toks, size_t from = 0) {
    std::string s;
    for (size_t i = from; i < toks.size(); ++i) {
        if (i > from && toks[i].space) s += ' ';
        s += toks[i].raw;
    }
    return s;
}

std::string read_file(const fs::path& p, bool& ok) {
    std::ifstream f(p, std::ios::binary);
    ok = static_cast<bool>(f);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

/// Eingabe des Präprozessors als Stapel von Segmenten. Ein Segment ist eine
/// Token-Folge mit Leseposition: eine Datei, das Ergebnis einer Makroexpansion …
/// Vorne einfügen (`#include`, Expansion) legt ein neues Segment oben auf – die
/// Tokens werden dabei weder umgedreht noch umkopiert.
/// Invariante: Kein Segment im Stapel ist ausgeschöpft.
class TokenStack {
public:
    bool empty() const { return segs_.empty(); }
    size_t size() const {
        size_t n = 0;
        for (const auto& s : segs_) n += s.toks.size() - s.pos;
        return n;
    }
    const Token& front() const { return segs_.back().toks[segs_.back().pos]; }
    Token pop_front() {
        Segment& s = segs_.back();
        Token t = std::move(s.toks[s.pos++]);
        if (s.pos == s.toks.size()) segs_.pop_back();
        return t;
    }
    void push_front(Token t) {
        // Meist wurde gerade ein Token aus dem obersten Segment genommen: dessen Platz nutzen.
        if (!segs_.empty() && segs_.back().pos > 0) {
            Segment& s = segs_.back();
            s.toks[--s.pos] = std::move(t);
            return;
        }
        std::vector<Token> one;
        one.push_back(std::move(t));
        segs_.push_back(Segment{std::move(one), 0});
    }
    /// Legt `toks` vor die bisherige Eingabe (toks[0] kommt als Nächstes).
    void prepend(std::vector<Token>&& toks) {
        if (!toks.empty()) segs_.push_back(Segment{std::move(toks), 0});
    }
    void prepend(const std::vector<Token>& toks) {
        if (!toks.empty()) segs_.push_back(Segment{toks, 0});
    }

private:
    struct Segment {
        std::vector<Token> toks;
        size_t pos = 0;
    };
    std::vector<Segment> segs_;  // oberstes Segment hinten
};

class Preprocessor {
public:
    Preprocessor(const PreprocessOptions& opts, SourceManager& sm) : opts_(opts), sm_(sm) {}

    PreprocessResult run(const std::string& src) {
        int main_file = sm_.add(opts_.file_name, src);
        define_builtin("__cplusplus", "201703L");
        define_builtin("__cpp2c__", "1");
        define_builtin("__LINE__", "0");  // Wert wird bei der Expansion eingesetzt
        define_builtin("__FILE__", "\"\"");
        for (const auto& [name, value] : opts_.defines) define_builtin(name, value.empty() ? "1" : value);
        fs::path dir = fs::path(opts_.file_name).parent_path();
        canon_.push_back(canonical(opts_.file_name));
        try {
            push_file(main_file, dir);
            // Die meisten Tokens kommen unverändert durch. Reservieren belegt nur Adressraum,
            // erspart aber das wiederholte Umkopieren beim Wachsen.
            out_.reserve(in_.size());
            loop();
        } catch (const Diagnostics::LimitReached&) {
        } catch (const Diagnostics::Fatal&) {
        }
        diag_.raise_if_any();
        return PreprocessResult{std::move(out_), std::move(warnings_)};
    }

private:
    const PreprocessOptions& opts_;
    SourceManager& sm_;
    std::map<std::string, Macro, std::less<>> macros_;  // less<>: Suche direkt mit string_view
    std::vector<Cond> conds_;
    std::vector<Frame> frames_;
    std::vector<std::string> canon_;  // pro Datei-Index: kanonischer Pfad
    std::set<std::string> once_;
    TokenStack in_;
    std::vector<Token> out_;
    std::vector<std::string> warnings_;
    /// Fehler werden gesammelt; nach einem Fehler geht es mit der nächsten Zeile
    /// (Direktiven) bzw. dem nächsten Token (Makroaufrufe) weiter.
    Diagnostics diag_;

    void report(const CompileError& e) { diag_.add(e); }

    /// Bedingung von `#if`/`#elif`; ist sie fehlerhaft, gilt sie als falsch.
    bool condition(const std::vector<Token>& toks, Span span, const std::string& directive) {
        try {
            return eval_condition(toks, span, directive) != 0;
        } catch (const CompileError& e) {
            report(e);
            return false;
        }
    }

    static std::string canonical(const std::string& p) {
        std::error_code ec;
        fs::path c = fs::weakly_canonical(fs::path(p), ec);
        return ec ? p : c.string();
    }

    void define_builtin(const std::string& name, const std::string& value) {
        Macro m;
        std::vector<Token> toks = lex(sm_.keep(value), 0, nullptr, &sm_.store());
        toks.pop_back();  // Eof
        for (auto& t : toks) t.bol = false;
        m.body = std::move(toks);
        set_macro(name, std::move(m));
    }

    /// Wie viele Makronamen mit einem Zeichen beginnen: Vorfilter für expand, das
    /// für jeden Bezeichner läuft. Meist gibt es nur die eingebauten Makros.
    std::array<uint32_t, 256> macro_first_{};
    void set_macro(const std::string& name, Macro m) {
        auto [it, added] = macros_.insert_or_assign(name, std::move(m));
        (void)it;
        if (added) ++macro_first_[static_cast<unsigned char>(name[0])];
    }
    void erase_macro(const std::string& name) {
        if (macros_.erase(name)) --macro_first_[static_cast<unsigned char>(name[0])];
    }

    bool active() const { return conds_.empty() || conds_.back().active; }

    void push_file(int file, const fs::path& dir) {
        std::vector<Token> toks = lex(sm_.text(file), file, &diag_, &sm_.store());
        frames_.push_back(Frame{file, conds_.size(), dir});
        in_.prepend(std::move(toks));
    }

    Token pop() {
        return in_.pop_front();
    }

    void loop() {
        while (!in_.empty()) {
            Token t = pop();
            if (t.kind == TokKind::Eof && !is_placemarker(t)) {
                Frame fr = frames_.back();
                if (conds_.size() > fr.cond_depth) {
                    report(CompileError("`#if` ohne `#endif`", conds_[fr.cond_depth].span));
                    conds_.resize(fr.cond_depth);  // offene Blöcke dieser Datei schliessen
                }
                frames_.pop_back();
                if (frames_.empty()) {
                    out_.push_back(t);
                    return;
                }
                continue;
            }
            if (t.is_p(P::Hash) && t.bol) {
                // Die Direktive hat ihre Zeile schon gelesen: weiter mit der nächsten
                try {
                    directive(t);
                } catch (const CompileError& e) {
                    report(e);
                }
                continue;
            }
            if (!active()) continue;
            try {
                if (expand(t)) continue;
            } catch (const CompileError& e) {
                report(e);  // fehlerhafter Makroaufruf: fällt samt Argumenten weg
                continue;
            }
            out_.push_back(std::move(t));
        }
    }

    // ----- Direktiven ------------------------------------------------------

    std::vector<Token> rest_of_line() {
        std::vector<Token> line;
        while (!in_.empty() && !in_.front().bol && in_.front().kind != TokKind::Eof) line.push_back(pop());
        return line;
    }

    void directive(const Token& hash) {
        std::vector<Token> line = rest_of_line();
        if (line.empty()) return;  // leere Direktive `#`
        if (!line[0].is_word()) fail("Name einer Präprozessor-Direktive erwartet", line[0].span);
        const std::string name(line[0].text);
        std::vector<Token> rest(line.begin() + 1, line.end());
        Span span = line[0].span;

        if (name == "if" || name == "ifdef" || name == "ifndef") {
            bool parent = active();
            bool value = false;
            if (parent) {
                if (name == "if") {
                    value = condition(rest, span, name);
                } else if (rest.empty() || !rest[0].is_word()) {
                    report(CompileError("Makroname erwartet", span));  // Block gilt als nicht aktiv
                } else {
                    value = macros_.count(rest[0].text) > 0;
                    if (name == "ifndef") value = !value;
                }
            }
            conds_.push_back(Cond{parent && value, !parent || value, false, parent, span});
            return;
        }
        if (name == "elif" || name == "else" || name == "endif") {
            if (conds_.size() <= frames_.back().cond_depth) fail("`#" + name + "` ohne passendes `#if`", span);
            Cond& c = conds_.back();
            if (name == "endif") {
                conds_.pop_back();
                return;
            }
            if (c.seen_else) fail("`#" + name + "` nach `#else`", span);
            if (name == "else") {
                c.seen_else = true;
                c.active = c.parent_active && !c.taken;
                c.taken = true;
            } else if (!c.parent_active || c.taken) {
                c.active = false;
            } else {
                c.active = condition(rest, span, name);
                c.taken = c.active;
            }
            return;
        }
        if (!active()) return;  // andere Direktiven in übersprungenen Blöcken ignorieren

        if (name == "include") return include(rest, span);
        if (name == "define") return define(rest, span);
        if (name == "undef") {
            if (rest.empty() || !rest[0].is_word()) fail("Makroname erwartet", span);
            erase_macro(std::string(rest[0].text));
            return;
        }
        if (name == "error") {
            report(CompileError("#error " + spelling(rest), hash.span));
            return;
        }
        if (name == "warning") {
            warnings_.push_back(sm_.path(span.file) + ":" + std::to_string(span.line) + ": warnung: " + spelling(rest));
            return;
        }
        if (name == "pragma") {
            if (!rest.empty() && rest[0].is_ident("once")) once_.insert(canon_[static_cast<size_t>(span.file)]);
            return;
        }
        if (name == "line") return;
        fail("unbekannte Präprozessor-Direktive `#" + name + "`", span);
    }

    void include(std::vector<Token> toks, Span span) {
        if (!toks.empty() && toks[0].kind != TokKind::Str && !toks[0].is_p(P::Lt)) toks = expand_all(toks);
        if (toks.empty()) fail("`#include` erwartet \"datei\" oder <datei>", span);
        std::string name;
        bool quoted = toks[0].kind == TokKind::Str;
        if (quoted) {
            name = toks[0].text;
        } else if (toks[0].is_p(P::Lt)) {
            size_t i = 1;
            for (; i < toks.size() && !toks[i].is_p(P::Gt); ++i) name += toks[i].raw;
            if (i == toks.size()) fail("`>` fehlt in `#include`", span);
        } else {
            fail("`#include` erwartet \"datei\" oder <datei>", span);
        }
        std::vector<fs::path> dirs;
        if (quoted) dirs.push_back(frames_.back().dir);
        for (const auto& d : opts_.include_dirs) dirs.emplace_back(d);
        fs::path found;
        for (const auto& d : dirs) {
            fs::path p = d.empty() ? fs::path(name) : d / name;
            std::error_code ec;
            if (fs::is_regular_file(p, ec)) {
                found = p;
                break;
            }
        }
        if (found.empty()) {
            if (is_system_header(name)) return;  // eingebaute Bibliothek
            fail(std::string("Header ") + (quoted ? "\"" + name + "\"" : "<" + name + ">") + " nicht gefunden", span);
        }
        std::string canon = canonical(found.string());
        if (once_.count(canon)) return;
        if (frames_.size() > 200) {
            report(CompileError("`#include` ist zu tief verschachtelt (Endlosschleife?)", span));
            throw Diagnostics::Fatal{};
        }
        bool ok = false;
        std::string text = read_file(found, ok);
        if (!ok) fail("`" + found.string() + "` kann nicht gelesen werden", span);
        int file = sm_.add(found.string(), std::move(text));
        canon_.push_back(canon);
        push_file(file, found.parent_path());
    }

    static bool same_macro(const Macro& a, const Macro& b) {
        if (a.function_like != b.function_like || a.params != b.params || a.variadic != b.variadic) return false;
        if (a.body.size() != b.body.size()) return false;
        for (size_t i = 0; i < a.body.size(); ++i) {
            if (a.body[i].raw != b.body[i].raw) return false;
            if (i > 0 && a.body[i].space != b.body[i].space) return false;
        }
        return true;
    }

    void define(const std::vector<Token>& toks, Span span) {
        if (toks.empty() || !toks[0].is_word()) fail("Makroname erwartet", span);
        const std::string name(toks[0].text);
        if (name == "defined" || name == "__LINE__" || name == "__FILE__") {
            fail("`" + name + "` kann nicht als Makro definiert werden", toks[0].span);
        }
        Macro m;
        m.span = toks[0].span;
        size_t i = 1;
        if (toks.size() > 1 && toks[1].is_p(P::LParen) && !toks[1].space) {
            m.function_like = true;
            i = 2;
            for (;;) {
                if (i >= toks.size()) fail("`)` fehlt in der Parameterliste des Makros", span);
                const Token& t = toks[i];
                if (t.is_p(P::RParen) && m.params.empty() && !m.variadic) {
                    ++i;
                    break;
                }
                if (t.is_p(P::Ellipsis)) {
                    m.variadic = true;
                    ++i;
                } else if (t.is_word()) {
                    for (const auto& p : m.params)
                        if (p == t.text) fail("Makroparameter `" + p + "` ist doppelt", t.span);
                    m.params.emplace_back(t.text);
                    ++i;
                } else {
                    fail("Makroparameter erwartet, gefunden " + t.describe(), t.span);
                }
                if (i < toks.size() && toks[i].is_p(P::RParen)) {
                    ++i;
                    break;
                }
                if (m.variadic) fail("`...` muss der letzte Makroparameter sein", toks[i - 1].span);
                if (i >= toks.size() || !toks[i].is_p(P::Comma)) fail("`,` oder `)` erwartet", span);
                ++i;
            }
        }
        m.body.assign(toks.begin() + static_cast<long>(i), toks.end());
        for (auto& t : m.body) t.bol = false;
        if (!m.body.empty()) {
            if (m.body.front().is_p(P::HashHash) || m.body.back().is_p(P::HashHash)) {
                fail("`##` darf nicht am Anfang oder Ende eines Makros stehen", m.span);
            }
        }
        if (m.function_like) {
            for (size_t k = 0; k < m.body.size(); ++k) {
                if (m.body[k].is_p(P::Hash) && (k + 1 >= m.body.size() || param_index(m, m.body[k + 1]) < 0)) {
                    fail("`#` muss vor einem Makroparameter stehen", m.body[k].span);
                }
            }
        }
        auto it = macros_.find(name);
        if (it != macros_.end() && !same_macro(it->second, m)) {
            fail("Makro `" + name + "` ist schon anders definiert (vorher `#undef " + name + "`)", toks[0].span);
        }
        set_macro(name, std::move(m));
    }

    // ----- Makroexpansion --------------------------------------------------

    static int param_index(const Macro& m, const Token& t) {
        if (!t.is_word()) return -1;
        for (size_t i = 0; i < m.params.size(); ++i)
            if (m.params[i] == t.text) return static_cast<int>(i);
        if (m.variadic && t.text == "__VA_ARGS__") return static_cast<int>(m.params.size());
        return -1;
    }

    /// Ersetzt `t`, falls es ein Makroaufruf ist, und legt das Ergebnis vorne
    /// in die Eingabe (damit es erneut untersucht wird).
    bool expand(const Token& t) {
        if (!t.is_word()) return false;
        const std::string_view name = t.text;
        if (t.hide && t.hide->count(std::string(name))) return false;
        if (name == "__LINE__" || name == "__FILE__") {
            Token r;
            if (name == "__LINE__") {
                r.kind = TokKind::Int;
                r.ival = static_cast<uint64_t>(t.span.line);
                r.raw = sm_.keep(std::to_string(t.span.line));
            } else {
                r.kind = TokKind::Str;
                r.text = sm_.path(t.span.file);
                r.raw = sm_.keep(quote(r.text));
            }
            r.span = t.span;
            r.space = t.space;
            in_.push_front(std::move(r));
            return true;
        }
        if (macro_first_[static_cast<unsigned char>(name[0])] == 0) return false;  // kein Makro beginnt so
        auto it = macros_.find(name);
        if (it == macros_.end()) return false;
        const Macro& m = it->second;
        std::vector<Token> result;
        if (!m.function_like) {
            result = paste_all(m.body);
        } else {
            if (in_.empty() || !in_.front().is_p(P::LParen)) return false;  // nur der Name: kein Aufruf
            pop();
            std::vector<std::vector<Token>> args = collect_args(m, std::string(name), t.span);
            result = substitute(m, args);
        }
        HideSet hs = with_name(t.hide, std::string(name));
        for (auto& r : result) {
            r.hide = merge(r.hide, hs);
            r.span = t.span;
            r.bol = false;
        }
        if (!result.empty()) result.front().space = t.space;
        in_.prepend(std::move(result));
        return true;
    }

    std::vector<std::vector<Token>> collect_args(const Macro& m, const std::string& name, Span span) {
        std::vector<std::vector<Token>> args;
        std::vector<Token> cur;
        int depth = 0;
        for (;;) {
            if (in_.empty() || (in_.front().kind == TokKind::Eof && !is_placemarker(in_.front()))) {
                fail("unvollständiger Aufruf des Makros `" + name + "`", span);
            }
            Token tok = pop();
            if (tok.is_p(P::LParen)) ++depth;
            if (tok.is_p(P::RParen)) {
                if (depth == 0) {
                    args.push_back(std::move(cur));
                    break;
                }
                --depth;
            }
            if (tok.is_p(P::Comma) && depth == 0 && !(m.variadic && args.size() == m.params.size())) {
                args.push_back(std::move(cur));
                cur.clear();
                continue;
            }
            cur.push_back(std::move(tok));
        }
        if (m.params.empty() && !m.variadic && args.size() == 1 && args[0].empty()) args.clear();
        if (m.variadic && args.size() == m.params.size()) args.emplace_back();
        size_t want = m.params.size() + (m.variadic ? 1 : 0);
        if (args.size() != want) {
            fail("Makro `" + name + "` erwartet " + std::to_string(m.params.size()) + (m.variadic ? " oder mehr" : "") +
                     " Argument(e), bekommen " + std::to_string(args.size()),
                 span);
        }
        return args;
    }

    static std::string quote(std::string_view s) {
        std::string r = "\"";
        for (char c : s) {
            if (c == '"' || c == '\\') r += '\\';
            r += c;
        }
        return r + "\"";
    }

    /// `#arg`: Argument als Zeichenkette.
    Token stringize(const std::vector<Token>& arg, const Token& at) {
        Token t;
        t.kind = TokKind::Str;
        t.text = sm_.keep(spelling(arg));
        t.raw = sm_.keep(quote(t.text));
        t.span = at.span;
        t.space = at.space;
        return t;
    }

    std::vector<Token> substitute(const Macro& m, const std::vector<std::vector<Token>>& args) {
        std::vector<Token> out;
        const auto& body = m.body;
        for (size_t i = 0; i < body.size(); ++i) {
            const Token& tok = body[i];
            if (tok.is_p(P::Hash) && i + 1 < body.size()) {
                int idx = param_index(m, body[i + 1]);
                out.push_back(stringize(args[static_cast<size_t>(idx)], tok));
                ++i;
                continue;
            }
            int idx = param_index(m, tok);
            if (idx < 0) {
                out.push_back(tok);
                continue;
            }
            bool raw = (i + 1 < body.size() && body[i + 1].is_p(P::HashHash)) || (i > 0 && body[i - 1].is_p(P::HashHash));
            std::vector<Token> arg = raw ? args[static_cast<size_t>(idx)] : expand_all(args[static_cast<size_t>(idx)]);
            if (arg.empty()) {
                if (raw) out.push_back(placemarker());
                continue;
            }
            arg.front().space = tok.space;
            out.insert(out.end(), arg.begin(), arg.end());
        }
        return paste_all(out);
    }

    /// Verarbeitet `##` (Token verketten).
    std::vector<Token> paste_all(const std::vector<Token>& in) {
        std::vector<Token> r;
        for (size_t i = 0; i < in.size(); ++i) {
            if (in[i].is_p(P::HashHash) && !r.empty() && i + 1 < in.size()) {
                Token lhs = r.back();
                r.pop_back();
                r.push_back(paste(lhs, in[++i]));
                continue;
            }
            r.push_back(in[i]);
        }
        std::vector<Token> clean;
        for (auto& t : r)
            if (!is_placemarker(t)) clean.push_back(std::move(t));
        return clean;
    }

    Token paste(const Token& a, const Token& b) {
        if (is_placemarker(a)) return b;
        if (is_placemarker(b)) return a;
        std::string s = std::string(a.raw) + std::string(b.raw);
        std::vector<Token> toks;
        try {
            toks = lex(sm_.keep(s), a.span.file, nullptr, &sm_.store());
        } catch (const CompileError&) {
            toks.clear();
        }
        if (toks.size() != 2) fail("`##` ergibt kein gültiges Token: `" + s + "`", a.span);
        Token t = toks[0];
        t.span = a.span;
        t.space = a.space;
        t.bol = false;
        t.hide = merge(a.hide, b.hide);
        return t;
    }

    /// Expandiert eine Tokenfolge vollständig (für Makroargumente und `#if`).
    std::vector<Token> expand_all(const std::vector<Token>& toks) {
        TokenStack saved = std::move(in_);
        in_ = TokenStack();
        in_.prepend(toks);
        std::vector<Token> out;
        try {
            while (!in_.empty()) {
                Token t = pop();
                if (expand(t)) continue;
                out.push_back(std::move(t));
            }
        } catch (...) {
            in_ = std::move(saved);
            throw;
        }
        in_ = std::move(saved);
        return out;
    }

    // ----- `#if`-Ausdrücke ---------------------------------------------------

    int64_t eval_condition(const std::vector<Token>& toks, Span span, const std::string& directive = "if") {
        if (toks.empty()) fail("`#" + directive + "` ohne Bedingung", span);
        // 1. `defined X` / `defined(X)` ersetzen
        std::vector<Token> t1;
        for (size_t i = 0; i < toks.size(); ++i) {
            if (!toks[i].is_ident("defined")) {
                t1.push_back(toks[i]);
                continue;
            }
            bool paren = i + 1 < toks.size() && toks[i + 1].is_p(P::LParen);
            size_t n = i + (paren ? 2 : 1);
            if (n >= toks.size() || !toks[n].is_word()) fail("`defined` erwartet einen Makronamen", toks[i].span);
            if (paren && (n + 1 >= toks.size() || !toks[n + 1].is_p(P::RParen))) fail("`)` erwartet", toks[i].span);
            Token v;
            v.kind = TokKind::Int;
            v.ival = macros_.count(toks[n].text) ? 1 : 0;
            v.raw = v.ival ? "1" : "0";
            v.span = toks[i].span;
            t1.push_back(v);
            i = paren ? n + 1 : n;
        }
        // 2. Makros expandieren, 3. übrige Namen werden 0 (`true` wird 1)
        std::vector<Token> t2 = expand_all(t1);
        for (auto& t : t2) {
            if (t.is_word()) {
                uint64_t v = t.is_kw(Kw::True) ? 1 : 0;
                t = Token{};
                t.kind = TokKind::Int;
                t.ival = v;
            }
        }
        cond_toks_ = &t2;
        cond_pos_ = 0;
        cond_span_ = span;
        int64_t v = cond_expr(true);
        if (cond_pos_ != t2.size()) fail("unerwartetes " + t2[cond_pos_].describe() + " in `#if`", t2[cond_pos_].span);
        return v;
    }

    const std::vector<Token>* cond_toks_ = nullptr;
    size_t cond_pos_ = 0;
    Span cond_span_;

    const Token* cpeek() const { return cond_pos_ < cond_toks_->size() ? &(*cond_toks_)[cond_pos_] : nullptr; }
    bool cat(P p) const { return cpeek() && cpeek()->is_p(p); }

    int64_t cond_expr(bool ev) {
        int64_t c = cond_binary(0, ev);
        if (!cat(P::Question)) return c;
        ++cond_pos_;
        int64_t a = cond_expr(ev && c != 0);
        if (!cat(P::Colon)) fail("`:` erwartet in `#if`", cond_span_);
        ++cond_pos_;
        int64_t b = cond_expr(ev && c == 0);
        return c ? a : b;
    }

    static int prec(P p) {
        switch (p) {
            case P::OrOr: return 1;
            case P::AndAnd: return 2;
            case P::Pipe: return 3;
            case P::Caret: return 4;
            case P::Amp: return 5;
            case P::EqEq:
            case P::Ne: return 6;
            case P::Lt:
            case P::Le:
            case P::Gt:
            case P::Ge: return 7;
            case P::Shl:
            case P::Shr: return 8;
            case P::Plus:
            case P::Minus: return 9;
            case P::Star:
            case P::Slash:
            case P::Percent: return 10;
            default: return 0;
        }
    }

    int64_t cond_binary(int min, bool ev) {
        int64_t l = cond_unary(ev);
        for (;;) {
            const Token* t = cpeek();
            if (!t || t->kind != TokKind::P) return l;
            int p = prec(t->p);
            if (p == 0 || p < min) return l;
            P op = t->p;
            Span sp = t->span;
            ++cond_pos_;
            bool rev = ev && !((op == P::AndAnd && l == 0) || (op == P::OrOr && l != 0));
            int64_t r = cond_binary(p + 1, rev);
            switch (op) {
                case P::OrOr: l = (l || r); break;
                case P::AndAnd: l = (l && r); break;
                case P::Pipe: l |= r; break;
                case P::Caret: l ^= r; break;
                case P::Amp: l &= r; break;
                case P::EqEq: l = l == r; break;
                case P::Ne: l = l != r; break;
                case P::Lt: l = l < r; break;
                case P::Le: l = l <= r; break;
                case P::Gt: l = l > r; break;
                case P::Ge: l = l >= r; break;
                case P::Shl: l = static_cast<int64_t>(static_cast<uint64_t>(l) << (r & 63)); break;
                case P::Shr: l >>= (r & 63); break;
                case P::Plus: l += r; break;
                case P::Minus: l -= r; break;
                case P::Star: l *= r; break;
                case P::Slash:
                case P::Percent:
                    if (r == 0) {
                        if (rev) fail("Division durch null in `#if`", sp);
                        l = 0;
                    } else {
                        l = op == P::Slash ? l / r : l % r;
                    }
                    break;
                default: break;
            }
        }
    }

    int64_t cond_unary(bool ev) {
        const Token* t = cpeek();
        if (!t) fail("unvollständiger Ausdruck in `#if`", cond_span_);
        if (t->is_p(P::Bang) || t->is_p(P::Tilde) || t->is_p(P::Minus) || t->is_p(P::Plus)) {
            P op = t->p;
            ++cond_pos_;
            int64_t v = cond_unary(ev);
            return op == P::Bang ? !v : op == P::Tilde ? ~v : op == P::Minus ? -v : v;
        }
        if (t->is_p(P::LParen)) {
            ++cond_pos_;
            int64_t v = cond_expr(ev);
            if (!cat(P::RParen)) fail("`)` erwartet in `#if`", cond_span_);
            ++cond_pos_;
            return v;
        }
        if (t->kind == TokKind::Int || t->kind == TokKind::Char) {
            ++cond_pos_;
            return static_cast<int64_t>(t->ival);
        }
        fail("in `#if` sind nur ganzzahlige Konstanten erlaubt, gefunden " + t->describe(), t->span);
    }
};

}  // namespace

PreprocessResult preprocess(const std::string& src, const PreprocessOptions& opts, SourceManager& sm) {
    return Preprocessor(opts, sm).run(src);
}

std::string tokens_to_text(const std::vector<Token>& tokens) {
    std::string s;
    const Token* prev = nullptr;
    for (const auto& t : tokens) {
        if (t.kind == TokKind::Eof) break;
        if (prev) {
            bool new_line = t.span.line != prev->span.line || t.span.file != prev->span.file;
            s += new_line ? "\n" : (t.space ? " " : "");
        }
        s += t.raw;
        prev = &t;
    }
    return s + "\n";
}

}  // namespace cpp2c
