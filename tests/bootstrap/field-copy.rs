struct Options { label: String, enabled: bool }
fn main() {
    let opts = Options { label: "original".to_owned(), enabled: true };
    let data = [1, 2, 3];
    let marks: Vec<bool> = data.iter().map(|_| opts.enabled).collect();
    assert_eq!(marks, [true; 3]);
    assert_eq!(opts.label, "original");
}
