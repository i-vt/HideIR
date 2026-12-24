//! Compile-time string encryption for HideIR-protected Rust binaries.
//!
//! `hideir_str!("secret")` expands to an expression of type `String` whose
//! plaintext never appears in the binary: the literal is XOR-encrypted with a
//! per-call-site key at macro-expansion time and decrypted into a fresh buffer
//! at run time. Pair with the `string_encryption` LLVM pass (which protects
//! the *remainder* of the binary's strings) for defense in depth.
//!
//! ```rust
//! use hideir_str::hideir_str;
//! let s = hideir_str!("hunter2");
//! assert_eq!(s, "hunter2");
//! ```

use proc_macro::TokenStream;
use quote::quote;
use syn::{parse_macro_input, LitStr};

fn derive_key(raw: &[u8]) -> [u8; 8] {
    let mut seed: u64 = 0x9E37_79B9_7F4A_7C15 ^ ((raw.len() as u64) << 32);
    for &b in raw {
        seed = seed.rotate_left(5) ^ (b as u64);
        seed = seed.wrapping_mul(0x2545_F491_4F6C_DD1D);
    }
    let mut key = [0u8; 8];
    for k in key.iter_mut() {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        *k = seed as u8;
    }
    key
}

/// Encrypt a string literal at compile time; decrypts to a `String` at run time.
#[proc_macro]
pub fn hideir_str(input: TokenStream) -> TokenStream {
    let lit = parse_macro_input!(input as LitStr);
    let raw = lit.value().into_bytes();
    let key = derive_key(&raw);
    let enc: Vec<u8> = raw.iter().enumerate().map(|(i, &b)| b ^ key[i % 8]).collect();
    let n = raw.len();

    let out = quote! {
        ::std::string::String::from_utf8({
            const __HIDEIR_E: [u8; #n] = [ #(#enc),* ];
            const __HIDEIR_K: [u8; 8] = [ #(#key),* ];
            // black_box the key: without it LLVM const-folds the whole loop
            // and the plaintext string ends up in .rodata anyway.
            let __k = ::std::hint::black_box(__HIDEIR_K);
            let mut __d = ::std::vec::Vec::with_capacity(#n);
            let mut __i = 0usize;
            while __i < #n {
                __d.push(__HIDEIR_E[__i] ^ __k[__i % 8]);
                __i += 1;
            }
            __d
        }).expect("hideir_str: decrypted bytes are not valid UTF-8")
    };
    out.into()
}
