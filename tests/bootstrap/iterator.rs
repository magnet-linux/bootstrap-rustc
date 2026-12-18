#![no_std]

struct Step<F> {
    current: Option<i32>,
    step: F,
}

impl<F> Iterator for Step<F>
where
    F: FnMut(usize, &i32) -> Option<i32>,
{
    type Item = i32;

    fn next(self: &mut Self) -> Option<i32> {
        let x = self.current.take()?;
        self.current = (self.step)(1, &x);
        Some(x)
    }
}

fn numbers(n: i32) -> impl Iterator<Item = i32> {
    Step {
        current: Some(n),
        step: move |_, x: &i32| if *x == 0 { None } else { Some(*x - 1) },
    }
}

fn empty() -> impl IntoIterator<Item = i32> {
    None
}

fn main() {
    let mut it = numbers(2);
    assert!(it.next() == Some(2));
    assert!(it.next() == Some(1));
    assert!(it.next() == Some(0));
    assert!(it.next() == None);
    assert!(empty().into_iter().next() == None);
}
