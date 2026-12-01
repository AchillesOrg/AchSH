#pragma once

#include "ast.hpp"
#include <sys/types.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace kilnsh {

constexpr const char* KILNSH_VERSION = "0.1.0";

struct Shell {
    int last_status = 0;
    bool should_exit = false;
    int exit_code = 0;
    bool returning = false;
    int return_code = 0;
    int function_depth = 0;
    bool interactive = false;

    std::string script_name = "kilnsh";
    std::vector<std::string> positional_args;
    std::unordered_map<std::string, std::string> local_vars;
    std::unordered_map<std::string, std::string> aliases;
    std::unordered_map<std::string, NodePtr> functions;
    std::vector<std::string> history;
    std::vector<pid_t> bg_pids;

    std::string get_var(const std::string& name) const;
    bool has_var(const std::string& name) const;
    void set_local_var(const std::string& name, const std::string& value);
    void export_var(const std::string& name, const std::string& value);
    void export_existing(const std::string& name);
    void unset_var(const std::string& name);

    std::string expand_word(const Word& w);
    std::string expand_string(const std::string& text, bool tilde_eligible);
    long long eval_arithmetic(const std::string& expr);
    std::string capture_command(const std::string& cmd);

    int eval(const std::string& input);
    int run_file(const std::string& path, const std::vector<std::string>& args);
    void reap_background_jobs();
};

} // namespace kilnsh
