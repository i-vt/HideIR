// Sample program for testing HideIR Rust obfuscation.
// Build with:  ./hideir.sh examples/hello.rs -o hello_rs
//
// The string constants below should NOT appear in `strings hello_rs`
// when the string_encryption pass is enabled.

const ADMIN_USER: &str = "admin";
const ADMIN_PASS: &str = "s3cur3-P@ssw0rd!";
const API_KEY: &str = "sk-94a7f2e1b830d465c9";
const LAUNCH_CODES: &str = "Launch codes: 74982-BRAVO-00X";

fn validate_licence(serial: u32) -> Result<(), i32> {
    if serial == 0 {
        return Err(-1);
    }
    let digit_sum: u32 = serial.to_string().bytes().map(|b| (b - b'0') as u32).sum();
    if digit_sum % 2 != 0 {
        return Err(-3);
    }
    Ok(())
}

fn authenticate(user: &str, pass: &str) -> bool {
    user == ADMIN_USER && pass == ADMIN_PASS
}

fn main() {
    println!("+-----------------------------------------+");
    println!("|  SecureApp-rs v0.1 (HideIR protected)   |");
    println!("+-----------------------------------------+");

    let serial: u32 = std::env::args()
        .nth(1)
        .and_then(|s| s.parse().ok())
        .unwrap_or(1234);

    match validate_licence(serial) {
        Ok(()) => println!("[licence] OK serial={}", serial),
        Err(code) => println!("[licence] INVALID (code {})", code),
    }

    if authenticate(ADMIN_USER, ADMIN_PASS) {
        println!("[auth] built-in credentials accepted");
    }

    let encoded: Vec<u8> = LAUNCH_CODES.bytes().map(|b| b ^ 0xAB).collect();
    print!("[crypto] Encoded : ");
    for b in &encoded {
        print!("{:02x}", b);
    }
    println!();
    let decoded: String = encoded.iter().map(|b| (b ^ 0xAB) as char).collect();
    println!("[crypto] Decoded : {}", decoded);

    println!("[config] API key prefix : {:.8}...", API_KEY);
    println!("Done.");
}
