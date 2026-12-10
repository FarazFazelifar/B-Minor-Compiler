#include "semantic.h"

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