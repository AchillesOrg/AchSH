#pragma once

#include "shell.hpp"
#include <string>

namespace achsh {

enum class ReadStatus {
    Ok,
    Interrupted,
    Eof
};

// Persistent history helpers (~/.achsh_history)
void load_history_file(Shell& sh);
void append_history_file(const std::string& line);

// Interactive Fish-style line editor (raw termios):
// - Inline grey ghost-text autosuggestions (accept with Right Arrow or Ctrl+E)
// - Live syntax highlighting (green valid cmd, red invalid cmd, yellow strings, cyan pipes)
// - Tab completion for builtins, $PATH commands, and file/directory paths
// - Prefix-filtered Up/Down history search and standard Emacs/readline keybindings
ReadStatus read_interactive_line(Shell& sh,
                                 const std::string& display_prompt,
                                 std::size_t prompt_visible_len,
                                 std::string& out_line);

} // namespace achsh
