// Öffentliche Schnittstelle: C++-Quelltext → C-Quelltext.
//
//   Quelltext ─► Präprozessor ─► Parser ─► Semantik ─► Codegenerierung ─► C11
//                Tokens          AST       TIR
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "error.hpp"

namespace cpp2c {

struct CompileOptions {
    /// Name der Hauptdatei (für Meldungen, `__FILE__` und `#include "..."`)
    std::string file_name = "<eingabe>";
    std::vector<std::string> include_dirs;                      // -I
    std::vector<std::pair<std::string, std::string>> defines;  // -D NAME[=WERT]
    /// Falls gesetzt, landen `#warning`-Meldungen hier.
    std::vector<std::string>* warnings = nullptr;
};

/// Übersetzt ein C++-Programm nach C. Wirft `CompileError`; stammt der Fehler
/// aus einer eingebundenen Datei, kennt der Fehler deren Namen und Text.
std::string compile(const std::string& src, const CompileOptions& opts = {});

/// Nur den Präprozessor ausführen (`cpp2c -E`).
std::string preprocess_only(const std::string& src, const CompileOptions& opts = {});

}  // namespace cpp2c
