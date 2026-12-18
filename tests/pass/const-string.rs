const NAME: &str = "native";
fn classify(name: &str) -> i32 {
    match name { NAME => 1, "near" => 2, _ => 3 }
}
fn main() {
    assert!(classify("near") == 2);
    assert!(classify("native") == 1);
    assert!(classify("natives") == 3);
}
