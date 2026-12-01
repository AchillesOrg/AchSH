#pragma once

#include "ast.hpp"
#include "token.hpp"
#include <string>
#include <vector>

namespace kilnsh {

struct ParseResult {
    NodePtr root;
    std::string error;

    bool ok() const { return error.empty(); }
};

ParseResult parse(const std::vector<Token>& tokens);
ParseResult parse_script(const std::string& source);

} // namespace kilnsh
