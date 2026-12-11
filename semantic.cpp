#include "semantic.h"

Analyzer::Analyzer(const vector<Token> &tokens, const vector<Error> &phaseErrors, string file)
    : tokens_(tokens), file_(move(file)) {
    // Lexer and parser errors become part of the unified diagnostic system
    for (auto &e : phaseErrors) {
        Diag d;
        d.severity = "error";
        d.message = e.msg;
        d.file = e.file.empty() ? file_ : e.file;
        d.line = e.line;
        d.column = e.col;
        d.length = lengthAt(e.line, e.col);
        diags_.push_back(move(d));
    }
}

// Length of the token at a source position, for the diagnostic span
int Analyzer::lengthAt(int line, int col) const {
    for (auto &t : tokens_) {
        if (t.line == line && t.col == col) {
            return t.end - t.start;
        }
        if (t.line > line) {
            break;
        }
    }
    return 1;
}

void Analyzer::run(Node *prog) {
    // Semantic passes are added on top of this entry point
    (void)prog;
}

string Type::str() const {
    if (base == "array") {
        return "array [" + to_string(size) + "] " + elem;
    }
    return base;
}

Symbol *Scope::find(const string &name) {
    for (auto &s : syms) {
        if (s.name == name) {
            return &s;
        }
    }
    return nullptr;
}

bool Scope::declare(Symbol s) {
    if (find(s.name)) {
        return false;
    }
    syms.push_back(move(s));
    return true;
}