fn stage(_: &str) {}
mod point;
fn main() {
    let args: Vec<_> = std::env::args().collect();
    point::run(&args[1], &args[2]);
}
