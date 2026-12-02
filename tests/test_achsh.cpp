#include "builtins.hpp"
#include "executor.hpp"
#include "explain.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "shell.hpp"
#include "structured.hpp"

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
    achsh::Shell sh;
    return sh.capture_command(cmd);
}

// Runs ./build/achsh with given argv and captures stdout + exit code
std::pair<int, std::string> run_achsh_cli(const std::vector<std::string>& args) {
    int fds[2];
    if (pipe(fds) < 0) return {-1, ""};

    pid_t pid = fork();
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);

        std::vector<char*> argv;
        std::string bin = "./build/achsh";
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
    auto r1 = achsh::tokenize("echo 'hello world' \"foo\\$bar\" # comment\n");
    check(r1.ok(), "lexer: basic quotes and comment");
    check(r1.tokens.size() == 5, "lexer: token count (3 words + newline + eof)");
    check(r1.tokens[0].text() == "echo", "lexer: word 0");
    check(r1.tokens[1].text() == "hello world", "lexer: single-quoted word");
    check(!r1.tokens[1].word.parts[0].expandable, "lexer: single-quoted not expandable");
    check(r1.tokens[2].text() == "foo$bar", "lexer: double-quoted escaped dollar");

    auto r2 = achsh::tokenize("a | b && c || d; e < in > out >> app 2> err &");
    check(r2.ok(), "lexer: operators");
    check(r2.tokens[1].type == achsh::TokenType::Pipe, "lexer: |");
    check(r2.tokens[3].type == achsh::TokenType::AndIf, "lexer: &&");
    check(r2.tokens[5].type == achsh::TokenType::OrIf, "lexer: ||");
    check(r2.tokens[7].type == achsh::TokenType::Semi, "lexer: ;");
    check(r2.tokens[9].type == achsh::TokenType::RedirIn, "lexer: <");
    check(r2.tokens[11].type == achsh::TokenType::RedirOut, "lexer: >");
    check(r2.tokens[13].type == achsh::TokenType::RedirAppend, "lexer: >>");
    check(r2.tokens[15].type == achsh::TokenType::RedirErr, "lexer: 2>");
    check(r2.tokens[17].type == achsh::TokenType::Amp, "lexer: &");

    auto r3 = achsh::tokenize("echo 'unterminated");
    check(!r3.ok(), "lexer: unterminated single quote fails cleanly");

    auto r4 = achsh::tokenize("echo \"unterminated");
    check(!r4.ok(), "lexer: unterminated double quote fails cleanly");
}

void test_parser() {
    auto p1 = achsh::parse_script("echo a | tr a A | cat");
    check(p1.ok() && p1.root && p1.root->kind == achsh::NodeKind::Pipeline,
          "parser: 3-stage pipeline");
    if (p1.ok() && p1.root && p1.root->kind == achsh::NodeKind::Pipeline) {
        auto* pn = static_cast<achsh::PipelineNode*>(p1.root.get());
        check(pn->pipeline.commands.size() == 3, "parser: pipeline has 3 commands");
    }

    auto p2 = achsh::parse_script("if true; then echo yes; else echo no; fi");
    check(p2.ok() && p2.root && p2.root->kind == achsh::NodeKind::If,
          "parser: if/then/else/fi");

    auto p3 = achsh::parse_script("for x in 1 2 3; do echo $x; done");
    check(p3.ok() && p3.root && p3.root->kind == achsh::NodeKind::For,
          "parser: for/in/do/done");

    auto p4 = achsh::parse_script("greet() { echo hi $1; }");
    check(p4.ok() && p4.root && p4.root->kind == achsh::NodeKind::FunctionDef,
          "parser: function definition");

    auto p5 = achsh::parse_script("if true; then echo missing_fi");
    check(!p5.ok(), "parser: missing fi reports error");

    auto p6 = achsh::parse_script("ls-data | where size >= 100 | select name size");
    check(p6.ok() && p6.root && p6.root->kind == achsh::NodeKind::Pipeline,
          "parser: unquoted >= in where stage");
    if (p6.ok() && p6.root && p6.root->kind == achsh::NodeKind::Pipeline) {
        auto* pn = static_cast<achsh::PipelineNode*>(p6.root.get());
        check(pn->pipeline.commands[1].args.size() == 4 &&
              pn->pipeline.commands[1].args[2].raw_text() == ">=",
              "parser: where parses >= as operator arg");
    }
}

void test_expansions() {
    check(run_capture("export ACH_TEST=hello && echo $ACH_TEST") == "hello",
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
    check(run_capture("echo $(echo achsh | tr a-z A-Z)") == "ACHSH",
          "expand: command substitution $(...)");
    check(run_capture("A=7; B=6; echo $((A * B))") == "42",
          "expand: arithmetic $((A * B))");
    check(run_capture("echo $(((10 + 5) / 3))") == "5",
          "expand: nested arithmetic parentheses");
}

void test_builtins() {
    achsh::Shell sh;
    check(sh.eval("true") == 0, "builtin: true returns 0");
    check(sh.eval("false") == 1, "builtin: false returns 1");

    sh.eval("export ACH_B=123");
    check(sh.get_var("ACH_B") == "123", "builtin: export sets var");
    sh.eval("unset ACH_B");
    check(sh.get_var("ACH_B").empty(), "builtin: unset clears var");

    check(run_capture("alias hi='echo hello'; hi world") == "hello world",
          "builtin: alias expansion");
    check(run_capture("alias hi='echo hello'; unalias hi; type hi 2>/dev/null || echo gone") == "gone",
          "builtin: unalias removes alias");

    check(run_capture("type echo").find("shell builtin") != std::string::npos,
          "builtin: type identifies builtin");
    check(run_capture("type ls-data").find("structured shell builtin") != std::string::npos,
          "builtin: type identifies structured builtin");
    check(run_capture("version").find("AchSH") != std::string::npos,
          "builtin: version prints AchSH");
    check(run_capture("help").find("AchSH") != std::string::npos,
          "builtin: help prints AchSH");

    std::string tmp_pwd = run_capture("cd /tmp && pwd");
    check(tmp_pwd == "/tmp" || tmp_pwd == "/private/tmp",
          "builtin: cd /tmp && pwd", "got: " + tmp_pwd);

    check(run_capture("echo -n abc") == "abc", "builtin: echo -n");
    check(run_capture("[ 5 -gt 3 ] && echo ok") == "ok", "builtin: [ -gt ]");
    check(run_capture("test foo = foo && echo eq") == "eq", "builtin: test =");

    achsh::Shell sh_exit;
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
    std::string f_out = "/tmp/achsh_test_out.txt";
    std::string f_err = "/tmp/achsh_test_err.txt";
    std::remove(f_out.c_str());
    std::remove(f_err.c_str());

    achsh::Shell sh;
    sh.eval("echo line1 > " + f_out);
    sh.eval("echo line2 >> " + f_out);
    check(read_file_str(f_out) == "line1\nline2\n",
          "redir: > and >>");

    check(run_capture("cat < " + f_out) == "line1\nline2",
          "redir: < input redirection");

    sh.eval("ls /nonexistent_achsh_path_xyz 2> " + f_err);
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
    achsh::Shell sh;
    int st = sh.eval("sleep 0.05 &");
    check(st == 0, "background: sleep & returns 0 immediately");
    usleep(80000);
    sh.reap_background_jobs();
    check(sh.bg_pids.empty(), "background: reaped cleanly");
}

void test_structured_pipelines() {
    // 1. ls-data, files, ls --structured
    std::string ls_tbl = run_capture("ls-data src | where ext == cpp | select name ext");
    check(ls_tbl.find("┌") != std::string::npos && ls_tbl.find("structured.cpp") != std::string::npos,
          "structured: ls-data renders aligned table with structured.cpp", "got: " + ls_tbl);

    std::string ls_cnt = run_capture("ls-data src | where ext == cpp | count");
    check(ls_cnt == "8", "structured: ls-data | where ext == cpp | count == 8", "got: " + ls_cnt);

    std::string files_cnt = run_capture("files src | where ext == hpp | count");
    check(files_cnt == "10", "structured: files alias works", "got: " + files_cnt);

    std::string ls_flag = run_capture("ls --structured src | where name == main.cpp | count");
    check(ls_flag == "1", "structured: ls --structured works", "got: " + ls_flag);

    // 2. env-data
    std::string env_out = run_capture("export ACH_ENV_TEST=achilles && env-data | where key == ACH_ENV_TEST | select value | to-csv");
    check(env_out == "value\nachilles", "structured: env-data | where | select | to-csv", "got: " + env_out);

    // 3. CSV -> where (numeric > / <= / != / contains) -> sort-by -> select -> to-json
    std::string csv_file = "/tmp/achsh_test_data.csv";
    {
        std::ofstream ofs(csv_file);
        ofs << "name,size,active\n"
            << "alpha,50,true\n"
            << "beta,250,false\n"
            << "gamma,120,true\n"
            << "delta,1000,true\n";
    }

    std::string csv_json = run_capture(
        "cat " + csv_file + " | from-csv | where size > 100 | sort-by size --desc | select name size | to-json --compact");
    check(csv_json == "[{\"name\":\"delta\",\"size\":1000},{\"name\":\"beta\",\"size\":250},{\"name\":\"gamma\",\"size\":120}]",
          "structured: cat | from-csv | where size > 100 | sort-by --desc | select | to-json",
          "got: " + csv_json);

    // 4. first / last / count
    std::string first2 = run_capture(
        "cat " + csv_file + " | from-csv | sort-by size | first 2 | select name | to-csv");
    check(first2 == "name\nalpha\ngamma", "structured: sort-by asc | first 2", "got: " + first2);

    std::string last1 = run_capture(
        "cat " + csv_file + " | from-csv | sort-by size | last 1 | select name | to-csv");
    check(last1 == "name\ndelta", "structured: sort-by asc | last 1", "got: " + last1);

    std::string ge_cnt = run_capture(
        "from-csv " + csv_file + " | where size >= 120 | count");
    check(ge_cnt == "3", "structured: where size >= 120 | count", "got: " + ge_cnt);

    std::string le_cnt = run_capture(
        "from-csv " + csv_file + " | where size <= 120 | count");
    check(le_cnt == "2", "structured: where size <= 120 | count", "got: " + le_cnt);

    std::string ne_cnt = run_capture(
        "from-csv " + csv_file + " | where active != false | count");
    check(ne_cnt == "3", "structured: where active != false | count", "got: " + ne_cnt);

    std::string contains_out = run_capture(
        "from-csv " + csv_file + " | where name contains amm | select name | to-csv");
    check(contains_out == "name\ngamma", "structured: where contains", "got: " + contains_out);

    // 5. from-json roundtrip
    std::string json_rt = run_capture(
        "echo '[{\"id\":2,\"tag\":\"b\"},{\"id\":1,\"tag\":\"a\"}]' | from-json | sort-by id | to-json --compact");
    check(json_rt == "[{\"id\":1,\"tag\":\"a\"},{\"id\":2,\"tag\":\"b\"}]",
          "structured: from-json | sort-by | to-json", "got: " + json_rt);

    // 6. Mixed structured -> text POSIX command (grep / wc)
    std::string mixed = run_capture("ls-data src | where ext == cpp | select name | grep structured");
    check(mixed.find("structured.cpp") != std::string::npos,
          "structured: mixed structured -> POSIX grep", "got: " + mixed);

    // 7. Output redirection on structured pipeline
    std::string json_out_file = "/tmp/achsh_test_out.json";
    std::remove(json_out_file.c_str());
    achsh::Shell sh;
    sh.eval("from-csv " + csv_file + " | where size > 200 | select name | to-json --compact > " + json_out_file);
    std::string written_json = read_file_str(json_out_file);
    check(written_json == "[{\"name\":\"beta\"},{\"name\":\"delta\"}]\n",
          "structured: redirection > out.json", "got: " + written_json);

    std::remove(csv_file.c_str());
    std::remove(json_out_file.c_str());
}

void test_explain_mode() {
    std::string untouched = "/tmp/achsh_explain_should_not_exist";
    std::remove(untouched.c_str());

    std::string err;
    std::string exp = achsh::explain_source(
        "touch " + untouched + " && ls -la | grep cpp > out.txt", &err);
    check(err.empty(), "explain: parses cleanly");
    check(!file_exists(untouched), "explain: does NOT execute side effects");
    check(exp.find("Conditional chain") != std::string::npos, "explain: describes && chain");
    check(exp.find("Pipeline (2 stages)") != std::string::npos, "explain: describes pipeline");
    check(exp.find("write stdout to out.txt") != std::string::npos, "explain: describes redirection");

    // Structured pipeline explain
    std::string sexp = achsh::explain_source(
        "ls-data src | where size > 100 | select name size | to-json", &err);
    check(err.empty(), "explain structured: parses cleanly");
    check(sexp.find("Produces structured table of files") != std::string::npos,
          "explain structured: describes ls-data", "got: " + sexp);
    check(sexp.find("Filters structured rows where size > 100") != std::string::npos,
          "explain structured: describes where", "got: " + sexp);
    check(sexp.find("Projects columns: name, size") != std::string::npos,
          "explain structured: describes select", "got: " + sexp);
    check(sexp.find("Serializes structured data to JSON") != std::string::npos,
          "explain structured: describes to-json", "got: " + sexp);

    auto [code1, out1] = run_achsh_cli({"--explain", "-c", "echo hi | tr a-z A-Z > res.txt"});
    check(code1 == 0, "cli --explain -c: exits 0");
    check(out1.find("Pipeline (2 stages)") != std::string::npos, "cli --explain -c: mentions pipeline");

    auto [code2, out2] = run_achsh_cli({"--explain", "examples/structured.ash"});
    check(code2 == 0, "cli --explain structured.ash: exits 0");
    check(out2.find("Produces structured table of files") != std::string::npos,
          "cli --explain structured.ash: describes structured stages");
}

void test_examples() {
    auto [c1, o1] = run_achsh_cli({"examples/hello.ash", "Ada"});
    check(c1 == 0, "example hello.ash: exits 0");
    check(o1.find("Hello, Ada! (from AchSH)") != std::string::npos,
          "example hello.ash: greets Ada", "got: " + o1);
    check(o1.find("step 3 -> square is 9") != std::string::npos,
          "example hello.ash: loop arithmetic");

    auto [c2, o2] = run_achsh_cli({"examples/pipeline.ash"});
    check(c2 == 0, "example pipeline.ash: exits 0");
    check(o2.find("Item count: 4") != std::string::npos,
          "example pipeline.ash: item count", "got: " + o2);

    auto [c3, o3] = run_achsh_cli({"examples/calculator.ash"});
    check(c3 == 0, "example calculator.ash (demo): exits 0");
    check(o3.find("12 + 30 = 42") != std::string::npos, "example calculator.ash: demo +");
    check(o3.find("84 / 2 = 42") != std::string::npos, "example calculator.ash: demo /");

    auto [c4, o4] = run_achsh_cli({"examples/calculator.ash", "15", "+", "27"});
    check(c4 == 0 && o4.find("15 + 27 = 42") != std::string::npos, "calculator: +");

    auto [c5, o5] = run_achsh_cli({"examples/calculator.ash", "100", "-", "58"});
    check(c5 == 0 && o5.find("100 - 58 = 42") != std::string::npos, "calculator: -");

    auto [c6, o6] = run_achsh_cli({"examples/calculator.ash", "6", "*", "7"});
    check(c6 == 0 && o6.find("6 * 7 = 42") != std::string::npos, "calculator: *");

    auto [c7, o7] = run_achsh_cli({"examples/calculator.ash", "84", "/", "2"});
    check(c7 == 0 && o7.find("84 / 2 = 42") != std::string::npos, "calculator: /");

    auto [c8, o8] = run_achsh_cli({"examples/calculator.ash", "10", "/", "0"});
    check(c8 == 1 && o8.find("division by zero") != std::string::npos, "calculator: div by zero");

    auto [c9, o9] = run_achsh_cli({"examples/structured.ash"});
    check(c9 == 0, "example structured.ash: exits 0", "got: " + o9);
    check(o9.find("AchSH Structured Data Showcase") != std::string::npos,
          "example structured.ash: header");
    check(o9.find("\"name\": \"structured.cpp\"") != std::string::npos,
          "example structured.ash: JSON output");
    check(o9.find("auth-api") != std::string::npos,
          "example structured.ash: JSON filter output");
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
    test_structured_pipelines();
    test_explain_mode();
    test_examples();

    std::cout << "AchSH tests: " << g_passed << " passed, " << g_failed << " failed.\n";
    return g_failed == 0 ? 0 : 1;
}
