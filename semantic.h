#pragma once

#include "ast.h"

#include <string>
#include <vector>

using namespace std;

// B-Minor type system
struct Type {
    string base;    // integer | boolean | char | string | array | void | function | unknown
    long long size; // element count when base == "array"
    string elem;    // element type when base == "array" (elements are always atomic)
    Type() : base("unknown"), size(0) {}
    bool isArray() const {
        return base == "array";
    }
    bool isUnknown() const {
        return base == "unknown";
    }
    bool operator==(const Type &o) const {
        return base == o.base && size == o.size && elem == o.elem;
    }
    bool operator!=(const Type &o) const {
        return !(*this == o);
    }
    string str() const;
};

enum class SymbolKind { Variable, Function, Parameter };

struct Symbol {
    string name;
    SymbolKind kind = SymbolKind::Variable;
    Type type;                    // declared type; functions: return type
    vector<string> paramNames;    // functions only
    vector<Type> paramTypes;      // functions only
    int defLine = 0, defCol = 0;  // declaration location
    int defStart = -1;            // source offset of the declaration, for use-before-declaration
    vector<pair<int, int>> refs;  // (line, column) of every use
    bool isInitialized = false;   // assigned or zero-initialized
    bool isUsed = false;          // read at least once
    bool isPrototype = false;     // function introduced by a prototype only
    bool isDefined = false;       // function body seen
};

struct Scope {
    Scope *parent = nullptr;
    vector<Scope *> children;
    vector<Symbol> syms;
    int depth = 0;
    int beginLine = 0, beginCol = 0; // position where the scope opens
    int beginOffset = -1, endOffset = -1; // source span; endOffset -1 means "to end of file"
    string owner;                    // "global" | function name | "block"
    Symbol *find(const string &name);
    bool declare(Symbol s); // false when the name already exists in this scope
};

// Structured diagnostic; the single reporting format of every phase
struct Diag {
    string severity; // error | warning | info
    string message;
    string file;
    int line = 0, column = 0, length = 0;
};

// Phase 2 semantic analyzer: symbol table, type checking, diagnostics
class Analyzer {
  public:
    Analyzer(const vector<Token> &tokens, const vector<Error> &phaseErrors, string file);
    void run(Node *prog);
    const vector<Diag> &diags() const {
        return diags_;
    }
    // The symbol table as JSON: one entry per scope, innermost data per symbol
    string symbolsJson() const;
    // Scope-aware completion suggestions at a source offset
    string completeJson(int line, int col, int offset, const string &src);
    // Symbol information for the identifier under a source offset
    string hoverJson(int line, int col, int offset, const string &src);

  private:
    int lengthAt(int line, int col) const;
    void scanDeclarations(Node *prog);
    void resolveProgram(Node *prog);
    void reportUnused();
    void dedupDiags();
    void resolveNode(Node *n);
    Scope *pushScope(const string &owner, const Node &at, const Node *body);
    void popScope();
    const Token *matchingBrace(int from) const;
    Scope *scopeAt(int offset);
    void checkDeclInit(Node *n, Scope *scope);
    Symbol *resolveIdent(const Node &id, bool read = true);
    void checkShadow(const string &name, const Node &at);
    Type typeOf(Node *n);
    Type typeFromNode(const Node *n) const;
    void diag(int line, int col, int length, const string &severity, const string &message);
    const vector<Token> &tokens_;
    string file_;
    Node *root_ = nullptr;
    vector<Diag> diags_;
    Scope global_;
    vector<unique_ptr<Scope>> scopePool_;
    Scope *cur_ = nullptr;
    // Enclosing function while resolving a body, by value because Scope::syms
    // is a vector and declaring can invalidate Symbol pointers
    string curFnName_;
    Type curFnRet_;
};