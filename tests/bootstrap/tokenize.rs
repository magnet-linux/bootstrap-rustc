#![no_std]
use rustc_lexer::{tokenize, Base, LiteralKind, TokenKind, FrontmatterAllowed};
fn main() {
    let mut it = tokenize("let λ = 42;", FrontmatterAllowed::No);
    let t = it.next().unwrap();
    assert!(t.kind == TokenKind::Ident);
    assert!(t.len == 3);
    let t = it.next().unwrap();
    assert!(t.kind == TokenKind::Whitespace);
    assert!(t.len == 1);
    let t = it.next().unwrap();
    assert!(t.kind == TokenKind::Ident);
    assert!(t.len == 2);
    assert!(it.next().unwrap().kind == TokenKind::Whitespace);
    assert!(it.next().unwrap().kind == TokenKind::Eq);
    assert!(it.next().unwrap().kind == TokenKind::Whitespace);
    let t = it.next().unwrap();
    assert!(t.len == 2);
    assert!(t.kind == TokenKind::Literal {
        kind: LiteralKind::Int { base: Base::Decimal, empty_int: false },
        suffix_start: 2,
    });
    assert!(it.next().unwrap().kind == TokenKind::Semi);
    assert!(it.next().is_none());

    let mut it = tokenize("// a very long line comment to exercise the byte search path and CPU detection\n/* outer /* nested */ */", FrontmatterAllowed::No);
    let line = it.next().unwrap();
    assert!(line.kind == TokenKind::LineComment { doc_style: None });
    assert!(it.next().unwrap().kind == TokenKind::Whitespace);
    assert!(it.next().unwrap().kind == TokenKind::BlockComment {
        doc_style: None, terminated: true
    });
    assert!(it.next().is_none());

    let mut it = tokenize("---cargo\n[package]\n---\nfn", FrontmatterAllowed::Yes);
    let t = it.next().unwrap();
    assert!(t.len == 22);
    assert!(t.kind == TokenKind::Frontmatter {
        has_invalid_preceding_whitespace: false, invalid_infostring: false
    });
    assert!(it.next().unwrap().kind == TokenKind::Whitespace);
    assert!(it.next().unwrap().kind == TokenKind::Ident);
    assert!(it.next().is_none());
}
