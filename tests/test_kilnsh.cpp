#include "builtins.hpp"
#include "executor.hpp"
#include "explain.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "shell.hpp"

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool cond, const std::string& name, const std::string& detail = "") {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "[FAIL] " << name;
        if (!detail.empty()) std::cerr << " — " << detail;
        std::cerr << "\n";
    }
}

std::string read_file_str(const std::string& path) {
    std::ifstream ifs(path);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

bool file_exists(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0;
}

// Runs a shell command via Shell::capture_command (in a fresh Shell instance)
std::string run_capture(const std::string& cmd) {
    kilnsh::Shell sh;
    return sh.capture_command(cmd);
}

// Runs ./build/kilnsh with given argv and captures stdout + exit code
std::pair<int, std::string> run_kilnsh_cli(const std::vector<std::string>& args) {
    int fds[2];
    if (pipe(fds) < 0) return {-1, ""};

    pid_t pid = fork();
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);

        std::vector<char*> argv;
        std::string bin = "./build/kilnsh";
        argv.push_back(const_cast<char*>(bin.c_str()));
        for (const auto& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        execv(bin.c_str(), argv.data());
        _exit(127);
    }

    close(fds[1]);
    std::string out;
    char buf[4096];
    ssize_t n = 0;
    while ((n = read(fds[0], buf, sizeof(buf))) > 0) {
        out.append(buf, static_cast<std::size_t>(n));
    }
    close(fds[0]);

    int status = 0;
    waitpid(pid, &status, 0);
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return {code, out};
}

void test_lexer() {
    auto r1 = kilnsh::tokenize("echo 'hello world' \"foo\\$bar\" # comment\n");
    check(r1.ok(), "lexer: basic quotes and comment");
    check(r1.tokens.size() == 5, "lexer: token count (3 words + newline + eof)");
    check(r1.tokens[0].text() == "echo", "lexer: word 0");
    check(r1.tokens[1].text() == "hello world", "lexer: single-quoted word");
    check(!r1.tokens[1].word.parts[0].expandable, "lexer: single-quoted not expandable");
    check(r1.tokens[2].text() == "foo$bar", "lexer: double-quoted escaped dollar");

    auto r2 = kilnsh::tokenize("a | b && c || d; e < in > out >> app 2> err &");
    check(r2.ok(), "lexer: operators");
    check(r2.tokens[1].type == kilnsh::TokenType::Pipe, "lexer: |");
    check(r2.tokens[3].type == kilnsh::TokenType::AndIf, "lexer: &&");
    check(r2.tokens[5].type == kilnsh::TokenType::OrIf, "lexer: ||");
    check(r2.tokens[7].type == kilnsh::TokenType::Semi, "lexer: ;");
    check(r2.tokens[9].type == kilnsh::TokenType::RedirIn, "lexer: <");
    check(r2.tokens[11].type == kilnsh::TokenType::RedirOut, "lexer: >");
    check(r2.tokens[13].type == kilnsh::TokenType::RedirAppend, "lexer: >>");
    check(r2.tokens[15].type == kilnsh::TokenType::RedirErr, "lexer: 2>");
    check(r2.tokens[17].type == kilnsh::TokenType::Amp, "lexer: &");

    auto r3 = kilnsh::tokenize("echo 'unterminated");
    check(!r3.ok(), "lexer: unterminated single quote fails cleanly");

    auto r4 = kilnsh::tokenize("echo \"unterminated");
    check(!r4.ok(), "lexer: unterminated double quote fails cleanly");
}

void test_parser() {
    auto p1 = kilnsh::parse_script("echo a | tr a A | cat");
    check(p1.ok() && p1.root && p1.root->kind == kilnsh::NodeKind::Pipeline,
          "parser: 3-stage pipeline");
    if (p1.ok() && p1.root && p1.root->kind == kilnsh::NodeKind::Pipeline) {
        auto* pn = static_cast<kilnsh::PipelineNode*>(p1.root.get());
        check(pn->pipeline.commands.size() == 3, "parser: pipeline has 3 commands");
    }

    auto p2 = kilnsh::parse_script("if true; then echo yes; else echo no; fi");
    check(p2.ok() && p2.root && p2.root->kind == kilnsh::NodeKind::If,
          "parser: if/then/else/fi");

    auto p3 = kilnsh::parse_script("for x in 1 2 3; do echo $x; done");
    check(p3.ok() && p3.root && p3.root->kind == kilnsh::NodeKind::For,
          "parser: for/in/do/done");

    auto p4 = kilnsh::parse_script("greet() { echo hi $1; }");
    check(p4.ok() && p4.root && p4.root->kind == kilnsh::NodeKind::FunctionDef,
          "parser: function definition");

    auto p5 = kilnsh::parse_script("if true; then echo missing_fi");
    check(!p5.ok(), "parser: missing fi reports error");
}

void test_expansions() {
    check(run_capture("export KILN_TEST=hello && echo $KILN_TEST") == "hello",
          "expand: $VAR after export");
    check(run_capture("X=world; echo ${X}!") == "world!",
          "expand: ${VAR}");
    check(run_capture("unset UNSET_VAR; echo ${UNSET_VAR:-fallback}") == "fallback",
          "expand: ${VAR:-default}");
    check(run_capture("X=secret; echo '$X' \"$X\" \\$X") == "$X secret $X",
          "expand: quote and escape rules");
    check(run_capture("false; echo $?") == "1",
          "expand: $? after false");
    check(run_capture("true; echo $?") == "0",
          "expand: $? after true");
    check(run_capture("echo $(echo kiln | tr a-z A-Z)") == "KILN",
          "expand: command substitution $(...)");
    check(run_capture("A=7; B=6; echo $((A * B))") == "42",
          "expand: arithmetic $((A * B))");
    check(run_capture("echo $(((10 + 5) / 3))") == "5",
          "expand: nested arithmetic parentheses");
}

void test_builtins() {
    kilnsh::Shell sh;
    check(sh.eval("true") == 0, "builtin: true returns 0");
    check(sh.eval("false") == 1, "builtin: false returns 1");

    sh.eval("export KILN_B=123");
    check(sh.get_var("KILN_B") == "123", "builtin: export sets var");
    sh.eval("unset KILN_B");
    check(sh.get_var("KILN_B").empty(), "builtin: unset clears var");

    check(run_capture("alias hi='echo hello'; hi world") == "hello world",
          "builtin: alias expansion");
    check(run_capture("alias hi='echo hello'; unalias hi; type hi 2>/dev/null || echo gone") == "gone",
          "builtin: unalias removes alias");

    check(run_capture("type echo").find("shell builtin") != std::string::npos,
          "builtin: type identifies builtin");
    check(run_capture("version").find("KilnSH") != std::string::npos,
          "builtin: version prints KilnSH");
    check(run_capture("help").find("KilnSH") != std::string::npos,
          "builtin: help prints KilnSH");

    std::string tmp_pwd = run_capture("cd /tmp && pwd");
    check(tmp_pwd == "/tmp" || tmp_pwd == "/private/tmp",
          "builtin: cd /tmp && pwd", "got: " + tmp_pwd);

    check(run_capture("echo -n abc") == "abc", "builtin: echo -n");
    check(run_capture("[ 5 -gt 3 ] && echo ok") == "ok", "builtin: [ -gt ]");
    check(run_capture("test foo = foo && echo eq") == "eq", "builtin: test =");

    kilnsh::Shell sh_exit;
    sh_exit.eval("exit 42");
    check(sh_exit.should_exit && sh_exit.exit_code == 42, "builtin: exit sets exit_code");
}

void test_pipelines_and_chains() {
    check(run_capture("echo hello | tr a-z A-Z") == "HELLO",
          "pipeline: 2-stage");
    check(run_capture("echo -e 'c\\na\\nb\\na' | sort | uniq | tr '\\n' ','") == "a,b,c,",
          "pipeline: 4-stage");
    check(run_capture("true && echo yes || echo no") == "yes",
          "chain: true && yes || no");
    check(run_capture("false && echo yes || echo no") == "no",
          "chain: false && yes || no");
    check(run_capture("echo one; echo two") == "one\ntwo",
          "chain: semicolon sequence");
}

void test_redirections() {
    std::string f_out = "/tmp/kilnsh_test_out.txt";
    std::string f_err = "/tmp/kilnsh_test_err.txt";
    std::remove(f_out.c_str());
    std::remove(f_err.c_str());

    kilnsh::Shell sh;
    sh.eval("echo line1 > " + f_out);
    sh.eval("echo line2 >> " + f_out);
    check(read_file_str(f_out) == "line1\nline2\n",
          "redir: > and >>");

    check(run_capture("cat < " + f_out) == "line1\nline2",
          "redir: < input redirection");

    sh.eval("ls /nonexistent_kilnsh_path_xyz 2> " + f_err);
    check(!read_file_str(f_err).empty(), "redir: 2> captures stderr");

    std::remove(f_out.c_str());
    std::remove(f_err.c_str());
}

void test_control_flow_and_functions() {
    std::string if_script =
        "X=10\n"
        "if [ $X -eq 5 ]; then\n"
        "  echo five\n"
        "elif [ $X -eq 10 ]; then\n"
        "  echo ten\n"
        "else\n"
        "  echo other\n"
        "fi\n";
    check(run_capture(if_script) == "ten", "control: if/elif/else/fi");

    std::string for_script =
        "SUM=0\n"
        "for n in 1 2 3 4; do\n"
        "  SUM=$((SUM + n))\n"
        "done\n"
        "echo $SUM\n";
    check(run_capture(for_script) == "10", "control: for loop accumulation");

    std::string fn_script =
        "add() {\n"
        "  echo $(($1 + $2))\n"
        "  return 0\n"
        "}\n"
        "add 19 23\n";
    check(run_capture(fn_script) == "42", "function: definition, call, positional args, return");
}

void test_background_job() {
    kilnsh::Shell sh;
    int st = sh.eval("sleep 0.05 &");
    check(st == 0, "background: sleep & returns 0 immediately");
    // Wait briefly and reap
    usleep(80000);
    sh.reap_background_jobs();
    check(sh.bg_pids.empty(), "background: reaped cleanly");
}

void test_explain_mode() {
    std::string untouched = "/tmp/kilnsh_explain_should_not_exist";
    std::remove(untouched.c_str());

    std::string err;
    std::string exp = kilnsh::explain_source(
        "touch " + untouched + " && ls -la | grep cpp > out.txt", &err);
    check(err.empty(), "explain: parses cleanly");
    check(!file_exists(untouched), "explain: does NOT execute side effects");
    check(exp.find("Conditional chain") != std::string::npos, "explain: describes && chain");
    check(exp.find("Pipeline (2 stages)") != std::string::npos, "explain: describes pipeline");
    check(exp.find("write stdout to out.txt") != std::string::npos, "explain: describes redirection");

    auto [code1, out1] = run_kilnsh_cli({"--explain", "-c", "echo hi | tr a-z A-Z > res.txt"});
    check(code1 == 0, "cli --explain -c: exits 0");
    check(out1.find("Pipeline (2 stages)") != std::string::npos, "cli --explain -c: mentions pipeline");

    auto [code2, out2] = run_kilnsh_cli({"--explain", "examples/pipeline.ksh"});
    check(code2 == 0, "cli --explain file: exits 0");
    check(out2.find("Pipeline") != std::string::npos, "cli --explain file: describes pipeline");
}

void test_examples() {
    auto [c1, o1] = run_kilnsh_cli({"examples/hello.ksh", "Ada"});
    check(c1 == 0, "example hello.ksh: exits 0");
    check(o1.find("Hello, Ada! (from KilnSH)") != std::string::npos,
          "example hello.ksh: greets Ada", "got: " + o1);
    check(o1.find("step 3 -> square is 9") != std::string::npos,
          "example hello.ksh: loop arithmetic");

    auto [c2, o2] = run_kilnsh_cli({"examples/pipeline.ksh"});
    check(c2 == 0, "example pipeline.ksh: exits 0");
    check(o2.find("Item count: 4") != std::string::npos,
          "example pipeline.ksh: item count", "got: " + o2);

    auto [c3, o3] = run_kilnsh_cli({"examples/calculator.ksh"});
    check(c3 == 0, "example calculator.ksh (demo): exits 0");
    check(o3.find("12 + 30 = 42") != std::string::npos, "example calculator.ksh: demo +");
    check(o3.find("84 / 2 = 42") != std::string::npos, "example calculator.ksh: demo /");

    auto [c4, o4] = run_kilnsh_cli({"examples/calculator.ksh", "15", "+", "27"});
    check(c4 == 0 && o4.find("15 + 27 = 42") != std::string::npos, "calculator: +");

    auto [c5, o5] = run_kilnsh_cli({"examples/calculator.ksh", "100", "-", "58"});
    check(c5 == 0 && o5.find("100 - 58 = 42") != std::string::npos, "calculator: -");

    auto [c6, o6] = run_kilnsh_cli({"examples/calculator.ksh", "6", "*", "7"});
    check(c6 == 0 && o6.find("6 * 7 = 42") != std::string::npos, "calculator: *");

    auto [c7, o7] = run_kilnsh_cli({"examples/calculator.ksh", "84", "/", "2"});
    check(c7 == 0 && o7.find("84 / 2 = 42") != std::string::npos, "calculator: /");

    auto [c8, o8] = run_kilnsh_cli({"examples/calculator.ksh", "10", "/", "0"});
    check(c8 == 1 && o8.find("division by zero") != std::string::npos, "calculator: div by zero");
}

} // namespace

int main() {
    test_lexer();
    test_parser();
    test_expansions();
    test_builtins();
    test_pipelines_and_chains();
    test_redirections();
    test_control_flow_and_functions();
    test_background_job();
    test_explain_mode();
    test_examples();

    std::cout << "KilnSH tests: " << g_passed << " passed, " << g_failed << " failed.\n";
    return g_failed == 0 ? 0 : 1;
}
