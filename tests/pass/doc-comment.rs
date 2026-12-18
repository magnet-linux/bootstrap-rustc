macro_rules! read_doc {
    (#[$attr:meta]) => { stringify!($attr) }
}

fn main() {
    let text = read_doc! {
        /// quoted "# text
    };
    assert!(match text { r###"doc = r##" quoted "# text"##"### => true, _ => false });
}
