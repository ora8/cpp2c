// Präprozessor: arbeitet auf Tokens (wie in einem echten C++-Compiler).
//
//  * `#include "datei"` (relativ zur einbindenden Datei, dann `-I`-Pfade) und
//    `#include <datei>` (`-I`-Pfade; bekannte Standard-Header werden überlesen),
//    `#pragma once`
//  * `#define`/`#undef` für Objekt- und Funktionsmakros mit `#`, `##` und
//    `__VA_ARGS__`; Expansion mit "Hide-Sets" gegen Endlosrekursion
//  * `#if`, `#elif`, `#else`, `#endif`, `#ifdef`, `#ifndef`, `defined`
//  * `#error`, `#warning`, `#line` (ignoriert), `#pragma` (ausser `once` ignoriert)
//  * vordefiniert: `__cplusplus`, `__FILE__`, `__LINE__`, `__cpp2c__`
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "lexer.hpp"

namespace cpp2c {

/// Alle gelesenen Dateien; der Index steht in `Span::file`.
class SourceManager {
public:
    int add(std::string path, std::string text) {
        files_.push_back({std::move(path), std::move(text)});
        return static_cast<int>(files_.size()) - 1;
    }
    const std::string& path(int file) const { return files_.at(static_cast<size_t>(file)).path; }
    const std::string& text(int file) const { return files_.at(static_cast<size_t>(file)).text; }

private:
    struct File {
        std::string path, text;
    };
    std::vector<File> files_;
};

struct PreprocessOptions {
    std::string file_name = "<eingabe>";
    std::vector<std::string> include_dirs;
    /// `-D NAME` bzw. `-D NAME=WERT`
    std::vector<std::pair<std::string, std::string>> defines;
};

struct PreprocessResult {
    std::vector<Token> tokens;  // endet mit `Eof`
    std::vector<std::string> warnings;
};

/// Liest und verarbeitet die Hauptdatei `src`. Wirft `CompileError`.
PreprocessResult preprocess(const std::string& src, const PreprocessOptions& opts, SourceManager& sm);

/// Gibt Tokens wieder als Quelltext aus (für `cpp2c -E`).
std::string tokens_to_text(const std::vector<Token>& tokens);

}  // namespace cpp2c
