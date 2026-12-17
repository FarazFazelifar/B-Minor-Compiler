#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "ast.h"
#include "semantic.h"

using namespace std;

// Lexing
class Lexer {
    string src, file;
    size_t pos = 0, utf8End = 0;
    int line = 1, col = 1;
    bool done() const {
        return pos >= src.size();
    }
    char peek(size_t n = 0) const {
        if (pos + n < src.size()) {
            return src[pos + n];
        } else {
            return '\0';
        }
    }
    int utf8Length() const {
        unsigned char lead = (unsigned char)peek();
        int n;
        if (lead >= 0xC2 && lead <= 0xDF) {
            n = 2;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            n = 3;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            n = 4;
        } else {
            n = 1;
        }
        if (pos + n > src.size()) {
            return 1;
        }
        for (int j = 1; j < n; ++j) {
            unsigned char b = (unsigned char)peek(j);
            if (b < 0x80 || b > 0xBF ||
                (j == 1 && ((lead == 0xE0 && b < 0xA0) || (lead == 0xED && b >= 0xA0) ||
                            (lead == 0xF0 && b < 0x90) || (lead == 0xF4 && b >= 0x90)))) {
                return 1;
            }
        }
        return n;
    }
    char take() {
        if (done()) {
            return '\0';
        }
        bool continuation = pos < utf8End;
        if (!continuation) {
            utf8End = pos + utf8Length();
        }
        char c = src[pos++];
        if (c == '\r' || (c == '\n' && (pos < 2 || src[pos - 2] != '\r'))) {
            ++line;
            col = 1;
        } else if (c != '\n' && !continuation) {
            ++col;
        }
        return c;
    }

  public:
    vector<Token> tokens;
    vector<Error> errors;
    Lexer(string s, string f) : src(move(s)), file(move(f)) {
    }
    vector<Token> run() {
        // Keywords
        static const unordered_set<string> words = {
            "array",   "boolean", "char",   "else",   "false", "for",  "function", "if",
            "integer", "print",   "return", "string", "true",  "void", "while"};
        while (!done()) {
            // Whitespace
            if (isspace((unsigned char)peek())) {
                take();
                continue;
            }
            // Token position
            int st = (int)pos, ln = line, cl = col;
            char c = peek();
            Kind k = Kind::Invalid;

            // Words
            if (isalpha((unsigned char)c) || c == '_') {
                take();
                while (isalnum((unsigned char)peek()) || peek() == '_') {
                    take();
                }
                string t = src.substr(st, pos - st);
                if (t.size() > 256) {
                    errors.push_back({"identifier exceeds 256 characters", file, ln, cl});
                }
                if (t == "true" || t == "false") {
                    k = Kind::Boolean;
                } else if (words.count(t)) {
                    k = Kind::Keyword;
                } else {
                    k = Kind::Identifier;
                }
            } else if (isdigit((unsigned char)c)) {
                // Integers
                take();
                while (isdigit((unsigned char)peek())) {
                    take();
                }
                k = Kind::Integer;
            } else if (c == '"' || c == '\'') {
                // Literals
                char q = take();
                if (q == '"') {
                    k = Kind::String;
                } else {
                    k = Kind::Character;
                }
                bool closed = false, validChar = true;
                size_t literalLen = 0;
                while (!done() && peek() != '\n' && peek() != '\r') {
                    char x = take();
                    if (x == q) {
                        closed = true;
                        break;
                    }
                    if ((static_cast<unsigned char>(x) & 0xC0) != 0x80) {
                        ++literalLen;
                    }
                    if (q == '\'' && static_cast<unsigned char>(x) >= 128) {
                        validChar = false;
                    }
                    if (x == '\\' && !done() && peek() != '\n' && peek() != '\r') {
                        char escaped = take();
                        if (q == '\'' && static_cast<unsigned char>(escaped) >= 128) {
                            validChar = false;
                        }
                    }
                }
                // Literal validation
                if (!closed) {
                    k = Kind::Invalid;
                    if (q == '"') {
                        errors.push_back({"unterminated string literal", file, ln, cl});
                    } else {
                        errors.push_back({"unterminated character literal", file, ln, cl});
                    }
                } else if (q == '\'' && (!validChar || literalLen != 1)) {
                    k = Kind::Invalid;
                    errors.push_back({"character literal must contain exactly one ASCII character",
                                      file, ln, cl});
                } else if (q == '"' && literalLen > 256) {
                    errors.push_back({"string literal exceeds 256 characters", file, ln, cl});
                }
            } else if (c == '/' && peek(1) == '/') {
                // Line comments
                take();
                take();
                while (!done() && peek() != '\n' && peek() != '\r') {
                    take();
                }
                k = Kind::Comment;
            } else if (c == '/' && peek(1) == '*') {
                // Block comments
                take();
                take();
                bool closed = false;
                while (!done()) {
                    if (peek() == '*' && peek(1) == '/') {
                        take();
                        take();
                        closed = true;
                        break;
                    }
                    take();
                }
                if (closed) {
                    k = Kind::Comment;
                } else {
                    k = Kind::Invalid;
                    errors.push_back({"unterminated block comment", file, ln, cl});
                }
            } else {
                // Operators and separators
                string two;
                two += c;
                two += peek(1);
                static const unordered_set<string> pairs = {
                    "==", "!=", "<=", ">=", "++", "--", "&&", "||"};
                if (pairs.count(two)) {
                    take();
                    take();
                    k = Kind::Operator;
                } else if (string("+-*/%=<>!^=").find(c) != string::npos) {
                    take();
                    k = Kind::Operator;
                } else if (string("(){}[];,:?.").find(c) != string::npos) {
                    take();
                    k = Kind::Separator;
                } else {
                    // Invalid characters
                    int n = utf8Length();
                    for (int j = 0; j < n; ++j) {
                        take();
                    }
                    errors.push_back(
                        {"invalid character '" + src.substr(st, pos - st) + "'", file, ln, cl});
                }
            }
            // Token storage
            tokens.push_back({k, src.substr(st, pos - st), file, ln, cl, st, (int)pos});
        }
        // End marker
        tokens.push_back({Kind::End, "", file, line, col, (int)pos, (int)pos});
        return tokens;
    }
};

// Parsing
class Parser {
    vector<Token> &t;
    size_t i = 0;

    Token &cur() {
        return t[min(i, t.size() - 1)];
    }

    Token take() {
        Token x = cur();
        if (cur().kind != Kind::End) {
            ++i;
        }
        return x;
    }

    bool is(const string &s) {
        return cur().text == s;
    }

    bool accept(const string &s) {
        if (is(s)) {
            take();
            return true;
        }
        return false;
    }

    unique_ptr<Node> node(string k, Token x) {
        return make_unique<Node>(move(k), move(x));
    }

    void error(string m) {
        errors.push_back({move(m), cur().file, cur().line, cur().col});
    }

    Token need(const string &s) {
        if (is(s)) {
            return take();
        }
        error("expected '" + s + "'");
        return cur();
    }

    void sync() {
        size_t old = i;
        while (cur().kind != Kind::End && !is(";") && !is("}") && !is("if") && !is("return")) {
            take();
        }
        if (is(";")) {
            take();
        }
        if (i == old && cur().kind != Kind::End) {
            take();
        }
    }

    bool atomType() {
        return is("integer") || is("boolean") || is("char") || is("string");
    }

    unique_ptr<Node> type(bool allowArray = true) {
        Token a = cur();
        if (atomType()) {
            take();
            return node("Type", a);
        }
        if (accept("array")) {
            if (!allowArray) {
                error("function return type must be atomic or void");
            }
            auto n = node("ArrayType", a);
            need("[");
            if (cur().kind == Kind::Integer) {
                n->kids.push_back(node("Literal", take()));
            }
            need("]");
            if (atomType()) {
                Token el = take();
                n->kids.push_back(node("Type", el));
            } else {
                error("expected array element type");
            }
            return n;
        }
        error("expected type");
        return node("Error", a);
    }

    unique_ptr<Node> returnType() {
        if (is("void")) {
            Token a = take();
            return node("Type", a);
        }
        return type(false);
    }

    bool declarationStart() {
        return cur().kind == Kind::Identifier && i + 1 < t.size() && (t[i + 1].text == ":");
    }

    unique_ptr<Node> arrayInit() {
        Token a = need("{");
        auto n = node("ArrayInit", a);
        if (!is("}")) {
            n->kids.push_back(expr());
            while (accept(",")) {
                if (is("}")) {
                    error("expected array initializer element");
                    break;
                }
                n->kids.push_back(expr());
            }
        }
        Token z = need("}");
        n->end = z.end;
        return n;
    }

    unique_ptr<Node> declaration() {
        Token name = take();
        auto id = node("Identifier", name);
        need(":");
        if (accept("function")) {
            auto f = node("FuncDecl", name);
            f->kids.push_back(move(id));
            f->kids.push_back(returnType());
            need("(");
            if (!is(")")) {
                do {
                    Token p = cur();
                    if (cur().kind != Kind::Identifier) {
                        error("expected parameter name");
                        break;
                    }
                    take();
                    auto param = node("Parameter", p);
                    need(":");
                    param->kids.push_back(type());
                    f->kids.push_back(move(param));
                } while (accept(","));
            }
            need(")");
            if (accept("=")) {
                f->kids.push_back(stmt());
            } else {
                need(";");
            }
            return f;
        }
        auto v = node("VarDecl", name);
        v->kids.push_back(move(id));
        v->kids.push_back(type());
        if (accept("=")) {
            if (v->kids.back()->kind == "ArrayType" && is("{")) {
                v->kids.push_back(arrayInit());
            } else {
                v->kids.push_back(expr());
            }
        }
        need(";");
        return v;
    }

    int precedence(const string &op) {
        if (op == "=") {
            return 1;
        }
        if (op == "||") {
            return 2;
        }
        if (op == "&&") {
            return 3;
        }
        if (op == "==" || op == "!=") {
            return 4;
        }
        if (op == "<" || op == ">" || op == "<=" || op == ">=") {
            return 5;
        }
        if (op == "+" || op == "-") {
            return 6;
        }
        if (op == "*" || op == "/" || op == "%") {
            return 7;
        }
        if (op == "^") {
            return 8;
        }
        return 0;
    }

    unique_ptr<Node> expr(int minp = 1) {
        // Missing expression
        if (is(";") || is(")") || is("]") || is("}") || is(",")) {
            error("expected expression");
            return node("Error", cur());
        }
        // Primary and unary expressions
        Token a = take();
        unique_ptr<Node> left;
        if (a.kind == Kind::Identifier) {
            left = node("Identifier", a);
        } else if (a.kind == Kind::Integer || a.kind == Kind::Boolean || a.kind == Kind::String ||
                   a.kind == Kind::Character) {
            left = node("Literal", a);
        } else if (a.text == "(") {
            left = node("GroupExpr", a);
            left->kids.push_back(expr());
            Token z = need(")");
            left->end = z.end;
        } else if (a.text == "!" || a.text == "-" || a.text == "+") {
            left = node("UnaryExpr", a);
            left->kids.push_back(expr(9));
        } else {
            errors.push_back({"expected expression", a.file, a.line, a.col});
            left = node("Error", a);
        }
        while (true) {
            // Function calls
            if (is("(") && 12 >= minp) {
                Token op = take();
                auto n = node("CallExpr", op);
                n->line = left->line;
                n->col = left->col;
                n->start = left->start;
                n->kids.push_back(move(left));
                if (!is(")")) {
                    do {
                        n->kids.push_back(expr());
                    } while (accept(","));
                }
                Token z = need(")");
                n->end = z.end;
                left = move(n);
                continue;
            }
            // Array indexing
            if (is("[") && 12 >= minp) {
                Token op = take();
                auto n = node("IndexExpr", op);
                n->line = left->line;
                n->col = left->col;
                n->start = left->start;
                n->kids.push_back(move(left));
                n->kids.push_back(expr());
                Token z = need("]");
                n->end = z.end;
                left = move(n);
                continue;
            }
            // Postfix operators
            if ((is("++") || is("--")) && 11 >= minp) {
                Token op = take();
                auto n = node("PostfixExpr", op);
                n->line = left->line;
                n->col = left->col;
                n->start = left->start;
                n->kids.push_back(move(left));
                left = move(n);
                continue;
            }
            // Binary operators
            string op = cur().text;
            int p = precedence(op);
            if (!p || p < minp) {
                break;
            }
            Token oper = take();
            string kind;
            if (p == 1) {
                kind = "AssignExpr";
            } else if (p == 8) {
                kind = "PowerExpr";
            } else {
                kind = "BinaryExpr";
            }
            auto n = node(kind, oper);
            n->line = left->line;
            n->col = left->col;
            n->start = left->start;
            n->kids.push_back(move(left));
            // Associativity
            if (p == 1 || p == 8) {
                n->kids.push_back(expr(p));
            } else {
                n->kids.push_back(expr(p + 1));
            }
            left = move(n);
        }
        return left;
    }

    unique_ptr<Node> stmt() {
        Token a = cur();
        // Blocks
        if (accept("{")) {
            auto n = node("BlockStmt", a);
            while (cur().kind != Kind::End && !is("}")) {
                size_t old = i, count = errors.size();
                n->kids.push_back(stmt());
                if (errors.size() > count && i > old && t[i - 1].text != ";" &&
                    t[i - 1].text != "}") {
                    while (cur().kind != Kind::End && !is(";") && !is("}") && !is("if") &&
                           !is("return") && !declarationStart()) {
                        take();
                    }
                    accept(";");
                }
                if (i == old) {
                    take();
                }
            }
            Token z = need("}");
            n->end = z.end;
            return n;
        }
        // Conditionals
        if (accept("if")) {
            auto n = node("IfStmt", a);
            need("(");
            n->kids.push_back(expr());
            need(")");
            n->kids.push_back(stmt());
            if (accept("else")) {
                n->kids.push_back(stmt());
            }
            return n;
        }
        // Loops
        if (accept("for")) {
            auto n = node("ForStmt", a);
            need("(");
            if (is(";")) {
                n->kids.push_back(node("EmptyExpr", cur()));
            } else {
                n->kids.push_back(expr());
            }
            need(";");
            if (is(";")) {
                n->kids.push_back(node("EmptyExpr", cur()));
            } else {
                n->kids.push_back(expr());
            }
            need(";");
            if (is(")")) {
                n->kids.push_back(node("EmptyExpr", cur()));
            } else {
                n->kids.push_back(expr());
            }
            need(")");
            n->kids.push_back(stmt());
            return n;
        }
        // Return and print
        if (accept("return") || accept("print")) {
            string kind;
            if (a.text == "return") {
                kind = "ReturnStmt";
            } else {
                kind = "PrintStmt";
            }
            auto n = node(kind, a);
            if (a.text == "print" || (!is(";") && cur().kind != Kind::End)) {
                do {
                    n->kids.push_back(expr());
                } while (a.text == "print" && accept(","));
            }
            need(";");
            return n;
        }
        // Empty statement
        if (accept(";")) {
            return node("EmptyStmt", a);
        }
        // Local declarations
        if (declarationStart()) {
            if (i + 2 < t.size() && t[i + 2].text == "function") {
                error("nested function declarations are not allowed");
            }
            return declaration();
        }
        // Expression statement
        auto n = node("ExprStmt", a);
        n->kids.push_back(expr());
        need(";");
        return n;
    }

  public:
    vector<Error> errors;
    Parser(vector<Token> &v) : t(v) {
    }
    unique_ptr<Node> parse() {
        Token a = cur();
        auto root = node("Program", a);
        while (cur().kind != Kind::End) {
            size_t old = i;
            if (declarationStart()) {
                root->kids.push_back(declaration());
            } else {
                error("expected declaration");
                sync();
            }
            if (i == old && cur().kind != Kind::End) {
                take();
            }
        }
        return root;
    }
};
string esc(const string &s) {
    string o;
    for (char c : s) {
        if (c == '&') {
            o += "&amp;";
        } else if (c == '<') {
            o += "&lt;";
        } else if (c == '>') {
            o += "&gt;";
        } else if (c == '\"') {
            o += "&quot;";
        } else {
            o += c;
        }
    }
    return o;
}
void jsonString(const string &s) {
    static const char hex[] = "0123456789abcdef";
    cout << char(34);
    for (unsigned char c : s) {
        switch (c) {
        case 34:
            cout << "\\\"";
            break;
        case 92:
            cout << "\\\\";
            break;
        case 8:
            cout << "\\b";
            break;
        case 12:
            cout << "\\f";
            break;
        case 10:
            cout << "\\n";
            break;
        case 13:
            cout << "\\r";
            break;
        case 9:
            cout << "\\t";
            break;
        default:
            if (c < 32) {
                cout << "\\u00" << hex[c >> 4] << hex[c & 15];
            } else {
                cout << static_cast<char>(c);
            }
        }
    }
    cout << char(34);
}
void json(const Node *n) {
    cout << "{\"kind\":";
    jsonString(n->kind);
    cout << ",\"value\":";
    jsonString(n->value);
    cout << ",\"line\":" << n->line << ",\"column\":" << n->col << ",\"type\":";
    jsonString(n->type_annotation);
    cout << ",\"children\":[";
    for (size_t j = 0; j < n->kids.size(); ++j) {
        if (j) {
            cout << ",";
        }
        json(n->kids[j].get());
    }
    cout << "]}";
}
void markCalls(const Node *n, unordered_set<int> &calls, unordered_set<int> &decls) {
    if (n->kind == "CallExpr" && !n->kids.empty()) {
        const Node *callee = n->kids[0].get();
        while (callee->kind == "GroupExpr" && !callee->kids.empty()) {
            callee = callee->kids[0].get();
        }
        if (callee->kind == "Identifier") {
            calls.insert(callee->start);
        }
    }
    if (n->kind == "FuncDecl" && !n->kids.empty()) {
        decls.insert(n->kids[0]->start);
    }
    for (auto &k : n->kids) {
        markCalls(k.get(), calls, decls);
    }
}
string color(const Token &t) {
    if (t.kind == Kind::Keyword &&
        (t.text == "integer" || t.text == "boolean" || t.text == "char" || t.text == "string" ||
         t.text == "void" || t.text == "array")) {
        return "type";
    }
    switch (t.kind) {
    case Kind::Keyword:
        return "kw";
    case Kind::Identifier:
        return "id";
    case Kind::Integer:
    case Kind::Boolean:
    case Kind::String:
    case Kind::Character:
        return "lit";
    case Kind::Comment:
        return "comment";
    case Kind::Operator:
        return "op";
    case Kind::Invalid:
        return "err";
    default:
        return "";
    }
}
string tokenKind(Kind k) {
    switch (k) {
    case Kind::Invalid:
        return "INVALID";
    case Kind::Identifier:
        return "IDENTIFIER";
    case Kind::Integer:
        return "INTEGER";
    case Kind::Boolean:
        return "BOOLEAN";
    case Kind::String:
        return "STRING";
    case Kind::Character:
        return "CHARACTER";
    case Kind::Comment:
        return "COMMENT";
    case Kind::Keyword:
        return "KEYWORD";
    case Kind::Operator:
        return "OPERATOR";
    case Kind::Separator:
        return "SEPARATOR";
    default:
        return "END";
    }
}
// Execution
int main(int argc, char **argv) {
    // Arguments
    string mode = "html", file = "<stdin>";
    if (argc > 1) {
        mode = argv[1];
    }
    bool needsPos = mode == "complete" || mode == "hover";
    bool validMode = mode == "tokens" || mode == "ast" || mode == "html" || mode == "ansi" ||
                     mode == "check" || mode == "symbols" || mode == "complete" ||
                     mode == "hover";
    if (!validMode || argc > (needsPos ? 5 : 3) || (needsPos && argc != 5)) {
        cerr << "usage: bminor <tokens|ast|html|ansi|check|symbols|complete|hover> [file] [line col]\n";
        return 2;
    }
    if (argc > 2) {
        file = argv[2];
    }
    // Source input
    string src;
    if (file == "<stdin>") {
        ostringstream b;
        b << cin.rdbuf();
        src = b.str();
    } else {
        ifstream in(file);
        if (!in) {
            cerr << "cannot open " << file << "\n";
            return 2;
        }
        ostringstream b;
        b << in.rdbuf();
        src = b.str();
    }
    // Tokenization
    Lexer lx(src, file);
    auto ts = lx.run();
    // Comment filtering
    vector<Token> parsed;
    for (auto &t : ts) {
        if (t.kind != Kind::Comment) {
            parsed.push_back(t);
        }
    }
    // Syntax tree
    Parser p(parsed);
    unique_ptr<Node> ast;
    if (mode != "tokens") {
        ast = p.parse();
    }
    // Diagnostics
    vector<Error> errs = lx.errors;
    errs.insert(errs.end(), p.errors.begin(), p.errors.end());
    // Semantic analysis (phase 2)
    vector<Diag> semDiags;
    unique_ptr<Analyzer> an;
    if (mode == "check" || mode == "symbols" || mode == "complete" || mode == "hover") {
        an = make_unique<Analyzer>(ts, errs, file);
        an->run(ast.get());
        semDiags = an->diags();
    }
    // Cursor position as a source offset, for the IntelliSense modes
    int curoff = 0;
    if (needsPos) {
        int cline = atoi(argv[3]), ccol = atoi(argv[4]);
        curoff = 0;
        for (int i = 1; i < cline; ++i) {
            size_t nl = src.find('\n', curoff);
            if (nl == string::npos) {
                curoff = (int)src.size();
                break;
            }
            curoff = (int)nl + 1;
        }
        curoff += ccol - 1;
        if (curoff < 0) {
            curoff = 0;
        }
        if (curoff > (int)src.size()) {
            curoff = (int)src.size();
        }
    }
    unordered_set<int> bad;
    for (auto &e : errs) {
        for (auto &t : ts) {
            if (t.line == e.line && t.col == e.col) {
                bad.insert(t.start);
                break;
            }
        }
    }
    // Output modes
    if (mode == "tokens") {
        for (auto &t : ts) {
            if (t.kind != Kind::End) {
                cout << t.file << ":" << t.line << ":" << t.col << " " << tokenKind(t.kind) << " "
                     << t.text << "\n";
            }
        }
    } else if (mode == "ast") {
        json(ast.get());
    } else if (mode == "check") {
        cout << "{\"file\":";
        jsonString(file);
        cout << ",\"diagnostics\":[";
        for (size_t j = 0; j < semDiags.size(); ++j) {
            if (j) {
                cout << ",";
            }
            const Diag &d = semDiags[j];
            cout << "{\"severity\":";
            jsonString(d.severity);
            cout << ",\"message\":";
            jsonString(d.message);
            cout << ",\"file\":";
            jsonString(d.file);
            cout << ",\"line\":" << d.line << ",\"column\":" << d.column << ",\"length\":"
                 << d.length << "}";
        }
        cout << "],\"ast\":";
        json(ast.get());
        cout << "}";
    } else if (mode == "symbols") {
        cout << an->symbolsJson();
    } else if (mode == "complete") {
        cout << an->completeJson(atoi(argv[3]), atoi(argv[4]), curoff, src);
    } else if (mode == "hover") {
        cout << an->hoverJson(atoi(argv[3]), atoi(argv[4]), curoff, src);
    } else if (mode == "ansi") {
        unordered_set<int> calls, decls;
        markCalls(ast.get(), calls, decls);
        int at = 0;
        for (auto &t : ts) {
            if (t.kind == Kind::End) {
                break;
            }
            cout << src.substr(at, t.start - at);
            string c;
            if (bad.count(t.start)) {
                c = "err";
            } else {
                c = color(t);
            }
            if (c != "err" && t.kind == Kind::Identifier &&
                (calls.count(t.start) || decls.count(t.start))) {
                c = "fn";
            }
            string code;
            if (c == "kw") {
                code = "\033[1;34m";
            } else if (c == "type") {
                code = "\033[35m";
            } else if (c == "id") {
                code = "\033[37m";
            } else if (c == "fn") {
                code = "\033[1;33m";
            } else if (c == "lit") {
                code = "\033[32m";
            } else if (c == "comment") {
                code = "\033[90m";
            } else if (c == "op") {
                code = "\033[36m";
            } else if (c == "err") {
                code = "\033[31m";
            }
            if (!code.empty()) {
                cout << code << t.text << "\033[0m";
            } else {
                cout << t.text;
            }
            at = t.end;
        }
        cout << src.substr(at);
    } else {
        unordered_set<int> calls, decls;
        markCalls(ast.get(), calls, decls);
        cout << "<!doctype html><html><head><meta "
                "charset=\"utf-8\"><style>body{background:#1e1e1e;color:#ddd}pre{white-space:pre-"
                "wrap;font:14px "
                "monospace}.kw{color:#569cd6}.type{color:#c586c0}.id{color:#ddd}.fn{color:#dcdcaa}."
                "lit{color:#ce9178}.comment{color:#6a9955}.op{color:#4ec9b0}.err{color:#f44747}</"
                "style></head><body><pre>";
        int at = 0;
        for (auto &t : ts) {
            if (t.kind == Kind::End) {
                break;
            }
            cout << esc(src.substr(at, t.start - at));
            string c;
            if (bad.count(t.start)) {
                c = "err";
            } else {
                c = color(t);
            }
            if (c != "err" && t.kind == Kind::Identifier &&
                (calls.count(t.start) || decls.count(t.start))) {
                c = "fn";
            }
            string text = esc(t.text);
            if (!c.empty()) {
                cout << "<span class=\"" << c << "\">" << text << "</span>";
            } else {
                cout << text;
            }
            at = t.end;
        }
        cout << esc(src.substr(at)) << "</pre></body></html>";
    }
    // Error reporting
    if (mode == "check") {
        for (auto &d : semDiags) {
            if (d.severity == "error") {
                return 1;
            }
        }
        return 0;
    }
    if (mode == "symbols" || mode == "complete" || mode == "hover") {
        return 0;
    }
    for (auto &e : errs) {
        cerr << e.file << ":" << e.line << ":" << e.col << ": error: " << e.msg << "\n";
    }
    if (errs.empty()) {
        return 0;
    } else {
        return 1;
    }
}
