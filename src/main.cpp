// Command-line program `cpp2c`.

#include <sys/resource.h>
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
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compiler.hpp"
#include "safety.hpp"

namespace fs = std::filesystem;

namespace {

const char* const USAGE = R"(Usage: cpp2c <file.cpp>... [options]

Translates a subset of C++ to C. Several source files are translated together
into one C file (each one is preprocessed on its own).

Options:
  -o <file>      write the C output to <file> (`-` = standard output).
                 Default: <file>.c next to the (first) source file
  -r, --run      compile the result with the C compiler and run it right away
      --cc <cc>  C compiler to use (default: $CC or `cc`)
      --max-memory <MiB>  memory limit of the translation (default: 4096; 0 = none)
  -I <dir>       search path for `#include` (may be repeated, also `-Idir`)
  -D <name>[=<value>]  define a macro (also `-Dname=value`)
  --embed-dir=<dir>    a folder where `#embed` looks for files (as `-I` for `#include`)
  -fcontract-evaluation-semantic=<s>
                       C++26 contracts: ignore, observe, enforce (default) or quick_enforce
  -E             run only the preprocessor and print the result
  -h, --help     show this help
)";

struct Options {
    std::vector<fs::path> inputs;
    std::optional<std::string> output;
    bool run = false;
    bool preprocess_only = false;
    std::vector<std::string> include_dirs;
    std::vector<std::pair<std::string, std::string>> defines;
    int contract_semantic = 2;
    std::vector<std::string> embed_dirs;
    std::string cc = "cc";
    bool help = false;
    uint64_t max_memory_mib = 4096;
};

/// Reads the command line. On a usage error the message is returned instead
/// of the options (exit code 2).
std::expected<Options, std::string> parse_args(int argc, char** argv) {
    Options opts;
    if (const char* cc = std::getenv("CC")) opts.cc = cc;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "-h" || a == "--help") {
            opts.help = true;
            return opts;
        } else if (a == "-o" && i + 1 < argc) {
            opts.output = argv[++i];
        } else if (a == "-r" || a == "--run") {
            opts.run = true;
        } else if (a == "--max-memory" && i + 1 < argc) {
            std::string_view v = argv[++i];
            uint64_t n = 0;
            for (char c : v) {
                if (c < '0' || c > '9' || n > (uint64_t{1} << 40)) {
                    return std::unexpected(std::format("`--max-memory` needs a number of MiB, not `{}`", v));
                }
                n = n * 10 + static_cast<uint64_t>(c - '0');
            }
            if (v.empty()) return std::unexpected("`--max-memory` needs a number of MiB");
            opts.max_memory_mib = n;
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
        } else if (a == "--embed-dir" && i + 1 < argc) {
            opts.embed_dirs.emplace_back(argv[++i]);
        } else if (a.starts_with("--embed-dir=")) {
            opts.embed_dirs.emplace_back(a.substr(12));
        } else if (a.starts_with("-fcontract-evaluation-semantic=")) {
            std::string_view v = a.substr(a.find('=') + 1);
            if (v == "ignore")
                opts.contract_semantic = 0;
            else if (v == "observe")
                opts.contract_semantic = 1;
            else if (v == "enforce")
                opts.contract_semantic = 2;
            else if (v == "quick_enforce")
                opts.contract_semantic = 3;
            else
                return std::unexpected(
                    std::format("`-fcontract-evaluation-semantic=` needs ignore, observe, enforce or "
                                "quick_enforce, not `{}`",
                                v));
        } else if (a.starts_with('-')) {
            return std::unexpected(std::format("unknown or incomplete option `{}`", a));
        } else {
            opts.inputs.emplace_back(a);
        }
    }
    if (opts.inputs.empty()) return std::unexpected("no source file given");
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

/// Limits the address space of this process (the soft limit only, so that it can be lifted
/// again): a hostile program must not let the translation use up the memory of the machine
/// (safety.hpp). Not with AddressSanitizer, which reserves huge areas of address space.
std::optional<rlimit> limit_memory(uint64_t mib) {
#if defined(__SANITIZE_ADDRESS__)
    (void)mib;
    return std::nullopt;
#else
    rlimit old{};
    if (mib == 0 || getrlimit(RLIMIT_AS, &old) != 0) return std::nullopt;
    // the thread stack of the translation (`kStackBytes`) is address space, too
    rlim_t want = static_cast<rlim_t>(mib << 20) + static_cast<rlim_t>(cpp2c::kStackBytes);
    if (old.rlim_max != RLIM_INFINITY && want > old.rlim_max) want = old.rlim_max;
    if (old.rlim_cur != RLIM_INFINITY && want >= old.rlim_cur) return std::nullopt;  // already lower
    rlimit lim = old;
    lim.rlim_cur = want;
    if (setrlimit(RLIMIT_AS, &lim) != 0) return std::nullopt;
    return old;
#endif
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

    std::vector<cpp2c::SourceFile> srcs;
    for (const auto& input : opts.inputs) {
        std::error_code ec;
        // only regular files: `/dev/zero` or a pipe would never end
        std::ifstream in;
        if (fs::is_regular_file(input, ec)) in.open(input, std::ios::binary);
        if (!in) {
            std::println(stderr, "error: `{}` cannot be read (not a regular file?)", input.string());
            return 1;
        }
        std::string text;
        char buf[1 << 16];
        while (in.read(buf, sizeof buf) || in.gcount() > 0) {
            text.append(buf, static_cast<size_t>(in.gcount()));
            if (text.size() > cpp2c::kMaxSourceBytes) {
                std::println(stderr, "error: `{}` is too large (more than {} MiB)", input.string(),
                             cpp2c::kMaxSourceBytes >> 20);
                return 1;
            }
        }
        srcs.push_back({input.string(), std::move(text)});
    }
    // errors in the first file are shown with its text; those of the others carry their own
    const std::string& src = srcs[0].text;

    cpp2c::CompileOptions copts;
    copts.file_name = srcs[0].name;
    copts.include_dirs = opts.include_dirs;
    copts.defines = opts.defines;
    copts.contract_semantic = opts.contract_semantic;
    copts.embed_dirs = opts.embed_dirs;
    std::vector<std::string> warnings;
    copts.warnings = &warnings;
    std::optional<rlimit> memory_limit = limit_memory(opts.max_memory_mib);
    std::string c_code;
    try {
        if (!opts.preprocess_only) {
            c_code = cpp2c::compile(srcs, copts);
        } else {
            std::vector<std::string> all;
            for (const auto& f : srcs) {
                copts.file_name = f.name;
                try {
                    c_code += cpp2c::preprocess_only(f.text, copts);
                } catch (const cpp2c::CompileError& e) {  // each file has its own file ids
                    std::print(stderr, "{}", e.render(f.text, f.name));
                    return 1;
                }
                all.insert(all.end(), warnings.begin(), warnings.end());
            }
            warnings = std::move(all);
        }
    } catch (const cpp2c::CompileError& e) {
        std::print(stderr, "{}", e.render(src, srcs[0].name));
        return 1;
    } catch (const std::bad_alloc&) {
        std::println(stderr, "error: out of memory (limit: {} MiB, see `--max-memory`)", opts.max_memory_mib);
        return 1;
    }
    if (memory_limit) setrlimit(RLIMIT_AS, &*memory_limit);  // the C compiler and the program: no limit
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
        fs::path out = opts.inputs[0];
        out.replace_extension(".c");
        if (!write_file(out, c_code)) return 1;
        written = out;
    }
    if (!opts.run) return 0;

    // compile and run in a new temporary directory: `mkdtemp` creates it with a random name,
    // accessible only to the user, and fails if it exists – no other user can prepare it
    // (a fixed name such as `/tmp/cpp2c-<pid>` could be a symbolic link planted beforehand)
    std::error_code ec;
    std::string tmpl = (fs::temp_directory_path(ec) / "cpp2c-XXXXXX").string();
    if (ec || !mkdtemp(tmpl.data())) {
        std::println(stderr, "error: no temporary directory can be created");
        return 1;
    }
    fs::path dir = tmpl;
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
