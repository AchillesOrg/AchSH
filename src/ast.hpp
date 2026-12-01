#pragma once

#include "token.hpp"
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace kilnsh {

enum class RedirKind {
    In,        // <
    Out,       // >
    Append,    // >>
    ErrOut,    // 2>
    ErrAppend  // 2>>
};

struct Redirection {
    RedirKind kind;
    Word target;
};

struct SimpleCommand {
    std::vector<Word> args;
    std::vector<Redirection> redirs;
    int line = 1;
};

struct Pipeline {
    std::vector<SimpleCommand> commands;
    bool background = false;
    int line = 1;
};

enum class NodeKind {
    Sequence,
    AndOr,
    Pipeline,
    If,
    For,
    FunctionDef
};

struct AstNode {
    NodeKind kind;
    int line = 1;
    virtual ~AstNode() = default;
protected:
    explicit AstNode(NodeKind k, int ln = 1) : kind(k), line(ln) {}
};

using NodePtr = std::shared_ptr<AstNode>;

struct SequenceNode : AstNode {
    std::vector<NodePtr> statements;
    explicit SequenceNode(int ln = 1) : AstNode(NodeKind::Sequence, ln) {}
};

enum class LogicOp {
    And, // &&
    Or   // ||
};

struct AndOrNode : AstNode {
    NodePtr left;
    LogicOp op;
    NodePtr right;
    AndOrNode(NodePtr l, LogicOp o, NodePtr r, int ln = 1)
        : AstNode(NodeKind::AndOr, ln), left(std::move(l)), op(o), right(std::move(r)) {}
};

struct PipelineNode : AstNode {
    Pipeline pipeline;
    explicit PipelineNode(Pipeline p)
        : AstNode(NodeKind::Pipeline, p.line), pipeline(std::move(p)) {}
};

struct IfNode : AstNode {
    std::vector<std::pair<NodePtr, NodePtr>> branches; // (condition, body) for if / elif
    NodePtr else_body;
    explicit IfNode(int ln = 1) : AstNode(NodeKind::If, ln) {}
};

struct ForNode : AstNode {
    std::string var_name;
    std::vector<Word> items;
    NodePtr body;
    explicit ForNode(int ln = 1) : AstNode(NodeKind::For, ln) {}
};

struct FunctionDefNode : AstNode {
    std::string name;
    NodePtr body;
    FunctionDefNode(std::string n, NodePtr b, int ln = 1)
        : AstNode(NodeKind::FunctionDef, ln), name(std::move(n)), body(std::move(b)) {}
};

} // namespace kilnsh
