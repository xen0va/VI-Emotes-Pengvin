fn main() {
    println!("cargo:rerun-if-changed=native");
    println!("cargo:rerun-if-changed=../poseplug/src");
    cc::Build::new()
        .cpp(true)
        .std("c++20")
        .pic(true)
        .opt_level(2)
        .file("../poseplug/src/plugin.cpp")
        // port.hpp stands in for windows.h and VISE's SDK.
        .include("native")
        .flag("-fvisibility=hidden")
        .flag("-fno-gnu-unique")
        // The plugin calls the title's Win64 functions.
        .flag("-maccumulate-outgoing-args")
        .compile("vi_emotes_pose");
}
