enum Value<T> { Number(i32), Other(T) }

fn accept<T>(_: T) -> bool { true }

fn read<T>(value: Value<T>) -> i32 {
    match value {
        Value::Number(n) => n,
        Value::Other(other) => {
            let ok = accept(other);
            assert!(ok);
            0
        }
    }
}

fn main() {
    assert!(read::<!>(Value::Number(42)) == 42);
    assert!(read(Value::Other(7)) == 0);
}
