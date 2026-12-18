use std::collections::HashMap;
use std::hash::Hash;

fn lookup<K: Eq + Hash>(map: &HashMap<K, i32>) -> i32 {
    let mut sum = 0;
    for key in map.keys() {
        sum += *map.get(&key).unwrap();
    }
    sum
}

fn main() {
    let map = HashMap::from([(1, 10), (2, 32)]);
    assert_eq!(lookup(&map), 42);
}
