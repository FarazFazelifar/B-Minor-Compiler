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

void Analyzer::diag(int line, int col, int length, const string &severity,
                    const string &message) {
    Diag d;
    d.severity = severity;
    d.message = message;
    d.file = file_;
    d.line = line;
    d.column = col;
    d.length = length;
    diags_.push_back(move(d));
}

// Type of a Type/ArrayType AST node
Type Analyzer::typeFromNode(const Node *n) const {
    Type t;
    if (!n) {
        return t;
    }
    if (n->kind == "Type") {
        t.base = n->value;
    } else if (n->kind == "ArrayType") {
        t.base = "array";
        // Children are [Literal size, Type element], or [Type] when the size is omitted
        size_t j = 0;
        if (j < n->kids.size() && n->kids[j]->kind == "Literal") {
            t.size = stoll(n->kids[j]->value);
            ++j;
        }
        if (j < n->kids.size()) {
            t.elem = n->kids[j]->value;
        }
    }
    return t;
}

// Pass 1: collect every top-level function declaration before any body is entered,
// so that forward references and prototypes resolve
void Analyzer::scanDeclarations(Node *prog) {
    if (!prog) {
        return;
    }
    for (auto &k : prog->kids) {
        Node *n = k.get();
        if (n->kind != "FuncDecl" || n->kids.size() < 2) {
            continue;
        }
        Symbol s;
        s.name = n->value;
        s.kind = SymbolKind::Function;
        s.type = typeFromNode(n->kids[1].get());
        for (size_t j = 2; j < n->kids.size(); ++j) {
            Node *p = n->kids[j].get();
            if (p->kind == "Parameter") {
                s.paramNames.push_back(p->value);
                s.paramTypes.push_back(
                    typeFromNode(p->kids.empty() ? nullptr : p->kids[0].get()));
            } else {
                s.isDefined = true;
            }
        }
        s.isPrototype = !s.isDefined;
        s.defLine = n->line;
        s.defCol = n->col;
        Symbol *old = global_.find(s.name);
        if (!old) {
            global_.declare(move(s));
            continue;
        }
        if (old->kind != SymbolKind::Function) {
            diag(n->line, n->col, n->end - n->start, "error",
                 "'" + s.name + "' is already declared in this scope");
            continue;
        }
        // A prototype and a definition of the same function must agree
        bool same = old->type == s.type && old->paramTypes.size() == s.paramTypes.size();
        for (size_t j = 0; same && j < s.paramTypes.size(); ++j) {
            same = old->paramTypes[j] == s.paramTypes[j];
        }
        if (!same) {
            diag(n->line, n->col, n->end - n->start, "error",
                 "prototype and definition of '" + s.name + "' disagree");
        } else if (old->isDefined && s.isDefined) {
            diag(n->line, n->col, n->end - n->start, "error",
                 "'" + s.name + "' is already declared in this scope");
        } else {
            // Merge prototype and definition into one symbol
            if (!old->isDefined && s.isDefined) {
                old->defLine = n->line;
                old->defCol = n->col;
            }
            old->isDefined = s.isDefined;
            old->isPrototype = !s.isDefined;
        }
    }
}

void Analyzer::run(Node *prog) {
    scanDeclarations(prog);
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