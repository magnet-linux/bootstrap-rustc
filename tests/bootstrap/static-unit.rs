enum Code { None, Detail(String) }

fn code(input: Option<&Code>) -> &Code {
    input.unwrap_or(&Code::None)
}

fn main() {
    let a = code(None);
    let b = Code::Detail("info".to_owned());
    if let Code::Detail(detail) = code(Some(&b)) {
        assert_eq!(detail, "info");
    }
    assert!(matches!(a, Code::None));
}
