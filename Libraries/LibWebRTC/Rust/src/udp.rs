/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! What the UDP sockets of the ICE agent's candidates do when Windows tells them that a datagram they sent found no
//! one.

use webrtc_util::conn::conn_udp::set_word_of_an_earlier_datagram_is_an_error;

/// The variable that says what. "stop" has the receive give the error, at which the agent stops receiving from the
/// candidate. Anything else, or nothing, has the receive go on to the next datagram.
pub const SETTING: &str = "LADYBIRD_WEBRTC_UDP_RESETS";

/// On Windows, the receive after a datagram that went to a closed port fails once, and the agent takes no more from
/// a candidate's socket after an error. Its connectivity checks go to closed ports as a matter of course, so without
/// this the candidate that could reach the peer is often one that no longer hears it.
pub fn word_of_an_earlier_datagram_is_an_error_for(setting: Option<&str>) -> bool {
    setting == Some("stop")
}

/// Has the sockets of this process do as the environment of this process says.
pub fn apply_setting_from_environment() {
    let setting = std::env::var(SETTING).ok();
    let is_an_error = word_of_an_earlier_datagram_is_an_error_for(setting.as_deref());
    if is_an_error {
        log::info!("A UDP socket stops receiving at word of a datagram that found no one");
    }
    set_word_of_an_earlier_datagram_is_an_error(is_an_error);
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::SocketAddr;
    use std::time::Duration;
    use tokio::net::UdpSocket;
    use webrtc_util::Conn;

    #[test]
    fn only_the_setting_stops_a_socket_at_such_an_error() {
        assert!(!word_of_an_earlier_datagram_is_an_error_for(None));
        assert!(!word_of_an_earlier_datagram_is_an_error_for(Some("")));
        assert!(!word_of_an_earlier_datagram_is_an_error_for(Some("1")));
        assert!(word_of_an_earlier_datagram_is_an_error_for(Some("stop")));
    }

    /// What a socket receives first after a datagram of its own went to a port that no one has open, and its peer
    /// then sent it "hello".
    async fn first_receive_after_a_datagram_found_no_one()
    -> (webrtc_util::Result<(usize, SocketAddr)>, [u8; 16], SocketAddr) {
        let socket = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        let peer = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        let port_of_no_one = {
            let closed = UdpSocket::bind("127.0.0.1:0").await.unwrap();
            closed.local_addr().unwrap()
        };

        Conn::send_to(&socket, b"is anyone there", port_of_no_one)
            .await
            .unwrap();
        // The word that no one is there comes back at once, on the same computer.
        tokio::time::sleep(Duration::from_millis(100)).await;
        peer.send_to(b"hello", socket.local_addr().unwrap()).await.unwrap();

        let mut buffer = [0u8; 16];
        let received = tokio::time::timeout(Duration::from_secs(5), Conn::recv_from(&socket, &mut buffer))
            .await
            .expect("nothing was received within five seconds");
        (received, buffer, peer.local_addr().unwrap())
    }

    // NB: One test, because what it sets is set for the whole process.
    #[tokio::test]
    async fn a_socket_still_receives_after_a_datagram_of_its_own_found_no_one() {
        // The crate as it was. Only Windows has such an error to give.
        set_word_of_an_earlier_datagram_is_an_error(true);
        let (received, ..) = first_receive_after_a_datagram_found_no_one().await;
        assert_eq!(received.is_err(), cfg!(windows));

        set_word_of_an_earlier_datagram_is_an_error(false);
        let (received, buffer, peer) = first_receive_after_a_datagram_found_no_one().await;
        let (length, from) = received.expect("the receive gave an error");
        assert_eq!(&buffer[..length], b"hello");
        assert_eq!(from, peer);
    }
}
