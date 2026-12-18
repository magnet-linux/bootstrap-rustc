#[repr(transparent)]
struct Key(i16);
#[repr(transparent)]
struct Rate(f64);
struct Id(Key);
enum Side { Left, Right }

fn blend(side: Side, id: Id, other: &mut Key, rate: Rate) -> Id {
    let left = id.0.0;
    let right = other.0;
    let chosen = match side { Side::Left => left, Side::Right => right };
    other.0 = left - right;
    Id(Key(chosen * (rate.0 as i16)))
}

fn scale(id: Id, mut other: Key, rate: Rate) -> Key {
    let side = if rate.0 < 2.0 { Side::Right } else { Side::Left };
    let result = blend(side, id, &mut other, rate);
    Key(result.0.0 + other.0)
}

fn main() {
    assert!(scale(Id(Key(-323)), Key(11), Rate(3.25)).0 == -1303);
    assert!(scale(Id(Key(-323)), Key(11), Rate(1.25)).0 == -323);
}
