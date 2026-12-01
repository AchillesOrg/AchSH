#pragma once

#include "token.hpp"
#include <string>
#include <vector>

namespace achsh {

struct LexResult {
    std::vector<Token> tokens;
    std::string error;

    bool ok() const { return error.empty(); }
};

LexResult tokenize(const std::string& input);

} // namespace achsh
