#include "semantic.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_set>

static bool isExpression(const string &kind) {
    return kind == "Identifier" || kind == "Literal" || kind == "GroupExpr" ||
           kind == "UnaryExpr" || kind == "BinaryExpr" || kind == "PowerExpr" ||
           kind == "AssignExpr" || kind == "CallExpr" || kind == "IndexExpr" ||
           kind == "PostfixExpr" || kind == "ArrayInit" || kind == "EmptyExpr" ||
           kind == "Error";
}

Analyzer::Analyzer(const vector<Token> &tokens, const vector<Error> &phaseErrors, string file)
    : tokens_(tokens), file_(move(file)) {
    global_.owner = "global";
    global_.beginOffset = 0; // the global scope spans the whole file
    cur_ = &global_;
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
        if (n->kind == "VarDecl" && n->kids.size() >= 2) {
            Symbol s;
            s.name = n->value;
            s.kind = SymbolKind::Variable;
            s.type = typeFromNode(n->kids[1].get());
            s.defLine = n->line;
            s.defCol = n->col;
            s.defStart = n->start;
            s.isInitialized = n->kids.size() >= 3;
            if (!global_.find(s.name)) {
                global_.declare(move(s));
            } else {
                diag(n->line, n->col, n->end - n->start, "error",
                     "'" + s.name + "' is already declared in this scope");
            }
            continue;
        }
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
        s.defStart = n->start;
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

// Resolve one identifier through the full scope chain, innermost scope first.
// `read` distinguishes uses that read the value from plain assignment targets.
Symbol *Analyzer::resolveIdent(const Node &id, bool read) {
    for (Scope *s = cur_; s; s = s->parent) {
        Symbol *sym = s->find(id.value);
        if (!sym) {
            continue;
        }
        // Functions may be referenced before their definition; global variables
        // collecting in the first pass does not make use-before-declaration legal
        if (s == &global_ && sym->kind != SymbolKind::Function && id.start < sym->defStart) {
            diag(id.line, id.col, id.end - id.start, "error",
                 "use of '" + id.value + "' before its declaration");
            return sym;
        }
        sym->refs.push_back({id.line, id.col});
        if (read) {
            sym->isUsed = true;
            // Arrays are zero-initialized by declaration; other scalars are not
            if (sym->kind == SymbolKind::Variable && !sym->isInitialized &&
                sym->type.base != "array") {
                diag(id.line, id.col, id.end - id.start, "warning",
                     "'" + id.value + "' is used before it is initialized");
            }
        }
        return sym;
    }
    diag(id.line, id.col, id.end - id.start, "error", "undeclared symbol '" + id.value + "'");
    return nullptr;
}

// The node an assignment or ++/-- may target, looking through parentheses
static Node *assignableTarget(Node *n) {
    while (n && n->kind == "GroupExpr" && !n->kids.empty()) {
        n = n->kids[0].get();
    }
    if (n && (n->kind == "Identifier" || n->kind == "IndexExpr")) {
        return n;
    }
    return nullptr;
}

// Check a variable's initializer against its declared type. Array initializers
// are checked element by element; sizeless arrays take the initializer's count.
void Analyzer::checkDeclInit(Node *n, Scope *scope) {
    if (n->kids.size() < 3) {
        return;
    }
    Node *init = n->kids[2].get();
    Type dt = typeFromNode(n->kids[1].get());
    if (n->kids[1]->kind == "ArrayType" && init->kind == "ArrayInit") {
        long long count = (long long)init->kids.size();
        if (dt.size == 0) {
            dt.size = count;
            if (Symbol *s = scope->find(n->value)) {
                s->type = dt;
            }
        }
        for (size_t i = 0; i < init->kids.size(); ++i) {
            Type e = typeOf(init->kids[i].get());
            if (!e.isUnknown() && !dt.elem.empty() && e.base != dt.elem) {
                Node &at = *init->kids[i];
                diag(at.line, at.col, at.end - at.start, "error",
                     "element " + to_string(i + 1) + " of '" + n->value + "' expects " +
                         dt.elem + ", got " + e.str());
            }
        }
        if (dt.size > 0 && count > dt.size) {
            diag(init->line, init->col, init->end - init->start, "error",
                 "initializer of '" + n->value + "' has " + to_string(count) +
                     " elements, array holds " + to_string(dt.size));
        }
        return;
    }
    Type it = typeOf(init);
    if (!dt.isUnknown() && !it.isUnknown() && dt != it) {
        diag(init->line, init->col, init->end - init->start, "error",
             "'" + n->value + "' is " + dt.str() + " but initialized " + it.str());
    }
}

// An inner declaration reusing an outer name shadows it; that is a warning,
// while redeclaring the same name in the same scope is an error
void Analyzer::checkShadow(const string &name, const Node &at) {
    for (Scope *s = cur_->parent; s; s = s->parent) {
        if (s->find(name)) {
            diag(at.line, at.col, at.end - at.start, "warning",
                 "'" + name + "' shadows a name from an outer scope");
            return;
        }
    }
}

// The brace token closing the block that opens at or after source offset `from`
const Token *Analyzer::matchingBrace(int from) const {
    int depth = 0;
    bool seen = false;
    for (auto &t : tokens_) {
        if (t.start < from) {
            continue;
        }
        if (t.text == "{") {
            depth++;
            seen = true;
        } else if (t.text == "}") {
            depth--;
            if (seen && depth == 0) {
                return &t;
            }
        }
    }
    return nullptr;
}

// The largest end offset covered by a subtree, for bodies without braces
static int maxEnd(const Node *n) {
    int m = n->end;
    for (auto &k : n->kids) {
        int e = maxEnd(k.get());
        if (e > m) {
            m = e;
        }
    }
    return m;
}

Scope *Analyzer::pushScope(const string &owner, const Node &at, const Node *body) {
    auto s = make_unique<Scope>();
    s->parent = cur_;
    s->depth = cur_->depth + 1;
    s->owner = owner;
    s->beginLine = at.line;
    s->beginCol = at.col;
    s->beginOffset = at.start;
    // The scope ends at the closing brace of its block; a single-statement
    // function body ends after its last token instead
    if (body && body->kind != "BlockStmt") {
        s->endOffset = maxEnd(body);
    } else {
        const Node &block = body ? *body : at;
        if (const Token *z = matchingBrace(block.start)) {
            s->endOffset = z->end;
        }
    }
    Scope *raw = s.get();
    cur_->children.push_back(raw);
    scopePool_.push_back(move(s));
    cur_ = raw;
    return raw;
}

void Analyzer::popScope() {
    cur_ = cur_->parent;
}

// Pass 2: enter every function body in source order, building the lexical scopes
void Analyzer::resolveProgram(Node *prog) {
    if (!prog) {
        return;
    }
    for (auto &k : prog->kids) {
        Node *n = k.get();
        if (n->kind == "VarDecl" && n->kids.size() >= 3) {
            checkDeclInit(n, &global_); // global initializers, in source order
            continue;
        }
        if (n->kind != "FuncDecl" || n->kids.size() < 2) {
            continue;
        }
        Node *body = nullptr;
        for (size_t j = 2; j < n->kids.size(); ++j) {
            if (n->kids[j]->kind != "Parameter") {
                body = n->kids[j].get();
            }
        }
        if (!body) {
            continue; // prototype without a body
        }
        pushScope(n->value, *n, body);
        for (size_t j = 2; j < n->kids.size(); ++j) {
            Node *p = n->kids[j].get();
            if (p->kind != "Parameter") {
                continue;
            }
            Symbol ps;
            ps.name = p->value;
            ps.kind = SymbolKind::Parameter;
            ps.type = typeFromNode(p->kids.empty() ? nullptr : p->kids[0].get());
            ps.isInitialized = true;
            ps.defLine = p->line;
            ps.defCol = p->col;
            ps.defStart = p->start;
            string nm = ps.name;
            checkShadow(nm, *p);
            if (!cur_->declare(move(ps))) {
                diag(p->line, p->col, p->end - p->start, "error",
                     "duplicate parameter '" + nm + "'");
            }
        }
        curFnName_ = n->value;
        curFnRet_ = typeFromNode(n->kids[1].get());
        resolveNode(body);
        curFnName_.clear();
        popScope();
    }
}

// Compute and annotate the type of an expression node
Type Analyzer::typeOf(Node *n) {
    Type t;
    if (!n) {
        return t;
    }
    if (n->kind == "Literal") {
        if (n->value == "true" || n->value == "false") {
            t.base = "boolean";
        } else if (!n->value.empty() && n->value[0] == '\'') {
            t.base = "char";
        } else if (!n->value.empty() && n->value[0] == '"') {
            t.base = "string";
        } else {
            t.base = "integer";
        }
    } else if (n->kind == "Identifier") {
        Symbol *s = resolveIdent(*n);
        if (s) {
            if (s->kind == SymbolKind::Function) {
                t.base = "function"; // functions are not first-class values
            } else {
                t = s->type;
            }
        }
    } else if (n->kind == "GroupExpr" && !n->kids.empty()) {
        t = typeOf(n->kids[0].get());
    } else if (n->kind == "UnaryExpr" && !n->kids.empty()) {
        Type o = typeOf(n->kids[0].get());
        Node &at = *n->kids[0];
        if (n->value == "!") {
            if (!o.isUnknown() && o.base != "boolean") {
                diag(at.line, at.col, at.end - at.start, "error",
                     "'!' requires a boolean operand, got " + o.str());
            }
            t.base = "boolean";
        } else {
            if (!o.isUnknown() && o.base != "integer") {
                diag(at.line, at.col, at.end - at.start, "error",
                     "unary '" + n->value + "' requires an integer operand, got " + o.str());
            }
            t.base = "integer";
        }
    } else if ((n->kind == "BinaryExpr" || n->kind == "PowerExpr") && n->kids.size() >= 2) {
        Type a = typeOf(n->kids[0].get());
        Type b = typeOf(n->kids[1].get());
        const string op = n->value;
        Node &at = *n->kids[0];
        bool arith = op == "+" || op == "-" || op == "*" || op == "/" || op == "%" || op == "^";
        bool ordering = op == "<" || op == ">" || op == "<=" || op == ">=";
        bool logical = op == "&&" || op == "||";
        if (arith || ordering) {
            // B-Minor has no implicit conversions; ordering applies to integers only
            if (!a.isUnknown() && !b.isUnknown() && !(a.base == "integer" && b.base == "integer")) {
                diag(at.line, at.col, at.end - at.start, "error",
                     "'" + op + "' requires integer operands, got " + a.str() + " and " +
                         b.str());
            }
            t.base = ordering ? "boolean" : "integer";
        } else if (logical) {
            if (!a.isUnknown() && !b.isUnknown() && !(a.base == "boolean" && b.base == "boolean")) {
                diag(at.line, at.col, at.end - at.start, "error",
                     "'" + op + "' requires boolean operands, got " + a.str() + " and " +
                         b.str());
            }
            t.base = "boolean";
        } else if (op == "==" || op == "!=") {
            if (!a.isUnknown() && !b.isUnknown()) {
                if (a != b) {
                    diag(at.line, at.col, at.end - at.start, "error",
                         "'" + op + "' requires operands of the same type, got " + a.str() +
                             " and " + b.str());
                } else if (a.base == "array" || a.base == "void" || a.base == "function") {
                    diag(at.line, at.col, at.end - at.start, "error",
                         "'" + op + "' is not defined for " + a.str());
                }
            }
            t.base = "boolean";
        }
    } else if (n->kind == "AssignExpr" && n->kids.size() >= 2) {
        // Assignment requires exactly matching types; there are no conversions
        Type r = typeOf(n->kids[1].get());
        Node *target = assignableTarget(n->kids[0].get());
        if (!target) {
            typeOf(n->kids[0].get());
            diag(n->line, n->col, n->end - n->start, "error",
                 "left-hand side of assignment must be a variable");
        } else if (target->kind == "Identifier") {
            Symbol *s = resolveIdent(*target, false);
            if (s && !r.isUnknown()) {
                if (s->kind == SymbolKind::Function) {
                    diag(target->line, target->col, target->end - target->start, "error",
                         "'" + s->name + "' is a function, not a variable");
                } else if (s->type != r) {
                    diag(target->line, target->col, target->end - target->start, "error",
                         "type mismatch: '" + s->name + "' is " + s->type.str() +
                             " but assigned " + r.str());
                } else {
                    s->isInitialized = true;
                }
            }
            if (s && s->kind != SymbolKind::Function) {
                t = s->type;
            }
        } else {
            Type lt = typeOf(target);
            if (!lt.isUnknown() && !r.isUnknown() && lt != r) {
                diag(target->line, target->col, target->end - target->start, "error",
                     "type mismatch: element is " + lt.str() + " but assigned " + r.str());
            }
            t = lt;
        }
    } else if (n->kind == "IndexExpr" && n->kids.size() >= 2) {
        Type b = typeOf(n->kids[0].get());
        Type ix = typeOf(n->kids[1].get());
        Node &base = *n->kids[0];
        Node &index = *n->kids[1];
        if (!b.isUnknown() && b.base != "array") {
            diag(base.line, base.col, base.end - base.start, "error",
                 "indexing requires an array, got " + b.str());
        }
        if (!ix.isUnknown() && ix.base != "integer") {
            diag(index.line, index.col, index.end - index.start, "error",
                 "array index must be an integer, got " + ix.str());
        }
        // Constant indices are checked against the declared array size
        if (b.base == "array" && b.size > 0 && index.kind == "Literal" && ix.base == "integer") {
            long long v = stoll(index.value);
            if (v < 0 || v >= b.size) {
                diag(index.line, index.col, index.end - index.start, "error",
                     "index " + to_string(v) + " out of bounds for array [" +
                         to_string(b.size) + "]");
            }
        }
        if (b.base == "array") {
            t.base = b.elem;
        }
    } else if (n->kind == "PostfixExpr" && !n->kids.empty()) {
        Node *target = assignableTarget(n->kids[0].get());
        if (!target) {
            typeOf(n->kids[0].get());
            diag(n->line, n->col, n->end - n->start, "error",
                 "operand of '" + n->value + "' must be a variable");
        } else if (target->kind == "Identifier") {
            Symbol *s = resolveIdent(*target, true); // ++ and -- read the old value
            if (s && s->kind != SymbolKind::Function) {
                if (!s->type.isUnknown() && s->type.base != "integer") {
                    diag(target->line, target->col, target->end - target->start, "error",
                         "operand of '" + n->value + "' must be an integer, got " +
                             s->type.str());
                }
                s->isInitialized = true;
            }
        } else {
            Type o = typeOf(target);
            if (!o.isUnknown() && o.base != "integer") {
                diag(target->line, target->col, target->end - target->start, "error",
                     "operand of '" + n->value + "' must be an integer, got " + o.str());
            }
        }
        t.base = "integer";
    } else if (n->kind == "CallExpr" && !n->kids.empty()) {
        if (n->kids[0]->kind == "Identifier") {
            Symbol *fn = resolveIdent(*n->kids[0], true);
            if (fn && fn->kind != SymbolKind::Function) {
                diag(n->kids[0]->line, n->kids[0]->col, n->kids[0]->end - n->kids[0]->start,
                     "error", "'" + fn->name + "' is not a function");
            } else if (fn) {
                size_t nargs = n->kids.size() - 1;
                if (nargs != fn->paramTypes.size()) {
                    diag(n->line, n->col, n->end - n->start, "error",
                         "'" + fn->name + "' expects " + to_string(fn->paramTypes.size()) +
                             " argument(s), got " + to_string(nargs));
                } else {
                    for (size_t i = 1; i < n->kids.size(); ++i) {
                        Type a = typeOf(n->kids[i].get());
                        const Type &want = fn->paramTypes[i - 1];
                        if (!a.isUnknown() && !want.isUnknown() && want != a) {
                            Node &at = *n->kids[i];
                            diag(at.line, at.col, at.end - at.start, "error",
                                 "argument " + to_string(i) + " of '" + fn->name +
                                     "' expects " + want.str() + ", got " + a.str());
                        }
                    }
                }
                t = fn->type; // the call evaluates to the return type
            }
        } else {
            // (f)(1) style: resolve the target, but no signature is available
            Type ct = typeOf(n->kids[0].get());
            if (!ct.isUnknown() && ct.base != "function") {
                diag(n->kids[0]->line, n->kids[0]->col,
                     n->kids[0]->end - n->kids[0]->start, "error",
                     "call target is not a function");
            }
            for (size_t i = 1; i < n->kids.size(); ++i) {
                typeOf(n->kids[i].get());
            }
        }
    } else {
        // Kinds whose rules come in later passes still resolve their contents
        for (auto &k : n->kids) {
            typeOf(k.get());
        }
    }
    n->type_annotation = t.str();
    return t;
}

// Walk statements, opening a scope for every block and registering local declarations
void Analyzer::resolveNode(Node *n) {
    if (!n) {
        return;
    }
    if (n->kind == "BlockStmt") {
        pushScope("block", *n, nullptr);
        for (auto &k : n->kids) {
            resolveNode(k.get());
        }
        popScope();
        return;
    }
    if (n->kind == "VarDecl" && n->kids.size() >= 2) {
        Symbol s;
        s.name = n->value;
        s.kind = SymbolKind::Variable;
        s.type = typeFromNode(n->kids[1].get());
        s.defLine = n->line;
        s.defCol = n->col;
        s.defStart = n->start;
        s.isInitialized = n->kids.size() >= 3;
        string nm = s.name;
        checkShadow(nm, *n);
        if (!cur_->declare(move(s))) {
            diag(n->line, n->col, n->end - n->start, "error",
                 "'" + nm + "' is already declared in this scope");
        }
        if (n->kids.size() >= 3) {
            checkDeclInit(n, cur_); // the initializer sees the new declaration
        }
        return;
    }
    if (n->kind == "IfStmt" && n->kids.size() >= 2) {
        Type c = typeOf(n->kids[0].get());
        if (!c.isUnknown() && c.base != "boolean") {
            Node &at = *n->kids[0];
            diag(at.line, at.col, at.end - at.start, "error",
                 "if condition must be boolean, got " + c.str());
        }
        resolveNode(n->kids[1].get());
        if (n->kids.size() >= 3) {
            resolveNode(n->kids[2].get());
        }
        return;
    }
    if (n->kind == "ForStmt" && n->kids.size() >= 4) {
        resolveNode(n->kids[0].get()); // initializer
        if (n->kids[1]->kind != "EmptyExpr") {
            Type c = typeOf(n->kids[1].get());
            if (!c.isUnknown() && c.base != "boolean") {
                Node &at = *n->kids[1];
                diag(at.line, at.col, at.end - at.start, "error",
                     "for condition must be boolean, got " + c.str());
            }
        }
        resolveNode(n->kids[2].get()); // step
        resolveNode(n->kids[3].get()); // body
        return;
    }
    if (n->kind == "ReturnStmt") {
        if (n->kids.empty()) {
            if (!curFnRet_.isUnknown() && curFnRet_.base != "void") {
                diag(n->line, n->col, n->end - n->start, "error",
                     "return without a value in function '" + curFnName_ + "'");
            }
            return;
        }
        Type t = typeOf(n->kids[0].get());
        if (!curFnRet_.isUnknown() && !t.isUnknown()) {
            Node &at = *n->kids[0];
            if (curFnRet_.base == "void") {
                diag(at.line, at.col, at.end - at.start, "error",
                     "return value in void function '" + curFnName_ + "'");
            } else if (curFnRet_ != t) {
                diag(at.line, at.col, at.end - at.start, "error",
                     "return in '" + curFnName_ + "' expects " + curFnRet_.str() + ", got " +
                         t.str());
            }
        }
        return;
    }
    if (isExpression(n->kind)) {
        typeOf(n);
        return;
    }
    for (auto &k : n->kids) {
        resolveNode(k.get());
    }
}

void Analyzer::run(Node *prog) {
    root_ = prog;
    scanDeclarations(prog);
    resolveProgram(prog);
    reportUnused();
    dedupDiags();
}

// A single mistake must not produce several identical reports; unknown operand
// types already suppress downstream mismatches, this drops exact repeats
void Analyzer::dedupDiags() {
    vector<Diag> out;
    for (auto &d : diags_) {
        bool dup = false;
        for (auto &o : out) {
            if (o.severity == d.severity && o.message == d.message && o.line == d.line &&
                o.column == d.column && o.length == d.length) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            out.push_back(d);
        }
    }
    diags_ = move(out);
}

static string jstr(const string &s) {
    string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') {
            r += '\\';
        }
        r += c;
    }
    return r + "\"";
}

static const char *kindName(SymbolKind k) {
    switch (k) {
    case SymbolKind::Variable:
        return "variable";
    case SymbolKind::Function:
        return "function";
    case SymbolKind::Parameter:
        return "parameter";
    }
    return "variable";
}

string Analyzer::symbolsJson() const {
    auto symJson = [](const Symbol &s) {
        string r = "{\"name\":" + jstr(s.name) + ",\"kind\":" + jstr(kindName(s.kind)) +
                   ",\"type\":" + jstr(s.type.str()) + ",\"definition_line\":" +
                   to_string(s.defLine) + ",\"definition_column\":" + to_string(s.defCol) +
                   ",\"references\":[";
        for (size_t i = 0; i < s.refs.size(); ++i) {
            if (i) {
                r += ",";
            }
            r += "{\"line\":" + to_string(s.refs[i].first) + ",\"column\":" +
                 to_string(s.refs[i].second) + "}";
        }
        r += "],\"signature\":";
        if (s.kind == SymbolKind::Function) {
            r += "{\"parameters\":[";
            for (size_t i = 0; i < s.paramTypes.size(); ++i) {
                if (i) {
                    r += ",";
                }
                r += jstr(s.paramTypes[i].str());
            }
            r += "],\"returns\":" + jstr(s.type.str()) + "}";
        } else {
            r += "null";
        }
        r += ",\"is_initialized\":" + string(s.isInitialized ? "true" : "false");
        r += ",\"is_used\":" + string(s.isUsed ? "true" : "false") + "}";
        return r;
    };
    auto scopeJson = [&](const Scope &sc) {
        string r = "{\"owner\":" + jstr(sc.owner) + ",\"depth\":" + to_string(sc.depth) +
                   ",\"line\":" + to_string(sc.beginLine) + ",\"column\":" + to_string(sc.beginCol) +
                   ",\"symbols\":[";
        for (size_t i = 0; i < sc.syms.size(); ++i) {
            if (i) {
                r += ",";
            }
            r += symJson(sc.syms[i]);
        }
        return r + "]}";
    };
    string r = "{\"file\":" + jstr(file_) + ",\"scopes\":[" + scopeJson(global_);
    for (auto &sc : scopePool_) {
        r += "," + scopeJson(*sc);
    }
    return r + "]}";
}

// The innermost scope whose source span contains the offset
Scope *Analyzer::scopeAt(int offset) {
    Scope *best = &global_;
    for (auto &sc : scopePool_) {
        if (sc->beginOffset <= offset && (sc->endOffset < 0 || offset < sc->endOffset)) {
            if (sc->depth > best->depth ||
                (sc->depth == best->depth && sc->beginOffset > best->beginOffset)) {
                best = sc.get();
            }
        }
    }
    return best;
}

// Case-insensitive prefix match, or the prefix letters appearing in order
// (fuzzy) somewhere in the name
static bool matches(const string &name, const string &prefix) {
    if (prefix.empty()) {
        return true;
    }
    string n = name, p = prefix;
    transform(n.begin(), n.end(), n.begin(), ::tolower);
    transform(p.begin(), p.end(), p.begin(), ::tolower);
    if (n.compare(0, p.size(), p) == 0) {
        return true;
    }
    size_t i = 0;
    for (char c : n) {
        if (i < p.size() && c == p[i]) {
            ++i;
        }
    }
    return i == p.size();
}

// The innermost call whose argument list contains the offset
static Node *findCallAt(Node *n, int offset) {
    Node *best = nullptr;
    if (n->kind == "CallExpr" && n->kids.size() > 1 && offset > n->kids[0]->end &&
        offset < n->end) {
        best = n;
    }
    for (auto &k : n->kids) {
        Node *c = findCallAt(k.get(), offset);
        if (c) {
            best = c;
        }
    }
    return best;
}

string Analyzer::completeJson(int line, int col, int offset, const string &src) {
    // The identifier being typed at the cursor
    int b = offset;
    while (b > 0 && (isalnum((unsigned char)src[b - 1]) || src[b - 1] == '_')) {
        --b;
    }
    string prefix = src.substr(b, offset - b);
    // A declaration after ":" or after "function" expects a type name; the
    // word before the prefix decides, not the prefix itself
    int w = b;
    while (w > 0 && isspace((unsigned char)src[w - 1])) {
        --w;
    }
    bool typeCtx = w > 0 && src[w - 1] == ':';
    if (!typeCtx) {
        int e = w;
        while (e > 0 && (isalnum((unsigned char)src[e - 1]) || src[e - 1] == '_')) {
            --e;
        }
        typeCtx = src.compare(e, w - e, "function") == 0;
    }

    struct Item {
        int rank; // prefix match and type match before the rest
        string name, kind, type;
    };
    vector<Item> items;
    // Inside a call's argument list, the expected parameter type ranks
    // matching symbols higher and is reported as a hint
    string expected;
    if (!typeCtx && root_) {
        if (Node *call = findCallAt(root_, offset)) {
            int argIdx = 0;
            for (size_t i = 1; i < call->kids.size(); ++i) {
                if (call->kids[i]->start < offset) {
                    ++argIdx;
                }
            }
            Node *callee = call->kids[0].get();
            if (callee->kind == "Identifier") {
                const Symbol *fn = nullptr;
                for (Scope *s = scopeAt(offset); s && !fn; s = s->parent) {
                    fn = s->find(callee->value);
                }
                if (fn && fn->kind == SymbolKind::Function &&
                    argIdx < (int)fn->paramTypes.size()) {
                    expected = fn->paramTypes[argIdx].str();
                }
            }
        }
    }
    if (typeCtx) {
        static const vector<string> types = {"array", "boolean", "char", "function", "integer",
                                             "string"};
        string p = prefix;
        transform(p.begin(), p.end(), p.begin(), ::tolower);
        for (auto &t : types) {
            if (!matches(t, prefix)) {
                continue;
            }
            string tl = t;
            transform(tl.begin(), tl.end(), tl.begin(), ::tolower);
            items.push_back({tl.compare(0, p.size(), p) == 0 ? 0 : 1, t, "type", t});
        }
    } else {
        const Scope *scope = scopeAt(offset);
        unordered_set<string> seen;
        for (const Scope *s = scope; s; s = s->parent) {
            for (auto &sym : s->syms) {
                // Variables declared later in the file are not visible yet;
                // functions are, they can be called before their definition
                if (sym.kind != SymbolKind::Function && sym.defStart > offset) {
                    continue;
                }
                if (seen.count(sym.name) || !matches(sym.name, prefix)) {
                    continue;
                }
                seen.insert(sym.name);
                string n = sym.name;
                transform(n.begin(), n.end(), n.begin(), ::tolower);
                string p = prefix;
                transform(p.begin(), p.end(), p.begin(), ::tolower);
                bool typeOk = expected.empty() || sym.type.str() == expected;
                items.push_back({(n.compare(0, p.size(), p) == 0 ? 0 : 2) + (typeOk ? 0 : 1),
                                 sym.name, kindName(sym.kind), sym.type.str()});
            }
        }
    }
    stable_sort(items.begin(), items.end(), [](const Item &a, const Item &b) {
        return a.rank < b.rank || (a.rank == b.rank && a.name < b.name);
    });

    string r = "{\"file\":" + jstr(file_) + ",\"line\":" + to_string(line) + ",\"column\":" +
               to_string(col) + ",\"context\":" + jstr(typeCtx ? "type" : "identifier") +
               ",\"expected\":" + (expected.empty() ? "null" : jstr(expected)) +
               ",\"completions\":[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) {
            r += ",";
        }
        r += "{\"name\":" + jstr(items[i].name) + ",\"kind\":" + jstr(items[i].kind) +
             ",\"type\":" + jstr(items[i].type) + "}";
    }
    return r + "]}";
}

string Analyzer::hoverJson(int line, int col, int offset, const string &src) {
    // The identifier under the cursor, in the scope open at that position
    int b = offset;
    while (b > 0 && (isalnum((unsigned char)src[b - 1]) || src[b - 1] == '_')) {
        --b;
    }
    int e = offset;
    while (e < (int)src.size() && (isalnum((unsigned char)src[e]) || src[e] == '_')) {
        ++e;
    }
    string name = src.substr(b, e - b);
    string r = "{\"file\":" + jstr(file_) + ",\"line\":" + to_string(line) + ",\"column\":" +
               to_string(col) + ",\"name\":" + jstr(name) + ",";
    const Symbol *sym = nullptr;
    for (Scope *s = scopeAt(offset); s && !sym; s = s->parent) {
        sym = s->find(name);
    }
    if (!sym) {
        return r + "\"resolved\":false}";
    }
    r += "\"resolved\":true,\"kind\":" + jstr(kindName(sym->kind)) + ",\"type\":" +
         jstr(sym->type.str()) + ",\"definition_line\":" + to_string(sym->defLine) +
         ",\"definition_column\":" + to_string(sym->defCol) + ",\"references\":[";
    for (size_t i = 0; i < sym->refs.size(); ++i) {
        if (i) {
            r += ",";
        }
        r += "{\"line\":" + to_string(sym->refs[i].first) + ",\"column\":" +
             to_string(sym->refs[i].second) + "}";
    }
    r += "],\"signature\":";
    if (sym->kind == SymbolKind::Function) {
        r += "{\"parameters\":[";
        for (size_t i = 0; i < sym->paramTypes.size(); ++i) {
            if (i) {
                r += ",";
            }
            r += jstr(sym->paramTypes[i].str());
        }
        r += "],\"returns\":" + jstr(sym->type.str()) + "}";
    } else {
        r += "null";
    }
    r += ",\"is_initialized\":" + string(sym->isInitialized ? "true" : "false");
    r += ",\"is_used\":" + string(sym->isUsed ? "true" : "false") + "}";
    return r;
}

// Variables that are declared but never read are reported as info
void Analyzer::reportUnused() {
    auto report = [this](Scope &sc) {
        for (auto &s : sc.syms) {
            if (s.kind == SymbolKind::Variable && !s.isUsed) {
                diag(s.defLine, s.defCol, (int)s.name.size(), "info",
                     "'" + s.name + "' is declared but never read");
            }
        }
    };
    report(global_);
    for (auto &sc : scopePool_) {
        report(*sc);
    }
}

string Type::str() const {
    if (base == "array") {
        return "array [" + (size > 0 ? to_string(size) : string()) + "] " + elem;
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