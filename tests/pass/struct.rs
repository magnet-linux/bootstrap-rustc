struct Triple { x: i64, y: i64, z: i64 }
fn rotate(t: Triple) -> Triple {
    Triple { x: t.z, y: t.x, z: t.y }
}
fn main() {
    let t = Triple { x: 111, z: 333, y: 222 };
    let rotated = rotate(t);
    let Triple { x, y: b, .. } = rotated;
    assert!(x + b == 444);
    assert!(rotated.z == 222);
}
