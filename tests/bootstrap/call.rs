use test_macros::Answer;

#[derive(Answer)]
struct Question;

#[test_macros::twice(two)]
fn first() -> i32 { 21 }

fn main() {
    assert!(test_macros::echo!((1+2)*3) == 9);
    assert!(Question::answer() == second());
}
