//! GET requests through WinHTTP, Windows' own HTTP client: it uses the system's certificate store and proxy settings,
//! and needs no TLS library of ours. Plain HTTP is only allowed to this PC itself, which the tests use.

use crate::{Context, Error, Result, fail, win::wide};
use std::ffi::c_void;
use std::io;
use windows::Win32::Networking::WinHttp::{
    INTERNET_DEFAULT_HTTPS_PORT, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_ADDREQ_FLAG_ADD, WINHTTP_FLAG_SECURE,
    WINHTTP_OPEN_REQUEST_FLAGS, WINHTTP_QUERY_ETAG, WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_QUERY_STATUS_CODE,
    WinHttpAddRequestHeaders, WinHttpCloseHandle, WinHttpConnect, WinHttpOpen, WinHttpOpenRequest,
    WinHttpQueryDataAvailable, WinHttpQueryHeaders, WinHttpReadData, WinHttpReceiveResponse, WinHttpSendRequest,
    WinHttpSetTimeouts,
};
use windows::core::PCWSTR;

struct Handle(*mut c_void);

impl Drop for Handle {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe {
                let _ = WinHttpCloseHandle(self.0);
            }
        }
    }
}

// SAFETY: WinHTTP handles may be used from any thread.
unsafe impl Send for Handle {}

pub struct Client {
    session: Handle,
}

/// The parts of a URL that WinHTTP takes apart.
#[derive(Debug, PartialEq, Eq)]
pub struct Target {
    pub secure: bool,
    pub host: String,
    pub port: u16,
    /// The path and query, starting with `/`.
    pub path: String,
}

pub fn parse_url(url: &str) -> Result<Target> {
    let (secure, rest) = if let Some(rest) = url.strip_prefix("https://") {
        (true, rest)
    } else if let Some(rest) = url.strip_prefix("http://") {
        (false, rest)
    } else {
        fail!("{url:?} is not an http(s) URL");
    };
    let (authority, path) = match rest.find('/') {
        Some(index) => (&rest[..index], &rest[index..]),
        None => (rest, "/"),
    };
    if authority.is_empty() || authority.contains('@') {
        fail!("{url:?} has no host, or has a user name in it");
    }
    let (host, port) = match authority.rsplit_once(':') {
        Some((host, port)) if !host.ends_with(']') || authority.starts_with('[') => {
            let port: u16 = port
                .parse()
                .map_err(|_| Error::new(format!("{url:?} has an invalid port")))?;
            (host.to_owned(), port)
        }
        _ => (
            authority.to_owned(),
            if secure { INTERNET_DEFAULT_HTTPS_PORT } else { 80 },
        ),
    };
    if !secure && !matches!(host.as_str(), "127.0.0.1" | "localhost" | "[::1]") {
        fail!("{url:?} is plain HTTP to another machine; only HTTPS is allowed there");
    }
    Ok(Target {
        secure,
        host,
        port,
        path: path.to_owned(),
    })
}

pub struct Response {
    pub status: u32,
    pub etag: Option<String>,
}

impl Client {
    pub fn new() -> Result<Self> {
        let session = unsafe {
            WinHttpOpen(
                &windows::core::HSTRING::from("Oxide"),
                WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                PCWSTR::null(),
                PCWSTR::null(),
                0,
            )
        };
        if session.is_null() {
            return Err(windows::core::Error::from_thread().into());
        }
        let session = Handle(session);
        unsafe { WinHttpSetTimeouts(session.0, 15_000, 15_000, 30_000, 60_000) }.context("setting timeouts")?;
        Ok(Self { session })
    }

    /// Sends a GET request and passes the body to `sink` as it arrives.
    pub fn get(
        &self,
        url: &str,
        headers: &[(&str, &str)],
        sink: impl FnMut(&[u8]) -> io::Result<()>,
    ) -> Result<Response> {
        self.send("GET", url, headers, None, sink)
    }

    /// Sends a POST request with `body`, and reads (and drops) at most 64 KB of the answer.
    pub fn post(&self, url: &str, headers: &[(&str, &str)], body: &[u8]) -> Result<Response> {
        let mut size = 0usize;
        self.send("POST", url, headers, Some(body), |block| {
            size += block.len();
            if size > 64 << 10 {
                return Err(io::Error::other("the answer is larger than 64 KB"));
            }
            Ok(())
        })
    }

    fn send(
        &self,
        method: &str,
        url: &str,
        headers: &[(&str, &str)],
        body: Option<&[u8]>,
        mut sink: impl FnMut(&[u8]) -> io::Result<()>,
    ) -> Result<Response> {
        let target = parse_url(url)?;
        let host = wide(&target.host);
        let connection = Handle(unsafe { WinHttpConnect(self.session.0, PCWSTR(host.as_ptr()), target.port, 0) });
        if connection.0.is_null() {
            return Err(Error::new(format!(
                "connecting to {}: {}",
                target.host,
                windows::core::Error::from_thread()
            )));
        }
        let path = wide(&target.path);
        let flags = if target.secure {
            WINHTTP_FLAG_SECURE
        } else {
            WINHTTP_OPEN_REQUEST_FLAGS(0)
        };
        let request = Handle(unsafe {
            WinHttpOpenRequest(
                connection.0,
                &windows::core::HSTRING::from(method),
                PCWSTR(path.as_ptr()),
                PCWSTR::null(),
                PCWSTR::null(),
                std::ptr::null(),
                flags,
            )
        });
        if request.0.is_null() {
            return Err(windows::core::Error::from_thread().into());
        }
        if !headers.is_empty() {
            let text: String = headers
                .iter()
                .map(|(name, value)| format!("{name}: {value}\r\n"))
                .collect();
            let text: Vec<u16> = text.encode_utf16().collect();
            unsafe { WinHttpAddRequestHeaders(request.0, &text, WINHTTP_ADDREQ_FLAG_ADD) }.context("adding headers")?;
        }
        let (optional, length) = match body {
            Some(body) => (Some(body.as_ptr().cast()), body.len() as u32),
            None => (None, 0),
        };
        unsafe {
            WinHttpSendRequest(request.0, None, optional, length, length, 0).context(format!("requesting {url}"))?;
            WinHttpReceiveResponse(request.0, std::ptr::null_mut()).context(format!("waiting for {url}"))?;
        }

        let mut status = 0u32;
        let mut length = size_of::<u32>() as u32;
        unsafe {
            WinHttpQueryHeaders(
                request.0,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                PCWSTR::null(),
                Some((&raw mut status).cast()),
                &mut length,
                std::ptr::null_mut(),
            )
        }
        .context("reading the status")?;
        let etag = query_text(&request, WINHTTP_QUERY_ETAG);

        let mut buffer = vec![0u8; 1 << 16];
        loop {
            let mut available = 0u32;
            unsafe { WinHttpQueryDataAvailable(request.0, &mut available) }.context(format!("reading {url}"))?;
            if available == 0 {
                break;
            }
            let mut read = 0u32;
            let wanted = (available as usize).min(buffer.len()) as u32;
            unsafe { WinHttpReadData(request.0, buffer.as_mut_ptr().cast(), wanted, &mut read) }
                .context(format!("reading {url}"))?;
            if read == 0 {
                break;
            }
            sink(&buffer[..read as usize]).context(format!("storing {url}"))?;
        }
        Ok(Response { status, etag })
    }

    /// A GET whose whole body is wanted, as for small files.
    pub fn get_bytes(&self, url: &str, headers: &[(&str, &str)]) -> Result<(Response, Vec<u8>)> {
        let mut body = Vec::new();
        let response = self.get(url, headers, |block| {
            if body.len() + block.len() > 4 << 20 {
                return Err(io::Error::other("the answer is larger than 4 MB"));
            }
            body.extend_from_slice(block);
            Ok(())
        })?;
        Ok((response, body))
    }
}

fn query_text(request: &Handle, level: u32) -> Option<String> {
    let mut buffer = vec![0u16; 256];
    let mut length = (buffer.len() * 2) as u32;
    unsafe {
        WinHttpQueryHeaders(
            request.0,
            level,
            PCWSTR::null(),
            Some(buffer.as_mut_ptr().cast()),
            &mut length,
            std::ptr::null_mut(),
        )
    }
    .ok()?;
    Some(String::from_utf16_lossy(&buffer[..length as usize / 2]))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{BufRead, BufReader, Write};
    use std::net::TcpListener;

    #[test]
    fn takes_urls_apart_and_refuses_plain_http_elsewhere() {
        let target = parse_url("https://feed.example.workers.dev/releases/x/oxide.zip").unwrap();
        assert_eq!(
            target,
            Target {
                secure: true,
                host: "feed.example.workers.dev".into(),
                port: 443,
                path: "/releases/x/oxide.zip".into()
            }
        );
        let target = parse_url("http://127.0.0.1:8080/latest.json").unwrap();
        assert_eq!(
            (target.secure, target.port, target.path.as_str()),
            (false, 8080, "/latest.json")
        );
        assert_eq!(parse_url("https://example.org").unwrap().path, "/");
        assert!(parse_url("http://example.org/latest.json").is_err());
        assert!(parse_url("ftp://example.org/").is_err());
        assert!(parse_url("https://user@example.org/").is_err());
    }

    #[test]
    fn reads_the_status_the_etag_and_the_body() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let server = std::thread::spawn(move || {
            let (stream, _) = listener.accept().unwrap();
            let mut reader = BufReader::new(stream.try_clone().unwrap());
            let mut request = Vec::new();
            loop {
                let mut line = String::new();
                reader.read_line(&mut line).unwrap();
                if line == "\r\n" || line.is_empty() {
                    break;
                }
                request.push(line.trim_end().to_owned());
            }
            let mut stream = stream;
            stream
                .write_all(b"HTTP/1.1 200 OK\r\nETag: \"abc\"\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhello")
                .unwrap();
            request
        });
        let client = Client::new().unwrap();
        let (response, body) = client
            .get_bytes(
                &format!("http://127.0.0.1:{port}/latest.json"),
                &[("Authorization", "Bearer token")],
            )
            .unwrap();
        assert_eq!(response.status, 200);
        assert_eq!(response.etag.as_deref(), Some("\"abc\""));
        assert_eq!(body, b"hello");
        let request = server.join().unwrap();
        assert_eq!(request[0], "GET /latest.json HTTP/1.1");
        assert!(request.iter().any(|line| line == "Authorization: Bearer token"));
    }
}
