#![no_std]
use core::marker::PhantomData;

trait Family { type Member; }
trait Driver { type Types: Family; }
struct Context<D: Driver<Types = F>, F: Family = <D as Driver>::Types> {
    marker: PhantomData<D>,
    value: F::Member,
}

impl<D: Driver<Types = F>, F: Family> Context<D> {
    fn test(&self) -> i32 { 42 }
    fn apply(&self, f: impl Fn(&Context<D>, &F::Member) -> i32) -> i32 {
        f(self, &self.value)
    }
    fn run(&self) -> i32 { self.apply(callback) }
}

fn callback<D: Driver<Types = F>, F: Family>(cx: &Context<D>, _: &F::Member) -> i32 {
    cx.test()
}

struct Numbers;
impl Driver for Numbers { type Types = Self; }
impl Family for Numbers { type Member = u32; }

fn main() {
    let cx = Context::<Numbers> { marker: PhantomData, value: 0 };
    assert!(cx.run() == 42);
}
