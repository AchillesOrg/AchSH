#include "builtins.hpp"
#include "structured.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <unordered_set>

extern char** environ;

namespace achsh {
namespace {

bool is_executable_file(const std::string& path) {
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) return false;
    if (!S_ISREG(st.st_mode)) return false;
    return access(path.c_str(), X_OK) == 0;
}

bool parse_int(const std::string& s, long long& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    errno = 0;
    long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0') return false;
    out = v;
    return true;
}

int builtin_cd(Shell& sh, const std::vector<std::string>& args) {
    std::string target;
    bool print_dir = false;
    if (args.size() < 2) {
        const char* home = std::getenv("HOME");
        if (!home) {
            std::cerr << "achsh: cd: HOME not set\n";
            return 1;
        }
        target = home;
    } else if (args[1] == "-") {
        const char* oldpwd = std::getenv("OLDPWD");
        if (!oldpwd) {
            std::cerr << "achsh: cd: OLDPWD not set\n";
            return 1;
        }
        target = oldpwd;
        print_dir = true;
    } else {
        target = args[1];
    }

    char prev_buf[PATH_MAX];
    std::string prev_pwd = getcwd(prev_buf, sizeof(prev_buf)) ? std::string(prev_buf) : "";

    if (chdir(target.c_str()) != 0) {
        std::cerr << "achsh: cd: " << target << ": " << std::strerror(errno) << "\n";
        return 1;
    }

    char cur_buf[PATH_MAX];
    std::string cur_pwd = getcwd(cur_buf, sizeof(cur_buf)) ? std::string(cur_buf) : target;

    if (!prev_pwd.empty()) {
        sh.export_var("OLDPWD", prev_pwd);
    }
    sh.export_var("PWD", cur_pwd);

    if (print_dir) {
        std::cout << cur_pwd << "\n";
    }
    return 0;
}

int builtin_pwd() {
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof(buf))) {
        std::cerr << "achsh: pwd: " << std::strerror(errno) << "\n";
        return 1;
    }
    std::cout << buf << "\n";
    return 0;
}

int builtin_echo(const std::vector<std::string>& args) {
    bool no_newline = false;
    bool interpret_escapes = false;
    std::size_t idx = 1;

    while (idx < args.size() && args[idx].size() >= 2 && args[idx][0] == '-') {
        bool valid_flag = true;
        bool f_n = false;
        bool f_e = false;
        for (std::size_t j = 1; j < args[idx].size(); ++j) {
            if (args[idx][j] == 'n') f_n = true;
            else if (args[idx][j] == 'e') f_e = true;
            else if (args[idx][j] == 'E') f_e = false;
            else {
                valid_flag = false;
                break;
            }
        }
        if (!valid_flag) break;
        if (f_n) no_newline = true;
        if (f_e) interpret_escapes = true;
        ++idx;
    }

    for (std::size_t i = idx; i < args.size(); ++i) {
        if (i > idx) std::cout << ' ';
        if (!interpret_escapes) {
            std::cout << args[i];
        } else {
            const std::string& s = args[i];
            for (std::size_t j = 0; j < s.size(); ++j) {
                if (s[j] == '\\' && j + 1 < s.size()) {
                    ++j;
                    switch (s[j]) {
                        case 'n': std::cout << '\n'; break;
                        case 't': std::cout << '\t'; break;
                        case 'r': std::cout << '\r'; break;
                        case '\\': std::cout << '\\'; break;
                        default: std::cout << '\\' << s[j]; break;
                    }
                } else {
                    std::cout << s[j];
                }
            }
        }
    }
    if (!no_newline) std::cout << '\n';
    std::cout.flush();
    return 0;
}

int builtin_export(Shell& sh, const std::vector<std::string>& args) {
    if (args.size() == 1) {
        std::vector<std::string> entries;
        if (environ) {
            for (char** ep = environ; *ep != nullptr; ++ep) {
                entries.emplace_back(*ep);
            }
        }
        std::sort(entries.begin(), entries.end());
        for (const auto& e : entries) {
            std::cout << "export " << e << "\n";
        }
        return 0;
    }

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        std::size_t eq = arg.find('=');
        if (eq != std::string::npos) {
            std::string name = arg.substr(0, eq);
            std::string val = arg.substr(eq + 1);
            if (name.empty()) {
                std::cerr << "achsh: export: invalid identifier '" << arg << "'\n";
                return 1;
            }
            sh.export_var(name, val);
        } else {
            sh.export_existing(arg);
        }
    }
    return 0;
}

int builtin_unset(Shell& sh, const std::vector<std::string>& args) {
    for (std::size_t i = 1; i < args.size(); ++i) {
        sh.unset_var(args[i]);
    }
    return 0;
}

int builtin_env() {
    if (environ) {
        for (char** ep = environ; *ep != nullptr; ++ep) {
            std::cout << *ep << "\n";
        }
    }
    return 0;
}

int builtin_alias(Shell& sh, const std::vector<std::string>& args) {
    if (args.size() == 1) {
        std::vector<std::string> keys;
        keys.reserve(sh.aliases.size());
        for (const auto& kv : sh.aliases) keys.push_back(kv.first);
        std::sort(keys.begin(), keys.end());
        for (const auto& k : keys) {
            std::cout << "alias " << k << "='" << sh.aliases[k] << "'\n";
        }
        return 0;
    }

    int status = 0;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        std::size_t eq = arg.find('=');
        if (eq != std::string::npos) {
            std::string name = arg.substr(0, eq);
            std::string val = arg.substr(eq + 1);
            sh.aliases[name] = val;
        } else {
            auto it = sh.aliases.find(arg);
            if (it != sh.aliases.end()) {
                std::cout << "alias " << it->first << "='" << it->second << "'\n";
            } else {
                std::cerr << "achsh: alias: " << arg << ": not found\n";
                status = 1;
            }
        }
    }
    return status;
}

int builtin_unalias(Shell& sh, const std::vector<std::string>& args) {
    if (args.size() < 2) {
        std::cerr << "achsh: unalias: usage: unalias [-a] name...\n";
        return 1;
    }
    if (args[1] == "-a") {
        sh.aliases.clear();
        return 0;
    }
    int status = 0;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (sh.aliases.erase(args[i]) == 0) {
            std::cerr << "achsh: unalias: " << args[i] << ": not found\n";
            status = 1;
        }
    }
    return status;
}

int builtin_history(const Shell& sh) {
    for (std::size_t i = 0; i < sh.history.size(); ++i) {
        std::cout << "  " << (i + 1) << "  " << sh.history[i] << "\n";
    }
    return 0;
}

int builtin_type(const Shell& sh, const std::vector<std::string>& args) {
    if (args.size() < 2) return 0;
    int status = 0;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& name = args[i];
        auto ait = sh.aliases.find(name);
        if (ait != sh.aliases.end()) {
            std::cout << name << " is aliased to `" << ait->second << "`\n";
        } else if (sh.functions.count(name) > 0) {
            std::cout << name << " is a shell function\n";
        } else if (is_structured_builtin_name(name)) {
            std::cout << name << " is a structured shell builtin\n";
        } else if (is_builtin(name)) {
            std::cout << name << " is a shell builtin\n";
        } else {
            std::string path = find_in_path(name);
            if (!path.empty()) {
                std::cout << name << " is " << path << "\n";
            } else {
                std::cerr << "achsh: type: " << name << ": not found\n";
                status = 1;
            }
        }
    }
    return status;
}

int builtin_which(const std::vector<std::string>& args) {
    if (args.size() < 2) return 1;
    int status = 0;
    for (std::size_t i = 1; i < args.size(); ++i) {
        std::string path = find_in_path(args[i]);
        if (!path.empty()) {
            std::cout << path << "\n";
        } else {
            status = 1;
        }
    }
    return status;
}

int builtin_help() {
    std::cout
        << "AchSH " << ACHSH_VERSION << " (Achilles Shell) — zero-dependency C++20 structured-data & POSIX shell\n"
        << "\n"
        << "Usage:\n"
        << "  achsh                           Start interactive shell\n"
        << "  achsh -c \"<command>\"            Execute a command string\n"
        << "  achsh <script.ash> [args...]    Execute a script with $1..$9\n"
        << "  achsh --explain <script.ash>    Explain a script without executing it\n"
        << "  achsh --explain -c \"<cmd>\"      Explain a command without executing it\n"
        << "\n"
        << "POSIX Builtins:\n"
        << "  cd, pwd, echo, export, unset, env, alias, unalias, history,\n"
        << "  type, which, test, [, read, return, help, version, true, false, exit\n"
        << "\n"
        << "Structured Data Builtins (tables/records/JSON in pipelines):\n"
        << "  ls-data [path] [--json]         Structured directory listing (also: files, ls --structured)\n"
        << "  env-data [--json]               Structured environment table (key, value)\n"
        << "  from-csv / to-csv               Convert between CSV text and structured tables\n"
        << "  from-json / to-json [--compact] Convert between JSON and structured tables/records\n"
        << "  where <field> <op> <value>      Filter rows (==, !=, >, >=, <, <=, contains)\n"
        << "  select <col1> [col2 ...]        Project specific columns\n"
        << "  sort-by <field> [--desc]        Sort rows numerically or lexicographically\n"
        << "  first [n] / last [n] / count    Slice or count structured rows\n"
        << "\n"
        << "Syntax:\n"
        << "  Quotes ('...', \"...\", \\), variables ($VAR, ${VAR}, $?, $1..$9),\n"
        << "  command substitution $(...), arithmetic $((...)), functions,\n"
        << "  pipelines (|), redirections (<, >, >>, 2>), chains (;, &&, ||, &),\n"
        << "  control flow (if/elif/else/fi, for/in/do/done).\n";
    return 0;
}

int builtin_version() {
    std::cout << "AchSH " << ACHSH_VERSION << " (Achilles Shell, C++20)\n";
    return 0;
}

int builtin_exit(Shell& sh, const std::vector<std::string>& args) {
    int code = sh.last_status;
    if (args.size() >= 2) {
        long long parsed = 0;
        if (!parse_int(args[1], parsed)) {
            std::cerr << "achsh: exit: " << args[1] << ": numeric argument required\n";
            sh.should_exit = true;
            sh.exit_code = 2;
            return 2;
        }
        code = static_cast<int>(parsed & 0xFF);
    }
    sh.should_exit = true;
    sh.exit_code = code;
    return code;
}

int builtin_return(Shell& sh, const std::vector<std::string>& args) {
    if (sh.function_depth <= 0) {
        std::cerr << "achsh: return: can only return from a function\n";
        return 1;
    }
    int code = sh.last_status;
    if (args.size() >= 2) {
        long long parsed = 0;
        if (!parse_int(args[1], parsed)) {
            std::cerr << "achsh: return: " << args[1] << ": numeric argument required\n";
            return 2;
        }
        code = static_cast<int>(parsed & 0xFF);
    }
    sh.returning = true;
    sh.return_code = code;
    return code;
}

int builtin_read(Shell& sh, const std::vector<std::string>& args) {
    std::size_t idx = 1;
    if (idx + 1 < args.size() && args[idx] == "-p") {
        std::cout << args[idx + 1] << std::flush;
        idx += 2;
    }
    std::string line;
    if (!std::getline(std::cin, line)) {
        return 1;
    }
    if (idx >= args.size()) {
        sh.set_local_var("REPLY", line);
        return 0;
    }
    if (idx + 1 == args.size()) {
        sh.set_local_var(args[idx], line);
        return 0;
    }
    std::istringstream iss(line);
    for (std::size_t i = idx; i < args.size(); ++i) {
        if (i + 1 == args.size()) {
            std::string rest;
            std::getline(iss >> std::ws, rest);
            sh.set_local_var(args[i], rest);
        } else {
            std::string word;
            iss >> word;
            sh.set_local_var(args[i], word);
        }
    }
    return 0;
}

int eval_test_expr(const std::vector<std::string>& expr) {
    if (expr.empty()) return 1;

    if (expr[0] == "!") {
        std::vector<std::string> rest(expr.begin() + 1, expr.end());
        return eval_test_expr(rest) == 0 ? 1 : 0;
    }

    if (expr.size() == 1) {
        return expr[0].empty() ? 1 : 0;
    }

    if (expr.size() == 2) {
        const std::string& op = expr[0];
        const std::string& val = expr[1];
        struct stat st {};
        if (op == "-z") return val.empty() ? 0 : 1;
        if (op == "-n") return !val.empty() ? 0 : 1;
        if (op == "-e") return (stat(val.c_str(), &st) == 0) ? 0 : 1;
        if (op == "-f") return (stat(val.c_str(), &st) == 0 && S_ISREG(st.st_mode)) ? 0 : 1;
        if (op == "-d") return (stat(val.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : 1;
        if (op == "-r") return (access(val.c_str(), R_OK) == 0) ? 0 : 1;
        if (op == "-w") return (access(val.c_str(), W_OK) == 0) ? 0 : 1;
        if (op == "-x") return (access(val.c_str(), X_OK) == 0) ? 0 : 1;
        std::cerr << "achsh: test: unknown unary operator '" << op << "'\n";
        return 2;
    }

    if (expr.size() == 3) {
        const std::string& lhs = expr[0];
        const std::string& op = expr[1];
        const std::string& rhs = expr[2];

        if (op == "=" || op == "==") return (lhs == rhs) ? 0 : 1;
        if (op == "!=") return (lhs != rhs) ? 0 : 1;

        long long a = 0;
        long long b = 0;
        if (op == "-eq" || op == "-ne" || op == "-lt" || op == "-le" || op == "-gt" || op == "-ge") {
            if (!parse_int(lhs, a) || !parse_int(rhs, b)) {
                std::cerr << "achsh: test: integer expression expected\n";
                return 2;
            }
            if (op == "-eq") return (a == b) ? 0 : 1;
            if (op == "-ne") return (a != b) ? 0 : 1;
            if (op == "-lt") return (a < b) ? 0 : 1;
            if (op == "-le") return (a <= b) ? 0 : 1;
            if (op == "-gt") return (a > b) ? 0 : 1;
            if (op == "-ge") return (a >= b) ? 0 : 1;
        }
        std::cerr << "achsh: test: unknown binary operator '" << op << "'\n";
        return 2;
    }

    std::cerr << "achsh: test: too many arguments\n";
    return 2;
}

int builtin_test(const std::vector<std::string>& args) {
    bool bracket = (args[0] == "[");
    std::size_t end = args.size();
    if (bracket) {
        if (args.size() < 2 || args.back() != "]") {
            std::cerr << "achsh: [: missing ']'\n";
            return 2;
        }
        end = args.size() - 1;
    }
    std::vector<std::string> expr(args.begin() + 1, args.begin() + static_cast<std::ptrdiff_t>(end));
    return eval_test_expr(expr);
}

} // namespace

std::string find_in_path(const std::string& cmd) {
    if (cmd.empty()) return "";
    if (cmd.find('/') != std::string::npos) {
        return is_executable_file(cmd) ? cmd : "";
    }
    const char* path_env = std::getenv("PATH");
    if (!path_env) return "";

    std::string path_str(path_env);
    std::size_t start = 0;
    while (start <= path_str.size()) {
        std::size_t colon = path_str.find(':', start);
        std::string dir = (colon == std::string::npos)
                              ? path_str.substr(start)
                              : path_str.substr(start, colon - start);
        if (dir.empty()) dir = ".";
        std::string candidate = dir + "/" + cmd;
        if (is_executable_file(candidate)) {
            return candidate;
        }
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return "";
}

bool is_builtin(const std::string& name) {
    static const std::unordered_set<std::string> kBuiltins = {
        "cd", "pwd", "echo", "export", "unset", "env",
        "alias", "unalias", "history", "type", "which",
        "help", "version", "true", "false", "exit",
        "return", "test", "[", "read"
    };
    return kBuiltins.count(name) > 0;
}

int run_builtin(Shell& sh, const std::vector<std::string>& args) {
    if (args.empty()) return 0;
    const std::string& cmd = args[0];

    if (cmd == "cd") return builtin_cd(sh, args);
    if (cmd == "pwd") return builtin_pwd();
    if (cmd == "echo") return builtin_echo(args);
    if (cmd == "export") return builtin_export(sh, args);
    if (cmd == "unset") return builtin_unset(sh, args);
    if (cmd == "env") return builtin_env();
    if (cmd == "alias") return builtin_alias(sh, args);
    if (cmd == "unalias") return builtin_unalias(sh, args);
    if (cmd == "history") return builtin_history(sh);
    if (cmd == "type") return builtin_type(sh, args);
    if (cmd == "which") return builtin_which(args);
    if (cmd == "help") return builtin_help();
    if (cmd == "version") return builtin_version();
    if (cmd == "true") return 0;
    if (cmd == "false") return 1;
    if (cmd == "exit") return builtin_exit(sh, args);
    if (cmd == "return") return builtin_return(sh, args);
    if (cmd == "test" || cmd == "[") return builtin_test(args);
    if (cmd == "read") return builtin_read(sh, args);
    return 127;
}

} // namespace achsh
