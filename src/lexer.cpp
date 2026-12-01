#include "lexer.hpp"

#include <cctype>

namespace kilnsh {
namespace {

bool is_operator_char(char c) {
    return c == '|' || c == '&' || c == ';' || c == '<' || c == '>' || c == '(' || c == ')';
}

bool is_hspace(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

// Consumes a $(...) or $((...)) or ${...} starting at `i` (where input[i] == '$').
// Appends raw characters to `out`, advancing `i` and `line`.
bool consume_dollar_group(const std::string& input, std::size_t& i, int& line,
                          std::string& out, std::string& error) {
    const std::size_t n = input.size();
    if (i + 1 >= n) {
        out.push_back(input[i++]);
        return true;
    }

    char next = input[i + 1];

    // Arithmetic expansion $(( ... ))
    if (next == '(' && i + 2 < n && input[i + 2] == '(') {
        out.append("$((");
        i += 3;
        int depth = 2;
        while (i < n && depth > 0) {
            char c = input[i];
            if (c == '\n') ++line;
            if (c == '(') {
                ++depth;
                out.push_back(c);
                ++i;
            } else if (c == ')') {
                --depth;
                out.push_back(c);
                ++i;
            } else {
                out.push_back(c);
                ++i;
            }
        }
        if (depth != 0) {
            error = "unterminated arithmetic expansion $(( ... ))";
            return false;
        }
        return true;
    }

    // Command substitution $( ... )
    if (next == '(') {
        out.append("$(");
        i += 2;
        int depth = 1;
        bool in_single = false;
        bool in_double = false;
        while (i < n && depth > 0) {
            char c = input[i];
            if (c == '\n') ++line;
            if (in_single) {
                if (c == '\'') in_single = false;
                out.push_back(c);
                ++i;
            } else if (in_double) {
                if (c == '\\' && i + 1 < n) {
                    out.push_back(c);
                    out.push_back(input[i + 1]);
                    if (input[i + 1] == '\n') ++line;
                    i += 2;
                } else {
                    if (c == '"') in_double = false;
                    out.push_back(c);
                    ++i;
                }
            } else {
                if (c == '\\' && i + 1 < n) {
                    out.push_back(c);
                    out.push_back(input[i + 1]);
                    if (input[i + 1] == '\n') ++line;
                    i += 2;
                } else if (c == '\'') {
                    in_single = true;
                    out.push_back(c);
                    ++i;
                } else if (c == '"') {
                    in_double = true;
                    out.push_back(c);
                    ++i;
                } else if (c == '(') {
                    ++depth;
                    out.push_back(c);
                    ++i;
                } else if (c == ')') {
                    --depth;
                    out.push_back(c);
                    ++i;
                } else {
                    out.push_back(c);
                    ++i;
                }
            }
        }
        if (depth != 0) {
            error = "unterminated command substitution $( ... )";
            return false;
        }
        return true;
    }

    // Braced parameter expansion ${ ... }
    if (next == '{') {
        out.append("${");
        i += 2;
        int depth = 1;
        while (i < n && depth > 0) {
            char c = input[i];
            if (c == '\n') ++line;
            if (c == '\\' && i + 1 < n) {
                out.push_back(c);
                out.push_back(input[i + 1]);
                if (input[i + 1] == '\n') ++line;
                i += 2;
            } else if (c == '{') {
                ++depth;
                out.push_back(c);
                ++i;
            } else if (c == '}') {
                --depth;
                out.push_back(c);
                ++i;
            } else {
                out.push_back(c);
                ++i;
            }
        }
        if (depth != 0) {
            error = "unterminated parameter expansion ${ ... }";
            return false;
        }
        return true;
    }

    out.push_back(input[i++]);
    return true;
}

} // namespace

LexResult tokenize(const std::string& input) {
    LexResult result;
    const std::size_t n = input.size();
    std::size_t i = 0;
    int line = 1;

    while (i < n) {
        // Skip horizontal whitespace
        while (i < n && is_hspace(input[i])) {
            ++i;
        }
        if (i >= n) break;

        char c = input[i];

        // Comments: '#' at start of a token
        if (c == '#') {
            while (i < n && input[i] != '\n') {
                ++i;
            }
            continue;
        }

        // Newline
        if (c == '\n') {
            Token tok;
            tok.type = TokenType::Newline;
            tok.line = line;
            result.tokens.push_back(std::move(tok));
            ++line;
            ++i;
            continue;
        }

        // Stderr redirection: 2> or 2>>
        if (c == '2' && i + 1 < n && input[i + 1] == '>') {
            Token tok;
            tok.line = line;
            if (i + 2 < n && input[i + 2] == '>') {
                tok.type = TokenType::RedirErrAppend;
                i += 3;
            } else {
                tok.type = TokenType::RedirErr;
                i += 2;
            }
            result.tokens.push_back(std::move(tok));
            continue;
        }

        // Operators
        if (is_operator_char(c)) {
            Token tok;
            tok.line = line;
            if (c == '|') {
                if (i + 1 < n && input[i + 1] == '|') {
                    tok.type = TokenType::OrIf;
                    i += 2;
                } else {
                    tok.type = TokenType::Pipe;
                    ++i;
                }
            } else if (c == '&') {
                if (i + 1 < n && input[i + 1] == '&') {
                    tok.type = TokenType::AndIf;
                    i += 2;
                } else {
                    tok.type = TokenType::Amp;
                    ++i;
                }
            } else if (c == ';') {
                tok.type = TokenType::Semi;
                ++i;
            } else if (c == '<') {
                tok.type = TokenType::RedirIn;
                ++i;
            } else if (c == '>') {
                if (i + 1 < n && input[i + 1] == '>') {
                    tok.type = TokenType::RedirAppend;
                    i += 2;
                } else {
                    tok.type = TokenType::RedirOut;
                    ++i;
                }
            } else if (c == '(') {
                tok.type = TokenType::LParen;
                ++i;
            } else if (c == ')') {
                tok.type = TokenType::RParen;
                ++i;
            }
            result.tokens.push_back(std::move(tok));
            continue;
        }

        // Word token
        Token tok;
        tok.type = TokenType::Word;
        tok.line = line;

        auto push_part = [&](const std::string& txt, bool expandable, bool quoted) {
            if (!tok.word.parts.empty() &&
                tok.word.parts.back().expandable == expandable &&
                tok.word.parts.back().quoted == quoted) {
                tok.word.parts.back().text += txt;
            } else {
                tok.word.parts.push_back(WordPart{txt, expandable, quoted});
            }
        };

        while (i < n) {
            char ch = input[i];
            if (is_hspace(ch) || ch == '\n' || is_operator_char(ch)) {
                break;
            }

            if (ch == '\'') {
                // Single-quoted literal segment
                ++i;
                std::string seg;
                bool closed = false;
                while (i < n) {
                    if (input[i] == '\'') {
                        closed = true;
                        ++i;
                        break;
                    }
                    if (input[i] == '\n') ++line;
                    seg.push_back(input[i++]);
                }
                if (!closed) {
                    result.error = "unterminated single quote on line " + std::to_string(tok.line);
                    return result;
                }
                push_part(seg, false, true);
            } else if (ch == '"') {
                // Double-quoted expandable segment
                ++i;
                std::string seg;
                bool closed = false;
                bool pushed_any = false;
                while (i < n) {
                    char dc = input[i];
                    if (dc == '"') {
                        closed = true;
                        ++i;
                        break;
                    }
                    if (dc == '\\' && i + 1 < n) {
                        char nc = input[i + 1];
                        if (nc == '\n') {
                            ++line;
                            i += 2;
                            continue;
                        }
                        if (nc == '"' || nc == '\\' || nc == '$' || nc == '`') {
                            if (!seg.empty()) {
                                push_part(seg, true, true);
                                seg.clear();
                                pushed_any = true;
                            }
                            push_part(std::string(1, nc), false, true);
                            pushed_any = true;
                            i += 2;
                            continue;
                        }
                    }
                    if (dc == '$') {
                        if (!consume_dollar_group(input, i, line, seg, result.error)) {
                            return result;
                        }
                        continue;
                    }
                    if (dc == '\n') ++line;
                    seg.push_back(input[i++]);
                }
                if (!closed) {
                    result.error = "unterminated double quote on line " + std::to_string(tok.line);
                    return result;
                }
                if (!seg.empty() || !pushed_any) {
                    push_part(seg, true, true);
                }
            } else if (ch == '\\') {
                if (i + 1 < n) {
                    char nc = input[i + 1];
                    if (nc == '\n') {
                        // Line continuation
                        ++line;
                        i += 2;
                        continue;
                    }
                    push_part(std::string(1, nc), false, true);
                    i += 2;
                } else {
                    push_part("\\", false, true);
                    ++i;
                }
            } else if (ch == '$') {
                std::string seg;
                if (!consume_dollar_group(input, i, line, seg, result.error)) {
                    return result;
                }
                push_part(seg, true, false);
            } else {
                std::string seg(1, ch);
                ++i;
                push_part(seg, true, false);
            }
        }

        if (!tok.word.parts.empty()) {
            result.tokens.push_back(std::move(tok));
        }
    }

    Token eof;
    eof.type = TokenType::Eof;
    eof.line = line;
    result.tokens.push_back(std::move(eof));
    return result;
}

} // namespace kilnsh
