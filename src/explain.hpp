#pragma once

#include "ast.hpp"
#include <string>

namespace kilnsh {

std::string explain_ast(const NodePtr& root);
std::string explain_source(const std::string& source, std::string* error_out = nullptr);

} // namespace kilnsh
