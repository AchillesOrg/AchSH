<img src="assets/logo.svg" alt="AchSH logo" width="128" height="128" />

# AchSH (`achsh`) — Achilles Shell

A fast, zero-dependency **C++20** bash/zsh-compatible shell with **native structured data pipelines** (tables, records, CSV, and JSON) and an offline `--explain` mode.

Forked from **KilnSH**, preserving its POSIX shell foundation (`fork`, `execvp`, `waitpid`, `pipe`, `dup2`, `open`, `chdir`, `getcwd`, `getenv`, `setenv`, `signal`) and adding first-class structured data flowing seamlessly alongside plain text pipes.

## The AchSH Twist: Structured Data + POSIX Pipes

Commands in AchSH can return **typed structured tables/records** (`Int`, `Float`, `Bool`, `String`, `Null`) as well as plain text, and you can freely mix structured stages with classic POSIX tools (`cat`, `grep`, `wc`, `tr`, `sort`, etc.) in the same pipeline:

```sh
# Structured directory inspection -> filter -> sort -> project -> crisp table
ls-data src | where type == file | sort-by size --desc | select name size ext

# Plain POSIX text -> CSV -> typed filter -> JSON
cat data.csv | from-csv | where size > 100 | select name size | to-json

# Structured table -> POSIX grep
ls-data src | where ext == cpp | select name | grep structured
```

At the end of a pipeline, structured tables render as aligned Unicode tables (with right-aligned numeric columns), or as JSON via `to-json` / `--json`.

## Features

- **Structured Data Builtins**:
  - `ls-data [path] [--json]` (also `files [path]` and `ls --structured`): structured directory table (`name`, `type`, `size`, `ext`).
  - `env-data [--json]`: environment variables as a structured table (`key`, `value`).
  - `from-csv` / `to-csv`: RFC 4180 CSV parsing (with automatic type inference) and serialization.
  - `from-json` / `to-json [--compact]`: zero-dependency JSON parsing and serialization.
  - `where <field> <op> <value>`: filter rows (`==`, `!=`, `>`, `>=`, `<`, `<=`, `contains`, with unquoted `>`, `>=`, `<`, `<=` supported directly!).
  - `select <col1> [col2 ...]`: project specific columns.
  - `sort-by <field> [--desc]`: sort rows numerically or lexicographically.
  - `first [n]` / `last [n]` / `count`: slice or count structured rows.
- **Bash/Zsh-Compatible Shell Core**:
  - Single/double quotes, backslash escapes, `#` comments, `;`, `&&`, `||`, multi-stage pipelines (`|`), I/O redirections (`<`, `>`, `>>`, `2>`, `2>>`), and background jobs (`&`).
  - Expansions: `$VAR`, `${VAR}`, `${VAR:-default}`, `$?`, `$0`, `$1..$9`, `$#`, `$@`, `~`, `$(...)`, `$((...))`.
  - Control flow & functions: `if`/`elif`/`else`/`fi`, `for x in ... do ... done`, shell functions (`name() { ... }` / `function name { ... }` with `return`).
  - POSIX builtins: `cd`, `pwd`, `echo`, `export`, `unset`, `env`, `alias`, `unalias`, `history`, `type`, `which`, `test` / `[`, `read`, `return`, `help`, `version`, `true`, `false`, `exit`.
- **Achilles Offline `--explain` Mode**: parse and explain any script or structured/POSIX pipeline step-by-step without executing it.

## Quick Install

```sh
curl -fsSL https://hub.mandrusia.tech/AchillesOrg/AchSH/raw/main/install.sh | sh
```

## Build & Test

```sh
make
make test
make install   # installs to ~/.local/bin/achsh
```

Requires only a C++20 compiler (`c++`, `clang++`, or `g++`) and POSIX headers — zero external dependencies.

## Usage

```sh
achsh                                           # interactive REPL
achsh -c 'ls-data src | where ext == cpp | count'
achsh examples/structured.ash                   # structured data showcase
achsh examples/calculator.ash 12 + 30           # calculator script
achsh examples/hello.ash Ada                    # variables, functions, loops
achsh --explain examples/structured.ash         # explain script without executing
```

## Examples

- [`examples/structured.ash`](examples/structured.ash) — structured data pipelines (`ls-data`, `from-csv`, `where`, `sort-by`, `select`, `to-json`, `from-json`, and mixed POSIX pipes).
- [`examples/calculator.ash`](examples/calculator.ash) — arithmetic calculator supporting `+`, `-`, `*`, `/` with division-by-zero checks.
- [`examples/hello.ash`](examples/hello.ash) — variables, functions, conditionals, and `for` loops.
- [`examples/pipeline.ash`](examples/pipeline.ash) — classic POSIX multi-stage pipelines, `$(...)` command substitution, and `&&`/`||` chains.

## License

MIT — see [LICENSE](LICENSE).
