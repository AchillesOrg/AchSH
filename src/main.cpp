#include "builtins.hpp"
#include "explain.hpp"
#include "lexer.hpp"
#include "line_editor.hpp"
#include "shell.hpp"

#include <limits.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

volatile sig_atomic_t g_sigint_received = 0;

void handle_sigint(int) {
    g_sigint_received = 1;
}

std::string prompt_user() {
    const char* u = std::getenv("USER");
    return (u && *u) ? std::string(u) : "user";
}

std::string prompt_host() {
    char buf[256];
    if (gethostname(buf, sizeof(buf)) != 0) return "localhost";
    buf[sizeof(buf) - 1] = '\0';
    std::string h(buf);
    if (h.size() > 6 && h.compare(h.size() - 6, 6, ".local") == 0) {
        h.resize(h.size() - 6);
    }
    return h;
}

std::string prompt_full_path() {
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof(buf))) return "";
    std::string cwd(buf);
    const char* home = std::getenv("HOME");
    if (home && *home) {
        std::string h(home);
        if (cwd == h) return "~";
        if (cwd.size() > h.size() && cwd.compare(0, h.size(), h) == 0 && cwd[h.size()] == '/') {
            return "~" + cwd.substr(h.size());
        }
    }
    return cwd;
}

std::string prompt_git_info() {
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof(buf))) return "";
    std::string dir(buf);

    // Walk up looking for .git/HEAD
    std::string head_path;
    while (!dir.empty()) {
        std::string candidate = dir + "/.git/HEAD";
        struct stat st {};
        if (stat(candidate.c_str(), &st) == 0) {
            head_path = candidate;
            break;
        }
        std::size_t slash = dir.find_last_of('/');
        if (slash == std::string::npos || slash == 0) break;
        dir.resize(slash);
    }
    if (head_path.empty()) return "";

    std::ifstream ifs(head_path);
    std::string head;
    if (!ifs || !std::getline(ifs, head)) return "";

    std::string branch;
    const std::string ref_prefix = "ref: refs/heads/";
    if (head.compare(0, ref_prefix.size(), ref_prefix) == 0) {
        branch = head.substr(ref_prefix.size());
    } else if (head.size() >= 7) {
        branch = head.substr(0, 7);
    } else {
        branch = head;
    }

    // Check dirty working tree quickly
    bool dirty = false;
    FILE* fp = popen("git status --porcelain 2>/dev/null", "r");
    if (fp) {
        char tmp[16];
        if (std::fgets(tmp, sizeof(tmp), fp) != nullptr) {
            dirty = true;
        }
        pclose(fp);
    }

    return dirty ? (branch + "*") : branch;
}

// Simple heuristic to check if a multi-line interactive buffer has unclosed if/for/{ blocks.
bool needs_more_input(const std::string& buf) {
    auto lex = achsh::tokenize(buf);
    if (!lex.ok()) return false;
    int depth = 0;
    for (const auto& tok : lex.tokens) {
        if (tok.type != achsh::TokenType::Word || !tok.word.is_plain()) continue;
        const std::string w = tok.word.raw_text();
        if (w == "if" || w == "for" || w == "{") ++depth;
        else if (w == "fi" || w == "done" || w == "}") --depth;
    }
    return depth > 0;
}

int run_explain_text(const std::string& source) {
    std::string err;
    std::string out = achsh::explain_source(source, &err);
    if (!err.empty()) {
        std::cerr << "achsh: syntax error: " << err << "\n";
        return 2;
    }
    std::cout << out;
    return 0;
}

int run_explain_file(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) {
        std::cerr << "achsh: cannot open script '" << path << "': " << std::strerror(errno) << "\n";
        return 127;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return run_explain_text(oss.str());
}

int run_repl(achsh::Shell& sh) {
    bool is_tty = (isatty(STDIN_FILENO) != 0);
    sh.interactive = is_tty;

    if (is_tty) {
        achsh::load_history_file(sh);
        struct sigaction sa {};
        sa.sa_handler = handle_sigint;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        sigaction(SIGINT, &sa, nullptr);
    }

    std::string buffer;
    while (!sh.should_exit) {
        sh.reap_background_jobs();
        std::string line;

        if (is_tty) {
            std::string display_prompt;
            std::size_t visible_len = 0;
            if (buffer.empty()) {
                std::string user = prompt_user();
                std::string host = prompt_host();
                std::string path = prompt_full_path();
                std::string git = prompt_git_info();

                std::cout << "\x1b[38;5;209m╭─\x1b[0m"
                          << "\x1b[1;32m" << user << "@" << host << "\x1b[0m "
                          << "\x1b[1;34m" << path << "\x1b[0m";
                if (!git.empty()) {
                    std::cout << "  \x1b[38;5;214m‹" << git << "›\x1b[0m";
                }
                std::cout << "\n" << std::flush;

                const char* arrow_color = (sh.last_status == 0) ? "\x1b[38;5;209m" : "\x1b[31m";
                display_prompt = std::string("\x1b[38;5;209m╰─\x1b[0m") + arrow_color + "➤\x1b[0m  ";
                visible_len = 5;
            } else {
                display_prompt = "\x1b[90m> \x1b[0m";
                visible_len = 2;
            }

            achsh::ReadStatus st = achsh::read_interactive_line(sh, display_prompt, visible_len, line);
            if (st == achsh::ReadStatus::Interrupted) {
                g_sigint_received = 0;
                buffer.clear();
                continue;
            }
            if (st == achsh::ReadStatus::Eof) {
                break;
            }
        } else {
            if (!std::getline(std::cin, line)) {
                break;
            }
        }

        if (g_sigint_received) {
            g_sigint_received = 0;
            buffer.clear();
            continue;
        }

        if (!buffer.empty()) buffer.push_back('\n');
        buffer += line;

        if (needs_more_input(buffer)) {
            continue;
        }

        if (!buffer.empty()) {
            bool has_non_ws = false;
            for (char c : buffer) {
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                    has_non_ws = true;
                    break;
                }
            }
            if (has_non_ws) {
                sh.history.push_back(buffer);
                if (is_tty) {
                    achsh::append_history_file(buffer);
                }
                sh.eval(buffer);
            }
        }
        buffer.clear();
    }

    return sh.should_exit ? sh.exit_code : sh.last_status;
}

} // namespace

int main(int argc, char* argv[]) {
    achsh::Shell sh;

    if (argc == 1) {
        return run_repl(sh);
    }

    int idx = 1;
    bool explain_mode = false;

    while (idx < argc) {
        std::string arg = argv[idx];
        if (arg == "--help" || arg == "-h") {
            return achsh::run_builtin(sh, {"help"});
        }
        if (arg == "--version" || arg == "-v") {
            return achsh::run_builtin(sh, {"version"});
        }
        if (arg == "--explain") {
            explain_mode = true;
            ++idx;
            continue;
        }
        if (arg == "-c") {
            if (idx + 1 >= argc) {
                std::cerr << "achsh: -c requires a command string\n";
                return 2;
            }
            std::string cmd = argv[idx + 1];
            if (explain_mode) {
                return run_explain_text(cmd);
            }
            if (idx + 2 < argc) {
                sh.script_name = argv[idx + 2];
                for (int j = idx + 3; j < argc; ++j) {
                    sh.positional_args.emplace_back(argv[j]);
                }
            }
            int st = sh.eval(cmd);
            return sh.should_exit ? sh.exit_code : st;
        }
        break;
    }

    if (idx < argc) {
        std::string script_path = argv[idx];
        if (explain_mode) {
            return run_explain_file(script_path);
        }
        std::vector<std::string> script_args;
        for (int j = idx + 1; j < argc; ++j) {
            script_args.emplace_back(argv[j]);
        }
        return sh.run_file(script_path, script_args);
    }

    if (explain_mode) {
        std::ostringstream oss;
        oss << std::cin.rdbuf();
        return run_explain_text(oss.str());
    }

    return run_repl(sh);
}
