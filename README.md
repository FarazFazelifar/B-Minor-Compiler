# B-Minor compiler

Phase 1: lexer, parser, AST, and syntax highlighting.
Phase 2: semantic analysis (symbol table, type checking, diagnostics) and IntelliSense (completion, hover).

Build: `g++ -std=c++17 -Wall -Wextra -pedantic main.cpp semantic.cpp -o bminor`
Run: `./bminor <tokens|ast|html|ansi|check|symbols|complete|hover> [file]` (stdin without a file; HTML by default)
IntelliSense positions: `./bminor <complete|hover> <file> <line> <column>` (1-based)
Test: `python3 tests.py`
Save highlighting: `./bminor html input.bminor > output.html`

`check` prints diagnostics and an annotated AST as JSON; exit 1 when any diagnostic is an error.
`symbols` prints the symbol table: every scope with its symbols, types, definition locations, references and signatures.
`complete` suggests the identifiers or type names visible at a position, ranked by prefix match, then by the expected parameter type inside call arguments.
`hover` prints the symbol under a position: kind, type, definition location, references and signature.

Exit codes: 0 success, 1 source errors, 2 invalid arguments or unreadable file.
Grammar and lexer rules: [GRAMMAR.md](GRAMMAR.md)
