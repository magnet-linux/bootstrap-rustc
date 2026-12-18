enum Code { Error = -42 }
const ERROR: i128 = Code::Error as i128;

fn widen(code: Code) -> i128 { code as i128 }

fn main() {
    assert!(ERROR == -42);
    assert!(widen(Code::Error) == ERROR);
    assert!(Code::Error as u128 == (-42i128) as u128);
}
