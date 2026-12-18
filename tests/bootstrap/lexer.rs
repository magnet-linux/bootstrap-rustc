#![no_std]
fn main() {
    assert!(rustc_lexer::is_whitespace('\u{200e}'));
    assert!(!rustc_lexer::is_horizontal_whitespace('\n'));
    assert!(rustc_lexer::is_horizontal_whitespace('\t'));
    assert!(!rustc_lexer::is_whitespace('a'));
    assert!(rustc_lexer::is_id_start('λ'));
    assert!(!rustc_lexer::is_id_start('0'));
    assert!(rustc_lexer::is_id_continue('0'));
    assert!(rustc_lexer::is_ident("λ0"));
    assert!(!rustc_lexer::is_ident("0x"));
    assert!(!rustc_lexer::is_ident("x y"));
}
