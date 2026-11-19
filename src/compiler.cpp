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
        // Der Syntaxbaum ist ein Temporärobjekt: Er wird nach analyze freigegeben, noch
        // vor generate (die TIR verweist nicht auf ihn). Das senkt den Speicherbedarf.
        TProgram tir = analyze(parse(std::move(pp.tokens)));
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
