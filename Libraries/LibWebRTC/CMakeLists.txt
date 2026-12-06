# webrtc-test plays and records sound with libraries that the browser does not build for Windows.
if (NOT WIN32)
    build_rust_binary(
        MANIFEST_PATH Rust/Cargo.toml
        CRATE_NAME ladybird_webrtc
        BINARY_NAME webrtc-test
        OUTPUT_PATH_VAR LADYBIRD_WEBRTC_TEST_BINARY
        FEATURES test-tools
    )
endif()

test_rust_crate(MANIFEST_PATH Rust/Cargo.toml CRATE_NAME ladybird_webrtc)
