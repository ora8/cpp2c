// Preprocessor: works on tokens (as in a real C++ compiler).
//
//  * `#include "file"` (relative to the including file, then `-I` paths) and
//    `#include <file>` (`-I` paths; known standard headers are skipped),
//    `#pragma once`
//  * `#define`/`#undef` for object-like and function-like macros with `#`, `##` and
//    `__VA_ARGS__`; expansion with "hide sets" against endless recursion
//  * `#if`, `#elif`, `#else`, `#endif`, `#ifdef`, `#ifndef`, `defined`
//  * `#error`, `#warning`, `#line` (ignored), `#pragma` (ignored except `once`)
//  * predefined: `__cplusplus`, `__FILE__`, `__LINE__`, `__cpp2c__`
#pragma once

#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lexer.hpp"

namespace cpp2c {

/// All files read; the index is stored in `Span::file`.
///
/// `Token::raw` points into these texts as a string_view. That is why they live in a
/// deque: unlike with a vector, the strings do not move when adding
/// (short strings are otherwise stored inside the object and would get a new address).
/// The SourceManager must live as long as tokens are used.
class SourceManager {
public:
    int add(std::string path, std::string text) {
        files_.push_back({std::move(path), std::move(text)});
        return static_cast<int>(files_.size()) - 1;
    }
    size_t size() const { return files_.size(); }
    const std::string& path(int file) const { return files_.at(static_cast<size_t>(file)).path; }
    const std::string& text(int file) const { return files_.at(static_cast<size_t>(file)).text; }

    /// Keeps a spelling produced by the preprocessor (`##`, `#arg`,
    /// `__LINE__` …) and returns a view that is valid as long as the SourceManager.
    std::string_view keep(std::string s) { return store_.keep(std::move(s)); }
    /// Storage for token texts that do not appear verbatim in the source.
    StringStore& store() { return store_; }

private:
    struct File {
        std::string path, text;
    };
    std::deque<File> files_;
    StringStore store_;
};

struct PreprocessOptions {
    std::string file_name = "<input>";
    std::vector<std::string> include_dirs;
    std::vector<std::string> embed_dirs;  // `--embed-dir`: where `#embed` looks (as g++)
    /// `-D NAME` or `-D NAME=VALUE`
    std::vector<std::pair<std::string, std::string>> defines;
};

struct PreprocessResult {
    std::vector<Token> tokens;  // ends with `Eof`
    std::vector<std::string> warnings;
};

/// Reads and processes the main file `src`. Throws `CompileError`.
PreprocessResult preprocess(const std::string& src, const PreprocessOptions& opts, SourceManager& sm);

/// Prints tokens back as source text (for `cpp2c -E`).
std::string tokens_to_text(const std::vector<Token>& tokens);

}  // namespace cpp2c
