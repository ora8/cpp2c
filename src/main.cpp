// Command-line program `cpp2c`.

#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compiler.hpp"

namespace fs = std::filesystem;

namespace {

const char* const USAGE = R"(Usage: cpp2c <file.cpp> [options]

Translates a subset of C++ to C.

Options:
  -o <file>      write the C output to <file> (`-` = standard output).
                 Default: <file>.c next to the source file
  -r, --run      compile the result with the C compiler and run it right away
      --cc <cc>  C compiler to use (default: $CC or `cc`)
  -I <dir>       search path for `#include` (may be repeated, also `-Idir`)
  -D <name>[=<value>]  define a macro (also `-Dname=value`)
  -E             run only the preprocessor and print the result
  -h, --help     show this help
)";

struct Options {
    fs::path input;
    std::optional<std::string> output;
    bool run = false;
    bool preprocess_only = false;
    std::vector<std::string> include_dirs;
    std::vector<std::pair<std::string, std::string>> defines;
    std::string cc = "cc";
    bool help = false;
};

/// Reads the command line. On a usage error the message is returned instead
/// of the options (exit code 2).
std::expected<Options, std::string> parse_args(int argc, char** argv) {
    Options opts;
    if (const char* cc = std::getenv("CC")) opts.cc = cc;
    bool have_input = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "-h" || a == "--help") {
            opts.help = true;
            return opts;
        } else if (a == "-o" && i + 1 < argc) {
            opts.output = argv[++i];
        } else if (a == "-r" || a == "--run") {
            opts.run = true;
        } else if (a == "--cc" && i + 1 < argc) {
            opts.cc = argv[++i];
        } else if (a == "-E") {
            opts.preprocess_only = true;
        } else if (a == "-I" && i + 1 < argc) {
            opts.include_dirs.emplace_back(argv[++i]);
        } else if (a.size() > 2 && a.starts_with("-I")) {
            opts.include_dirs.emplace_back(a.substr(2));
        } else if ((a == "-D" && i + 1 < argc) || (a.size() > 2 && a.starts_with("-D"))) {
            std::string_view d = a == "-D" ? std::string_view(argv[++i]) : a.substr(2);
            size_t eq = d.find('=');
            if (eq == std::string_view::npos)
                opts.defines.emplace_back(d, "");
            else
                opts.defines.emplace_back(d.substr(0, eq), d.substr(eq + 1));
        } else if (a.starts_with('-')) {
            return std::unexpected(std::format("unknown or incomplete option `{}`", a));
        } else if (have_input) {
            return std::unexpected("only one source file can be given");
        } else {
            opts.input = a;
            have_input = true;
        }
    }
    if (!have_input) return std::unexpected("no source file given");
    return opts;
}

/// Puts an argument in single quotes for the shell.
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
        std::println(stderr, "error: `{}` cannot be written", path.string());
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    auto parsed = parse_args(argc, argv);
    if (!parsed) {
        std::print(stderr, "error: {}\n\n{}", parsed.error(), USAGE);
        return 2;
    }
    const Options& opts = *parsed;
    if (opts.help) {
        std::print("{}", USAGE);
        return 0;
    }

    std::ifstream in(opts.input, std::ios::binary);
    if (!in) {
        std::println(stderr, "error: `{}` cannot be read", opts.input.string());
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
        std::print(stderr, "{}", e.render(src, opts.input.string()));
        return 1;
    }
    for (const auto& w : warnings) std::println(stderr, "{}", w);
    if (opts.preprocess_only) {
        if (opts.output && *opts.output != "-") return write_file(*opts.output, c_code) ? 0 : 1;
        std::print("{}", c_code);
        return 0;
    }

    std::optional<fs::path> written;
    if (opts.output && *opts.output == "-") {
        std::print("{}", c_code);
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

    // compile and run in a temporary directory
    fs::path dir = fs::temp_directory_path() / ("cpp2c-" + std::to_string(getpid()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        std::println(stderr, "error: temporary directory: {}", ec.message());
        return 1;
    }
    fs::path c_file = written ? *written : dir / "program.c";
    if (!written && !write_file(c_file, c_code)) return 1;
    fs::path exe = dir / "program";
    std::string cmd = quote(opts.cc) + " -std=c11 -O2 -o " + quote(exe.string()) + " " + quote(c_file.string()) + " -lm";
    int code;
    if (exit_code(std::system(cmd.c_str())) != 0) {
        std::println(stderr, "error: C compiler `{}` failed", opts.cc);
        code = 1;
    } else {
        std::fflush(stdout);
        code = exit_code(std::system(quote(exe.string()).c_str()));
    }
    fs::remove_all(dir, ec);
    return code;
}
