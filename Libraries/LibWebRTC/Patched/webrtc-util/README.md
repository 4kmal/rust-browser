# webrtc-util, with UDP sockets that keep receiving on Windows

This is the `webrtc-util` crate of the [webrtc-rs](https://github.com/webrtc-rs/webrtc) project, version 0.17.3, as
published on crates.io, under its own licences (`LICENSE-MIT`, `LICENSE-APACHE`). Its examples and benchmarks are
left out. The root `Cargo.toml` puts it in place of the crate from crates.io for everything in the browser that uses
it, which is the whole of the WebRTC stack.

## What was changed

`src/conn/conn_udp.rs`: receiving from a UDP socket goes on to the next datagram where Windows gives one of two
errors in place of one. `conn::conn_udp::set_word_of_an_earlier_datagram_is_an_error(true)` brings the crate's own
way back for the process. Search the sources for "the browser's change".

`src/lib.rs` also allows the compiler's warnings. The browser's build makes errors of them in every crate that is not
fetched from the registry, and this copy is to stay as close to the crate as it can.

## Why

On Windows, when a datagram that a UDP socket sent finds no one (the port is closed, and the computer it went to says
so), the next receive on that socket fails with WSAECONNRESET, and with WSAENETRESET where the datagram ran out of
hops. Neither says anything about the datagrams that are waiting: the receive after it gives the next one. The crate
knows this for the sockets it listens on (`conn_udp_listener.rs`). The ICE agent of `webrtc-ice`, though, ends the
receiving of a candidate's socket at the first error and tells no one, and its connectivity checks go to closed ports
as a matter of course: every address a peer's name stands for is tried with the ports of all of the peer's
candidates. From then on the candidate hears nothing, and where it was the one that could reach the peer, the
connection is never made. Two peer connections in one page on Windows never connected.

## Keeping it up to date

The patch in the root `Cargo.toml` applies while the WebRTC crates ask for a `webrtc-util` that 0.17.3 satisfies. When
`webrtc` is updated, take the new `webrtc-util` here and make the same change again, unless it has it by then;
`cargo` warns of a patch it did not use. A test of `ladybird_webrtc` fails on Windows where the change is gone
(`udp::tests`).
