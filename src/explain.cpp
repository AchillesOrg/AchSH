#include "explain.hpp"
#include "builtins.hpp"
#include "parser.hpp"
#include "structured.hpp"

#include <cctype>
#include <sstream>
#include <string>
#include <vector>

namespace achsh {
namespace {

bool is_ident_name(const std::string& s) {
    if (s.empty()) return false;
    if (!(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) return false;
    for (std::size_t i = 1; i < s.size(); ++i) {
        if (!(std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '_')) return false;
    }
    return true;
}

std::string indent_str(int depth) {
    return std::string(static_cast<std::size_t>(depth * 2), ' ');
}

std::string format_word(const Word& w) {
    std::string raw = w.raw_text();
    bool has_space = raw.find(' ') != std::string::npos || raw.find('\t') != std::string::npos;
    if (raw.empty()) return "\"\"";
    if (has_space) return "\"" + raw + "\"";
    return raw;
}

void detect_expansions(const Word& w, std::vector<std::string>& notes) {
    for (const auto& p : w.parts) {
        if (!p.expandable) continue;
        const std::string& s = p.text;
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (s[i] != '$' || i + 1 >= s.size()) continue;
            if (s[i + 1] == '(' && i + 2 < s.size() && s[i + 2] == '(') {
                notes.push_back("arithmetic expansion $((...))");
                break;
            }
            if (s[i + 1] == '(') {
                notes.push_back("command substitution $(...)");
                break;
            }
            if (s[i + 1] == '{' || s[i + 1] == '?' || s[i + 1] == '#' ||
                std::isalnum(static_cast<unsigned char>(s[i + 1])) || s[i + 1] == '_') {
                notes.push_back("variable expansion");
                break;
            }
        }
    }
}

std::string describe_redir(const Redirection& r) {
    std::string target = format_word(r.target);
    switch (r.kind) {
        case RedirKind::In: return "read stdin from " + target;
        case RedirKind::Out: return "write stdout to " + target + " (truncate)";
        case RedirKind::Append: return "append stdout to " + target;
        case RedirKind::ErrOut: return "write stderr to " + target + " (truncate)";
        case RedirKind::ErrAppend: return "append stderr to " + target;
    }
    return "";
}

std::vector<std::string> raw_command_argv(const SimpleCommand& cmd, std::size_t start_idx) {
    std::vector<std::string> argv;
    for (std::size_t i = start_idx; i < cmd.args.size(); ++i) {
        argv.push_back(cmd.args[i].raw_text());
    }
    return argv;
}

std::string describe_structured_stage(const std::vector<std::string>& argv) {
    if (argv.empty()) return "";
    const std::string& cmd = argv[0];

    if (cmd == "ls-data" || cmd == "files" || cmd == "ls") {
        std::string path;
        bool as_json = false;
        for (std::size_t i = 1; i < argv.size(); ++i) {
            if (argv[i] == "--json") as_json = true;
            else if (argv[i] != "--structured" && !argv[i].empty() && argv[i][0] != '-') {
                path = argv[i];
            }
        }
        std::string desc = "Produces structured table of files";
        if (!path.empty()) desc += " in " + path;
        if (as_json) desc += " (rendered as JSON)";
        return desc;
    }

    if (cmd == "env-data") {
        bool as_json = false;
        for (std::size_t i = 1; i < argv.size(); ++i) {
            if (argv[i] == "--json") as_json = true;
        }
        std::string desc = "Produces structured table of environment variables";
        if (as_json) desc += " (rendered as JSON)";
        return desc;
    }

    if (cmd == "from-csv") {
        return "Parses CSV text into a structured table";
    }

    if (cmd == "to-csv") {
        return "Serializes structured data to CSV";
    }

    if (cmd == "from-json") {
        return "Parses JSON text into structured data";
    }

    if (cmd == "to-json") {
        return "Serializes structured data to JSON";
    }

    if (cmd == "where") {
        if (argv.size() >= 4) {
            return "Filters structured rows where " + argv[1] + " " + argv[2] + " " + argv[3];
        }
        return "Filters structured rows";
    }

    if (cmd == "select") {
        std::string cols;
        for (std::size_t i = 1; i < argv.size(); ++i) {
            if (i > 1) cols += ", ";
            cols += argv[i];
        }
        return cols.empty() ? "Projects structured columns" : ("Projects columns: " + cols);
    }

    if (cmd == "sort-by") {
        std::string field;
        bool desc = false;
        for (std::size_t i = 1; i < argv.size(); ++i) {
            if (argv[i] == "--desc" || argv[i] == "-r") desc = true;
            else if (field.empty()) field = argv[i];
        }
        std::string dir = desc ? "descending" : "ascending";
        return field.empty()
                   ? ("Sorts structured rows (" + dir + ")")
                   : ("Sorts structured rows by " + field + " (" + dir + ")");
    }

    if (cmd == "first") {
        std::string n = (argv.size() >= 2) ? argv[1] : "1";
        return "Takes first " + n + " structured row(s)";
    }

    if (cmd == "last") {
        std::string n = (argv.size() >= 2) ? argv[1] : "1";
        return "Takes last " + n + " structured row(s)";
    }

    if (cmd == "count") {
        return "Counts structured rows";
    }

    return "";
}

bool stage_produces_structured(const SimpleCommand& cmd) {
    std::size_t idx = 0;
    while (idx < cmd.args.size()) {
        std::string raw = cmd.args[idx].raw_text();
        std::size_t eq = raw.find('=');
        if (eq != std::string::npos && eq > 0 && is_ident_name(raw.substr(0, eq))) {
            ++idx;
        } else {
            break;
        }
    }
    if (idx >= cmd.args.size()) return false;
    auto argv = raw_command_argv(cmd, idx);
    if (!is_structured_command(argv)) return false;
    const std::string& prog = argv[0];
    if (prog == "to-json" || prog == "to-csv") return false;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "--json") return false;
    }
    return true;
}

void explain_simple_command(const SimpleCommand& cmd, int depth, std::ostringstream& out,
                            bool include_line) {
    std::string pad = indent_str(depth);
    std::string line_prefix = include_line ? ("Line " + std::to_string(cmd.line) + ": ") : "";

    std::vector<std::pair<std::string, std::string>> assigns;
    std::size_t idx = 0;
    while (idx < cmd.args.size()) {
        std::string raw = cmd.args[idx].raw_text();
        std::size_t eq = raw.find('=');
        if (eq != std::string::npos && eq > 0 && is_ident_name(raw.substr(0, eq))) {
            assigns.emplace_back(raw.substr(0, eq), raw.substr(eq + 1));
            ++idx;
        } else {
            break;
        }
    }

    if (idx >= cmd.args.size()) {
        for (std::size_t i = 0; i < assigns.size(); ++i) {
            out << pad << (i == 0 ? line_prefix : "")
                << "Assign variable `" << assigns[i].first << "` = " << assigns[i].second << "\n";
        }
    } else {
        auto argv = raw_command_argv(cmd, idx);
        const std::string& prog = argv[0];
        bool is_struct = is_structured_command(argv);
        std::string kind = is_struct ? "structured builtin"
                                     : (is_builtin(prog) ? "builtin" : "command");
        out << pad << line_prefix << "Run " << kind << " `" << prog << "`";

        if (idx + 1 < cmd.args.size()) {
            out << " with args [";
            for (std::size_t i = idx + 1; i < cmd.args.size(); ++i) {
                if (i > idx + 1) out << ", ";
                out << format_word(cmd.args[i]);
            }
            out << "]";
        }

        if (!assigns.empty()) {
            out << " (env: ";
            for (std::size_t i = 0; i < assigns.size(); ++i) {
                if (i > 0) out << ", ";
                out << assigns[i].first << "=" << assigns[i].second;
            }
            out << ")";
        }

        std::vector<std::string> exp_notes;
        for (const auto& w : cmd.args) {
            detect_expansions(w, exp_notes);
        }
        if (!exp_notes.empty()) {
            out << " [" << exp_notes[0];
            for (std::size_t i = 1; i < exp_notes.size(); ++i) {
                if (exp_notes[i] != exp_notes[i - 1]) {
                    out << ", " << exp_notes[i];
                }
            }
            out << "]";
        }
        out << "\n";

        if (is_struct) {
            std::string sdesc = describe_structured_stage(argv);
            if (!sdesc.empty()) {
                out << pad << "  -> " << sdesc << "\n";
            }
        }
    }

    for (const auto& r : cmd.redirs) {
        out << pad << "  redirect: " << describe_redir(r) << "\n";
    }
}

void explain_node(const NodePtr& node, int depth, std::ostringstream& out) {
    if (!node) return;
    std::string pad = indent_str(depth);

    switch (node->kind) {
        case NodeKind::Sequence: {
            const auto* seq = static_cast<const SequenceNode*>(node.get());
            for (const auto& stmt : seq->statements) {
                explain_node(stmt, depth, out);
            }
            break;
        }

        case NodeKind::AndOr: {
            const auto* ao = static_cast<const AndOrNode*>(node.get());
            if (ao->op == LogicOp::And) {
                out << pad << "Line " << ao->line << ": Conditional chain (&& — run next only if previous succeeds):\n";
            } else {
                out << pad << "Line " << ao->line << ": Fallback chain (|| — run next only if previous fails):\n";
            }
            explain_node(ao->left, depth + 1, out);
            explain_node(ao->right, depth + 1, out);
            break;
        }

        case NodeKind::Pipeline: {
            const auto* pn = static_cast<const PipelineNode*>(node.get());
            const auto& pipe = pn->pipeline;
            if (pipe.commands.size() == 1) {
                explain_simple_command(pipe.commands[0], depth, out, true);
                if (pipe.background) {
                    out << pad << "  mode: run in background (&)\n";
                }
            } else {
                out << pad << "Line " << pipe.line << ": Pipeline (" << pipe.commands.size()
                    << " stages" << (pipe.background ? ", background &" : "") << "):\n";
                for (std::size_t i = 0; i < pipe.commands.size(); ++i) {
                    std::string flow = ":";
                    if (i + 1 < pipe.commands.size()) {
                        flow = stage_produces_structured(pipe.commands[i])
                                   ? " (structured data -> next stage):"
                                   : " (stdout -> next stdin):";
                    }
                    out << pad << "  Stage " << (i + 1) << flow << "\n";
                    explain_simple_command(pipe.commands[i], depth + 2, out, false);
                }
            }
            break;
        }

        case NodeKind::If: {
            const auto* ifn = static_cast<const IfNode*>(node.get());
            for (std::size_t i = 0; i < ifn->branches.size(); ++i) {
                out << pad << "Line " << ifn->line << ": " << (i == 0 ? "If" : "Else if") << " condition:\n";
                explain_node(ifn->branches[i].first, depth + 1, out);
                out << pad << "Then:\n";
                explain_node(ifn->branches[i].second, depth + 1, out);
            }
            if (ifn->else_body) {
                out << pad << "Else:\n";
                explain_node(ifn->else_body, depth + 1, out);
            }
            break;
        }

        case NodeKind::For: {
            const auto* fn = static_cast<const ForNode*>(node.get());
            out << pad << "Line " << fn->line << ": For loop — iterate `" << fn->var_name << "` over [";
            for (std::size_t i = 0; i < fn->items.size(); ++i) {
                if (i > 0) out << ", ";
                out << format_word(fn->items[i]);
            }
            out << "]:\n";
            explain_node(fn->body, depth + 1, out);
            break;
        }

        case NodeKind::FunctionDef: {
            const auto* fdef = static_cast<const FunctionDefNode*>(node.get());
            out << pad << "Line " << fdef->line << ": Define shell function `" << fdef->name << "()`:\n";
            explain_node(fdef->body, depth + 1, out);
            break;
        }
    }
}

} // namespace

std::string explain_ast(const NodePtr& root) {
    std::ostringstream out;
    explain_node(root, 0, out);
    return out.str();
}

std::string explain_source(const std::string& source, std::string* error_out) {
    ParseResult parsed = parse_script(source);
    if (!parsed.ok()) {
        if (error_out) *error_out = parsed.error;
        return "";
    }
    if (!parsed.root) {
        return "(empty script)\n";
    }
    return explain_ast(parsed.root);
}

} // namespace achsh
