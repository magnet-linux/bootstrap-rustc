enum Input<'a> {
    Buf(&'a [u8]),
    End,
}
fn parse(buf: Input<'_>) -> u8 {
    match buf {
        Input::Buf([a, b @ .., 8, 9]) => *a + b[0],
        Input::Buf([.., c]) => *c,
        _ => 0,
    }
}
fn main() {
    assert!(parse(Input::Buf(&[1u8, 3u8, 8u8, 9u8])) == 4);
    assert!(parse(Input::Buf(&[7u8])) == 7);
    assert!(parse(Input::End) == 0);
}
