mod first {
    pub struct Value(pub i32);
    impl Value {
        pub fn read(&self) -> i32 { self.0 }
    }
}

mod second {
    pub struct Value(pub i32);
    impl Value {
        pub fn read(&self) -> i32 { -self.0 }
    }
}

type Alias = first::Value;
impl Alias {
    fn twice(&self) -> i32 { self.read() * 2 }
}

fn main() {
    let x = first::Value(3);
    assert!(x.read() == 3 && x.twice() == 6);
    assert!(second::Value(3).read() == -3);
}
