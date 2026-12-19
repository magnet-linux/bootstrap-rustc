#[derive(Copy, Clone)]
struct Word((), i64, ());

#[derive(Copy, Clone)]
struct Pair(Word, Word);

fn bump(w: Word) -> Word {
    Word((), w.1 + 1, ())
}

fn make(x: i64, flip: bool) -> Pair {
    let a = Word((), x, ());
    let b = bump(a);
    if flip { Pair(b, a) } else { Pair(a, b) }
}

fn digits(x: Pair, y: Pair) -> i64 {
    1000 * x.0.1 + 100 * x.1.1 + 10 * y.0.1 + y.1.1
}

// Evaluating the second argument mutates the first argument's source.
fn snapshot(mut p: Pair) -> i64 {
    digits(p, {
        p.0 = bump(p.1);
        p
    })
}

fn main() {
    assert!(bump(Word((), -7, ())).1 == -6);
    assert!(digits(make(2, false), make(6, true)) == 2376);
    assert!(snapshot(make(3, true)) == 4343);
    assert!(snapshot(make(3, false)) == 3454);
}
