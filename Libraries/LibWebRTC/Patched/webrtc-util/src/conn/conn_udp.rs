use std::sync::atomic::{AtomicBool, Ordering};

use tokio::net::UdpSocket;

use super::*;

// This is the browser's change to the crate. README.md beside Cargo.toml says why.
//
// On Windows, a receive on a UDP socket fails once for a datagram that the socket sent earlier and that found no one:
// with WSAECONNRESET where the computer it went to said that the port is closed, and with WSAENETRESET where it ran
// out of hops. That is no word on the datagrams that wait to be received, and a caller that stops receiving at an
// error, as the ICE agent does, would hear nothing from then on. So a receive passes such an error over and gives
// the datagram after it.
static WORD_OF_AN_EARLIER_DATAGRAM_IS_AN_ERROR: AtomicBool = AtomicBool::new(false);

/// Has the receives of this process give such an error to their callers, which is the crate as it was, or pass it
/// over.
pub fn set_word_of_an_earlier_datagram_is_an_error(is_an_error: bool) {
    WORD_OF_AN_EARLIER_DATAGRAM_IS_AN_ERROR.store(is_an_error, Ordering::SeqCst);
}

fn is_to_be_passed_over(error: &std::io::Error) -> bool {
    const WSAENETRESET: i32 = 10052;
    const WSAECONNRESET: i32 = 10054;
    cfg!(windows)
        && matches!(error.raw_os_error(), Some(WSAENETRESET | WSAECONNRESET))
        && !WORD_OF_AN_EARLIER_DATAGRAM_IS_AN_ERROR.load(Ordering::SeqCst)
}

#[async_trait]
impl Conn for UdpSocket {
    async fn connect(&self, addr: SocketAddr) -> Result<()> {
        Ok(self.connect(addr).await?)
    }

    async fn recv(&self, buf: &mut [u8]) -> Result<usize> {
        loop {
            match self.recv(buf).await {
                Err(error) if is_to_be_passed_over(&error) => continue,
                result => return Ok(result?),
            }
        }
    }

    async fn recv_from(&self, buf: &mut [u8]) -> Result<(usize, SocketAddr)> {
        loop {
            match self.recv_from(buf).await {
                Err(error) if is_to_be_passed_over(&error) => continue,
                result => return Ok(result?),
            }
        }
    }

    async fn send(&self, buf: &[u8]) -> Result<usize> {
        Ok(self.send(buf).await?)
    }

    async fn send_to(&self, buf: &[u8], target: SocketAddr) -> Result<usize> {
        Ok(self.send_to(buf, target).await?)
    }

    fn local_addr(&self) -> Result<SocketAddr> {
        Ok(self.local_addr()?)
    }

    fn remote_addr(&self) -> Option<SocketAddr> {
        None
    }

    async fn close(&self) -> Result<()> {
        Ok(())
    }

    fn as_any(&self) -> &(dyn std::any::Any + Send + Sync) {
        self
    }
}
