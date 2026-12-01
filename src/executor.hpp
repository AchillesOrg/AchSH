#pragma once

#include "ast.hpp"
#include "shell.hpp"

namespace achsh {

int execute_node(Shell& sh, const NodePtr& node);

} // namespace achsh
