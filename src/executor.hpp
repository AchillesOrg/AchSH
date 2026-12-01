#pragma once

#include "ast.hpp"
#include "shell.hpp"

namespace kilnsh {

int execute_node(Shell& sh, const NodePtr& node);

} // namespace kilnsh
