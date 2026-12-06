# webrtc-mdns, with a way to keep to this computer

This is the `webrtc-mdns` crate of the [webrtc-rs](https://github.com/webrtc-rs/webrtc) project, version 0.17.3, as
published on crates.io, under its own licences (`LICENSE-MIT`, `LICENSE-APACHE`). Its examples are left out. The
root `Cargo.toml` puts it in place of the crate from crates.io for everything in the browser that uses it, which is
the ICE agent of `webrtc-ice`.

## What was added

`conn::Reach`, with `conn::set_reach` and `conn::reach`, `DnsConn::local_addr`, and `Parser::a_resource`, which reads
the address out of an answer. Search the sources for "the browser's addition".

- `Reach::Network` is the crate as it was: a connection opens UDP port 5353 on every interface, asks the local
  network for names and answers for its own.
- `Reach::ThisComputer` binds the connection to the loopback address and joins the mDNS group on the loopback
  interface only. Its questions and answers go to the programs on this computer that do the same, and no further.
  An answer then always comes from the loopback address, so the address of the name is read from the record in the
  answer, where the crate otherwise takes the address the answer came from. A record is only believed where it
  names an address of this computer. The answer names the address of the interface that traffic to the Internet
  leaves by. (As it was, the crate told a peer on the same Windows computer that the name is at the loopback
  address, which a candidate's socket, bound to an interface, cannot send to.)

`src/lib.rs` also allows the compiler's warnings. The browser's build makes errors of them in every crate that is not
fetched from the registry, and this copy is to stay as close to the crate as it can.

## Why

The ICE agent makes one of these connections for every peer connection whose host candidates carry mDNS names in
place of addresses, which is every one on a page that may not use the microphone. On Windows, a program that opens a
UDP port to the network makes Windows Security ask the user whether the program may take connections, once for each
path the program is run from. The helper process for WebRTC is run from a new path after every update of the browser.

The agent has no setting that keeps the names and leaves the port closed. With its mDNS turned off it puts the
addresses of the interfaces into the candidates.

## Keeping it up to date

The patch in the root `Cargo.toml` applies while `webrtc-ice` asks for a `webrtc-mdns` that 0.17.3 satisfies. When
`webrtc` is updated, take the new `webrtc-mdns` here and add the same again; `cargo` warns of a patch it did not use.
A test of `ladybird_webrtc` fails where `Reach` is gone (`mdns::tests`).
