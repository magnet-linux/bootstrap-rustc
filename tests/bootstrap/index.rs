rustc_index_macros::newtype_index! {
    #[orderable]
    #[debug_format = "idx{}"]
    pub struct NodeId { const ROOT = 8; }
}
fn main() {
    let id = NodeId::from_usize(19);
    assert!(ROOT < id);
    assert!(id.index() == 19);
    println!("{:?}", id);
}
