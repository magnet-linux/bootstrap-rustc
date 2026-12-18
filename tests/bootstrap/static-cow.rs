use std::borrow::Cow;
type Names = Cow<'static, [Cow<'static, str>]>;
fn families() -> Names {
    Cow::Borrowed(&[Cow::Borrowed("unix"), Cow::Borrowed("linux")])
}
fn scratch() -> Vec<u8> {
    let buf = [0x50u8; 1024];
    buf.to_vec()
}
fn main() {
    let a = families();
    assert_eq!(scratch()[1], 0x50);
    assert_eq!(a[0], "unix");
    assert_eq!(a[1], "linux");
}
