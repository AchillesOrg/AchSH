#include "parser.hpp"
#include "lexer.hpp"

#include <algorithm>
#include <cctype>

namespace achsh {
namespace {

bool is_valid_ident(const std::string& s) {
    if (s.empty()) return false;
    if (!(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) return false;
    for (std::size_t i = 1; i < s.size(); ++i) {
        if (!(std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '_')) return false;
    }
    return true;
}

bool is_redir_token(TokenType t) {
    return t == TokenType::RedirIn ||
           t == TokenType::RedirOut ||
           t == TokenType::RedirAppend ||
           t == TokenType::RedirErr ||
           t == TokenType::RedirErrAppend;
}

RedirKind token_to_redir(TokenType t) {
    switch (t) {
        case TokenType::RedirIn: return RedirKind::In;
        case TokenType::RedirOut: return RedirKind::Out;
        case TokenType::RedirAppend: return RedirKind::Append;
        case TokenType::RedirErr: return RedirKind::ErrOut;
        case TokenType::RedirErrAppend: return RedirKind::ErrAppend;
        default: return RedirKind::Out;
    }
}

class Parser {
public:
    explicit Parser(const std::vector<Token>& toks) : tokens_(toks) {}

    ParseResult parse_program() {
        ParseResult res;
        auto node = parse_list({});
        if (!error_.empty()) {
            res.error = error_;
            return res;
        }
        skip_separators();
        if (peek().type != TokenType::Eof) {
            res.error = "unexpected token '" + peek().text() + "' on line " + std::to_string(peek().line);
            return res;
        }
        res.root = node;
        return res;
    }

private:
    const std::vector<Token>& tokens_;
    std::size_t pos_ = 0;
    std::string error_;

    const Token& peek(std::size_t offset = 0) const {
        if (pos_ + offset >= tokens_.size()) return tokens_.back();
        return tokens_[pos_ + offset];
    }

    const Token& advance() {
        const Token& t = peek();
        if (pos_ + 1 < tokens_.size()) ++pos_;
        return t;
    }

    bool match(TokenType t) {
        if (peek().type == t) {
            advance();
            return true;
        }
        return false;
    }

    bool peek_keyword(const std::string& kw) const {
        return peek().type == TokenType::Word && peek().word.equals_keyword(kw);
    }

    bool is_stop_keyword(const std::vector<std::string>& stops) const {
        if (peek().type != TokenType::Word) return false;
        for (const auto& s : stops) {
            if (peek().word.equals_keyword(s)) return true;
        }
        return false;
    }

    void skip_newlines() {
        while (peek().type == TokenType::Newline) {
            advance();
        }
    }

    void skip_separators() {
        while (peek().type == TokenType::Newline || peek().type == TokenType::Semi) {
            advance();
        }
    }

    void fail(const std::string& msg) {
        if (error_.empty()) {
            error_ = msg;
        }
    }

    NodePtr parse_list(const std::vector<std::string>& stop_keywords) {
        int start_line = peek().line;
        auto seq = std::make_shared<SequenceNode>(start_line);

        while (error_.empty()) {
            skip_separators();
            if (peek().type == TokenType::Eof || is_stop_keyword(stop_keywords)) {
                break;
            }

            NodePtr stmt = parse_and_or();
            if (!error_.empty()) return nullptr;
            if (!stmt) break;

            // Check for background operator '&'
            if (match(TokenType::Amp)) {
                if (stmt->kind == NodeKind::Pipeline) {
                    static_cast<PipelineNode*>(stmt.get())->pipeline.background = true;
                } else {
                    fail("background '&' is only supported after a command or pipeline on line " +
                         std::to_string(peek().line));
                    return nullptr;
                }
            }

            seq->statements.push_back(std::move(stmt));

            // Expect separator, EOF, or stop keyword
            if (peek().type == TokenType::Semi || peek().type == TokenType::Newline) {
                skip_separators();
            } else if (peek().type == TokenType::Eof || is_stop_keyword(stop_keywords)) {
                break;
            } else {
                // Could be consecutive statements if previous ended with '&'
                if (pos_ > 0 && tokens_[pos_ - 1].type == TokenType::Amp) {
                    continue;
                }
                fail("unexpected token '" + peek().text() + "' on line " + std::to_string(peek().line));
                return nullptr;
            }
        }

        if (seq->statements.size() == 1) {
            return seq->statements[0];
        }
        return seq;
    }

    NodePtr parse_and_or() {
        NodePtr left = parse_command();
        if (!error_.empty() || !left) return nullptr;

        while (error_.empty() &&
               (peek().type == TokenType::AndIf || peek().type == TokenType::OrIf)) {
            Token op_tok = advance();
            LogicOp op = (op_tok.type == TokenType::AndIf) ? LogicOp::And : LogicOp::Or;
            skip_newlines();
            NodePtr right = parse_command();
            if (!error_.empty()) return nullptr;
            if (!right) {
                fail("expected command after '" + op_tok.text() + "' on line " +
                     std::to_string(op_tok.line));
                return nullptr;
            }
            left = std::make_shared<AndOrNode>(std::move(left), op, std::move(right), op_tok.line);
        }
        return left;
    }

    NodePtr parse_command() {
        if (peek_keyword("if")) {
            return parse_if();
        }
        if (peek_keyword("for")) {
            return parse_for();
        }
        if (peek_keyword("function")) {
            return parse_function_keyword();
        }
        // Check for POSIX function definition: name () { ... }
        if (peek().type == TokenType::Word && peek().word.is_plain() &&
            peek(1).type == TokenType::LParen && peek(2).type == TokenType::RParen) {
            return parse_function_posix();
        }
        return parse_pipeline();
    }

    NodePtr parse_if() {
        Token if_tok = advance(); // consume 'if'
        auto node = std::make_shared<IfNode>(if_tok.line);

        // Parse initial condition + then body
        NodePtr cond = parse_list({"then"});
        if (!error_.empty()) return nullptr;
        if (!peek_keyword("then")) {
            fail("expected 'then' after 'if' condition on line " + std::to_string(peek().line));
            return nullptr;
        }
        advance(); // consume 'then'

        NodePtr body = parse_list({"elif", "else", "fi"});
        if (!error_.empty()) return nullptr;
        node->branches.emplace_back(std::move(cond), std::move(body));

        // Optional elif branches
        while (peek_keyword("elif")) {
            advance(); // consume 'elif'
            NodePtr elif_cond = parse_list({"then"});
            if (!error_.empty()) return nullptr;
            if (!peek_keyword("then")) {
                fail("expected 'then' after 'elif' condition on line " + std::to_string(peek().line));
                return nullptr;
            }
            advance(); // consume 'then'
            NodePtr elif_body = parse_list({"elif", "else", "fi"});
            if (!error_.empty()) return nullptr;
            node->branches.emplace_back(std::move(elif_cond), std::move(elif_body));
        }

        // Optional else branch
        if (peek_keyword("else")) {
            advance(); // consume 'else'
            node->else_body = parse_list({"fi"});
            if (!error_.empty()) return nullptr;
        }

        if (!peek_keyword("fi")) {
            fail("expected 'fi' to close 'if' from line " + std::to_string(if_tok.line));
            return nullptr;
        }
        advance(); // consume 'fi'
        return node;
    }

    NodePtr parse_for() {
        Token for_tok = advance(); // consume 'for'
        auto node = std::make_shared<ForNode>(for_tok.line);

        if (peek().type != TokenType::Word || !peek().word.is_plain() ||
            !is_valid_ident(peek().word.raw_text())) {
            fail("expected variable name after 'for' on line " + std::to_string(peek().line));
            return nullptr;
        }
        node->var_name = advance().word.raw_text();

        skip_newlines();
        if (peek_keyword("in")) {
            advance(); // consume 'in'
            while (peek().type == TokenType::Word) {
                if (peek().word.equals_keyword("do")) break;
                node->items.push_back(advance().word);
            }
        }

        skip_separators();
        if (!peek_keyword("do")) {
            fail("expected 'do' in 'for' loop on line " + std::to_string(peek().line));
            return nullptr;
        }
        advance(); // consume 'do'

        node->body = parse_list({"done"});
        if (!error_.empty()) return nullptr;

        if (!peek_keyword("done")) {
            fail("expected 'done' to close 'for' loop from line " + std::to_string(for_tok.line));
            return nullptr;
        }
        advance(); // consume 'done'
        return node;
    }

    NodePtr parse_function_body(const std::string& name, int start_line) {
        skip_newlines();
        if (!peek_keyword("{")) {
            fail("expected '{' to start function '" + name + "' body on line " +
                 std::to_string(peek().line));
            return nullptr;
        }
        advance(); // consume '{'
        NodePtr body = parse_list({"}"});
        if (!error_.empty()) return nullptr;
        if (!peek_keyword("}")) {
            fail("expected '}' to close function '" + name + "' from line " +
                 std::to_string(start_line));
            return nullptr;
        }
        advance(); // consume '}'
        return std::make_shared<FunctionDefNode>(name, std::move(body), start_line);
    }

    NodePtr parse_function_posix() {
        Token name_tok = advance();
        std::string name = name_tok.word.raw_text();
        if (!is_valid_ident(name)) {
            fail("invalid function name '" + name + "' on line " + std::to_string(name_tok.line));
            return nullptr;
        }
        advance(); // '('
        advance(); // ')'
        return parse_function_body(name, name_tok.line);
    }

    NodePtr parse_function_keyword() {
        Token fn_tok = advance(); // consume 'function'
        if (peek().type != TokenType::Word || !peek().word.is_plain() ||
            !is_valid_ident(peek().word.raw_text())) {
            fail("expected function name after 'function' on line " + std::to_string(peek().line));
            return nullptr;
        }
        std::string name = advance().word.raw_text();
        if (peek().type == TokenType::LParen && peek(1).type == TokenType::RParen) {
            advance();
            advance();
        }
        return parse_function_body(name, fn_tok.line);
    }

    NodePtr parse_pipeline() {
        int start_line = peek().line;
        Pipeline pipe;
        pipe.line = start_line;

        SimpleCommand first = parse_simple_command();
        if (!error_.empty()) return nullptr;
        if (first.args.empty() && first.redirs.empty()) {
            fail("unexpected token '" + peek().text() + "' on line " + std::to_string(peek().line));
            return nullptr;
        }
        pipe.commands.push_back(std::move(first));

        while (match(TokenType::Pipe)) {
            skip_newlines();
            SimpleCommand next = parse_simple_command();
            if (!error_.empty()) return nullptr;
            if (next.args.empty() && next.redirs.empty()) {
                fail("expected command after '|' on line " + std::to_string(peek().line));
                return nullptr;
            }
            pipe.commands.push_back(std::move(next));
        }

        return std::make_shared<PipelineNode>(std::move(pipe));
    }

    SimpleCommand parse_simple_command() {
        SimpleCommand cmd;
        cmd.line = peek().line;

        while (error_.empty()) {
            // Allow unquoted comparison operators (>, >=, <, <=) in `where <field> <op> <value>`
            if (cmd.args.size() == 2 && cmd.args[0].equals_keyword("where") &&
                (peek().type == TokenType::RedirOut || peek().type == TokenType::RedirIn)) {
                TokenType op_type = advance().type;
                std::string op_str = (op_type == TokenType::RedirOut) ? ">" : "<";
                if (peek().type == TokenType::Word && peek().word.is_plain() &&
                    peek().word.raw_text() == "=") {
                    advance();
                    op_str += "=";
                }
                Word op_word;
                op_word.parts.push_back(WordPart{op_str, false, false});
                cmd.args.push_back(std::move(op_word));
                continue;
            }

            if (is_redir_token(peek().type)) {
                Token rtok = advance();
                if (peek().type != TokenType::Word) {
                    fail("expected filename after '" + rtok.text() + "' on line " +
                         std::to_string(rtok.line));
                    return cmd;
                }
                Word target = advance().word;
                cmd.redirs.push_back(Redirection{token_to_redir(rtok.type), std::move(target)});
            } else if (peek().type == TokenType::Word) {
                // Stop if this is a standalone '}' closing a block and we have no args yet
                if (cmd.args.empty() && cmd.redirs.empty() &&
                    (peek().word.equals_keyword("}") ||
                     peek().word.equals_keyword("fi") ||
                     peek().word.equals_keyword("done") ||
                     peek().word.equals_keyword("then") ||
                     peek().word.equals_keyword("do") ||
                     peek().word.equals_keyword("else") ||
                     peek().word.equals_keyword("elif"))) {
                    break;
                }
                cmd.args.push_back(advance().word);
            } else {
                break;
            }
        }
        return cmd;
    }
};

} // namespace

ParseResult parse(const std::vector<Token>& tokens) {
    Parser parser(tokens);
    return parser.parse_program();
}

ParseResult parse_script(const std::string& source) {
    LexResult lex = tokenize(source);
    if (!lex.ok()) {
        ParseResult res;
        res.error = lex.error;
        return res;
    }
    return parse(lex.tokens);
}

} // namespace achsh
