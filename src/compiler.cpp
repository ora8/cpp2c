#include "compiler.hpp"

#include "codegen.hpp"
#include "parser.hpp"
#include "preprocessor.hpp"
#include "sema.hpp"

namespace cpp2c {

namespace {

PreprocessOptions pp_options(const CompileOptions& opts) {
    PreprocessOptions p;
    p.file_name = opts.file_name;
    p.include_dirs = opts.include_dirs;
    p.defines = opts.defines;
    return p;
}

/// Runs `f`; errors from included files get their origin attached.
template <class F>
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
    SourceManager sm;
    return with_origin(sm, [&] {
        PreprocessResult pp = preprocess(src, pp_options(opts), sm);
        if (opts.warnings) *opts.warnings = pp.warnings;
        // The syntax tree is a temporary: it is freed after analyze, even
        // before generate (the TIR does not refer to it). This lowers memory use.
        std::vector<bool> library(sm.size());
        // the standard headers of lib/ (`<string>`); the program itself may also be `<input>`
        for (size_t f = 0; f < sm.size(); ++f) {
            const std::string& path = sm.path(static_cast<int>(f));
            library[f] = path.starts_with("<") && path != opts.file_name;
        }
        TProgram tir = analyze(parse(std::move(pp.tokens)), std::move(library));
        return generate(tir);
    });
}

std::string preprocess_only(const std::string& src, const CompileOptions& opts) {
    SourceManager sm;
    return with_origin(sm, [&] {
        PreprocessResult pp = preprocess(src, pp_options(opts), sm);
        if (opts.warnings) *opts.warnings = pp.warnings;
        return tokens_to_text(pp.tokens);
    });
}

}  // namespace cpp2c
