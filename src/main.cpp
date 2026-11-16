// Kommandozeilenprogramm `cpp2c`.

#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "compiler.hpp"

namespace fs = std::filesystem;

namespace {

const char* const USAGE = R"(Verwendung: cpp2c <datei.cpp> [Optionen]

Übersetzt eine Teilmenge von C++ nach C.

Optionen:
  -o <datei>     C-Ausgabe in <datei> schreiben (`-` = Standardausgabe).
                 Standard: <datei>.c neben der Quelldatei
  -r, --run      Ergebnis mit dem C-Compiler übersetzen und sofort ausführen
      --cc <cc>  zu verwendender C-Compiler (Standard: $CC oder `cc`)
  -I <ordner>    Suchpfad für `#include` (mehrfach möglich, auch `-Iordner`)
  -D <name>[=<wert>]  Makro definieren (auch `-Dname=wert`)
  -E             nur den Präprozessor ausführen und das Ergebnis ausgeben
  -h, --help     diese Hilfe anzeigen
)";

struct Options {
    fs::path input;
    std::optional<std::string> output;
    bool run = false;
    bool preprocess_only = false;
    std::vector<std::string> include_dirs;
    std::vector<std::pair<std::string, std::string>> defines;
    std::string cc = "cc";
};

/// Setzt ein Argument für die Shell in einfache Anführungszeichen.
std::string quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

int exit_code(int status) {
    if (status == -1) return 1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
}

bool write_file(const fs::path& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    f << text;
    if (!f) {
        std::cerr << "fehler: `" << path.string() << "` kann nicht geschrieben werden\n";
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    Options opts;
    if (const char* cc = std::getenv("CC")) opts.cc = cc;
    bool have_input = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-h" || a == "--help") {
            std::cout << USAGE;
            return 0;
        } else if (a == "-o" && i + 1 < argc) {
            opts.output = argv[++i];
        } else if (a == "-r" || a == "--run") {
            opts.run = true;
        } else if (a == "--cc" && i + 1 < argc) {
            opts.cc = argv[++i];
        } else if (a == "-E") {
            opts.preprocess_only = true;
        } else if (a == "-I" && i + 1 < argc) {
            opts.include_dirs.push_back(argv[++i]);
        } else if (a.size() > 2 && a.compare(0, 2, "-I") == 0) {
            opts.include_dirs.push_back(a.substr(2));
        } else if ((a == "-D" && i + 1 < argc) || (a.size() > 2 && a.compare(0, 2, "-D") == 0)) {
            std::string d = a == "-D" ? argv[++i] : a.substr(2);
            size_t eq = d.find('=');
            if (eq == std::string::npos) opts.defines.emplace_back(d, "");
            else opts.defines.emplace_back(d.substr(0, eq), d.substr(eq + 1));
        } else if (!a.empty() && a[0] == '-') {
            std::cerr << "fehler: unbekannte oder unvollständige Option `" << a << "`\n\n" << USAGE;
            return 2;
        } else if (have_input) {
            std::cerr << "fehler: es kann nur eine Quelldatei angegeben werden\n\n" << USAGE;
            return 2;
        } else {
            opts.input = a;
            have_input = true;
        }
    }
    if (!have_input) {
        std::cerr << "fehler: keine Quelldatei angegeben\n\n" << USAGE;
        return 2;
    }

    std::ifstream in(opts.input, std::ios::binary);
    if (!in) {
        std::cerr << "fehler: `" << opts.input.string() << "` kann nicht gelesen werden\n";
        return 1;
    }
    std::stringstream buf;
    buf << in.rdbuf();
    const std::string src = buf.str();

    cpp2c::CompileOptions copts;
    copts.file_name = opts.input.string();
    copts.include_dirs = opts.include_dirs;
    copts.defines = opts.defines;
    std::vector<std::string> warnings;
    copts.warnings = &warnings;
    std::string c_code;
    try {
        c_code = opts.preprocess_only ? cpp2c::preprocess_only(src, copts) : cpp2c::compile(src, copts);
    } catch (const cpp2c::CompileError& e) {
        std::cerr << e.render(src, opts.input.string());
        return 1;
    }
    for (const auto& w : warnings) std::cerr << w << "\n";
    if (opts.preprocess_only) {
        if (opts.output && *opts.output != "-") return write_file(*opts.output, c_code) ? 0 : 1;
        std::cout << c_code;
        return 0;
    }

    std::optional<fs::path> written;
    if (opts.output && *opts.output == "-") {
        std::cout << c_code;
    } else if (opts.output) {
        if (!write_file(*opts.output, c_code)) return 1;
        written = fs::path(*opts.output);
    } else if (!opts.run) {
        fs::path out = opts.input;
        out.replace_extension(".c");
        if (!write_file(out, c_code)) return 1;
        written = out;
    }
    if (!opts.run) return 0;

    // Übersetzen und ausführen in einem temporären Verzeichnis
    fs::path dir = fs::temp_directory_path() / ("cpp2c-" + std::to_string(getpid()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        std::cerr << "fehler: temporäres Verzeichnis: " << ec.message() << "\n";
        return 1;
    }
    fs::path c_file = written ? *written : dir / "programm.c";
    if (!written && !write_file(c_file, c_code)) return 1;
    fs::path exe = dir / "programm";
    std::string cmd = quote(opts.cc) + " -std=c11 -O2 -o " + quote(exe.string()) + " " + quote(c_file.string()) + " -lm";
    int code;
    if (exit_code(std::system(cmd.c_str())) != 0) {
        std::cerr << "fehler: C-Compiler `" << opts.cc << "` ist fehlgeschlagen\n";
        code = 1;
    } else {
        std::cout.flush();
        code = exit_code(std::system(quote(exe.string()).c_str()));
    }
    fs::remove_all(dir, ec);
    return code;
}
