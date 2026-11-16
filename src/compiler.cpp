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

/// Führt `f` aus; Fehler aus eingebundenen Dateien bekommen ihren Ursprung.
template <class F>
auto with_origin(const SourceManager& sm, F f) {
    try {
        return f();
    } catch (CompileError& e) {
        if (e.span().file != 0) e.set_origin(sm.path(e.span().file), sm.text(e.span().file));
        throw;
    }
}

}  // namespace

std::string compile(const std::string& src, const CompileOptions& opts) {
    SourceManager sm;
    return with_origin(sm, [&] {
        PreprocessResult pp = preprocess(src, pp_options(opts), sm);
        if (opts.warnings) *opts.warnings = pp.warnings;
        ast::Program program = parse(pp.tokens);
        TProgram tir = analyze(program);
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
