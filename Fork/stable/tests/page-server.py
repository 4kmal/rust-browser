"""Local pages for the tests in Fork/stable/tests: answers every GET with a small page and writes each request's path to
a log, so a test can tell when the browser loaded (or reloaded) a tab. Listens on 127.0.0.1 only, on a free port, which
it writes to the given file.

    python -I page-server.py <port file> <request log>

Paths with a meaning of their own, for cancelled-quit.ps1:

    /leave     a page that asks before it is left once it has been clicked (browsers ask only then), and that starts
               downloading /download at the first click, through a link with a download attribute
    /clicked   what /leave requests when it is clicked
    /download  the first time, a download that takes ten minutes and cannot be resumed; after that, a small one
"""

import http.server
import pathlib
import sys
import threading
import time

port_file, request_log = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])

LEAVE_PAGE = """<!doctype html><title>Oxide test /leave</title>
<style>html, body { margin: 0; height: 100%; }</style>
<body><p>Oxide test page /leave: click anywhere, and leaving asks first.</p>
<a id="download" href="/download" download="oxide-test-download.bin">download</a>
<script>
let downloading = false;
addEventListener("beforeunload", event => { event.preventDefault(); event.returnValue = "unsaved"; });
addEventListener("click", () => {
    fetch("/clicked", { cache: "no-store" });
    if (!downloading) {
        downloading = true;
        document.getElementById("download").click();
    }
});
</script>"""

slow_download_started = threading.Event()


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        with request_log.open("a", encoding="utf-8") as log:
            log.write(f"{time.time():.3f} {self.path}\n")
        if self.path == "/download":
            self.send_download()
            return
        if self.path == "/leave":
            body = LEAVE_PAGE.encode()
        else:
            body = f"<!doctype html><title>Oxide test {self.path}</title><p>Oxide test page {self.path}</p>".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    # No length, no Accept-Ranges and no validator, so the browser cannot resume it, and asks before it quits.
    def send_download(self):
        slow = not slow_download_started.is_set()
        slow_download_started.set()
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Disposition", 'attachment; filename="oxide-test-download.bin"')
        self.send_header("Cache-Control", "no-store")
        if not slow:
            self.send_header("Content-Length", "16")
            self.end_headers()
            self.wfile.write(b"oxide test file\n")
            return
        self.end_headers()
        try:
            for _ in range(1200):
                self.wfile.write(b"x" * 1024)
                self.wfile.flush()
                time.sleep(0.5)
        except OSError:
            pass

    def log_message(self, *arguments):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
server.daemon_threads = True
port_file.write_text(str(server.server_address[1]))
server.serve_forever()
