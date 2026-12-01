#pragma once

#include <string>
#include <vector>

namespace kilnsh {

enum class TokenType {
    Word,
    Pipe,           // |
    AndIf,          // &&
    OrIf,           // ||
    Semi,           // ;
    Amp,            // &
    RedirIn,        // <
    RedirOut,       // >
    RedirAppend,    // >>
    RedirErr,       // 2>
    RedirErrAppend, // 2>>
    LParen,         // (
    RParen,         // )
    Newline,        // \n
    Eof
};

struct WordPart {
    std::string text;
    bool expandable = true;
    bool quoted = false;
};

struct Word {
    std::vector<WordPart> parts;

    bool is_plain() const {
        for (const auto& p : parts) {
            if (p.quoted) return false;
        }
        return !parts.empty();
    }

    std::string raw_text() const {
        std::string out;
        for (const auto& p : parts) {
            out += p.text;
        }
        return out;
    }

    bool equals_keyword(const std::string& kw) const {
        return is_plain() && raw_text() == kw;
    }
};

struct Token {
    TokenType type = TokenType::Eof;
    Word word;
    int line = 1;

    std::string text() const {
        if (type == TokenType::Word) return word.raw_text();
        switch (type) {
            case TokenType::Pipe: return "|";
            case TokenType::AndIf: return "&&";
            case TokenType::OrIf: return "||";
            case TokenType::Semi: return ";";
            case TokenType::Amp: return "&";
            case TokenType::RedirIn: return "<";
            case TokenType::RedirOut: return ">";
            case TokenType::RedirAppend: return ">>";
            case TokenType::RedirErr: return "2>";
            case TokenType::RedirErrAppend: return "2>>";
            case TokenType::LParen: return "(";
            case TokenType::RParen: return ")";
            case TokenType::Newline: return "\\n";
            case TokenType::Eof: return "<eof>";
            case TokenType::Word: return word.raw_text();
        }
        return "";
    }
};

} // namespace kilnsh
