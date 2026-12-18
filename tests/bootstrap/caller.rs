#![no_std]
use core::panic::Location;

const READ_LINE: u32 = line!() + 2;
#[track_caller]
fn read(n: u32) -> u32 {
    Location::caller().line() + n
}

fn indirect(f: fn(u32) -> u32) -> u32 {
    f(3)
}

fn columns<T>(_: T) -> (u32, u32) {
    (Location::caller().column(), Location::caller().column())
}

fn main() {
    let direct = read(0);
    assert!(direct == line!() - 1);
    assert!(indirect(read) == READ_LINE + 3);
    assert!(dynamic(&1u32) == VIRTUAL_LINE + 1);
    assert!(1u32.line() == line!() + 1);
    let (a, b) = columns(1u8);
    let (c, d) = columns(true);
    assert!(a < b && a == c && b == d);
}
trait Read {
    #[track_caller]
    fn line(&self) -> u32;
}
impl Read for u32 {
    fn line(&self) -> u32 {
        Location::caller().line() + *self
    }
}
const VIRTUAL_LINE: u32 = line!() + 2;
fn dynamic(r: &dyn Read) -> u32 {
    r.line()
}
