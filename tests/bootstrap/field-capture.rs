struct State {
    pair: (String, String),
    name: String,
}

fn run<F: FnOnce() -> String>(f: F) -> String { f() }

fn main() {
    let state = State {
        pair: ("one".to_owned(), "two".to_owned()),
        name: "three".to_owned(),
    };
    let name = run(|| {
        assert_eq!(state.pair.0, "one");
        state.name
    });
    let next = move || run(move || state.pair.1);
    assert_eq!(name, "three");
    assert_eq!(next(), "two");
    assert_eq!(state.pair.0, "one");
    let pair = (name, state.pair.0);
    let wrap = move || State { pair, name: String::new() };
    assert_eq!(wrap().pair.1, "one");
}
