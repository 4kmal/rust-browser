"""A local page for Fork/stable/tests/real-browser.ps1: answers every GET with a small page and writes each request's
path to a log, so the test can tell when the browser loaded (or reloaded) a tab. Listens on 127.0.0.1 only, on a free
port, which it writes to the given file.

    python -I page-server.py <port file> <request log>
"""

import http.server
import pathlib
import sys
import time

port_file, request_log = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        with request_log.open("a", encoding="utf-8") as log:
            log.write(f"{time.time():.3f} {self.path}\n")
        body = f"<!doctype html><title>Oxide test {self.path}</title><p>Oxide test page {self.path}</p>".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *arguments):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
port_file.write_text(str(server.server_address[1]))
server.serve_forever()
