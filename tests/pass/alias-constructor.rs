struct Record { value: i32 }
trait Family { type Member; }
impl Family for bool { type Member = Record; }
type MemberOf<T> = <T as Family>::Member;
fn main() {
    let r = MemberOf::<bool> { value: 42 };
    assert!(r.value == 42);
}
