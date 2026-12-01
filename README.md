# KilnSH (`kilnsh`)

A fast, zero-dependency **C++20** POSIX/interactive command shell built for **Kiln OS**, macOS, and Linux.

Clean bash/zsh-compatible syntax, pure POSIX syscalls (`fork`, `execvp`, `waitpid`, `pipe`, `dup2`, `open`, `chdir`, `getcwd`, `getenv`, `setenv`, `signal`), and an offline `--explain` mode for inspecting scripts and pipelines without running them.

## Features

- **Tokenizer & Parser**: single/double quotes, backslash escapes, `#` comments, `;`, `&&`, `||`, multi-stage pipelines (`|`), I/O redirections (`<`, `>`, `>>`, `2>`, `2>>`), and background jobs (`&`).
- **Expansions**: environment & local variables (`$VAR`, `${VAR}`, `${VAR:-default}`, `$?`, `$0`, `$1..$9`, `$#`, `$@`), tilde (`~`), command substitution (`$(...)`), and integer arithmetic (`$((...))`).
- **Control Flow & Functions**: `if ... then ... elif ... else ... fi`, `for x in ... do ... done`, and shell functions (`name() { ... }` / `function name { ... }` with `return`).
- **Builtins**: `cd`, `pwd`, `echo`, `export`, `unset`, `env`, `alias`, `unalias`, `history`, `type`, `which`, `test` / `[`, `read`, `return`, `help`, `version`, `true`, `false`, `exit`.
- **Offline `--explain` Mode**: parse and explain any script or command pipeline step-by-step without executing it.

## Build & Test

```sh
make
make test
make install   # installs to ~/.local/bin/kilnsh
```

Requires only a C++20 compiler (`c++`, `clang++`, or `g++`) and POSIX headers — zero external dependencies.

## Usage

```sh
kilnsh                                    # interactive REPL
kilnsh -c 'echo "hello" | tr a-z A-Z'     # one-liner execution
kilnsh examples/hello.ksh Ada             # run script with positional args
kilnsh examples/pipeline.ksh              # run pipeline demo
kilnsh examples/calculator.ksh 12 + 30    # run calculator script
kilnsh --explain examples/pipeline.ksh    # explain script without executing
kilnsh --explain -c 'ls -la | grep .cpp > out.txt'
```

## Examples

- [`examples/hello.ksh`](examples/hello.ksh) — variables, functions, conditionals, and `for` loops.
- [`examples/pipeline.ksh`](examples/pipeline.ksh) — multi-stage pipelines, `$(...)` command substitution, and `&&`/`||` chains.
- [`examples/calculator.ksh`](examples/calculator.ksh) — arithmetic calculator supporting `+`, `-`, `*`, `/` with division-by-zero checks.

## License

MIT — see [LICENSE](LICENSE).
