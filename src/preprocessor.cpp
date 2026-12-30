#include "preprocessor.hpp"
#include "safety.hpp"
#include "std_headers.hpp"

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

/// Standard headers that are skipped (the library is built in).
const char* const SYSTEM_HEADERS[] = {
    "cstdio",   "cstdlib", "cmath",    "cstring",  "cstdint",  "climits",  "stdio.h",
    "stdlib.h", "math.h",  "string.h", "stdint.h", "stddef.h", "limits.h", "ostream",
    "ios",      "cassert", "assert.h", "cctype",   "ctype.h",
};

/// Standard headers that exist in C++ but whose library cpp2c does not provide.
/// Including one is an error with a clear message instead of "not found".
// clang-format off
const char* const UNSUPPORTED_HEADERS[] = {
    "fstream", "iosfwd", "streambuf",
    "compare",
    "filesystem", "regex",
    "cerrno", "cfloat", "ctime", "cstdarg", "source_location",
};
// clang-format on

bool is_unsupported_header(const std::string& name) {
    for (const char* h : UNSUPPORTED_HEADERS)
        if (name == h) return true;
    return false;
}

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
    bool active;       // is this branch currently being taken?
    bool taken;        // has a branch already been taken?
    bool seen_else;
    bool parent_active;
    Span span;
};

struct Frame {
    int file;
    size_t cond_depth;
    fs::path dir;
};

/// Hide sets are shared: every token of an expansion refers to the same set, and the same
/// expansion history gives the same set (`HideSets`). Without that, `#define A1 A0 A0` …
/// `A20` would give each of the million tokens its own copy of a set of 21 names.
class HideSets {
public:
    HideSet with_name(const HideSet& hs, const std::string& name) {
        if (hs && hs->count(name)) return hs;
        auto key = std::make_pair(static_cast<const void*>(hs.get()), name);
        if (auto it = added_.find(key); it != added_.end()) return it->second;
        std::set<std::string> s = hs ? *hs : std::set<std::string>{};
        s.insert(name);
        HideSet r = make_ref_count_ptr<const std::set<std::string>>(std::move(s));
        added_.emplace(std::move(key), r);
        keep_.push_back(hs);  // the key's address stays unique while the set lives
        return r;
    }

    HideSet merge(const HideSet& a, const HideSet& b) {
        if (!a || a == b) return b;
        if (!b) return a;
        if (std::ranges::includes(*b, *a)) return b;
        if (std::ranges::includes(*a, *b)) return a;
        auto key = std::make_pair(static_cast<const void*>(a.get()), static_cast<const void*>(b.get()));
        if (auto it = merged_.find(key); it != merged_.end()) return it->second;
        std::set<std::string> s = *a;
        s.insert(b->begin(), b->end());
        HideSet r = make_ref_count_ptr<const std::set<std::string>>(std::move(s));
        merged_.emplace(key, r);
        keep_.push_back(a);
        keep_.push_back(b);
        return r;
    }

private:
    std::map<std::pair<const void*, std::string>, HideSet> added_;
    std::map<std::pair<const void*, const void*>, HideSet> merged_;
    std::vector<HideSet> keep_;
};

/// Placeholder for empty arguments next to `##`.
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

/// Contents of the regular file `p`; `ok` is false if it cannot be read. Larger than
/// kMaxSourceBytes: an error (safety.hpp).
std::string read_file(const fs::path& p, bool& ok, Span span) {
    std::error_code ec;
    ok = fs::is_regular_file(p, ec);
    if (!ok) return {};
    if (uintmax_t size = fs::file_size(p, ec); !ec && size > kMaxSourceBytes) {
        fail(
            "`" + p.string() + "` is too large (more than " + std::to_string(kMaxSourceBytes >> 20) + " MiB)",
            span);
    }
    std::ifstream f(p, std::ios::binary);
    ok = static_cast<bool>(f);
    std::string text;
    char buf[1 << 16];
    while (f.read(buf, sizeof buf) || f.gcount() > 0) {  // also bounded if the file grows meanwhile
        text.append(buf, static_cast<size_t>(f.gcount()));
        if (text.size() > kMaxSourceBytes) {
            fail("`" + p.string() + "` is too large (more than " + std::to_string(kMaxSourceBytes >> 20) +
                     " MiB)",
                 span);
        }
    }
    return text;
}

/// Input of the preprocessor as a stack of segments. A segment is a
/// token sequence with a read position: a file, the result of a macro expansion …
/// Inserting at the front (`#include`, expansion) pushes a new segment on top – the
/// tokens are neither reversed nor copied.
/// Invariant: no segment on the stack is exhausted.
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
        // Usually a token was just taken from the top segment: reuse its slot.
        if (!segs_.empty() && segs_.back().pos > 0) {
            Segment& s = segs_.back();
            s.toks[--s.pos] = std::move(t);
            return;
        }
        std::vector<Token> one;
        one.push_back(std::move(t));
        segs_.push_back(Segment{std::move(one), 0});
    }
    /// Puts `toks` in front of the current input (toks[0] comes next).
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
    std::vector<Segment> segs_;  // top segment at the back
};

class Preprocessor {
public:
    Preprocessor(const PreprocessOptions& opts, SourceManager& sm) : opts_(opts), sm_(sm) {}

    PreprocessResult run(const std::string& src) {
        int main_file = sm_.add(opts_.file_name, src);
        define_builtin("__cplusplus", "201703L");
        define_builtin("__cpp2c__", "1");
        define_builtin("__LINE__", "0");  // value is substituted during expansion
        define_builtin("__FILE__", "\"\"");
        for (const auto& [name, value] : opts_.defines) define_builtin(name, value.empty() ? "1" : value);
        fs::path dir = fs::path(opts_.file_name).parent_path();
        // indexed by file id: the SourceManager may already hold the files of other source files
        canon_.resize(static_cast<size_t>(main_file));
        canon_.push_back(canonical(opts_.file_name));
        try {
            if (src.size() > kMaxSourceBytes) {
                fail("the source file is too large (more than " + std::to_string(kMaxSourceBytes >> 20) +
                         " MiB)",
                     Span{1, 1, main_file});
            }
            push_file(main_file, dir);
            // Most tokens pass through unchanged. Reserving only occupies address space,
            // but saves the repeated copying when growing.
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
    std::map<std::string, Macro, std::less<>> macros_;  // less<>: look up directly with string_view
    std::vector<Cond> conds_;
    std::vector<Frame> frames_;
    std::vector<std::string> canon_;  // per file index: canonical path
    size_t expansions_ = 0;           // macro expansions so far (limit: safety.hpp)
    HideSets hide_sets_;
    std::set<std::string> once_;
    TokenStack in_;
    std::vector<Token> out_;
    std::vector<std::string> warnings_;
    /// Errors are collected; after an error processing continues with the next line
    /// (directives) or the next token (macro calls).
    Diagnostics diag_;

    void report(const CompileError& e) { diag_.add(e); }

    /// Condition of `#if`/`#elif`; if it is faulty, it counts as false.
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

    /// How many macro names start with a given character: pre-filter for expand, which
    /// runs for every identifier. Usually there are only the built-in macros.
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
                    report(CompileError("`#if` without `#endif`", conds_[fr.cond_depth].span));
                    conds_.resize(fr.cond_depth);  // close the open blocks of this file
                }
                frames_.pop_back();
                if (frames_.empty()) {
                    out_.push_back(t);
                    return;
                }
                continue;
            }
            if (t.is_p(P::Hash) && t.bol) {
                // The directive has already read its line: continue with the next one
                try {
                    directive(t);
                } catch (const CompileError& e) {
                    report(e);
                }
                continue;
            }
            if (!active()) continue;
            try {
                if (expand(t)) {
                    // macros that expand to ever more macros (`#define A1 A0 A0` …)
                    if (++expansions_ > kMaxTokens) {
                        report(CompileError("too many macro expansions (more than " +
                                                std::to_string(kMaxTokens) +
                                                "; endless or exponential expansion?)",
                                            t.span));
                        throw Diagnostics::Fatal{};
                    }
                    continue;
                }
            } catch (const CompileError& e) {
                report(e);  // faulty macro call: dropped together with its arguments
                continue;
            }
            if (out_.size() >= kMaxTokens) {
                report(CompileError("the preprocessed program is too large (more than " +
                                        std::to_string(kMaxTokens) + " tokens)",
                                    t.span));
                throw Diagnostics::Fatal{};
            }
            out_.push_back(std::move(t));
        }
    }

    // ----- Directives ------------------------------------------------------

    std::array<std::string_view, 256> byte_text_{};  // `#embed`: the spellings of the bytes

    std::vector<Token> rest_of_line() {
        std::vector<Token> line;
        while (!in_.empty() && !in_.front().bol && in_.front().kind != TokKind::Eof) line.push_back(pop());
        return line;
    }

    void directive(const Token& hash) {
        std::vector<Token> line = rest_of_line();
        if (line.empty()) return;  // empty directive `#`
        if (!line[0].is_word()) fail("name of a preprocessor directive expected", line[0].span);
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
                    report(CompileError("macro name expected", span));  // block counts as inactive
                } else {
                    value = macros_.count(rest[0].text) > 0;
                    if (name == "ifndef") value = !value;
                }
            }
            conds_.push_back(Cond{parent && value, !parent || value, false, parent, span});
            return;
        }
        if (name == "elif" || name == "else" || name == "endif") {
            if (conds_.size() <= frames_.back().cond_depth) fail("`#" + name + "` without matching `#if`", span);
            Cond& c = conds_.back();
            if (name == "endif") {
                conds_.pop_back();
                return;
            }
            if (c.seen_else) fail("`#" + name + "` after `#else`", span);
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
        if (!active()) return;  // ignore other directives in skipped blocks

        if (name == "include") return include(rest, span);
        if (name == "embed") return embed(rest, span);
        if (name == "define") return define(rest, span);
        if (name == "undef") {
            if (rest.empty() || !rest[0].is_word()) fail("macro name expected", span);
            erase_macro(std::string(rest[0].text));
            return;
        }
        if (name == "error") {
            report(CompileError("#error " + spelling(rest), hash.span));
            return;
        }
        if (name == "warning") {
            warnings_.push_back(sm_.path(span.file) + ":" + std::to_string(span.line) + ": warning: " + spelling(rest));
            return;
        }
        if (name == "pragma") {
            if (!rest.empty() && rest[0].is_ident("once")) once_.insert(canon_[static_cast<size_t>(span.file)]);
            return;
        }
        if (name == "line") return;
        fail("unknown preprocessor directive `#" + name + "`", span);
    }

    /// `"file"` or `<file>` at the start of `toks` (of `#include`, `#embed`, `__has_include`):
    /// the name, whether it is quoted and the number of tokens it takes.
    static std::tuple<std::string, bool, size_t> resource_name(const std::vector<Token>& toks, Span span,
                                                               const std::string& what) {
        if (toks.empty()) fail("`" + what + "` expects \"file\" or <file>", span);
        if (toks[0].kind == TokKind::Str) return {std::string(toks[0].text), true, 1};
        if (!toks[0].is_p(P::Lt)) fail("`" + what + "` expects \"file\" or <file>", span);
        std::string name;
        size_t i = 1;
        for (; i < toks.size() && !toks[i].is_p(P::Gt); ++i) name += toks[i].raw;
        if (i == toks.size()) fail("`>` missing in `" + what + "`", span);
        return {name, false, i + 1};
    }

    /// The file `name` next to the current file (`"…"`), else in the include folders (`embed`:
    /// in the folders of `--embed-dir`, as g++ does); empty: none.
    fs::path find_file(const std::string& name, bool quoted, bool embed = false) const {
        std::vector<fs::path> dirs;
        if (quoted) dirs.push_back(frames_.back().dir);
        for (const auto& d : embed ? opts_.embed_dirs : opts_.include_dirs) dirs.emplace_back(d);
        for (const auto& d : dirs) {
            fs::path p = d.empty() ? fs::path(name) : d / name;
            std::error_code ec;
            if (fs::is_regular_file(p, ec)) return p;
        }
        return {};
    }

    /// The parameters of `#embed` / `__has_embed`: `limit(n)`, `prefix(…)`, `suffix(…)`,
    /// `if_empty(…)` (also `__limit__` …). Returns false for an unknown one (with `strict`: an error).
    struct EmbedParams {
        std::optional<uint64_t> limit;
        std::vector<Token> prefix, suffix, if_empty;
    };
    bool embed_params(const std::vector<Token>& toks, size_t i, Span span, EmbedParams& out, bool strict) {
        while (i < toks.size()) {
            if (!toks[i].is_word()) fail("a parameter of `#embed` expected", toks[i].span);
            std::string p(toks[i].text);
            Span ps = toks[i].span;
            if (p.size() > 4 && p.starts_with("__") && p.ends_with("__")) p = p.substr(2, p.size() - 4);
            ++i;
            if (i < toks.size() && toks[i].is_p(P::ColonColon)) {
                if (strict)
                    fail("the parameter `" + p +
                             "::" + std::string(toks[i + 1 < toks.size() ? i + 1 : i].text) +
                             "` of `#embed` is not supported",
                         ps);
                return false;
            }
            if (i >= toks.size() || !toks[i].is_p(P::LParen)) fail("`(` expected after `" + p + "`", ps);
            std::vector<Token> arg;
            int depth = 0;
            for (++i; i < toks.size(); ++i) {
                if (toks[i].is_p(P::LParen)) ++depth;
                if (toks[i].is_p(P::RParen) && depth-- == 0) break;
                arg.push_back(toks[i]);
            }
            if (i == toks.size()) fail("`)` missing after `" + p + "(`", ps);
            ++i;
            if (p == "limit") {
                int64_t n = eval_condition(arg, ps, "embed");
                if (n < 0) fail("the `limit` of `#embed` cannot be negative", ps);
                out.limit = static_cast<uint64_t>(n);
            } else if (p == "prefix") {
                out.prefix = std::move(arg);
            } else if (p == "suffix") {
                out.suffix = std::move(arg);
            } else if (p == "if_empty") {
                out.if_empty = std::move(arg);
            } else {
                if (strict) fail("unknown parameter `" + p + "` of `#embed`", ps);
                return false;
            }
        }
        (void)span;
        return true;
    }

    /// C++26 `#embed "file"`: the bytes of the file as a list of integers `72, 105, 33`.
    void embed(std::vector<Token> toks, Span span) {
        if (!toks.empty() && toks[0].kind != TokKind::Str && !toks[0].is_p(P::Lt)) toks = expand_all(toks);
        auto [name, quoted, used] = resource_name(toks, span, "#embed");
        EmbedParams ps;
        embed_params(toks, used, span, ps, true);
        fs::path found = find_file(name, quoted, true);
        if (found.empty())
            fail(std::string("file ") + (quoted ? "\"" + name + "\"" : "<" + name + ">") +
                     " of `#embed` not found",
                 span);
        bool ok = false;
        std::string data = read_file(found, ok, span);
        if (!ok) fail("`" + found.string() + "` cannot be read", span);
        size_t n = ps.limit ? static_cast<size_t>(std::min<uint64_t>(*ps.limit, data.size())) : data.size();
        std::vector<Token> out;
        if (n == 0) {
            out = std::move(ps.if_empty);
        } else {
            out = std::move(ps.prefix);
            for (size_t k = 0; k < n; ++k) {
                if (k) {
                    Token c;
                    c.kind = TokKind::P;
                    c.p = P::Comma;
                    c.text = c.raw = ",";
                    c.span = span;
                    out.push_back(std::move(c));
                }
                auto b = static_cast<unsigned char>(data[k]);
                Token v;
                v.kind = TokKind::Int;
                v.ival = b;
                if (byte_text_[b].empty()) byte_text_[b] = sm_.keep(std::to_string(b));
                v.raw = v.text = byte_text_[b];
                v.span = span;
                v.space = k > 0;
                out.push_back(std::move(v));
            }
            for (Token& t : ps.suffix) out.push_back(std::move(t));
        }
        for (Token& t : out) t.bol = false;
        in_.prepend(std::move(out));
    }

    void include(std::vector<Token> toks, Span span) {
        if (!toks.empty() && toks[0].kind != TokKind::Str && !toks[0].is_p(P::Lt)) toks = expand_all(toks);
        auto [name, quoted, used] = resource_name(toks, span, "#include");
        (void)used;
        fs::path found = find_file(name, quoted);
        if (found.empty()) {
            if (is_system_header(name)) return;  // built-in library
            if (!quoted) {
                if (auto text = builtin_header(name)) {  // <string>, <vector>: embedded from lib/
                    std::string canon = "<" + name + ">";
                    if (once_.count(canon)) return;
                    int file = sm_.add(canon, std::string(*text));
                    canon_.push_back(canon);
                    push_file(file, fs::path());
                    return;
                }
            }
            if (!quoted && is_unsupported_header(name)) {
                fail("standard header <" + name +
                         "> is not supported: cpp2c's library has <iostream>, <iomanip>, <string>, <vector>, "
                         "<inplace_vector>, <charconv>, <meta>, <new>, "
                         "<initializer_list>, <sstream>, <format>, <print>, <functional>, <optional>, "
                         "<memory>, <utility>, <any>, <array>, <atomic>, <barrier>, <bitset>, <chrono>, "
                         "<condition_variable>, "
                         "<deque>, <expected>, <flat_map>, <flat_set>, <future>, <generator>, <latch>, "
                         "<limits>, "
                         "<list>, <map>, <mdspan>, <mutex>, "
                         "<semaphore>, <set>, <shared_mutex>, "
                         "<unordered_map>, "
                         "<unordered_set>, <queue>, <ranges>, <ratio>, <stack>, <span>, <stop_token>, "
                         "<string_view>, "
                         "<syncstream>, "
                         "<thread>, "
                         "<tuple>, <variant> and "
                         "some C "
                         "headers",
                     span);
            }
            fail(std::string("Header ") + (quoted ? "\"" + name + "\"" : "<" + name + ">") + " not found", span);
        }
        std::string canon = canonical(found.string());
        if (once_.count(canon)) return;
        if (frames_.size() > 200) {
            report(CompileError("`#include` is nested too deeply (endless loop?)", span));
            throw Diagnostics::Fatal{};
        }
        bool ok = false;
        std::string text = read_file(found, ok, span);
        if (!ok) fail("`" + found.string() + "` cannot be read", span);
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
        if (toks.empty() || !toks[0].is_word()) fail("macro name expected", span);
        const std::string name(toks[0].text);
        if (name == "defined" || name == "__LINE__" || name == "__FILE__") {
            fail("`" + name + "` cannot be defined as a macro", toks[0].span);
        }
        Macro m;
        m.span = toks[0].span;
        size_t i = 1;
        if (toks.size() > 1 && toks[1].is_p(P::LParen) && !toks[1].space) {
            m.function_like = true;
            i = 2;
            for (;;) {
                if (i >= toks.size()) fail("`)` missing in the parameter list of the macro", span);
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
                        if (p == t.text) fail("macro parameter `" + p + "` is duplicated", t.span);
                    m.params.emplace_back(t.text);
                    ++i;
                } else {
                    fail("macro parameter expected, found " + t.describe(), t.span);
                }
                if (i < toks.size() && toks[i].is_p(P::RParen)) {
                    ++i;
                    break;
                }
                if (m.variadic) fail("`...` must be the last macro parameter", toks[i - 1].span);
                if (i >= toks.size() || !toks[i].is_p(P::Comma)) fail("`,` or `)` expected", span);
                ++i;
            }
        }
        m.body.assign(toks.begin() + static_cast<long>(i), toks.end());
        for (auto& t : m.body) t.bol = false;
        if (!m.body.empty()) {
            if (m.body.front().is_p(P::HashHash) || m.body.back().is_p(P::HashHash)) {
                fail("`##` must not appear at the start or end of a macro", m.span);
            }
        }
        if (m.function_like) {
            for (size_t k = 0; k < m.body.size(); ++k) {
                if (m.body[k].is_p(P::Hash) && (k + 1 >= m.body.size() || param_index(m, m.body[k + 1]) < 0)) {
                    fail("`#` must be followed by a macro parameter", m.body[k].span);
                }
            }
        }
        auto it = macros_.find(name);
        if (it != macros_.end() && !same_macro(it->second, m)) {
            fail("macro `" + name + "` is already defined differently (use `#undef " + name + "` first)", toks[0].span);
        }
        set_macro(name, std::move(m));
    }

    // ----- Macro expansion -------------------------------------------------

    static int param_index(const Macro& m, const Token& t) {
        if (!t.is_word()) return -1;
        for (size_t i = 0; i < m.params.size(); ++i)
            if (m.params[i] == t.text) return static_cast<int>(i);
        if (m.variadic && t.text == "__VA_ARGS__") return static_cast<int>(m.params.size());
        return -1;
    }

    /// Replaces `t` if it is a macro call, and puts the result in front
    /// of the input (so that it is scanned again).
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
        if (macro_first_[static_cast<unsigned char>(name[0])] == 0) return false;  // no macro starts like this
        auto it = macros_.find(name);
        if (it == macros_.end()) return false;
        const Macro& m = it->second;
        std::vector<Token> result;
        if (!m.function_like) {
            result = paste_all(m.body);
        } else {
            if (in_.empty() || !in_.front().is_p(P::LParen)) return false;  // only the name: not a call
            pop();
            std::vector<std::vector<Token>> args = collect_args(m, std::string(name), t.span);
            result = substitute(m, args);
        }
        HideSet hs = hide_sets_.with_name(t.hide, std::string(name));
        for (auto& r : result) {
            r.hide = hide_sets_.merge(r.hide, hs);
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
                fail("incomplete call of the macro `" + name + "`", span);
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
            fail("macro `" + name + "` expects " + std::to_string(m.params.size()) + (m.variadic ? " or more" : "") +
                     " argument(s), got " + std::to_string(args.size()),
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

    /// `#arg`: argument as a string.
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

    /// Processes `##` (token pasting).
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
        if (toks.size() != 2) fail("`##` does not produce a valid token: `" + s + "`", a.span);
        Token t = toks[0];
        t.span = a.span;
        t.space = a.space;
        t.bol = false;
        t.hide = hide_sets_.merge(a.hide, b.hide);
        return t;
    }

    /// Fully expands a token sequence (for macro arguments and `#if`).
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

    // ----- `#if` expressions -------------------------------------------------

    int64_t eval_condition(const std::vector<Token>& toks, Span span, const std::string& directive = "if") {
        if (toks.empty()) fail("`#" + directive + "` without a condition", span);
        // 1. replace `defined X` / `defined(X)`
        std::vector<Token> t1;
        for (size_t i = 0; i < toks.size(); ++i) {
            // `__has_include("file")`, C++26 `__has_embed("file" limit(…))`: 0 none, 1 found, 2 empty
            if ((toks[i].is_ident("__has_include") || toks[i].is_ident("__has_embed")) &&
                i + 1 < toks.size() && toks[i + 1].is_p(P::LParen)) {
                bool emb = toks[i].is_ident("__has_embed");
                std::vector<Token> arg;
                size_t j = i + 2;
                for (int depth = 0; j < toks.size(); ++j) {
                    if (toks[j].is_p(P::LParen)) ++depth;
                    if (toks[j].is_p(P::RParen) && depth-- == 0) break;
                    arg.push_back(toks[j]);
                }
                if (j == toks.size()) fail("`)` missing", toks[i].span);
                if (!arg.empty() && arg[0].kind != TokKind::Str && !arg[0].is_p(P::Lt)) arg = expand_all(arg);
                std::string what = emb ? "__has_embed" : "__has_include";
                auto [name, quoted, used] = resource_name(arg, toks[i].span, what);
                fs::path found = find_file(name, quoted, emb);
                int64_t value = 0;
                if (!emb) {
                    value = !found.empty() || (!quoted && (is_system_header(name) || builtin_header(name)));
                } else if (EmbedParams ps;
                           !found.empty() && embed_params(arg, used, toks[i].span, ps, false)) {
                    std::error_code ec;
                    uintmax_t size = fs::file_size(found, ec);
                    value = ec ? 0 : (size == 0 || (ps.limit && *ps.limit == 0)) ? 2 : 1;
                }
                Token v;
                v.kind = TokKind::Int;
                v.ival = static_cast<uint64_t>(value);
                v.raw = value == 0 ? "0" : value == 1 ? "1" : "2";
                v.span = toks[i].span;
                t1.push_back(v);
                i = j;
                continue;
            }
            if (!toks[i].is_ident("defined")) {
                t1.push_back(toks[i]);
                continue;
            }
            bool paren = i + 1 < toks.size() && toks[i + 1].is_p(P::LParen);
            size_t n = i + (paren ? 2 : 1);
            if (n >= toks.size() || !toks[n].is_word()) fail("`defined` expects a macro name", toks[i].span);
            if (paren && (n + 1 >= toks.size() || !toks[n + 1].is_p(P::RParen))) fail("`)` expected", toks[i].span);
            Token v;
            v.kind = TokKind::Int;
            v.ival = macros_.count(toks[n].text) ? 1 : 0;
            v.raw = v.ival ? "1" : "0";
            v.span = toks[i].span;
            t1.push_back(v);
            i = paren ? n + 1 : n;
        }
        // 2. expand macros, 3. remaining names become 0 (`true` becomes 1)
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
        if (cond_pos_ != t2.size()) fail("unexpected " + t2[cond_pos_].describe() + " in `#if`", t2[cond_pos_].span);
        return v;
    }

    const std::vector<Token>* cond_toks_ = nullptr;
    size_t cond_pos_ = 0;
    int cond_depth_ = 0;  // nesting of cond_unary
    Span cond_span_;

    const Token* cpeek() const { return cond_pos_ < cond_toks_->size() ? &(*cond_toks_)[cond_pos_] : nullptr; }
    bool cat(P p) const { return cpeek() && cpeek()->is_p(p); }

    int64_t cond_expr(bool ev) {
        int64_t c = cond_binary(0, ev);
        if (!cat(P::Question)) return c;
        ++cond_pos_;
        int64_t a = cond_expr(ev && c != 0);
        if (!cat(P::Colon)) fail("`:` expected in `#if`", cond_span_);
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
                case P::Shl: l = wrap_shl(l, r); break;
                case P::Shr: l >>= (r & 63); break;
                case P::Plus: l = wrap_add(l, r); break;  // wrap-around: no undefined behavior
                case P::Minus: l = wrap_sub(l, r); break;
                case P::Star: l = wrap_mul(l, r); break;
                case P::Slash:
                case P::Percent:
                    if (r == 0) {
                        if (rev) fail("division by zero in `#if`", sp);
                        l = 0;
                    } else {
                        l = op == P::Slash ? wrap_div(l, r) : wrap_rem(l, r);
                    }
                    break;
                default: break;
            }
        }
    }

    int64_t cond_unary(bool ev) {
        // `#if ((((…` or `#if - - - …` (safety.hpp)
        if (cond_depth_ >= kMaxNesting) {
            fail("`#if` is nested too deeply (more than " + std::to_string(kMaxNesting) + " levels)",
                 cond_span_);
        }
        ++cond_depth_;
        struct Leave {
            int& d;
            ~Leave() { --d; }
        } leave{cond_depth_};
        const Token* t = cpeek();
        if (!t) fail("incomplete expression in `#if`", cond_span_);
        if (t->is_p(P::Bang) || t->is_p(P::Tilde) || t->is_p(P::Minus) || t->is_p(P::Plus)) {
            P op = t->p;
            ++cond_pos_;
            int64_t v = cond_unary(ev);
            return op == P::Bang ? !v : op == P::Tilde ? ~v : op == P::Minus ? wrap_neg(v) : v;
        }
        if (t->is_p(P::LParen)) {
            ++cond_pos_;
            int64_t v = cond_expr(ev);
            if (!cat(P::RParen)) fail("`)` expected in `#if`", cond_span_);
            ++cond_pos_;
            return v;
        }
        if (t->kind == TokKind::Int || t->kind == TokKind::Char) {
            ++cond_pos_;
            return static_cast<int64_t>(t->ival);
        }
        fail("only integer constants are allowed in `#if`, found " + t->describe(), t->span);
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
            // a raw string literal may span several lines: compare with the line it ends on
            auto prev_end = prev->span.line + static_cast<int>(std::ranges::count(prev->raw, '\n'));
            bool new_line = t.span.line != prev_end || t.span.file != prev->span.file;
            s += new_line ? "\n" : (t.space ? " " : "");
        }
        s += t.raw;
        prev = &t;
    }
    return s + "\n";
}

}  // namespace cpp2c
