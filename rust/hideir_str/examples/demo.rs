use hideir_str::hideir_str;

fn main() {
    let user = hideir_str!("macro_admin_user");
    let pass = hideir_str!("macro_secret_password_42");
    println!("{}:{}", user, pass);
}
