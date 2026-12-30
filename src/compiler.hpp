// Public interface: C++ source → C source.
//
//   Source ─► Preprocessor ─► Parser ─► Semantics ─► Code generation ─► C11
//             Tokens          AST       TIR
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "error.hpp"

namespace cpp2c {

struct CompileOptions {
    /// Name of the main file (for messages, `__FILE__` and `#include "..."`)
    std::string file_name = "<input>";
    std::vector<std::string> include_dirs;                      // -I
    std::vector<std::string> embed_dirs;                        // --embed-dir (for `#embed`)
    std::vector<std::pair<std::string, std::string>> defines;  // -D NAME[=VALUE]
    /// If set, `#warning` messages end up here.
    std::vector<std::string>* warnings = nullptr;
    /// C++26 contracts (`-fcontract-evaluation-semantic=`): 0 ignore, 1 observe, 2 enforce, 3 quick_enforce
    int contract_semantic = 2;
};

/// One source file of a program.
struct SourceFile {
    std::string name;
    std::string text;
};

/// Translates a program of several `.cpp` files to one C file. Each file is preprocessed
/// on its own (own macros, own include guards); a header that several files include is
/// translated once. `static` names and anonymous namespaces stay private to their file.
/// `opts.file_name` is ignored.
std::string compile(const std::vector<SourceFile>& srcs, const CompileOptions& opts = {});

/// Translates a C++ program to C. Throws `CompileError`; if the error comes
/// from an included file, the error knows its name and text.
std::string compile(const std::string& src, const CompileOptions& opts = {});

/// Run only the preprocessor (`cpp2c -E`).
std::string preprocess_only(const std::string& src, const CompileOptions& opts = {});

}  // namespace cpp2c
