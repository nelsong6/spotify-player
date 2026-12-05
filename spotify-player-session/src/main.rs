fn main() {
    std::process::exit(spotify_player::run(std::env::args_os().skip(1).collect()));
}
