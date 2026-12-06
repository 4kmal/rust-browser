/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! Where the mDNS names that stand for addresses in host candidates are asked for and answered.

use webrtc_mdns::conn::{Reach, set_reach};

/// The variable that says where. "network" is the local network, on every system. Anything else, or nothing, is the
/// local network too, except on Windows.
pub const SETTING: &str = "LADYBIRD_WEBRTC_MDNS";

/// On Windows, a program that opens the mDNS port to the network has Windows Security ask the user whether it may
/// take connections, once for every path the program runs from, and this helper runs from a new path after every
/// update. So there the names stay on this computer unless the setting says otherwise: two peers on it still find
/// each other, and a peer elsewhere on the local network learns this side's address from its connectivity checks, as
/// one that can't resolve the name does anyway.
pub fn reach_for(setting: Option<&str>, on_windows: bool) -> Reach {
    if on_windows && setting != Some("network") {
        Reach::ThisComputer
    } else {
        Reach::Network
    }
}

/// Has the ICE agents made from now on reach as far as the environment of this process says.
pub fn apply_reach_from_environment() {
    let setting = std::env::var(SETTING).ok();
    let reach = reach_for(setting.as_deref(), cfg!(windows));
    log::info!("mDNS names of host candidates reach {reach:?}");
    set_reach(reach);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_stay_on_this_computer_on_windows_unless_the_setting_says_the_network() {
        assert_eq!(reach_for(None, true), Reach::ThisComputer);
        assert_eq!(reach_for(Some(""), true), Reach::ThisComputer);
        assert_eq!(reach_for(Some("local"), true), Reach::ThisComputer);
        assert_eq!(reach_for(Some("Network"), true), Reach::ThisComputer);
        assert_eq!(reach_for(Some("network"), true), Reach::Network);
    }

    #[test]
    fn names_reach_the_network_elsewhere() {
        assert_eq!(reach_for(None, false), Reach::Network);
        assert_eq!(reach_for(Some("local"), false), Reach::Network);
        assert_eq!(reach_for(Some("network"), false), Reach::Network);
    }

    // NB: This is also what tells that the patched webrtc-mdns is the one in use: the crate from crates.io has no
    //     Reach, and would open the mDNS port on every interface.
    #[cfg(windows)]
    #[tokio::test]
    async fn a_name_is_found_on_this_computer_through_the_loopback_interface() {
        use std::net::{SocketAddr, UdpSocket};
        use std::time::{Duration, SystemTime, UNIX_EPOCH};
        use webrtc_mdns::config::Config;
        use webrtc_mdns::conn::DnsConn;

        set_reach(Reach::ThisComputer);
        // What the ICE agent asks for on Windows.
        let every_interface: SocketAddr = "0.0.0.0:5353".parse().unwrap();
        let moment = SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos();
        let name = format!("ladybird-test-{}-{moment}.local", std::process::id());

        let answering = DnsConn::server(
            every_interface,
            Config {
                local_names: vec![name.clone()],
                ..Config::default()
            },
        )
        .unwrap();
        let asking = DnsConn::server(every_interface, Config::default()).unwrap();
        for connection in [&answering, &asking] {
            let bound_to = connection.local_addr().await.unwrap();
            assert!(bound_to.ip().is_loopback(), "bound to {bound_to}");
            assert_eq!(bound_to.port(), 5353);
        }

        let (_keep_asking, stop_asking) = tokio::sync::mpsc::channel(1);
        let (_, found_at) = tokio::time::timeout(Duration::from_secs(10), asking.query(&name, stop_asking))
            .await
            .expect("no answer within ten seconds")
            .unwrap();
        // An address that a socket can be bound to is one of this computer's.
        assert!(
            UdpSocket::bind(SocketAddr::new(found_at.ip(), 0)).is_ok(),
            "{found_at} is no address of this computer"
        );

        asking.close().await.unwrap();
        answering.close().await.unwrap();
        assert!(answering.local_addr().await.is_none());
    }
}
