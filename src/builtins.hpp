#pragma once

#include "shell.hpp"
#include <string>
#include <vector>

namespace kilnsh {

bool is_builtin(const std::string& name);
int run_builtin(Shell& sh, const std::vector<std::string>& args);
std::string find_in_path(const std::string& cmd);

} // namespace kilnsh
