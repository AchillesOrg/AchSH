#include "executor.hpp"
#include "builtins.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "structured.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <unordered_set>

namespace achsh {
namespace {

bool is_ident_start(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool is_ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

bool is_valid_var_name(const std::string& s) {
    if (s.empty() || !is_ident_start(s[0])) return false;
    for (std::size_t i = 1; i < s.size(); ++i) {
        if (!is_ident_char(s[i])) return false;
    }
    return true;
}

bool split_assignment(const std::string& s, std::string& name, std::string& val) {
    std::size_t eq = s.find('=');
    if (eq == std::string::npos || eq == 0) return false;
    std::string lhs = s.substr(0, eq);
    if (!is_valid_var_name(lhs)) return false;
    name = std::move(lhs);
    val = s.substr(eq + 1);
    return true;
}

class ArithParser {
public:
    ArithParser(const Shell& sh, const std::string& expr) : sh_(sh), s_(expr) {}

    long long eval() {
        long long v = parse_comparison();
        return v;
    }

private:
    const Shell& sh_;
    const std::string& s_;
    std::size_t i_ = 0;

    void skip_ws() {
        while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
    }

    long long parse_comparison() {
        long long lhs = parse_add_sub();
        while (true) {
            skip_ws();
            if (i_ + 1 < s_.size() && s_[i_] == '=' && s_[i_ + 1] == '=') {
                i_ += 2;
                lhs = (lhs == parse_add_sub()) ? 1 : 0;
            } else if (i_ + 1 < s_.size() && s_[i_] == '!' && s_[i_ + 1] == '=') {
                i_ += 2;
                lhs = (lhs != parse_add_sub()) ? 1 : 0;
            } else if (i_ + 1 < s_.size() && s_[i_] == '<' && s_[i_ + 1] == '=') {
                i_ += 2;
                lhs = (lhs <= parse_add_sub()) ? 1 : 0;
            } else if (i_ + 1 < s_.size() && s_[i_] == '>' && s_[i_ + 1] == '=') {
                i_ += 2;
                lhs = (lhs >= parse_add_sub()) ? 1 : 0;
            } else if (i_ < s_.size() && s_[i_] == '<') {
                ++i_;
                lhs = (lhs < parse_add_sub()) ? 1 : 0;
            } else if (i_ < s_.size() && s_[i_] == '>') {
                ++i_;
                lhs = (lhs > parse_add_sub()) ? 1 : 0;
            } else {
                break;
            }
        }
        return lhs;
    }

    long long parse_add_sub() {
        long long lhs = parse_mul_div();
        while (true) {
            skip_ws();
            if (i_ < s_.size() && s_[i_] == '+') {
                ++i_;
                lhs += parse_mul_div();
            } else if (i_ < s_.size() && s_[i_] == '-') {
                ++i_;
                lhs -= parse_mul_div();
            } else {
                break;
            }
        }
        return lhs;
    }

    long long parse_mul_div() {
        long long lhs = parse_unary();
        while (true) {
            skip_ws();
            if (i_ < s_.size() && s_[i_] == '*') {
                ++i_;
                lhs *= parse_unary();
            } else if (i_ < s_.size() && s_[i_] == '/') {
                ++i_;
                long long rhs = parse_unary();
                if (rhs == 0) {
                    std::cerr << "achsh: arithmetic: division by zero\n";
                    return 0;
                }
                lhs /= rhs;
            } else if (i_ < s_.size() && s_[i_] == '%') {
                ++i_;
                long long rhs = parse_unary();
                if (rhs == 0) {
                    std::cerr << "achsh: arithmetic: modulo by zero\n";
                    return 0;
                }
                lhs %= rhs;
            } else {
                break;
            }
        }
        return lhs;
    }

    long long parse_unary() {
        skip_ws();
        if (i_ < s_.size() && s_[i_] == '+') {
            ++i_;
            return parse_unary();
        }
        if (i_ < s_.size() && s_[i_] == '-') {
            ++i_;
            return -parse_unary();
        }
        return parse_primary();
    }

    long long parse_primary() {
        skip_ws();
        if (i_ >= s_.size()) return 0;

        if (s_[i_] == '(') {
            ++i_;
            long long v = parse_comparison();
            skip_ws();
            if (i_ < s_.size() && s_[i_] == ')') ++i_;
            return v;
        }

        if (std::isdigit(static_cast<unsigned char>(s_[i_]))) {
            long long val = 0;
            while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) {
                val = val * 10 + (s_[i_] - '0');
                ++i_;
            }
            return val;
        }

        // Variable reference: optional leading '$'
        if (s_[i_] == '$') {
            ++i_;
            if (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) {
                std::string name(1, s_[i_++]);
                std::string v = sh_.get_var(name);
                return v.empty() ? 0 : std::strtoll(v.c_str(), nullptr, 10);
            }
        }

        if (i_ < s_.size() && is_ident_start(s_[i_])) {
            std::size_t start = i_;
            while (i_ < s_.size() && is_ident_char(s_[i_])) ++i_;
            std::string name = s_.substr(start, i_ - start);
            std::string v = sh_.get_var(name);
            return v.empty() ? 0 : std::strtoll(v.c_str(), nullptr, 10);
        }

        return 0;
    }
};

struct SavedFds {
    int in_fd = -1;
    int out_fd = -1;
    int err_fd = -1;

    ~SavedFds() { restore(); }

    void save_and_restore_needed(bool need_in, bool need_out, bool need_err) {
        if (need_in && in_fd == -1) in_fd = dup(STDIN_FILENO);
        if (need_out && out_fd == -1) out_fd = dup(STDOUT_FILENO);
        if (need_err && err_fd == -1) err_fd = dup(STDERR_FILENO);
    }

    void restore() {
        std::cout.flush();
        std::cerr.flush();
        if (in_fd != -1) {
            dup2(in_fd, STDIN_FILENO);
            close(in_fd);
            in_fd = -1;
        }
        if (out_fd != -1) {
            dup2(out_fd, STDOUT_FILENO);
            close(out_fd);
            out_fd = -1;
        }
        if (err_fd != -1) {
            dup2(err_fd, STDERR_FILENO);
            close(err_fd);
            err_fd = -1;
        }
    }
};

bool apply_redirections(Shell& sh, const std::vector<Redirection>& redirs, SavedFds* saved = nullptr) {
    for (const auto& r : redirs) {
        std::string target = sh.expand_word(r.target);
        int fd = -1;
        int dest_fd = STDOUT_FILENO;
        switch (r.kind) {
            case RedirKind::In:
                fd = open(target.c_str(), O_RDONLY);
                dest_fd = STDIN_FILENO;
                break;
            case RedirKind::Out:
                fd = open(target.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
                dest_fd = STDOUT_FILENO;
                break;
            case RedirKind::Append:
                fd = open(target.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
                dest_fd = STDOUT_FILENO;
                break;
            case RedirKind::ErrOut:
                fd = open(target.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
                dest_fd = STDERR_FILENO;
                break;
            case RedirKind::ErrAppend:
                fd = open(target.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
                dest_fd = STDERR_FILENO;
                break;
        }
        if (fd < 0) {
            std::cerr << "achsh: " << target << ": " << std::strerror(errno) << "\n";
            return false;
        }
        if (saved) {
            saved->save_and_restore_needed(
                dest_fd == STDIN_FILENO,
                dest_fd == STDOUT_FILENO,
                dest_fd == STDERR_FILENO);
        }
        if (dup2(fd, dest_fd) < 0) {
            std::cerr << "achsh: dup2: " << std::strerror(errno) << "\n";
            close(fd);
            return false;
        }
        close(fd);
    }
    return true;
}

// Expands aliases for the first word of a SimpleCommand (non-recursively per alias name).
SimpleCommand expand_aliases(const Shell& sh, const SimpleCommand& cmd) {
    if (cmd.args.empty() || !cmd.args[0].is_plain()) return cmd;

    SimpleCommand current = cmd;
    std::unordered_set<std::string> seen;

    while (!current.args.empty() && current.args[0].is_plain()) {
        std::string name = current.args[0].raw_text();
        if (seen.count(name) > 0) break;
        auto it = sh.aliases.find(name);
        if (it == sh.aliases.end()) break;
        seen.insert(name);

        LexResult lex = tokenize(it->second);
        if (!lex.ok()) break;

        std::vector<Word> replacement;
        for (const auto& t : lex.tokens) {
            if (t.type == TokenType::Word) {
                replacement.push_back(t.word);
            }
        }
        if (replacement.empty()) break;

        for (std::size_t i = 1; i < current.args.size(); ++i) {
            replacement.push_back(current.args[i]);
        }
        current.args = std::move(replacement);
    }
    return current;
}

int run_function(Shell& sh, const NodePtr& body, const std::vector<std::string>& args) {
    auto saved_args = sh.positional_args;
    sh.positional_args.assign(args.begin() + 1, args.end());
    ++sh.function_depth;

    int status = execute_node(sh, body);
    if (sh.returning) {
        status = sh.return_code;
        sh.returning = false;
    }

    --sh.function_depth;
    sh.positional_args = std::move(saved_args);
    sh.last_status = status;
    return status;
}

int exec_external_direct(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    execvp(argv[0], argv.data());
    int err = errno;
    if (err == ENOENT) {
        std::cerr << "achsh: " << args[0] << ": command not found\n";
        _exit(127);
    }
    std::cerr << "achsh: " << args[0] << ": " << std::strerror(err) << "\n";
    _exit(126);
}

std::string read_fd_all(int fd) {
    std::string out;
    char buf[4096];
    ssize_t n = 0;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        out.append(buf, static_cast<std::size_t>(n));
    }
    return out;
}

bool structured_needs_stdin(const std::vector<std::string>& argv) {
    if (argv.empty()) return false;
    const std::string& cmd = argv[0];
    if (cmd == "from-csv" || cmd == "from-json") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            if (!argv[i].empty() && argv[i][0] != '-') return false; // file arg given
        }
        return true;
    }
    return cmd == "where" || cmd == "select" || cmd == "sort-by" ||
           cmd == "first" || cmd == "last" || cmd == "count" ||
           cmd == "to-json" || cmd == "to-csv";
}

int run_structured_standalone(const std::vector<std::string>& argv) {
    PipeValue in_val;
    const PipeValue* in_ptr = nullptr;
    if (structured_needs_stdin(argv)) {
        in_val = PipeValue::make_text(read_fd_all(STDIN_FILENO));
        in_ptr = &in_val;
    }
    PipeValue out_val;
    std::string err;
    int st = run_structured_command(argv, in_ptr, out_val, err);
    if (!err.empty()) {
        std::cerr << "achsh: " << err << "\n";
    }
    if (st == 0) {
        std::cout << (out_val.is_structured ? render_structured(out_val.data) : out_val.text);
        std::cout.flush();
    }
    return st;
}

bool pipeline_has_structured(const Shell& sh, const Pipeline& pipe_ast) {
    for (const auto& raw_cmd : pipe_ast.commands) {
        SimpleCommand cmd = expand_aliases(sh, raw_cmd);
        std::size_t idx = 0;
        while (idx < cmd.args.size()) {
            std::string k;
            std::string v;
            if (split_assignment(cmd.args[idx].raw_text(), k, v)) {
                ++idx;
            } else {
                break;
            }
        }
        if (idx >= cmd.args.size()) continue;
        std::vector<std::string> raw_argv;
        raw_argv.reserve(cmd.args.size() - idx);
        for (std::size_t j = idx; j < cmd.args.size(); ++j) {
            raw_argv.push_back(cmd.args[j].raw_text());
        }
        if (is_structured_command(raw_argv)) return true;
    }
    return false;
}

int run_text_stage(Shell& sh,
                   const SimpleCommand& cmd,
                   const std::vector<std::pair<std::string, std::string>>& assigns,
                   const std::vector<std::string>& argv,
                   const std::string* input_text,
                   bool capture_output,
                   std::string& captured_out) {
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};

    if (input_text && pipe(in_pipe) < 0) {
        std::cerr << "achsh: pipe: " << std::strerror(errno) << "\n";
        return 1;
    }
    if (capture_output && pipe(out_pipe) < 0) {
        std::cerr << "achsh: pipe: " << std::strerror(errno) << "\n";
        if (in_pipe[0] != -1) { close(in_pipe[0]); close(in_pipe[1]); }
        return 1;
    }

    std::cout.flush();
    std::cerr.flush();

    pid_t pid = fork();
    if (pid < 0) {
        std::cerr << "achsh: fork: " << std::strerror(errno) << "\n";
        if (in_pipe[0] != -1) { close(in_pipe[0]); close(in_pipe[1]); }
        if (out_pipe[0] != -1) { close(out_pipe[0]); close(out_pipe[1]); }
        return 1;
    }

    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        if (in_pipe[0] != -1) {
            dup2(in_pipe[0], STDIN_FILENO);
            close(in_pipe[0]);
            close(in_pipe[1]);
        }
        if (out_pipe[1] != -1) {
            dup2(out_pipe[1], STDOUT_FILENO);
            close(out_pipe[0]);
            close(out_pipe[1]);
        }
        for (const auto& kv : assigns) {
            setenv(kv.first.c_str(), kv.second.c_str(), 1);
        }
        if (!apply_redirections(sh, cmd.redirs, nullptr)) {
            _exit(1);
        }
        if (argv.empty()) {
            _exit(0);
        }
        const std::string& prog = argv[0];
        auto fit = sh.functions.find(prog);
        if (fit != sh.functions.end()) {
            _exit(run_function(sh, fit->second, argv));
        }
        if (is_structured_command(argv)) {
            _exit(run_structured_standalone(argv));
        }
        if (is_builtin(prog)) {
            _exit(run_builtin(sh, argv));
        }
        exec_external_direct(argv);
    }

    if (in_pipe[0] != -1) close(in_pipe[0]);
    if (out_pipe[1] != -1) close(out_pipe[1]);

    int write_fd = in_pipe[1];
    int read_fd = out_pipe[0];
    std::size_t written = 0;

    if (write_fd != -1) {
        if (!input_text || input_text->empty()) {
            close(write_fd);
            write_fd = -1;
        } else {
            int flags = fcntl(write_fd, F_GETFL, 0);
            if (flags != -1) fcntl(write_fd, F_SETFL, flags | O_NONBLOCK);
        }
    }

    struct sigaction ign {};
    struct sigaction old_pipe {};
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    sigaction(SIGPIPE, &ign, &old_pipe);

    captured_out.clear();
    char buf[4096];

    while (write_fd != -1 || read_fd != -1) {
        struct pollfd pfds[2];
        nfds_t nfds = 0;
        int write_idx = -1;
        int read_idx = -1;

        if (write_fd != -1) {
            write_idx = static_cast<int>(nfds);
            pfds[nfds].fd = write_fd;
            pfds[nfds].events = POLLOUT;
            pfds[nfds].revents = 0;
            ++nfds;
        }
        if (read_fd != -1) {
            read_idx = static_cast<int>(nfds);
            pfds[nfds].fd = read_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            ++nfds;
        }

        int rc = poll(pfds, nfds, -1);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (write_idx != -1 && pfds[write_idx].revents != 0) {
            ssize_t n = write(write_fd, input_text->data() + written,
                              input_text->size() - written);
            if (n > 0) {
                written += static_cast<std::size_t>(n);
                if (written >= input_text->size()) {
                    close(write_fd);
                    write_fd = -1;
                }
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                // retry on next poll
            } else {
                close(write_fd);
                write_fd = -1;
            }
        }

        if (read_idx != -1 && pfds[read_idx].revents != 0) {
            ssize_t n = read(read_fd, buf, sizeof(buf));
            if (n > 0) {
                captured_out.append(buf, static_cast<std::size_t>(n));
            } else if (n < 0 && errno == EINTR) {
                // retry
            } else {
                close(read_fd);
                read_fd = -1;
            }
        }
    }

    if (write_fd != -1) close(write_fd);
    if (read_fd != -1) close(read_fd);
    sigaction(SIGPIPE, &old_pipe, nullptr);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return 1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 0;
}

int execute_structured_pipeline_fg(Shell& sh, const Pipeline& pipe_ast) {
    const std::size_t n = pipe_ast.commands.size();
    bool has_prev = false;
    PipeValue prev;
    int last_code = 0;

    for (std::size_t i = 0; i < n; ++i) {
        SimpleCommand cmd = expand_aliases(sh, pipe_ast.commands[i]);
        std::vector<std::string> expanded;
        expanded.reserve(cmd.args.size());
        for (const auto& w : cmd.args) {
            expanded.push_back(sh.expand_word(w));
        }

        std::vector<std::pair<std::string, std::string>> assigns;
        std::size_t cmd_idx = 0;
        while (cmd_idx < expanded.size()) {
            std::string k;
            std::string v;
            if (split_assignment(expanded[cmd_idx], k, v)) {
                assigns.emplace_back(std::move(k), std::move(v));
                ++cmd_idx;
            } else {
                break;
            }
        }

        std::vector<std::string> argv(
            expanded.begin() + static_cast<std::ptrdiff_t>(cmd_idx),
            expanded.end());
        const bool is_last = (i + 1 == n);

        if (!argv.empty() && is_structured_command(argv)) {
            SavedFds saved;
            if (!cmd.redirs.empty() && !apply_redirections(sh, cmd.redirs, &saved)) {
                sh.last_status = 1;
                return 1;
            }

            PipeValue stage_in;
            const PipeValue* in_ptr = nullptr;
            if (has_prev) {
                in_ptr = &prev;
            } else if (i == 0 && structured_needs_stdin(argv)) {
                stage_in = PipeValue::make_text(read_fd_all(STDIN_FILENO));
                in_ptr = &stage_in;
            }

            PipeValue stage_out;
            std::string err;
            last_code = run_structured_command(argv, in_ptr, stage_out, err);
            if (!err.empty()) {
                std::cerr << "achsh: " << err << "\n";
            }
            if (last_code != 0) {
                sh.last_status = last_code;
                return last_code;
            }

            if (is_last) {
                std::cout << (stage_out.is_structured
                                  ? render_structured(stage_out.data)
                                  : stage_out.text);
                std::cout.flush();
            } else {
                prev = std::move(stage_out);
                has_prev = true;
            }
        } else {
            std::string in_text;
            const std::string* in_ptr = nullptr;
            if (has_prev) {
                in_text = prev.is_structured ? render_structured(prev.data) : prev.text;
                in_ptr = &in_text;
            }
            std::string captured;
            last_code = run_text_stage(sh, cmd, assigns, argv, in_ptr, !is_last, captured);
            if (!is_last) {
                prev = PipeValue::make_text(std::move(captured));
                has_prev = true;
            }
        }
    }

    sh.last_status = last_code;
    return last_code;
}

int execute_single_command(Shell& sh, const SimpleCommand& raw_cmd, bool background) {
    SimpleCommand cmd = expand_aliases(sh, raw_cmd);

    std::vector<std::string> expanded;
    expanded.reserve(cmd.args.size());
    for (const auto& w : cmd.args) {
        expanded.push_back(sh.expand_word(w));
    }

    // Separate leading VAR=VAL assignments
    std::vector<std::pair<std::string, std::string>> assigns;
    std::size_t cmd_idx = 0;
    while (cmd_idx < expanded.size()) {
        std::string k;
        std::string v;
        if (split_assignment(expanded[cmd_idx], k, v)) {
            assigns.emplace_back(std::move(k), std::move(v));
            ++cmd_idx;
        } else {
            break;
        }
    }

    // Pure variable assignment(s) with no command
    if (cmd_idx >= expanded.size()) {
        SavedFds saved;
        if (!cmd.redirs.empty() && !apply_redirections(sh, cmd.redirs, &saved)) {
            sh.last_status = 1;
            return 1;
        }
        for (const auto& kv : assigns) {
            sh.set_local_var(kv.first, kv.second);
        }
        sh.last_status = 0;
        return 0;
    }

    std::vector<std::string> argv(expanded.begin() + static_cast<std::ptrdiff_t>(cmd_idx),
                                  expanded.end());
    const std::string& prog = argv[0];

    // Shell function (foreground)
    if (!background) {
        auto fit = sh.functions.find(prog);
        if (fit != sh.functions.end()) {
            SavedFds saved;
            if (!cmd.redirs.empty() && !apply_redirections(sh, cmd.redirs, &saved)) {
                sh.last_status = 1;
                return 1;
            }
            return run_function(sh, fit->second, argv);
        }

        // Structured builtin (foreground)
        if (is_structured_command(argv)) {
            SavedFds saved;
            if (!cmd.redirs.empty() && !apply_redirections(sh, cmd.redirs, &saved)) {
                sh.last_status = 1;
                return 1;
            }
            int st = run_structured_standalone(argv);
            sh.last_status = st;
            return st;
        }

        // Shell builtin (foreground)
        if (is_builtin(prog)) {
            SavedFds saved;
            if (!cmd.redirs.empty() && !apply_redirections(sh, cmd.redirs, &saved)) {
                sh.last_status = 1;
                return 1;
            }
            int st = run_builtin(sh, argv);
            sh.last_status = st;
            return st;
        }
    }

    // External command (or backgrounded builtin/function)
    std::cout.flush();
    std::cerr.flush();

    pid_t pid = fork();
    if (pid < 0) {
        std::cerr << "achsh: fork: " << std::strerror(errno) << "\n";
        sh.last_status = 1;
        return 1;
    }

    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        for (const auto& kv : assigns) {
            setenv(kv.first.c_str(), kv.second.c_str(), 1);
        }
        if (!apply_redirections(sh, cmd.redirs, nullptr)) {
            _exit(1);
        }
        auto fit = sh.functions.find(prog);
        if (fit != sh.functions.end()) {
            _exit(run_function(sh, fit->second, argv));
        }
        if (is_structured_command(argv)) {
            _exit(run_structured_standalone(argv));
        }
        if (is_builtin(prog)) {
            _exit(run_builtin(sh, argv));
        }
        exec_external_direct(argv);
    }

    if (background) {
        sh.bg_pids.push_back(pid);
        if (sh.interactive) {
            std::cout << "[bg] " << pid << "\n";
        }
        sh.last_status = 0;
        return 0;
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            sh.last_status = 1;
            return 1;
        }
    }
    int code = 0;
    if (WIFEXITED(status)) {
        code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        code = 128 + WTERMSIG(status);
    }
    sh.last_status = code;
    return code;
}

int execute_pipeline(Shell& sh, const Pipeline& pipe_ast) {
    if (pipe_ast.commands.empty()) return 0;
    if (pipe_ast.commands.size() == 1) {
        return execute_single_command(sh, pipe_ast.commands[0], pipe_ast.background);
    }

    if (pipeline_has_structured(sh, pipe_ast)) {
        if (pipe_ast.background) {
            std::cout.flush();
            std::cerr.flush();
            pid_t pid = fork();
            if (pid < 0) {
                std::cerr << "achsh: fork: " << std::strerror(errno) << "\n";
                sh.last_status = 1;
                return 1;
            }
            if (pid == 0) {
                signal(SIGINT, SIG_DFL);
                _exit(execute_structured_pipeline_fg(sh, pipe_ast));
            }
            sh.bg_pids.push_back(pid);
            if (sh.interactive) {
                std::cout << "[bg] " << pid << "\n";
            }
            sh.last_status = 0;
            return 0;
        }
        return execute_structured_pipeline_fg(sh, pipe_ast);
    }

    const std::size_t n = pipe_ast.commands.size();
    std::vector<int> pipe_fds(2 * (n - 1), -1);

    for (std::size_t i = 0; i + 1 < n; ++i) {
        if (pipe(&pipe_fds[2 * i]) < 0) {
            std::cerr << "achsh: pipe: " << std::strerror(errno) << "\n";
            for (int fd : pipe_fds) {
                if (fd != -1) close(fd);
            }
            sh.last_status = 1;
            return 1;
        }
    }

    std::cout.flush();
    std::cerr.flush();

    std::vector<pid_t> pids;
    pids.reserve(n);

    for (std::size_t i = 0; i < n; ++i) {
        pid_t pid = fork();
        if (pid < 0) {
            std::cerr << "achsh: fork: " << std::strerror(errno) << "\n";
            for (int fd : pipe_fds) close(fd);
            for (pid_t p : pids) waitpid(p, nullptr, 0);
            sh.last_status = 1;
            return 1;
        }

        if (pid == 0) {
            signal(SIGINT, SIG_DFL);
            if (i > 0) {
                dup2(pipe_fds[2 * (i - 1)], STDIN_FILENO);
            }
            if (i + 1 < n) {
                dup2(pipe_fds[2 * i + 1], STDOUT_FILENO);
            }
            for (int fd : pipe_fds) close(fd);

            SimpleCommand cmd = expand_aliases(sh, pipe_ast.commands[i]);
            std::vector<std::string> expanded;
            expanded.reserve(cmd.args.size());
            for (const auto& w : cmd.args) {
                expanded.push_back(sh.expand_word(w));
            }

            std::size_t cmd_idx = 0;
            while (cmd_idx < expanded.size()) {
                std::string k;
                std::string v;
                if (split_assignment(expanded[cmd_idx], k, v)) {
                    setenv(k.c_str(), v.c_str(), 1);
                    ++cmd_idx;
                } else {
                    break;
                }
            }

            if (!apply_redirections(sh, cmd.redirs, nullptr)) {
                _exit(1);
            }
            if (cmd_idx >= expanded.size()) {
                _exit(0);
            }

            std::vector<std::string> argv(
                expanded.begin() + static_cast<std::ptrdiff_t>(cmd_idx),
                expanded.end());
            const std::string& prog = argv[0];

            auto fit = sh.functions.find(prog);
            if (fit != sh.functions.end()) {
                _exit(run_function(sh, fit->second, argv));
            }
            if (is_structured_command(argv)) {
            _exit(run_structured_standalone(argv));
        }
        if (is_builtin(prog)) {
                _exit(run_builtin(sh, argv));
            }
            exec_external_direct(argv);
        }

        pids.push_back(pid);
    }

    for (int fd : pipe_fds) close(fd);

    if (pipe_ast.background) {
        sh.bg_pids.push_back(pids.back());
        if (sh.interactive) {
            std::cout << "[bg] " << pids.back() << "\n";
        }
        sh.last_status = 0;
        return 0;
    }

    int last_code = 0;
    for (std::size_t i = 0; i < pids.size(); ++i) {
        int status = 0;
        while (waitpid(pids[i], &status, 0) < 0) {
            if (errno != EINTR) break;
        }
        if (i + 1 == pids.size()) {
            if (WIFEXITED(status)) last_code = WEXITSTATUS(status);
            else if (WIFSIGNALED(status)) last_code = 128 + WTERMSIG(status);
        }
    }
    sh.last_status = last_code;
    return last_code;
}

} // namespace

// ---------- Shell methods ----------

std::string Shell::get_var(const std::string& name) const {
    if (name == "?") return std::to_string(last_status);
    if (name == "#") return std::to_string(positional_args.size());
    if (name == "0") return script_name;
    if (name == "@" || name == "*") {
        std::string joined;
        for (std::size_t i = 0; i < positional_args.size(); ++i) {
            if (i > 0) joined.push_back(' ');
            joined += positional_args[i];
        }
        return joined;
    }
    if (name.size() == 1 && name[0] >= '1' && name[0] <= '9') {
        std::size_t idx = static_cast<std::size_t>(name[0] - '1');
        return (idx < positional_args.size()) ? positional_args[idx] : "";
    }
    auto it = local_vars.find(name);
    if (it != local_vars.end()) return it->second;
    const char* env_val = std::getenv(name.c_str());
    return env_val ? std::string(env_val) : "";
}

bool Shell::has_var(const std::string& name) const {
    if (name == "?" || name == "#" || name == "0" || name == "@" || name == "*") return true;
    if (name.size() == 1 && name[0] >= '1' && name[0] <= '9') {
        return static_cast<std::size_t>(name[0] - '1') < positional_args.size();
    }
    if (local_vars.count(name) > 0) return true;
    return std::getenv(name.c_str()) != nullptr;
}

void Shell::set_local_var(const std::string& name, const std::string& value) {
    local_vars[name] = value;
    if (std::getenv(name.c_str()) != nullptr) {
        setenv(name.c_str(), value.c_str(), 1);
    }
}

void Shell::export_var(const std::string& name, const std::string& value) {
    local_vars[name] = value;
    setenv(name.c_str(), value.c_str(), 1);
}

void Shell::export_existing(const std::string& name) {
    auto it = local_vars.find(name);
    if (it != local_vars.end()) {
        setenv(name.c_str(), it->second.c_str(), 1);
    } else if (std::getenv(name.c_str()) == nullptr) {
        setenv(name.c_str(), "", 1);
    }
}

void Shell::unset_var(const std::string& name) {
    local_vars.erase(name);
    unsetenv(name.c_str());
}

long long Shell::eval_arithmetic(const std::string& expr) {
    ArithParser ap(*this, expr);
    return ap.eval();
}

std::string Shell::capture_command(const std::string& cmd) {
    int fds[2];
    if (pipe(fds) < 0) {
        std::cerr << "achsh: pipe: " << std::strerror(errno) << "\n";
        return "";
    }

    std::cout.flush();
    std::cerr.flush();

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return "";
    }

    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        interactive = false;
        should_exit = false;
        int st = eval(cmd);
        std::cout.flush();
        std::cerr.flush();
        _exit(st);
    }

    close(fds[1]);
    std::string out;
    char buf[4096];
    ssize_t nread = 0;
    while ((nread = read(fds[0], buf, sizeof(buf))) > 0) {
        out.append(buf, static_cast<std::size_t>(nread));
    }
    close(fds[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }

    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

std::string Shell::expand_string(const std::string& text, bool tilde_eligible) {
    std::string out;
    std::size_t i = 0;
    const std::size_t n = text.size();

    if (tilde_eligible && n > 0 && text[0] == '~' && (n == 1 || text[1] == '/')) {
        const char* home = std::getenv("HOME");
        if (home) {
            out += home;
            i = 1;
        }
    }

    while (i < n) {
        if (text[i] != '$') {
            out.push_back(text[i++]);
            continue;
        }

        if (i + 1 >= n) {
            out.push_back('$');
            break;
        }

        char next = text[i + 1];

        // Arithmetic expansion $(( ... ))
        if (next == '(' && i + 2 < n && text[i + 2] == '(') {
            i += 3;
            std::size_t start = i;
            int depth = 2;
            while (i < n && depth > 0) {
                if (text[i] == '(') ++depth;
                else if (text[i] == ')') --depth;
                ++i;
            }
            // Strip the closing '))'
            std::size_t expr_len = (i >= start + 2) ? (i - start - 2) : 0;
            std::string expr = text.substr(start, expr_len);
            out += std::to_string(eval_arithmetic(expr));
            continue;
        }

        // Command substitution $( ... )
        if (next == '(') {
            i += 2;
            std::size_t start = i;
            int depth = 1;
            bool in_s = false;
            bool in_d = false;
            while (i < n && depth > 0) {
                char c = text[i];
                if (in_s) {
                    if (c == '\'') in_s = false;
                } else if (in_d) {
                    if (c == '\\' && i + 1 < n) ++i;
                    else if (c == '"') in_d = false;
                } else {
                    if (c == '\\' && i + 1 < n) ++i;
                    else if (c == '\'') in_s = true;
                    else if (c == '"') in_d = true;
                    else if (c == '(') ++depth;
                    else if (c == ')') --depth;
                }
                ++i;
            }
            std::size_t cmd_len = (i >= start + 1) ? (i - start - 1) : 0;
            std::string inner = text.substr(start, cmd_len);
            out += capture_command(inner);
            continue;
        }

        // Braced parameter expansion ${VAR} or ${VAR:-default}
        if (next == '{') {
            i += 2;
            std::size_t start = i;
            int depth = 1;
            while (i < n && depth > 0) {
                if (text[i] == '{') ++depth;
                else if (text[i] == '}') --depth;
                ++i;
            }
            std::size_t inner_len = (i >= start + 1) ? (i - start - 1) : 0;
            std::string inner = text.substr(start, inner_len);
            std::size_t def_pos = inner.find(":-");
            if (def_pos != std::string::npos) {
                std::string vname = inner.substr(0, def_pos);
                std::string fallback = inner.substr(def_pos + 2);
                std::string val = get_var(vname);
                out += val.empty() ? expand_string(fallback, false) : val;
            } else {
                out += get_var(inner);
            }
            continue;
        }

        // Special single-char parameters: $?, $#, $0-$9, $@, $*
        if (next == '?' || next == '#' || next == '@' || next == '*' ||
            std::isdigit(static_cast<unsigned char>(next))) {
            out += get_var(std::string(1, next));
            i += 2;
            continue;
        }

        // Regular $VAR
        if (is_ident_start(next)) {
            ++i;
            std::size_t start = i;
            while (i < n && is_ident_char(text[i])) ++i;
            out += get_var(text.substr(start, i - start));
            continue;
        }

        out.push_back('$');
        ++i;
    }

    return out;
}

std::string Shell::expand_word(const Word& w) {
    std::string out;
    for (std::size_t idx = 0; idx < w.parts.size(); ++idx) {
        const auto& p = w.parts[idx];
        if (!p.expandable) {
            out += p.text;
        } else {
            bool tilde_ok = (idx == 0 && !p.quoted);
            out += expand_string(p.text, tilde_ok);
        }
    }
    return out;
}

void Shell::reap_background_jobs() {
    auto it = bg_pids.begin();
    while (it != bg_pids.end()) {
        int status = 0;
        pid_t res = waitpid(*it, &status, WNOHANG);
        if (res > 0 || (res < 0 && errno == ECHILD)) {
            it = bg_pids.erase(it);
        } else {
            ++it;
        }
    }
}

int execute_node(Shell& sh, const NodePtr& node) {
    if (!node || sh.should_exit || sh.returning) return sh.last_status;

    switch (node->kind) {
        case NodeKind::Sequence: {
            const auto* seq = static_cast<const SequenceNode*>(node.get());
            int status = sh.last_status;
            for (const auto& stmt : seq->statements) {
                status = execute_node(sh, stmt);
                if (sh.should_exit || sh.returning) break;
            }
            return status;
        }

        case NodeKind::AndOr: {
            const auto* ao = static_cast<const AndOrNode*>(node.get());
            int left_status = execute_node(sh, ao->left);
            if (sh.should_exit || sh.returning) return left_status;
            if (ao->op == LogicOp::And) {
                if (left_status == 0) {
                    return execute_node(sh, ao->right);
                }
                return left_status;
            } else {
                if (left_status != 0) {
                    return execute_node(sh, ao->right);
                }
                return left_status;
            }
        }

        case NodeKind::Pipeline: {
            const auto* pn = static_cast<const PipelineNode*>(node.get());
            return execute_pipeline(sh, pn->pipeline);
        }

        case NodeKind::If: {
            const auto* ifn = static_cast<const IfNode*>(node.get());
            for (const auto& br : ifn->branches) {
                int cond_st = execute_node(sh, br.first);
                if (sh.should_exit || sh.returning) return cond_st;
                if (cond_st == 0) {
                    return execute_node(sh, br.second);
                }
            }
            if (ifn->else_body) {
                return execute_node(sh, ifn->else_body);
            }
            sh.last_status = 0;
            return 0;
        }

        case NodeKind::For: {
            const auto* fn = static_cast<const ForNode*>(node.get());
            int status = 0;
            for (const auto& item_word : fn->items) {
                std::string val = sh.expand_word(item_word);
                sh.set_local_var(fn->var_name, val);
                status = execute_node(sh, fn->body);
                if (sh.should_exit || sh.returning) break;
            }
            sh.last_status = status;
            return status;
        }

        case NodeKind::FunctionDef: {
            const auto* fdef = static_cast<const FunctionDefNode*>(node.get());
            sh.functions[fdef->name] = fdef->body;
            sh.last_status = 0;
            return 0;
        }
    }
    return 0;
}

int Shell::eval(const std::string& input) {
    reap_background_jobs();
    ParseResult parsed = parse_script(input);
    if (!parsed.ok()) {
        std::cerr << "achsh: syntax error: " << parsed.error << "\n";
        last_status = 2;
        return 2;
    }
    if (!parsed.root) {
        return last_status;
    }
    return execute_node(*this, parsed.root);
}

int Shell::run_file(const std::string& path, const std::vector<std::string>& args) {
    std::ifstream ifs(path);
    if (!ifs) {
        std::cerr << "achsh: cannot open script '" << path << "': " << std::strerror(errno) << "\n";
        last_status = 127;
        return 127;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();

    std::string prev_name = script_name;
    auto prev_args = positional_args;
    script_name = path;
    positional_args = args;

    int status = eval(oss.str());

    script_name = prev_name;
    positional_args = std::move(prev_args);
    return should_exit ? exit_code : status;
}

} // namespace achsh
