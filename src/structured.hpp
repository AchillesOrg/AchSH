#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

namespace achsh {

enum class ValueType {
    Null,
    Bool,
    Int,
    Float,
    String
};

struct CellValue {
    ValueType type = ValueType::Null;
    bool bool_val = false;
    long long int_val = 0;
    double float_val = 0.0;
    std::string str_val;

    static CellValue null();
    static CellValue boolean(bool b);
    static CellValue integer(long long v);
    static CellValue floating(double v);
    static CellValue string(std::string s);

    // Infers Bool, Int, Float, or String from raw text (e.g. CSV cell or filter value).
    static CellValue infer(const std::string& raw);

    bool is_numeric() const {
        return type == ValueType::Int || type == ValueType::Float;
    }

    double as_double() const {
        if (type == ValueType::Int) return static_cast<double>(int_val);
        if (type == ValueType::Float) return float_val;
        return 0.0;
    }

    std::string to_display_string() const;
    std::string to_json_string() const;
};

using Record = std::unordered_map<std::string, CellValue>;

struct Table {
    std::vector<std::string> columns;
    std::vector<Record> rows;
};

enum class StructuredKind {
    Empty,
    Table,
    Scalar
};

struct StructuredData {
    StructuredKind kind = StructuredKind::Empty;
    Table table;
    CellValue scalar;

    static StructuredData empty();
    static StructuredData from_table(Table t);
    static StructuredData from_scalar(CellValue v);
};

struct PipeValue {
    bool is_structured = false;
    StructuredData data;
    std::string text;

    static PipeValue make_text(std::string t);
    static PipeValue make_structured(StructuredData d);
};

// Rendering & serialization
std::string render_table(const Table& table);
std::string render_structured(const StructuredData& data);
std::string to_json(const StructuredData& data, bool compact = false);
std::string to_csv(const StructuredData& data);

// Parsing
bool parse_json(const std::string& input, StructuredData& out, std::string& err);
bool parse_csv(const std::string& input, StructuredData& out, bool no_header, std::string& err);

// Structured builtin detection & execution
bool is_structured_command(const std::vector<std::string>& argv);
bool is_structured_builtin_name(const std::string& name);

// Executes a structured builtin. Returns exit code (0 on success).
int run_structured_command(const std::vector<std::string>& argv,
                           const PipeValue* input,
                           PipeValue& output,
                           std::string& err);

} // namespace achsh
