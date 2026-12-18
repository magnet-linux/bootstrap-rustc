#[derive(Copy, Clone)]
struct Entry { key: u8 }

fn main() {
    let entries = [(true, Entry { key: 5 }), (false, Entry { key: 2 }),
                   (true, Entry { key: 1 })];
    // Both collecting references and copying elements implement Extend.
    // The tuple pattern and the type of the other partition decide which.
    let (mut left, mut right): (Vec<_>, Vec<_>) =
        entries.iter().partition(|&&(first, _)| first);
    left.sort_by_key(|(_, entry)| entry.key);
    right.sort_by_key(|(_, entry): &(_, Entry)| entry.key);
    assert!(left[0].1.key == 1 && left[1].1.key == 5);
    assert!(right[0].1.key == 2);
}
