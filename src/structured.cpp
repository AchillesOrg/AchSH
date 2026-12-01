#include "structured.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

extern char** environ;

namespace achsh {
namespace {

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string csv_escape(const std::string& s) {
    bool needs_quote = false;
    for (char c : s) {
        if (c == ',' || c == '"' || c == '\n' || c == '\r') {
            needs_quote = true;
            break;
        }
    }
    if (!needs_quote) return s;
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

std::string trim_ws(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    std::size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

bool try_parse_int(const std::string& s, long long& out) {
    if (s.empty()) return false;
    std::size_t i = 0;
    if (s[i] == '+' || s[i] == '-') ++i;
    if (i >= s.size()) return false;
    for (; i < s.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    }
    char* end = nullptr;
    errno = 0;
    long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno != 0 || end != s.c_str() + s.size()) return false;
    out = v;
    return true;
}

bool try_parse_double(const std::string& s, double& out) {
    if (s.empty()) return false;
    if (std::isspace(static_cast<unsigned char>(s[0]))) return false;
    char* end = nullptr;
    errno = 0;
    double v = std::strtod(s.c_str(), &end);
    if (errno != 0 || end != s.c_str() + s.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

std::string format_double(double v) {
    std::ostringstream oss;
    oss << std::setprecision(15) << v;
    return oss.str();
}

// UTF-8 codepoint count for column width alignment
std::size_t display_width(const std::string& s) {
    std::size_t w = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++w;
    }
    return w;
}

std::string repeat_str(const std::string& unit, std::size_t count) {
    std::string out;
    out.reserve(unit.size() * count);
    for (std::size_t i = 0; i < count; ++i) out += unit;
    return out;
}

int compare_cells(const CellValue& a, const CellValue& b) {
    if (a.type == ValueType::Null && b.type == ValueType::Null) return 0;
    if (a.type == ValueType::Null) return -1;
    if (b.type == ValueType::Null) return 1;

    if (a.is_numeric() && b.is_numeric()) {
        double da = a.as_double();
        double db = b.as_double();
        if (da < db) return -1;
        if (da > db) return 1;
        return 0;
    }

    if (a.type == ValueType::Bool && b.type == ValueType::Bool) {
        if (a.bool_val == b.bool_val) return 0;
        return a.bool_val ? 1 : -1;
    }

    std::string sa = a.to_display_string();
    std::string sb = b.to_display_string();
    double da = 0.0;
    double db = 0.0;
    if (try_parse_double(sa, da) && try_parse_double(sb, db)) {
        if (da < db) return -1;
        if (da > db) return 1;
        return 0;
    }

    if (sa < sb) return -1;
    if (sa > sb) return 1;
    return 0;
}

// ---------- Minimal zero-dependency JSON parser ----------

struct JsonValue {
    enum class Type { Null, Bool, Int, Float, String, Array, Object };
    Type type = Type::Null;
    bool bool_val = false;
    long long int_val = 0;
    double float_val = 0.0;
    std::string str_val;
    std::vector<JsonValue> arr_val;
    std::vector<std::pair<std::string, JsonValue>> obj_val; // preserves insertion order
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src) {}

    bool parse(JsonValue& out, std::string& err) {
        skip_ws();
        if (!parse_value(out, err)) return false;
        skip_ws();
        if (i_ != s_.size()) {
            err = "unexpected trailing characters in JSON at offset " + std::to_string(i_);
            return false;
        }
        return true;
    }

private:
    const std::string& s_;
    std::size_t i_ = 0;

    void skip_ws() {
        while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
    }

    bool parse_value(JsonValue& out, std::string& err) {
        skip_ws();
        if (i_ >= s_.size()) {
            err = "unexpected end of JSON input";
            return false;
        }
        char c = s_[i_];
        if (c == '{') return parse_object(out, err);
        if (c == '[') return parse_array(out, err);
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return parse_string(out.str_val, err);
        }
        if (c == 't' && s_.compare(i_, 4, "true") == 0) {
            i_ += 4;
            out.type = JsonValue::Type::Bool;
            out.bool_val = true;
            return true;
        }
        if (c == 'f' && s_.compare(i_, 5, "false") == 0) {
            i_ += 5;
            out.type = JsonValue::Type::Bool;
            out.bool_val = false;
            return true;
        }
        if (c == 'n' && s_.compare(i_, 4, "null") == 0) {
            i_ += 4;
            out.type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parse_number(out, err);
        }
        err = std::string("unexpected character '") + c + "' in JSON at offset " + std::to_string(i_);
        return false;
    }

    bool parse_string(std::string& out, std::string& err) {
        if (i_ >= s_.size() || s_[i_] != '"') {
            err = "expected '\"' in JSON string";
            return false;
        }
        ++i_;
        out.clear();
        while (i_ < s_.size()) {
            char c = s_[i_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (i_ >= s_.size()) {
                    err = "unterminated escape in JSON string";
                    return false;
                }
                char e = s_[i_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (i_ + 4 > s_.size()) {
                            err = "incomplete \\u escape in JSON string";
                            return false;
                        }
                        unsigned int code = 0;
                        for (int k = 0; k < 4; ++k) {
                            char h = s_[i_++];
                            code <<= 4;
                            if (h >= '0' && h <= '9') code |= static_cast<unsigned int>(h - '0');
                            else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned int>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned int>(h - 'A' + 10);
                            else {
                                err = "invalid hex digit in \\u escape";
                                return false;
                            }
                        }
                        if (code < 0x80) {
                            out.push_back(static_cast<char>(code));
                        } else if (code < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        }
                        break;
                    }
                    default:
                        err = std::string("invalid escape '\\") + e + "' in JSON string";
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "unterminated JSON string";
        return false;
    }

    bool parse_number(JsonValue& out, std::string& err) {
        std::size_t start = i_;
        if (s_[i_] == '-') ++i_;
        if (i_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[i_]))) {
            err = "invalid JSON number";
            return false;
        }
        while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) ++i_;
        bool is_float = false;
        if (i_ < s_.size() && s_[i_] == '.') {
            is_float = true;
            ++i_;
            if (i_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[i_]))) {
                err = "invalid fractional JSON number";
                return false;
            }
            while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) ++i_;
        }
        if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
            is_float = true;
            ++i_;
            if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) ++i_;
            if (i_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[i_]))) {
                err = "invalid exponent in JSON number";
                return false;
            }
            while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) ++i_;
        }
        std::string num_str = s_.substr(start, i_ - start);
        if (!is_float) {
            long long iv = 0;
            if (try_parse_int(num_str, iv)) {
                out.type = JsonValue::Type::Int;
                out.int_val = iv;
                return true;
            }
        }
        double dv = 0.0;
        if (!try_parse_double(num_str, dv)) {
            err = "JSON number out of range: " + num_str;
            return false;
        }
        out.type = JsonValue::Type::Float;
        out.float_val = dv;
        return true;
    }

    bool parse_array(JsonValue& out, std::string& err) {
        ++i_; // '['
        out.type = JsonValue::Type::Array;
        skip_ws();
        if (i_ < s_.size() && s_[i_] == ']') {
            ++i_;
            return true;
        }
        while (i_ < s_.size()) {
            JsonValue elem;
            if (!parse_value(elem, err)) return false;
            out.arr_val.push_back(std::move(elem));
            skip_ws();
            if (i_ < s_.size() && s_[i_] == ',') {
                ++i_;
                continue;
            }
            if (i_ < s_.size() && s_[i_] == ']') {
                ++i_;
                return true;
            }
            err = "expected ',' or ']' in JSON array";
            return false;
        }
        err = "unterminated JSON array";
        return false;
    }

    bool parse_object(JsonValue& out, std::string& err) {
        ++i_; // '{'
        out.type = JsonValue::Type::Object;
        skip_ws();
        if (i_ < s_.size() && s_[i_] == '}') {
            ++i_;
            return true;
        }
        while (i_ < s_.size()) {
            skip_ws();
            std::string key;
            if (!parse_string(key, err)) return false;
            skip_ws();
            if (i_ >= s_.size() || s_[i_] != ':') {
                err = "expected ':' after key in JSON object";
                return false;
            }
            ++i_;
            JsonValue val;
            if (!parse_value(val, err)) return false;
            out.obj_val.emplace_back(std::move(key), std::move(val));
            skip_ws();
            if (i_ < s_.size() && s_[i_] == ',') {
                ++i_;
                continue;
            }
            if (i_ < s_.size() && s_[i_] == '}') {
                ++i_;
                return true;
            }
            err = "expected ',' or '}' in JSON object";
            return false;
        }
        err = "unterminated JSON object";
        return false;
    }
};

std::string json_value_compact(const JsonValue& v) {
    switch (v.type) {
        case JsonValue::Type::Null: return "null";
        case JsonValue::Type::Bool: return v.bool_val ? "true" : "false";
        case JsonValue::Type::Int: return std::to_string(v.int_val);
        case JsonValue::Type::Float: return format_double(v.float_val);
        case JsonValue::Type::String: return json_escape(v.str_val);
        case JsonValue::Type::Array: {
            std::string out = "[";
            for (std::size_t i = 0; i < v.arr_val.size(); ++i) {
                if (i > 0) out += ",";
                out += json_value_compact(v.arr_val[i]);
            }
            out += "]";
            return out;
        }
        case JsonValue::Type::Object: {
            std::string out = "{";
            for (std::size_t i = 0; i < v.obj_val.size(); ++i) {
                if (i > 0) out += ",";
                out += json_escape(v.obj_val[i].first) + ":" + json_value_compact(v.obj_val[i].second);
            }
            out += "}";
            return out;
        }
    }
    return "null";
}

CellValue json_to_cell(const JsonValue& v) {
    switch (v.type) {
        case JsonValue::Type::Null: return CellValue::null();
        case JsonValue::Type::Bool: return CellValue::boolean(v.bool_val);
        case JsonValue::Type::Int: return CellValue::integer(v.int_val);
        case JsonValue::Type::Float: return CellValue::floating(v.float_val);
        case JsonValue::Type::String: return CellValue::string(v.str_val);
        case JsonValue::Type::Array:
        case JsonValue::Type::Object:
            return CellValue::string(json_value_compact(v));
    }
    return CellValue::null();
}

bool read_file_contents(const std::string& path, std::string& out, std::string& err) {
    std::ifstream ifs(path);
    if (!ifs) {
        err = "cannot open '" + path + "': " + std::strerror(errno);
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

std::string extract_ext(const std::string& name, const std::string& type) {
    if (type != "file") return "";
    std::size_t dot = name.find_last_of('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= name.size()) return "";
    return name.substr(dot + 1);
}

int cmd_ls_data(const std::vector<std::string>& argv, PipeValue& output, std::string& err) {
    std::string dir_path = ".";
    bool show_all = false;
    bool as_json = false;

    for (std::size_t i = 1; i < argv.size(); ++i) {
        const std::string& a = argv[i];
        if (a == "--structured") continue;
        if (a == "-a" || a == "--all") {
            show_all = true;
        } else if (a == "--json") {
            as_json = true;
        } else if (!a.empty() && a[0] != '-') {
            dir_path = a;
        }
    }

    DIR* dir = opendir(dir_path.c_str());
    if (!dir) {
        err = argv[0] + ": " + dir_path + ": " + std::strerror(errno);
        return 1;
    }

    Table table;
    table.columns = {"name", "type", "size", "ext"};

    std::vector<std::string> names;
    while (struct dirent* ent = readdir(dir)) {
        std::string name(ent->d_name);
        if (name == "." || name == "..") continue;
        if (!show_all && !name.empty() && name[0] == '.') continue;
        names.push_back(std::move(name));
    }
    closedir(dir);

    std::sort(names.begin(), names.end());

    for (const auto& name : names) {
        std::string full = (dir_path == "/") ? ("/" + name) : (dir_path + "/" + name);
        struct stat st {};
        std::string type = "other";
        long long size = 0;
        if (lstat(full.c_str(), &st) == 0) {
            if (S_ISREG(st.st_mode)) type = "file";
            else if (S_ISDIR(st.st_mode)) type = "dir";
            else if (S_ISLNK(st.st_mode)) type = "symlink";
            size = static_cast<long long>(st.st_size);
        }
        Record rec;
        rec["name"] = CellValue::string(name);
        rec["type"] = CellValue::string(type);
        rec["size"] = CellValue::integer(size);
        rec["ext"] = CellValue::string(extract_ext(name, type));
        table.rows.push_back(std::move(rec));
    }

    StructuredData sd = StructuredData::from_table(std::move(table));
    if (as_json) {
        output = PipeValue::make_text(to_json(sd, false));
    } else {
        output = PipeValue::make_structured(std::move(sd));
    }
    return 0;
}

int cmd_env_data(const std::vector<std::string>& argv, PipeValue& output) {
    bool as_json = false;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "--json") as_json = true;
    }

    Table table;
    table.columns = {"key", "value"};

    std::vector<std::pair<std::string, std::string>> pairs;
    if (environ) {
        for (char** ep = environ; *ep != nullptr; ++ep) {
            std::string entry(*ep);
            std::size_t eq = entry.find('=');
            if (eq != std::string::npos) {
                pairs.emplace_back(entry.substr(0, eq), entry.substr(eq + 1));
            } else {
                pairs.emplace_back(entry, "");
            }
        }
    }
    std::sort(pairs.begin(), pairs.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    for (auto& kv : pairs) {
        Record rec;
        rec["key"] = CellValue::string(std::move(kv.first));
        rec["value"] = CellValue::string(std::move(kv.second));
        table.rows.push_back(std::move(rec));
    }

    StructuredData sd = StructuredData::from_table(std::move(table));
    if (as_json) {
        output = PipeValue::make_text(to_json(sd, false));
    } else {
        output = PipeValue::make_structured(std::move(sd));
    }
    return 0;
}

int cmd_from_csv(const std::vector<std::string>& argv, const PipeValue* input,
                 PipeValue& output, std::string& err) {
    bool no_header = false;
    std::string file_path;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "--no-header") no_header = true;
        else if (!argv[i].empty() && argv[i][0] != '-') file_path = argv[i];
    }

    std::string raw;
    if (!file_path.empty()) {
        if (!read_file_contents(file_path, raw, err)) return 1;
    } else if (input) {
        raw = input->is_structured ? to_csv(input->data) : input->text;
    } else {
        err = "from-csv: no input provided";
        return 1;
    }

    StructuredData sd;
    if (!parse_csv(raw, sd, no_header, err)) {
        err = "from-csv: " + err;
        return 1;
    }
    output = PipeValue::make_structured(std::move(sd));
    return 0;
}

int cmd_from_json(const std::vector<std::string>& argv, const PipeValue* input,
                  PipeValue& output, std::string& err) {
    std::string file_path;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (!argv[i].empty() && argv[i][0] != '-') file_path = argv[i];
    }

    std::string raw;
    if (!file_path.empty()) {
        if (!read_file_contents(file_path, raw, err)) return 1;
    } else if (input) {
        raw = input->is_structured ? to_json(input->data, true) : input->text;
    } else {
        err = "from-json: no input provided";
        return 1;
    }

    StructuredData sd;
    if (!parse_json(raw, sd, err)) {
        err = "from-json: " + err;
        return 1;
    }
    output = PipeValue::make_structured(std::move(sd));
    return 0;
}

bool ensure_table_input(const std::string& cmd, const PipeValue* input,
                        Table& out_table, std::string& err) {
    if (!input) {
        err = cmd + ": expected structured table input from pipeline";
        return false;
    }
    if (input->is_structured && input->data.kind == StructuredKind::Table) {
        out_table = input->data.table;
        return true;
    }
    // Convenience: if plain text looks like JSON, try parsing it automatically
    if (!input->is_structured) {
        std::string trimmed = trim_ws(input->text);
        if (!trimmed.empty() && (trimmed[0] == '[' || trimmed[0] == '{')) {
            StructuredData sd;
            std::string jerr;
            if (parse_json(trimmed, sd, jerr) && sd.kind == StructuredKind::Table) {
                out_table = std::move(sd.table);
                return true;
            }
        }
    }
    err = cmd + ": expected structured table input";
    return false;
}

int cmd_where(const std::vector<std::string>& argv, const PipeValue* input,
              PipeValue& output, std::string& err) {
    if (argv.size() < 4) {
        err = "where: usage: where <field> <op> <value>";
        return 2;
    }
    const std::string& field = argv[1];
    const std::string& op = argv[2];
    const std::string& raw_val = argv[3];

    Table table;
    if (!ensure_table_input("where", input, table, err)) return 1;

    CellValue target = CellValue::infer(raw_val);

    Table filtered;
    filtered.columns = table.columns;

    for (const auto& row : table.rows) {
        auto it = row.find(field);
        CellValue cell = (it != row.end()) ? it->second : CellValue::null();

        bool match = false;
        if (op == "==" || op == "=") {
            match = (compare_cells(cell, target) == 0);
        } else if (op == "!=") {
            match = (compare_cells(cell, target) != 0);
        } else if (op == ">" || op == "gt") {
            match = (compare_cells(cell, target) > 0);
        } else if (op == ">=" || op == "ge") {
            match = (compare_cells(cell, target) >= 0);
        } else if (op == "<" || op == "lt") {
            match = (compare_cells(cell, target) < 0);
        } else if (op == "<=" || op == "le") {
            match = (compare_cells(cell, target) <= 0);
        } else if (op == "contains") {
            match = (cell.to_display_string().find(raw_val) != std::string::npos);
        } else {
            err = "where: unsupported operator '" + op +
                  "' (use ==, !=, >, >=, <, <=, contains)";
            return 2;
        }

        if (match) {
            filtered.rows.push_back(row);
        }
    }

    output = PipeValue::make_structured(StructuredData::from_table(std::move(filtered)));
    return 0;
}

int cmd_select(const std::vector<std::string>& argv, const PipeValue* input,
               PipeValue& output, std::string& err) {
    if (argv.size() < 2) {
        err = "select: usage: select <col1> [col2 ...]";
        return 2;
    }
    Table table;
    if (!ensure_table_input("select", input, table, err)) return 1;

    Table projected;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        projected.columns.push_back(argv[i]);
    }
    projected.rows.reserve(table.rows.size());
    for (const auto& row : table.rows) {
        Record rec;
        for (const auto& col : projected.columns) {
            auto it = row.find(col);
            rec[col] = (it != row.end()) ? it->second : CellValue::null();
        }
        projected.rows.push_back(std::move(rec));
    }

    output = PipeValue::make_structured(StructuredData::from_table(std::move(projected)));
    return 0;
}

int cmd_sort_by(const std::vector<std::string>& argv, const PipeValue* input,
                PipeValue& output, std::string& err) {
    std::string field;
    bool desc = false;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "--desc" || argv[i] == "-r") {
            desc = true;
        } else if (field.empty()) {
            field = argv[i];
        }
    }
    if (field.empty()) {
        err = "sort-by: usage: sort-by <field> [--desc]";
        return 2;
    }

    Table table;
    if (!ensure_table_input("sort-by", input, table, err)) return 1;

    std::stable_sort(table.rows.begin(), table.rows.end(),
                     [&](const Record& a, const Record& b) {
                         auto ia = a.find(field);
                         auto ib = b.find(field);
                         CellValue ca = (ia != a.end()) ? ia->second : CellValue::null();
                         CellValue cb = (ib != b.end()) ? ib->second : CellValue::null();
                         int cmp = compare_cells(ca, cb);
                         return desc ? (cmp > 0) : (cmp < 0);
                     });

    output = PipeValue::make_structured(StructuredData::from_table(std::move(table)));
    return 0;
}

int cmd_slice(const std::vector<std::string>& argv, const PipeValue* input,
              PipeValue& output, bool from_end, std::string& err) {
    long long n = 1;
    if (argv.size() >= 2) {
        if (!try_parse_int(argv[1], n) || n < 0) {
            err = argv[0] + ": invalid count '" + argv[1] + "'";
            return 2;
        }
    }

    Table table;
    if (!ensure_table_input(argv[0], input, table, err)) return 1;

    std::size_t count = static_cast<std::size_t>(n);
    Table sliced;
    sliced.columns = table.columns;
    if (count >= table.rows.size()) {
        sliced.rows = std::move(table.rows);
    } else if (!from_end) {
        sliced.rows.assign(table.rows.begin(),
                           table.rows.begin() + static_cast<std::ptrdiff_t>(count));
    } else {
        sliced.rows.assign(table.rows.end() - static_cast<std::ptrdiff_t>(count),
                           table.rows.end());
    }

    output = PipeValue::make_structured(StructuredData::from_table(std::move(sliced)));
    return 0;
}

int cmd_count(const PipeValue* input, PipeValue& output, std::string& err) {
    Table table;
    if (!ensure_table_input("count", input, table, err)) return 1;
    output = PipeValue::make_structured(
        StructuredData::from_scalar(CellValue::integer(static_cast<long long>(table.rows.size()))));
    return 0;
}

int cmd_to_json(const std::vector<std::string>& argv, const PipeValue* input,
                PipeValue& output, std::string& err) {
    bool compact = false;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "--compact" || argv[i] == "-c") compact = true;
    }
    if (!input) {
        err = "to-json: no input provided";
        return 1;
    }
    if (input->is_structured) {
        output = PipeValue::make_text(to_json(input->data, compact));
        return 0;
    }
    // Plain text input -> JSON string
    output = PipeValue::make_text(json_escape(input->text) + "\n");
    return 0;
}

int cmd_to_csv(const PipeValue* input, PipeValue& output, std::string& err) {
    if (!input) {
        err = "to-csv: no input provided";
        return 1;
    }
    if (input->is_structured) {
        output = PipeValue::make_text(to_csv(input->data));
        return 0;
    }
    output = PipeValue::make_text(input->text);
    return 0;
}

} // namespace

// ---------- CellValue ----------

CellValue CellValue::null() {
    CellValue v;
    v.type = ValueType::Null;
    return v;
}

CellValue CellValue::boolean(bool b) {
    CellValue v;
    v.type = ValueType::Bool;
    v.bool_val = b;
    return v;
}

CellValue CellValue::integer(long long iv) {
    CellValue v;
    v.type = ValueType::Int;
    v.int_val = iv;
    return v;
}

CellValue CellValue::floating(double dv) {
    CellValue v;
    v.type = ValueType::Float;
    v.float_val = dv;
    return v;
}

CellValue CellValue::string(std::string s) {
    CellValue v;
    v.type = ValueType::String;
    v.str_val = std::move(s);
    return v;
}

CellValue CellValue::infer(const std::string& raw) {
    if (raw == "true") return boolean(true);
    if (raw == "false") return boolean(false);
    long long iv = 0;
    if (try_parse_int(raw, iv)) return integer(iv);
    double dv = 0.0;
    if (try_parse_double(raw, dv)) return floating(dv);
    return string(raw);
}

std::string CellValue::to_display_string() const {
    switch (type) {
        case ValueType::Null: return "";
        case ValueType::Bool: return bool_val ? "true" : "false";
        case ValueType::Int: return std::to_string(int_val);
        case ValueType::Float: return format_double(float_val);
        case ValueType::String: return str_val;
    }
    return "";
}

std::string CellValue::to_json_string() const {
    switch (type) {
        case ValueType::Null: return "null";
        case ValueType::Bool: return bool_val ? "true" : "false";
        case ValueType::Int: return std::to_string(int_val);
        case ValueType::Float: return format_double(float_val);
        case ValueType::String: return json_escape(str_val);
    }
    return "null";
}

// ---------- StructuredData & PipeValue ----------

StructuredData StructuredData::empty() {
    return StructuredData{};
}

StructuredData StructuredData::from_table(Table t) {
    StructuredData d;
    d.kind = StructuredKind::Table;
    d.table = std::move(t);
    return d;
}

StructuredData StructuredData::from_scalar(CellValue v) {
    StructuredData d;
    d.kind = StructuredKind::Scalar;
    d.scalar = std::move(v);
    return d;
}

PipeValue PipeValue::make_text(std::string t) {
    PipeValue pv;
    pv.is_structured = false;
    pv.text = std::move(t);
    return pv;
}

PipeValue PipeValue::make_structured(StructuredData d) {
    PipeValue pv;
    pv.is_structured = true;
    pv.data = std::move(d);
    return pv;
}

// ---------- Rendering & Serialization ----------

std::string render_table(const Table& table) {
    if (table.columns.empty()) {
        return "(empty table)\n";
    }

    const std::size_t ncols = table.columns.size();
    std::vector<std::size_t> widths(ncols, 0);
    std::vector<bool> all_numeric(ncols, !table.rows.empty());

    for (std::size_t c = 0; c < ncols; ++c) {
        widths[c] = display_width(table.columns[c]);
    }

    std::vector<std::vector<std::string>> cells(table.rows.size(), std::vector<std::string>(ncols));
    for (std::size_t r = 0; r < table.rows.size(); ++r) {
        for (std::size_t c = 0; c < ncols; ++c) {
            auto it = table.rows[r].find(table.columns[c]);
            if (it != table.rows[r].end()) {
                cells[r][c] = it->second.to_display_string();
                if (!it->second.is_numeric() && it->second.type != ValueType::Null) {
                    all_numeric[c] = false;
                }
            } else {
                cells[r][c] = "";
            }
            std::size_t w = display_width(cells[r][c]);
            if (w > widths[c]) widths[c] = w;
        }
    }

    auto border = [&](const std::string& left, const std::string& mid, const std::string& right) {
        std::string line = left;
        for (std::size_t c = 0; c < ncols; ++c) {
            if (c > 0) line += mid;
            line += repeat_str("─", widths[c] + 2);
        }
        line += right + "\n";
        return line;
    };

    std::ostringstream oss;
    oss << border("┌", "┬", "┐");

    // Header row
    oss << "│";
    for (std::size_t c = 0; c < ncols; ++c) {
        std::size_t pad = widths[c] - display_width(table.columns[c]);
        oss << " " << table.columns[c] << std::string(pad, ' ') << " │";
    }
    oss << "\n";

    oss << border("├", "┼", "┤");

    // Data rows
    for (std::size_t r = 0; r < table.rows.size(); ++r) {
        oss << "│";
        for (std::size_t c = 0; c < ncols; ++c) {
            std::size_t pad = widths[c] - display_width(cells[r][c]);
            if (all_numeric[c]) {
                oss << " " << std::string(pad, ' ') << cells[r][c] << " │";
            } else {
                oss << " " << cells[r][c] << std::string(pad, ' ') << " │";
            }
        }
        oss << "\n";
    }

    oss << border("└", "┴", "┘");
    return oss.str();
}

std::string render_structured(const StructuredData& data) {
    switch (data.kind) {
        case StructuredKind::Empty:
            return "";
        case StructuredKind::Scalar:
            return data.scalar.to_display_string() + "\n";
        case StructuredKind::Table:
            return render_table(data.table);
    }
    return "";
}

std::string to_json(const StructuredData& data, bool compact) {
    if (data.kind == StructuredKind::Empty) return "null\n";
    if (data.kind == StructuredKind::Scalar) return data.scalar.to_json_string() + "\n";

    const Table& t = data.table;
    std::ostringstream oss;
    if (t.rows.empty()) {
        return "[]\n";
    }
    oss << (compact ? "[" : "[\n");
    for (std::size_t r = 0; r < t.rows.size(); ++r) {
        if (!compact) oss << "  {";
        else oss << "{";
        for (std::size_t c = 0; c < t.columns.size(); ++c) {
            if (c > 0) oss << (compact ? "," : ", ");
            const std::string& col = t.columns[c];
            auto it = t.rows[r].find(col);
            CellValue v = (it != t.rows[r].end()) ? it->second : CellValue::null();
            oss << json_escape(col) << (compact ? ":" : ": ") << v.to_json_string();
        }
        oss << "}";
        if (r + 1 < t.rows.size()) oss << ",";
        if (!compact) oss << "\n";
    }
    oss << "]\n";
    return oss.str();
}

std::string to_csv(const StructuredData& data) {
    if (data.kind == StructuredKind::Empty) return "";
    if (data.kind == StructuredKind::Scalar) return data.scalar.to_display_string() + "\n";

    const Table& t = data.table;
    std::ostringstream oss;
    for (std::size_t c = 0; c < t.columns.size(); ++c) {
        if (c > 0) oss << ",";
        oss << csv_escape(t.columns[c]);
    }
    oss << "\n";
    for (const auto& row : t.rows) {
        for (std::size_t c = 0; c < t.columns.size(); ++c) {
            if (c > 0) oss << ",";
            auto it = row.find(t.columns[c]);
            std::string val = (it != row.end()) ? it->second.to_display_string() : "";
            oss << csv_escape(val);
        }
        oss << "\n";
    }
    return oss.str();
}

// ---------- Parsers ----------

bool parse_json(const std::string& input, StructuredData& out, std::string& err) {
    JsonParser parser(input);
    JsonValue root;
    if (!parser.parse(root, err)) return false;

    if (root.type == JsonValue::Type::Array) {
        Table table;
        bool all_objects = true;
        for (const auto& elem : root.arr_val) {
            if (elem.type != JsonValue::Type::Object) {
                all_objects = false;
                break;
            }
        }
        if (all_objects && !root.arr_val.empty()) {
            std::unordered_set<std::string> seen_cols;
            for (const auto& obj : root.arr_val) {
                Record rec;
                for (const auto& kv : obj.obj_val) {
                    if (seen_cols.insert(kv.first).second) {
                        table.columns.push_back(kv.first);
                    }
                    rec[kv.first] = json_to_cell(kv.second);
                }
                table.rows.push_back(std::move(rec));
            }
        } else if (!root.arr_val.empty()) {
            table.columns = {"value"};
            for (const auto& elem : root.arr_val) {
                Record rec;
                rec["value"] = json_to_cell(elem);
                table.rows.push_back(std::move(rec));
            }
        }
        out = StructuredData::from_table(std::move(table));
        return true;
    }

    if (root.type == JsonValue::Type::Object) {
        Table table;
        Record rec;
        for (const auto& kv : root.obj_val) {
            table.columns.push_back(kv.first);
            rec[kv.first] = json_to_cell(kv.second);
        }
        table.rows.push_back(std::move(rec));
        out = StructuredData::from_table(std::move(table));
        return true;
    }

    out = StructuredData::from_scalar(json_to_cell(root));
    return true;
}

bool parse_csv(const std::string& input, StructuredData& out, bool no_header, std::string& err) {
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> cur_row;
    std::string field;
    bool in_quotes = false;
    bool field_started = false;

    const std::size_t n = input.size();
    for (std::size_t i = 0; i < n; ++i) {
        char c = input[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < n && input[i + 1] == '"') {
                    field.push_back('"');
                    ++i;
                } else {
                    in_quotes = false;
                }
            } else {
                field.push_back(c);
            }
        } else {
            if (c == '"' && !field_started) {
                in_quotes = true;
                field_started = true;
            } else if (c == ',') {
                cur_row.push_back(std::move(field));
                field.clear();
                field_started = false;
            } else if (c == '\r') {
                if (i + 1 < n && input[i + 1] == '\n') ++i;
                cur_row.push_back(std::move(field));
                field.clear();
                field_started = false;
                if (!(cur_row.size() == 1 && cur_row[0].empty())) {
                    rows.push_back(std::move(cur_row));
                }
                cur_row.clear();
            } else if (c == '\n') {
                cur_row.push_back(std::move(field));
                field.clear();
                field_started = false;
                if (!(cur_row.size() == 1 && cur_row[0].empty())) {
                    rows.push_back(std::move(cur_row));
                }
                cur_row.clear();
            } else {
                field.push_back(c);
                field_started = true;
            }
        }
    }

    if (in_quotes) {
        err = "unterminated quoted field in CSV";
        return false;
    }
    if (field_started || !cur_row.empty()) {
        cur_row.push_back(std::move(field));
        if (!(cur_row.size() == 1 && cur_row[0].empty())) {
            rows.push_back(std::move(cur_row));
        }
    }

    Table table;
    if (rows.empty()) {
        out = StructuredData::from_table(std::move(table));
        return true;
    }

    std::size_t data_start = 0;
    if (no_header) {
        for (std::size_t c = 0; c < rows[0].size(); ++c) {
            table.columns.push_back("col" + std::to_string(c + 1));
        }
        data_start = 0;
    } else {
        for (const auto& h : rows[0]) {
            table.columns.push_back(trim_ws(h));
        }
        data_start = 1;
    }

    for (std::size_t r = data_start; r < rows.size(); ++r) {
        Record rec;
        for (std::size_t c = 0; c < table.columns.size(); ++c) {
            std::string val = (c < rows[r].size()) ? trim_ws(rows[r][c]) : "";
            rec[table.columns[c]] = CellValue::infer(val);
        }
        table.rows.push_back(std::move(rec));
    }

    out = StructuredData::from_table(std::move(table));
    return true;
}

// ---------- Detection & Dispatch ----------

bool is_structured_builtin_name(const std::string& name) {
    static const std::unordered_set<std::string> kStructured = {
        "ls-data", "files", "env-data",
        "from-json", "to-json",
        "from-csv", "to-csv",
        "where", "select", "sort-by",
        "first", "last", "count"
    };
    return kStructured.count(name) > 0;
}

bool is_structured_command(const std::vector<std::string>& argv) {
    if (argv.empty()) return false;
    if (is_structured_builtin_name(argv[0])) return true;
    if (argv[0] == "ls") {
        for (std::size_t i = 1; i < argv.size(); ++i) {
            if (argv[i] == "--structured") return true;
        }
    }
    return false;
}

int run_structured_command(const std::vector<std::string>& argv,
                           const PipeValue* input,
                           PipeValue& output,
                           std::string& err) {
    if (argv.empty()) return 0;
    const std::string& cmd = argv[0];

    if (cmd == "ls-data" || cmd == "files" || cmd == "ls") {
        return cmd_ls_data(argv, output, err);
    }
    if (cmd == "env-data") {
        return cmd_env_data(argv, output);
    }
    if (cmd == "from-csv") {
        return cmd_from_csv(argv, input, output, err);
    }
    if (cmd == "to-csv") {
        return cmd_to_csv(input, output, err);
    }
    if (cmd == "from-json") {
        return cmd_from_json(argv, input, output, err);
    }
    if (cmd == "to-json") {
        return cmd_to_json(argv, input, output, err);
    }
    if (cmd == "where") {
        return cmd_where(argv, input, output, err);
    }
    if (cmd == "select") {
        return cmd_select(argv, input, output, err);
    }
    if (cmd == "sort-by") {
        return cmd_sort_by(argv, input, output, err);
    }
    if (cmd == "first") {
        return cmd_slice(argv, input, output, false, err);
    }
    if (cmd == "last") {
        return cmd_slice(argv, input, output, true, err);
    }
    if (cmd == "count") {
        return cmd_count(input, output, err);
    }

    err = "unknown structured command '" + cmd + "'";
    return 127;
}

} // namespace achsh
