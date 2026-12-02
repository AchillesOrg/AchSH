#include "line_editor.hpp"
#include "builtins.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace achsh {

namespace {

std::string history_file_path() {
    const char* home = std::getenv("HOME");
    if (!home || !*home) return "";
    return std::string(home) + "/.achsh_history";
}

const std::vector<std::string>& builtin_names() {
    static const std::vector<std::string> kBuiltins = {
        "ls-data", "files", "env-data", "from-csv", "to-csv",
        "from-json", "to-json", "where", "select", "sort-by",
        "first", "last", "count",
        "cd", "pwd", "echo", "export", "unset", "env",
        "alias", "unalias", "history", "type", "which",
        "test", "read", "return", "help", "version",
        "true", "false", "exit"
    };
    return kBuiltins;
}

bool is_keyword(const std::string& w) {
    static const std::unordered_set<std::string> kKeywords = {
        "if", "then", "elif", "else", "fi",
        "for", "in", "do", "done", "function"
    };
    return kKeywords.count(w) > 0;
}

bool is_valid_command(const Shell& sh,
                      const std::string& cmd,
                      std::unordered_map<std::string, bool>& cache) {
    if (cmd.empty()) return false;
    if (is_keyword(cmd) || is_builtin(cmd)) return true;
    for (const auto& b : builtin_names()) {
        if (b == cmd) return true;
    }
    if (sh.aliases.count(cmd) || sh.functions.count(cmd)) return true;
    auto it = cache.find(cmd);
    if (it != cache.end()) return it->second;
    bool ok = !find_in_path(cmd).empty();
    cache[cmd] = ok;
    return ok;
}

// Highlight input line with Fish-style ANSI colors
std::string highlight_line(const Shell& sh,
                           const std::string& line,
                           std::unordered_map<std::string, bool>& cmd_cache) {
    std::string out;
    out.reserve(line.size() + 64);

    bool expect_cmd = true;
    std::size_t i = 0;
    const std::size_t n = line.size();

    while (i < n) {
        char c = line[i];

        // Whitespace
        if (c == ' ' || c == '\t') {
            out.push_back(c);
            ++i;
            continue;
        }

        // Comment
        if (c == '#') {
            out += "\x1b[90m";
            out.append(line, i, n - i);
            out += "\x1b[0m";
            break;
        }

        // Quotes
        if (c == '\'' || c == '"') {
            char q = c;
            std::size_t start = i++;
            while (i < n) {
                if (q == '"' && line[i] == '\\' && i + 1 < n) {
                    i += 2;
                    continue;
                }
                if (line[i] == q) {
                    ++i;
                    break;
                }
                ++i;
            }
            out += "\x1b[33m";
            out.append(line, start, i - start);
            out += "\x1b[0m";
            expect_cmd = false;
            continue;
        }

        // Operators
        if (c == '|' || c == '&' || c == ';' || c == '<' || c == '>') {
            std::size_t start = i++;
            if (i < n && ((c == '|' && line[i] == '|') ||
                          (c == '&' && line[i] == '&') ||
                          (c == '>' && line[i] == '>'))) {
                ++i;
            }
            out += "\x1b[36m";
            out.append(line, start, i - start);
            out += "\x1b[0m";
            if (c == '|' || c == ';' || (c == '&' && i - start == 2)) {
                expect_cmd = true;
            }
            continue;
        }

        // Word token
        std::size_t start = i;
        while (i < n && line[i] != ' ' && line[i] != '\t' &&
               line[i] != '|' && line[i] != '&' && line[i] != ';' &&
               line[i] != '<' && line[i] != '>' && line[i] != '\'' &&
               line[i] != '"' && line[i] != '#') {
            ++i;
        }
        std::string word = line.substr(start, i - start);

        if (expect_cmd) {
            // Check for VAR=val assignment before command
            if (word.find('=') != std::string::npos && word[0] != '=' && word[0] != '-') {
                out += "\x1b[34m" + word + "\x1b[0m";
            } else if (is_valid_command(sh, word, cmd_cache)) {
                out += "\x1b[32m" + word + "\x1b[0m";
                expect_cmd = false;
            } else {
                out += "\x1b[31m" + word + "\x1b[0m";
                expect_cmd = false;
            }
        } else if (!word.empty() && word[0] == '-') {
            out += "\x1b[35m" + word + "\x1b[0m";
        } else if (!word.empty() && word[0] == '$') {
            out += "\x1b[36m" + word + "\x1b[0m";
        } else {
            out += word;
        }
    }
    return out;
}

// Compute Fish-style grey ghost-text autosuggestion suffix for current line
std::string find_autosuggestion(const Shell& sh, const std::string& line) {
    if (line.empty()) return "";

    // 1. Most recent history entry starting with `line`
    for (auto it = sh.history.rbegin(); it != sh.history.rend(); ++it) {
        if (it->size() > line.size() &&
            it->compare(0, line.size(), line) == 0 &&
            it->find('\n') == std::string::npos) {
            return it->substr(line.size());
        }
    }

    // 2. If single word (no space yet), suggest matching AchSH builtin
    if (line.find(' ') == std::string::npos) {
        for (const auto& b : builtin_names()) {
            if (b.size() > line.size() && b.compare(0, line.size(), line) == 0) {
                return b.substr(line.size());
            }
        }
    }

    return "";
}

std::vector<std::string> collect_path_matches(const std::string& prefix) {
    std::vector<std::string> results;
    std::string dir_part;
    std::string base_part = prefix;
    std::size_t slash = prefix.find_last_of('/');
    if (slash != std::string::npos) {
        dir_part = prefix.substr(0, slash + 1);
        base_part = prefix.substr(slash + 1);
    }

    std::string open_dir = dir_part.empty() ? "." : dir_part;
    if (!open_dir.empty() && open_dir[0] == '~') {
        const char* home = std::getenv("HOME");
        if (home) open_dir = std::string(home) + open_dir.substr(1);
    }

    DIR* d = opendir(open_dir.c_str());
    if (!d) return results;

    while (struct dirent* ent = readdir(d)) {
        std::string name(ent->d_name);
        if (name == "." || name == "..") continue;
        if (base_part.empty() && !name.empty() && name[0] == '.') continue;
        if (name.size() < base_part.size() || name.compare(0, base_part.size(), base_part) != 0) {
            continue;
        }
        std::string candidate = dir_part + name;
        std::string full_check = open_dir;
        if (!full_check.empty() && full_check.back() != '/') full_check.push_back('/');
        full_check += name;
        struct stat st {};
        if (stat(full_check.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            candidate.push_back('/');
        }
        results.push_back(candidate);
    }
    closedir(d);
    std::sort(results.begin(), results.end());
    return results;
}

std::vector<std::string> collect_cmd_matches(const Shell& sh, const std::string& prefix) {
    std::unordered_set<std::string> seen;
    std::vector<std::string> results;

    auto add = [&](const std::string& s) {
        if (s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0) {
            if (seen.insert(s).second) results.push_back(s);
        }
    };

    for (const auto& b : builtin_names()) add(b);
    for (const auto& kv : sh.aliases) add(kv.first);
    for (const auto& kv : sh.functions) add(kv.first);

    const char* path_env = std::getenv("PATH");
    if (path_env && !prefix.empty()) {
        std::stringstream ss(path_env);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            if (dir.empty()) continue;
            DIR* d = opendir(dir.c_str());
            if (!d) continue;
            while (struct dirent* ent = readdir(d)) {
                std::string name(ent->d_name);
                if (name.size() >= prefix.size() && name.compare(0, prefix.size(), prefix) == 0) {
                    if (seen.insert(name).second) results.push_back(name);
                }
            }
            closedir(d);
        }
    }

    std::sort(results.begin(), results.end());
    return results;
}

std::string common_prefix(const std::vector<std::string>& items) {
    if (items.empty()) return "";
    std::string p = items[0];
    for (std::size_t i = 1; i < items.size(); ++i) {
        std::size_t j = 0;
        while (j < p.size() && j < items[i].size() && p[j] == items[i][j]) ++j;
        p.resize(j);
    }
    return p;
}

struct RawTermGuard {
    termios orig {};
    bool active = false;

    RawTermGuard() {
        if (tcgetattr(STDIN_FILENO, &orig) == 0) {
            termios raw = orig;
            raw.c_iflag &= ~static_cast<tcflag_t>(IXON | ICRNL);
            raw.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON | IEXTEN | ISIG);
            raw.c_cc[VMIN] = 1;
            raw.c_cc[VTIME] = 0;
            if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
                active = true;
            }
        }
    }
    ~RawTermGuard() {
        if (active) {
            tcsetattr(STDIN_FILENO, TCSANOW, &orig);
        }
    }
};

void write_str(const std::string& s) {
    if (!s.empty()) {
        ssize_t ignored = write(STDOUT_FILENO, s.data(), s.size());
        (void)ignored;
    }
}

void redraw(const Shell& sh,
            const std::string& prompt,
            std::size_t prompt_len,
            const std::string& line,
            std::size_t cursor,
            const std::string& suggestion,
            std::unordered_map<std::string, bool>& cmd_cache) {
    std::string buf;
    buf += "\r\x1b[2K";
    buf += prompt;
    buf += highlight_line(sh, line, cmd_cache);
    if (!suggestion.empty() && cursor == line.size()) {
        buf += "\x1b[90m" + suggestion + "\x1b[0m";
    }
    // Move cursor to exact column (1-based)
    std::size_t target_col = prompt_len + cursor + 1;
    buf += "\r\x1b[" + std::to_string(target_col) + "G";
    write_str(buf);
}

} // namespace

void load_history_file(Shell& sh) {
    std::string path = history_file_path();
    if (path.empty()) return;
    std::ifstream ifs(path);
    if (!ifs) return;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty()) {
            sh.history.push_back(line);
        }
    }
}

void append_history_file(const std::string& line) {
    if (line.empty() || line.find('\n') != std::string::npos) return;
    std::string path = history_file_path();
    if (path.empty()) return;
    std::ofstream ofs(path, std::ios::app);
    if (ofs) {
        ofs << line << "\n";
    }
}

ReadStatus read_interactive_line(Shell& sh,
                                 const std::string& display_prompt,
                                 std::size_t prompt_visible_len,
                                 std::string& out_line) {
    RawTermGuard guard;
    if (!guard.active) {
        write_str(display_prompt);
        if (!std::getline(std::cin, out_line)) return ReadStatus::Eof;
        return ReadStatus::Ok;
    }

    std::string line;
    std::size_t cursor = 0;
    std::unordered_map<std::string, bool> cmd_cache;

    // History navigation state
    int hist_idx = static_cast<int>(sh.history.size());
    std::string saved_prefix;

    auto render = [&]() {
        std::string sug = (cursor == line.size()) ? find_autosuggestion(sh, line) : "";
        redraw(sh, display_prompt, prompt_visible_len, line, cursor, sug, cmd_cache);
    };

    render();

    while (true) {
        char c = 0;
        ssize_t nread = read(STDIN_FILENO, &c, 1);
        if (nread <= 0) {
            write_str("\r\n");
            return ReadStatus::Eof;
        }

        // Enter
        if (c == '\r' || c == '\n') {
            // Redraw without ghost suggestion before newline
            redraw(sh, display_prompt, prompt_visible_len, line, line.size(), "", cmd_cache);
            write_str("\r\n");
            out_line = line;
            return ReadStatus::Ok;
        }

        // Ctrl+C
        if (c == 3) {
            write_str("^C\r\n");
            out_line.clear();
            return ReadStatus::Interrupted;
        }

        // Ctrl+D (EOF if line is empty, else delete char under cursor)
        if (c == 4) {
            if (line.empty()) {
                write_str("\r\n");
                return ReadStatus::Eof;
            }
            if (cursor < line.size()) {
                line.erase(cursor, 1);
                render();
            }
            continue;
        }

        // Ctrl+A (Home)
        if (c == 1) {
            cursor = 0;
            render();
            continue;
        }

        // Ctrl+E (End / accept autosuggestion)
        if (c == 5) {
            if (cursor == line.size()) {
                std::string sug = find_autosuggestion(sh, line);
                if (!sug.empty()) {
                    line += sug;
                }
            }
            cursor = line.size();
            render();
            continue;
        }

        // Ctrl+L (Clear screen)
        if (c == 12) {
            write_str("\x1b[2J\x1b[H");
            render();
            continue;
        }

        // Ctrl+U (Kill to start of line)
        if (c == 21) {
            line.erase(0, cursor);
            cursor = 0;
            hist_idx = static_cast<int>(sh.history.size());
            render();
            continue;
        }

        // Ctrl+K (Kill to end of line)
        if (c == 11) {
            line.erase(cursor);
            hist_idx = static_cast<int>(sh.history.size());
            render();
            continue;
        }

        // Ctrl+W (Delete previous word)
        if (c == 23) {
            if (cursor > 0) {
                std::size_t p = cursor;
                while (p > 0 && line[p - 1] == ' ') --p;
                while (p > 0 && line[p - 1] != ' ') --p;
                line.erase(p, cursor - p);
                cursor = p;
                hist_idx = static_cast<int>(sh.history.size());
                render();
            }
            continue;
        }

        // Backspace (127 or 8)
        if (c == 127 || c == 8) {
            if (cursor > 0) {
                line.erase(cursor - 1, 1);
                --cursor;
                hist_idx = static_cast<int>(sh.history.size());
                render();
            }
            continue;
        }

        // Tab completion
        if (c == '\t') {
            std::size_t word_start = cursor;
            while (word_start > 0 && line[word_start - 1] != ' ' &&
                   line[word_start - 1] != '\t' && line[word_start - 1] != '|') {
                --word_start;
            }
            std::string prefix = line.substr(word_start, cursor - word_start);

            // Determine if we are completing a command or a file path
            bool is_cmd_pos = true;
            for (std::size_t k = 0; k < word_start; ++k) {
                if (line[k] != ' ' && line[k] != '\t') {
                    is_cmd_pos = false;
                    break;
                }
            }
            // Also command position right after a pipe '|'
            if (!is_cmd_pos && word_start > 0) {
                std::size_t p = word_start;
                while (p > 0 && (line[p - 1] == ' ' || line[p - 1] == '\t')) --p;
                if (p > 0 && (line[p - 1] == '|' || line[p - 1] == ';')) {
                    is_cmd_pos = true;
                }
            }

            std::vector<std::string> matches =
                (is_cmd_pos && prefix.find('/') == std::string::npos)
                    ? collect_cmd_matches(sh, prefix)
                    : collect_path_matches(prefix);

            if (matches.size() == 1) {
                std::string rep = matches[0];
                if (!rep.empty() && rep.back() != '/') rep.push_back(' ');
                line.replace(word_start, cursor - word_start, rep);
                cursor = word_start + rep.size();
                render();
            } else if (matches.size() > 1) {
                std::string cp = common_prefix(matches);
                if (cp.size() > prefix.size()) {
                    line.replace(word_start, cursor - word_start, cp);
                    cursor = word_start + cp.size();
                    render();
                } else {
                    write_str("\r\n");
                    std::size_t shown = 0;
                    for (const auto& m : matches) {
                        write_str(m + "  ");
                        if (++shown >= 24) {
                            write_str("...");
                            break;
                        }
                    }
                    write_str("\r\n");
                    render();
                }
            }
            continue;
        }

        // Escape sequences (arrow keys, Home/End, Delete)
        if (c == 27) {
            char seq[3] = {0, 0, 0};
            if (read(STDIN_FILENO, &seq[0], 1) <= 0) continue;
            if (seq[0] == '[') {
                if (read(STDIN_FILENO, &seq[1], 1) <= 0) continue;
                if (seq[1] == 'A') { // Up arrow (prefix-filtered history)
                    if (hist_idx == static_cast<int>(sh.history.size())) {
                        saved_prefix = line;
                    }
                    int j = hist_idx - 1;
                    while (j >= 0) {
                        if (saved_prefix.empty() ||
                            sh.history[static_cast<std::size_t>(j)].compare(
                                0, saved_prefix.size(), saved_prefix) == 0) {
                            hist_idx = j;
                            line = sh.history[static_cast<std::size_t>(j)];
                            cursor = line.size();
                            break;
                        }
                        --j;
                    }
                    render();
                } else if (seq[1] == 'B') { // Down arrow
                    if (hist_idx < static_cast<int>(sh.history.size())) {
                        int j = hist_idx + 1;
                        bool found = false;
                        while (j < static_cast<int>(sh.history.size())) {
                            if (saved_prefix.empty() ||
                                sh.history[static_cast<std::size_t>(j)].compare(
                                    0, saved_prefix.size(), saved_prefix) == 0) {
                                hist_idx = j;
                                line = sh.history[static_cast<std::size_t>(j)];
                                cursor = line.size();
                                found = true;
                                break;
                            }
                            ++j;
                        }
                        if (!found) {
                            hist_idx = static_cast<int>(sh.history.size());
                            line = saved_prefix;
                            cursor = line.size();
                        }
                        render();
                    }
                } else if (seq[1] == 'C') { // Right arrow (move right or accept autosuggestion!)
                    if (cursor < line.size()) {
                        ++cursor;
                    } else {
                        std::string sug = find_autosuggestion(sh, line);
                        if (!sug.empty()) {
                            line += sug;
                            cursor = line.size();
                        }
                    }
                    render();
                } else if (seq[1] == 'D') { // Left arrow
                    if (cursor > 0) --cursor;
                    render();
                } else if (seq[1] == 'H') { // Home
                    cursor = 0;
                    render();
                } else if (seq[1] == 'F') { // End
                    cursor = line.size();
                    render();
                } else if (seq[1] == '3') { // Delete key (ESC [ 3 ~)
                    if (read(STDIN_FILENO, &seq[2], 1) > 0 && seq[2] == '~') {
                        if (cursor < line.size()) {
                            line.erase(cursor, 1);
                            render();
                        }
                    }
                }
            }
            continue;
        }

        // Printable ASCII character
        if (static_cast<unsigned char>(c) >= 32 && static_cast<unsigned char>(c) < 127) {
            line.insert(cursor, 1, c);
            ++cursor;
            hist_idx = static_cast<int>(sh.history.size());
            render();
        }
    }
}

} // namespace achsh
