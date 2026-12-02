#include "builtins.hpp"
#include "explain.hpp"
#include "lexer.hpp"
#include "line_editor.hpp"
#include "shell.hpp"

#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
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

std::string prompt_dir() {
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof(buf))) return "";
    std::string cwd(buf);
    const char* home = std::getenv("HOME");
    if (home && cwd == home) return "~";
    std::size_t slash = cwd.find_last_of('/');
    if (slash != std::string::npos && slash + 1 < cwd.size()) {
        return cwd.substr(slash + 1);
    }
    return cwd;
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
                std::string dir = prompt_dir();
                if (!dir.empty()) {
                    display_prompt = "\x1b[38;5;209machsh\x1b[0m:\x1b[36m" + dir + "\x1b[0m> ";
                    visible_len = 5 + 1 + dir.size() + 2;
                } else {
                    display_prompt = "\x1b[38;5;209machsh\x1b[0m> ";
                    visible_len = 7;
                }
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
