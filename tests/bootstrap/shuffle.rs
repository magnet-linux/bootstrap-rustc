use std::arch::x86_64::*;

unsafe fn shift<const N: i32>(v: __m128i) -> __m128i {
    unsafe { _mm_srli_epi16(v, N) }
}

fn main() {
    unsafe {
        let bytes = _mm_set1_epi16(0x0080);
        assert_eq!(_mm_movemask_epi8(bytes), 0x5555);
        let z = _mm_setzero_si128();
        assert_eq!(_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, z)), 0xaaaa);
        let lanes = _mm_set1_epi16(0x4321);
        let bits: [u16; 8] = std::mem::transmute(shift::<4>(lanes));
        assert_eq!(bits, [0x0432; 8]);
        if is_x86_feature_detected!("sse4.1") {
            let pair = _mm_insert_epi64::<1>(lanes, -2);
            assert_eq!(_mm_extract_epi64::<0>(pair), 0x4321432143214321);
            assert_eq!(_mm_extract_epi64::<1>(pair), -2);
        }
        if is_x86_feature_detected!("ssse3") {
            let indexes = _mm_set1_epi16(0x0180);
            let result: [u16; 8] = std::mem::transmute(_mm_shuffle_epi8(lanes, indexes));
            assert_eq!(result, [0x4300; 8]);
        }
        if is_x86_feature_detected!("avx2") {
            let n = _mm256_set1_epi32(-1);
            let products: [u64; 4] = std::mem::transmute(_mm256_mul_epu32(n, n));
            assert_eq!(products, [0xffff_fffe_0000_0001; 4]);
            let lo = std::mem::transmute([1u32, 2, 3, 0x7fc0abcd]);
            let hi = std::mem::transmute([5u32, 6, 7, 8]);
            let packed: [u32; 8] = std::mem::transmute(_mm256_set_m128(hi, lo));
            assert_eq!(packed, [1, 2, 3, 0x7fc0abcd, 5, 6, 7, 8]);
            let mut bytes = [0u8; 32];
            for i in 0..32 {
                bytes[i] = i as u8;
            }
            let bytes: __m256i = std::mem::transmute(bytes);
            let indexes = _mm256_set1_epi8(2);
            let result: [u8; 32] = std::mem::transmute(_mm256_shuffle_epi8(bytes, indexes));
            assert_eq!(result[0], 2);
            assert_eq!(result[18], 18);
        }
    }
}
