use core::sync::atomic;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::sync::Arc;
use std::time::Duration;

use socket2::SockAddr;
use tokio::net::{ToSocketAddrs, UdpSocket};
use tokio::sync::{mpsc, watch, Mutex};
use util::ifaces;

use crate::config::*;
use crate::error::*;
use crate::message::header::*;
use crate::message::name::*;
use crate::message::parser::*;
use crate::message::question::*;
use crate::message::resource::a::*;
use crate::message::resource::*;
use crate::message::*;

mod conn_test;

pub const DEFAULT_DEST_ADDR: &str = "224.0.0.251:5353";

const INBOUND_BUFFER_SIZE: usize = 65535;
const DEFAULT_QUERY_INTERVAL: Duration = Duration::from_secs(1);
const MAX_MESSAGE_RECORDS: usize = 3;
const RESPONSE_TTL: u32 = 120;

/// Where the connections of this process ask for names, and answer for their own.
///
/// This is the browser's addition to the crate. README.md beside Cargo.toml says why.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Reach {
    /// The local network, through the mDNS port of every interface. Windows asks its user whether a program that
    /// opens that port may take connections.
    Network,
    /// This computer only, through its loopback interface. Programs on this computer that do the same find one
    /// another's names. Nothing is asked of the network and nothing is told to it.
    ThisComputer,
}

static REACH_IS_THIS_COMPUTER: atomic::AtomicBool = atomic::AtomicBool::new(false);

/// Sets where the connections made from now on reach. Connections that exist keep theirs.
pub fn set_reach(reach: Reach) {
    REACH_IS_THIS_COMPUTER.store(reach == Reach::ThisComputer, atomic::Ordering::SeqCst);
}

pub fn reach() -> Reach {
    if REACH_IS_THIS_COMPUTER.load(atomic::Ordering::SeqCst) {
        Reach::ThisComputer
    } else {
        Reach::Network
    }
}

// Conn represents a mDNS Server
pub struct DnsConn {
    socket: Mutex<Option<Arc<UdpSocket>>>,
    server_task: Mutex<Option<tokio::task::JoinHandle<Result<()>>>>,
    dst_addr: SocketAddr,

    query_interval: Duration,
    queries: Arc<Mutex<Vec<Query>>>,

    is_server_closed: Arc<atomic::AtomicBool>,
    closed: watch::Sender<bool>,
    close_server: mpsc::Sender<()>,
}

struct Query {
    name_with_suffix: String,
    query_result_chan: mpsc::Sender<QueryResult>,
}

struct QueryResult {
    answer: ResourceHeader,
    addr: SocketAddr,
}

impl DnsConn {
    #[cfg(test)]
    async fn socket_weak_for_test(&self) -> std::sync::Weak<UdpSocket> {
        let socket = self.socket.lock().await;
        Arc::downgrade(socket.as_ref().expect("mDNS socket is open"))
    }

    /// The address that the socket of this connection is bound to. None once the connection is closed.
    pub async fn local_addr(&self) -> Option<SocketAddr> {
        let socket = self.socket.lock().await;
        socket.as_ref().and_then(|socket| socket.local_addr().ok())
    }

    /// server establishes a mDNS connection over an existing connection
    pub fn server(addr: SocketAddr, config: Config) -> Result<Self> {
        let reach = reach();
        // A socket bound to the loopback address is one that Windows asks its user nothing about.
        let addr = match reach {
            Reach::Network => addr,
            Reach::ThisComputer => SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), addr.port()),
        };
        let socket = socket2::Socket::new(
            socket2::Domain::IPV4,
            socket2::Type::DGRAM,
            Some(socket2::Protocol::UDP),
        )?;

        #[cfg(all(target_family = "unix", feature = "reuse_port"))]
        socket.set_reuse_port(true)?;

        socket.set_reuse_address(true)?;
        socket.set_broadcast(true)?;
        socket.set_nonblocking(true)?;

        socket.bind(&SockAddr::from(addr))?;
        if reach == Reach::ThisComputer {
            socket.set_multicast_if_v4(&Ipv4Addr::LOCALHOST)?;
            socket.set_multicast_loop_v4(true)?;
            socket
                .join_multicast_v4(&Ipv4Addr::new(224, 0, 0, 251), &Ipv4Addr::LOCALHOST)
                .map_err(|_| Error::ErrJoiningMulticastGroup)?;
        } else {
            let mut join_error_count = 0;
            let interfaces = match ifaces::ifaces() {
                Ok(e) => e,
                Err(e) => {
                    log::error!("Error getting interfaces: {e:?}");
                    return Err(Error::Other(e.to_string()));
                }
            };

            for interface in &interfaces {
                if let Some(SocketAddr::V4(e)) = interface.addr {
                    if let Err(e) = socket.join_multicast_v4(&Ipv4Addr::new(224, 0, 0, 251), e.ip())
                    {
                        log::trace!("Error connecting multicast, error: {e:?}");
                        join_error_count += 1;
                        continue;
                    }

                    log::trace!("Connected to interface address {e:?}");
                }
            }

            if join_error_count >= interfaces.len() {
                return Err(Error::ErrJoiningMulticastGroup);
            }
        }

        let socket = UdpSocket::from_std(socket.into())?;

        let local_names = config
            .local_names
            .iter()
            .map(|l| l.to_string() + ".")
            .collect();

        let dst_addr: SocketAddr = DEFAULT_DEST_ADDR.parse()?;

        let is_server_closed = Arc::new(atomic::AtomicBool::new(false));

        let (close_server_send, close_server_rcv) = mpsc::channel(1);
        let (closed, _) = watch::channel(false);

        let queries = Arc::new(Mutex::new(vec![]));
        let socket = Arc::new(socket);
        let server_task = tokio::spawn({
            let is_server_closed = Arc::clone(&is_server_closed);
            let queries = Arc::clone(&queries);
            let socket = Arc::clone(&socket);

            async move {
                DnsConn::start(
                    close_server_rcv,
                    is_server_closed,
                    socket,
                    local_names,
                    dst_addr,
                    queries,
                    reach,
                )
                .await
            }
        });

        Ok(DnsConn {
            query_interval: if config.query_interval != Duration::from_secs(0) {
                config.query_interval
            } else {
                DEFAULT_QUERY_INTERVAL
            },
            queries,
            socket: Mutex::new(Some(socket)),
            server_task: Mutex::new(Some(server_task)),
            dst_addr,
            is_server_closed,
            closed,
            close_server: close_server_send,
        })
    }

    /// Close closes the mDNS Conn
    pub async fn close(&self) -> Result<()> {
        log::info!("Closing connection");
        if self.is_server_closed.swap(true, atomic::Ordering::SeqCst) {
            return Err(Error::ErrConnectionClosed);
        }
        self.closed.send_replace(true);

        log::trace!("Sending close command to server");
        let close_sent = self.close_server.send(()).await;
        let server_task = self.server_task.lock().await.take();
        let server_result = match server_task {
            Some(server_task) => match server_task.await {
                Ok(result) => result,
                Err(err) => Err(Error::Other(format!("mDNS server task failed: {err}"))),
            },
            None => Ok(()),
        };

        self.socket.lock().await.take();

        if let Err(err) = close_sent {
            log::warn!("Error sending close command to server: {err:?}");
            return Err(Error::ErrConnectionClosed);
        }

        log::trace!("Close command sent and server task stopped");
        server_result
    }

    /// Query sends mDNS Queries for the following name until
    /// either there's a close signal or we get a result
    pub async fn query(
        &self,
        name: &str,
        mut close_query_signal: mpsc::Receiver<()>,
    ) -> Result<(ResourceHeader, SocketAddr)> {
        let mut closed = self.closed.subscribe();
        if *closed.borrow() {
            return Err(Error::ErrConnectionClosed);
        }

        let name_with_suffix = name.to_owned() + ".";

        let (query_tx, mut query_rx) = mpsc::channel(1);
        {
            let mut queries = self.queries.lock().await;
            queries.push(Query {
                name_with_suffix: name_with_suffix.clone(),
                query_result_chan: query_tx,
            });
        }

        log::trace!("Sending query");
        self.send_question(&name_with_suffix).await;

        loop {
            tokio::select! {
                _ = tokio::time::sleep(self.query_interval) => {
                    log::trace!("Sending query");
                    self.send_question(&name_with_suffix).await
                },

                _ = close_query_signal.recv() => {
                    log::info!("Query close signal received.");
                    return Err(Error::ErrConnectionClosed)
                },

                _ = closed.changed() => {
                    log::info!("Connection close signal received by query.");
                    return Err(Error::ErrConnectionClosed)
                },

                res_opt = query_rx.recv() =>{
                    log::info!("Received query result");
                    if let Some(res) = res_opt{
                        return Ok((res.answer, res.addr));
                    }
                }
            }
        }
    }

    async fn send_question(&self, name: &str) {
        let socket = self.socket.lock().await.clone();
        let Some(socket) = socket else {
            log::warn!("Cannot send mDNS question on a closed connection");
            return;
        };

        let packed_name = match Name::new(name) {
            Ok(pn) => pn,
            Err(err) => {
                log::warn!("Failed to construct mDNS packet: {err}");
                return;
            }
        };

        let raw_query = {
            let mut msg = Message {
                header: Header::default(),
                questions: vec![Question {
                    typ: DnsType::A,
                    class: DNSCLASS_INET,
                    name: packed_name,
                }],
                ..Default::default()
            };

            match msg.pack() {
                Ok(v) => v,
                Err(err) => {
                    log::error!("Failed to construct mDNS packet {err}");
                    return;
                }
            }
        };

        log::trace!("{:?} sending {:?}...", socket.local_addr(), raw_query);
        if let Err(err) = socket.send_to(&raw_query, self.dst_addr).await {
            log::error!("Failed to send mDNS packet {err}");
        }
    }

    async fn start(
        mut closed_rx: mpsc::Receiver<()>,
        close_server: Arc<atomic::AtomicBool>,
        socket: Arc<UdpSocket>,
        local_names: Vec<String>,
        dst_addr: SocketAddr,
        queries: Arc<Mutex<Vec<Query>>>,
        reach: Reach,
    ) -> Result<()> {
        log::info!("Looping and listening {:?}", socket.local_addr());

        let mut b = vec![0u8; INBOUND_BUFFER_SIZE];
        let (mut n, mut src);

        loop {
            tokio::select! {
                _ = closed_rx.recv() => {
                    log::info!("Closing server connection");
                    close_server.store(true, atomic::Ordering::SeqCst);

                    return Ok(());
                }

                result = socket.recv_from(&mut b) => {
                    match result{
                        Ok((len, addr)) => {
                            n = len;
                            src = addr;
                            log::trace!("Received new connection from {addr:?}");
                        },

                        Err(err) => {
                            log::error!("Error receiving from socket connection: {err:?}");
                            continue;
                        },
                    }
                }
            }

            let mut p = Parser::default();
            if let Err(err) = p.start(&b[..n]) {
                log::error!("Failed to parse mDNS packet {err}");
                continue;
            }

            run(&mut p, &socket, &local_names, src, dst_addr, &queries, reach).await
        }
    }
}

async fn run(
    p: &mut Parser<'_>,
    socket: &Arc<UdpSocket>,
    local_names: &[String],
    src: SocketAddr,
    dst_addr: SocketAddr,
    queries: &Arc<Mutex<Vec<Query>>>,
    reach: Reach,
) {
    let mut interface_addr = None;
    for _ in 0..=MAX_MESSAGE_RECORDS {
        let q = match p.question() {
            Ok(q) => q,
            Err(err) => {
                if Error::ErrSectionDone == err {
                    log::trace!("Parsing has completed");
                    break;
                } else {
                    log::error!("Failed to parse mDNS packet {err}");
                    return;
                }
            }
        };

        for local_name in local_names {
            if *local_name == q.name.data {
                let interface_addr = match interface_addr {
                    Some(addr) => addr,
                    None => match address_to_answer_with(src, reach).await {
                        Ok(addr) => {
                            interface_addr.replace(addr);
                            addr
                        }
                        Err(e) => {
                            log::warn!(
                                "Failed to get local interface to communicate with {}: {:?}",
                                src,
                                e
                            );
                            continue;
                        }
                    },
                };

                log::trace!(
                    "Found local name: {} to send answer, IP {}, interface addr {}",
                    local_name,
                    src.ip(),
                    interface_addr
                );
                if let Err(e) =
                    send_answer(socket, &interface_addr, &q.name.data, src.ip(), dst_addr).await
                {
                    log::error!("Error sending answer to client: {e:?}");
                    continue;
                };
            }
        }
    }

    // There might be more than MAX_MESSAGE_RECORDS questions, so skip the rest
    let _ = p.skip_all_questions();

    for _ in 0..=MAX_MESSAGE_RECORDS {
        let a = match p.answer_header() {
            Ok(a) => a,
            Err(err) => {
                if Error::ErrSectionDone != err {
                    log::warn!("Failed to parse mDNS packet {err}");
                }
                return;
            }
        };

        if a.typ != DnsType::A && a.typ != DnsType::Aaaa {
            continue;
        }

        // Over the loopback interface every answer comes from the loopback address, which tells nothing of where the
        // name is. The record tells it.
        let src = match reach {
            Reach::Network => src,
            Reach::ThisComputer => match address_of_this_computer_in_answer(p, &a) {
                Some(ip) => SocketAddr::new(ip, src.port()),
                None => continue,
            },
        };

        let mut qs = queries.lock().await;
        for j in (0..qs.len()).rev() {
            if qs[j].name_with_suffix == a.name.data {
                let _ = qs[j]
                    .query_result_chan
                    .send(QueryResult {
                        answer: a.clone(),
                        addr: src,
                    })
                    .await;
                qs.remove(j);
            }
        }
    }
}

async fn send_answer(
    socket: &Arc<UdpSocket>,
    interface_addr: &SocketAddr,
    name: &str,
    dst: IpAddr,
    dst_addr: SocketAddr,
) -> Result<()> {
    let raw_answer = {
        let mut msg = Message {
            header: Header {
                response: true,
                authoritative: true,
                ..Default::default()
            },

            answers: vec![Resource {
                header: ResourceHeader {
                    typ: DnsType::A,
                    class: DNSCLASS_INET,
                    name: Name::new(name)?,
                    ttl: RESPONSE_TTL,
                    ..Default::default()
                },
                body: Some(Box::new(AResource {
                    a: match interface_addr.ip() {
                        IpAddr::V4(ip) => ip.octets(),
                        IpAddr::V6(_) => {
                            return Err(Error::Other("Unexpected IpV6 addr".to_owned()))
                        }
                    },
                })),
            }],
            ..Default::default()
        };

        msg.pack()?
    };

    socket.send_to(&raw_answer, dst_addr).await?;
    log::trace!("Sent answer to IP {dst}");

    Ok(())
}

async fn address_to_answer_with(src: SocketAddr, reach: Reach) -> std::io::Result<SocketAddr> {
    match reach {
        Reach::Network => get_interface_addr_for_ip(src).await,
        Reach::ThisComputer => Ok(address_of_this_computer_for_its_programs().await),
    }
}

/// An address of this computer that a program on it reaches a socket by, where that socket is bound to an interface
/// and not to the loopback address: that of the interface that traffic to the Internet leaves by, else that of any
/// interface. No packet is sent to find it.
async fn address_of_this_computer_for_its_programs() -> SocketAddr {
    // An address kept for documentation (RFC 5737), which has a route wherever there is a default route.
    if let Ok(addr) = get_interface_addr_for_ip("192.0.2.1:9").await {
        if !addr.ip().is_loopback() && !addr.ip().is_unspecified() {
            return addr;
        }
    }
    let of_an_interface = ifaces::ifaces().ok().and_then(|interfaces| {
        interfaces.iter().find_map(|interface| match interface.addr {
            Some(SocketAddr::V4(addr)) if !addr.ip().is_loopback() => Some(SocketAddr::V4(addr)),
            _ => None,
        })
    });
    of_an_interface.unwrap_or(SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), 0))
}

/// The address in an answer, if the answer is an address record and the address is one of this computer's. The
/// answer is taken from the parser either way.
fn address_of_this_computer_in_answer(p: &mut Parser<'_>, header: &ResourceHeader) -> Option<IpAddr> {
    if header.typ != DnsType::A {
        let _ = p.skip_answer();
        return None;
    }
    let ip = IpAddr::V4(Ipv4Addr::from(p.a_resource().ok()?.a));
    let is_of_this_computer = ip.is_loopback()
        || ifaces::ifaces().is_ok_and(|interfaces| {
            interfaces
                .iter()
                .any(|interface| interface.addr.is_some_and(|addr| addr.ip() == ip))
        });
    is_of_this_computer.then_some(ip)
}

async fn get_interface_addr_for_ip(addr: impl ToSocketAddrs) -> std::io::Result<SocketAddr> {
    let socket = UdpSocket::bind("0.0.0.0:0").await?;
    socket.connect(addr).await?;
    socket.local_addr()
}
