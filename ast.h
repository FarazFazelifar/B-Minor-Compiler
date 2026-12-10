#pragma once

#include <memory>
#include <string>
#include <vector>

using namespace std;

enum class Kind {
    End,
    Invalid,
    Identifier,
    Integer,
    Boolean,
    String,
    Character,
    Comment,
    Keyword,
    Operator,
    Separator
};
struct Token {
    Kind kind;
    string text, file;
    int line, col, start, end;
};
struct Error {
    string msg, file;
    int line, col;
};

// AST
struct Node {
    string kind, value, type_annotation;
    int line, col, start, end;
    vector<unique_ptr<Node>> kids;
    Node(string k, Token t)
        : kind(move(k)), value(t.text), line(t.line), col(t.col), start(t.start), end(t.end) {
    }
};