fn main() {
    let text = concat!(0x2a_u32, '/', 2_5, '/', 4f32, '/', 3.1_4f64);
    assert!(match text { "42/25/4/3.14" => true, _ => false });
    let wide = concat!(0x1_0000_0000_0000_0000u128);
    assert!(match wide { "18446744073709551616" => true, _ => false });
}
