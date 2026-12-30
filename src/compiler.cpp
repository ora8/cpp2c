#include "compiler.hpp"

#include <algorithm>
#include <set>
#include <tuple>

#include "codegen.hpp"
#include "parser.hpp"
#include "preprocessor.hpp"
#include "safety.hpp"
#include "sema.hpp"

namespace cpp2c {

namespace {

PreprocessOptions pp_options(const CompileOptions& opts) {
    PreprocessOptions p;
    p.file_name = opts.file_name;
    p.include_dirs = opts.include_dirs;
    p.embed_dirs = opts.embed_dirs;
    p.defines = opts.defines;
    return p;
}

/// Runs `f`; errors from included files get their origin attached.
template <typename F>
auto with_origin(const SourceManager& sm, F f) {
    auto fix = [&](CompileError& e) {
        if (e.span().file != 0) e.set_origin(sm.path(e.span().file), sm.text(e.span().file));
    };
    try {
        return f();
    } catch (CompileErrors& es) {
        fix(es);
        for (auto& e : es.all()) fix(e);
        throw;
    } catch (CompileError& e) {
        fix(e);
        throw;
    }
}

}  // namespace

std::string compile(const std::string& src, const CompileOptions& opts) {
    return compile(std::vector<SourceFile>{{opts.file_name, src}}, opts);
}

// The work itself; `compile` and `preprocess_only` run it on the big stack.
std::string compile_here(const std::vector<SourceFile>& srcs, const CompileOptions& opts);
std::string preprocess_only_here(const std::string& src, const CompileOptions& opts);

/// Runs `f` on the big stack (safety.hpp) and returns its result.
template <typename F>
auto on_big_stack(F f) {
    decltype(f()) result;
    run_on_big_stack([&] { result = f(); });
    return result;
}

std::string compile(const std::vector<SourceFile>& srcs, const CompileOptions& opts) {
    return on_big_stack([&] { return compile_here(srcs, opts); });
}

std::string preprocess_only(const std::string& src, const CompileOptions& opts) {
    return on_big_stack([&] { return preprocess_only_here(src, opts); });
}

std::string compile_here(const std::vector<SourceFile>& srcs, const CompileOptions& opts) {
    SourceManager sm;
    return with_origin(sm, [&] {
        std::vector<Token> tokens;
        Token eof;
        std::vector<int> mains;                            // file id of each source file
        std::set<std::tuple<std::string, int, int>> seen;  // header tokens of earlier files
        if (opts.warnings) opts.warnings->clear();
        for (size_t k = 0; k < srcs.size(); ++k) {
            PreprocessOptions po = pp_options(opts);
            po.file_name = srcs[k].name;
            int main_id = static_cast<int>(sm.size());
            mains.push_back(main_id);
            PreprocessResult pp = preprocess(srcs[k].text, po, sm);
            if (opts.warnings)
                opts.warnings->insert(opts.warnings->end(), pp.warnings.begin(), pp.warnings.end());
            // A header included by several files is translated once: its tokens
            // are already there (at the same place of the same file).
            std::set<std::tuple<std::string, int, int>> here;
            for (Token& t : pp.tokens) {
                if (t.kind == TokKind::Eof) {
                    eof = std::move(t);
                    break;
                }
                if (t.span.file != main_id) {
                    std::tuple<std::string, int, int> key{sm.path(t.span.file), t.span.line, t.span.col};
                    if (seen.count(key)) continue;
                    here.insert(std::move(key));
                }
                tokens.push_back(std::move(t));
            }
            seen.merge(here);
        }
        tokens.push_back(std::move(eof));  // that of the last file
        // The syntax tree is a temporary: it is freed after analyze, even
        // before generate (the TIR does not refer to it). This lowers memory use.
        std::vector<bool> library(sm.size());
        std::vector<int> file_tu;  // several files: file id → number of the source file (1, 2, ...)
        if (srcs.size() > 1) {
            file_tu.assign(sm.size(), 0);
            for (size_t k = 0; k < mains.size(); ++k)
                file_tu[static_cast<size_t>(mains[k])] = static_cast<int>(k) + 1;
        }
        // the standard headers of lib/ (`<string>`); the program itself may also be `<input>`
        for (size_t f = 0; f < sm.size(); ++f) {
            const std::string& path = sm.path(static_cast<int>(f));
            library[f] =
                path.starts_with("<") && std::ranges::find(mains, static_cast<int>(f)) == mains.end();
        }
        std::vector<std::string> paths;
        for (size_t f = 0; f < sm.size(); ++f) paths.push_back(sm.path(static_cast<int>(f)));
        TProgram tir = analyze(parse(std::move(tokens), std::move(file_tu)), std::move(library),
                               std::move(paths), opts.contract_semantic);
        return generate(tir);
    });
}

std::string preprocess_only_here(const std::string& src, const CompileOptions& opts) {
    SourceManager sm;
    return with_origin(sm, [&] {
        PreprocessResult pp = preprocess(src, pp_options(opts), sm);
        if (opts.warnings) *opts.warnings = pp.warnings;
        return tokens_to_text(pp.tokens);
    });
}

}  // namespace cpp2c
