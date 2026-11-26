#!/usr/bin/env python3
"""Local HTTP server for tests/test_engine.c.

Endpoints (all serve the same deterministic 300000-byte body,
byte i = (i*7+13) % 251):
  /file.bin   - full Range support (206 / 416 like Apache), HEAD ok
  /norng.bin  - ignores Range entirely, always 200 with full body
  /slow.bin   - 200, then drips 1 KB every 50 ms (cancel testing)
  /wrong.bin  - hostile: answers a resume with a 206 whose
                Content-Range starts at 0 and carries the full body
  /b416.bin   - like /file.bin, but its 416 carries an HTML body
  /chunk.bin  - 200 with chunked encoding and no Content-Length
Everything else: 404.
Requests are appended to $SF_SRV_LOG for the test to inspect.
"""
import os
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SIZE = 300000
BODY = bytes(((i * 7 + 13) % 251) for i in range(SIZE))
LOG = os.environ.get("SF_SRV_LOG", "")


def logline(s):
    if LOG:
        with open(LOG, "a") as f:
            f.write(s + "\n")


class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def _range(self):
        r = self.headers.get("Range")
        if not r or not r.startswith("bytes="):
            return None
        try:
            start_s, _, end_s = r[6:].partition("-")
            start = int(start_s) if start_s else 0
            end = int(end_s) if end_s else SIZE - 1
            return start, min(end, SIZE - 1)
        except ValueError:
            return None

    def _send_body(self, data):
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_HEAD(self):
        logline("HEAD %s" % self.path)
        if self.path in ("/file.bin", "/norng.bin", "/slow.bin", "/b416.bin"):
            self.send_response(200)
            self.send_header("Content-Length", str(SIZE))
            self.send_header("Accept-Ranges", "bytes")
            self.end_headers()
        else:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()

    def do_GET(self):
        rng = self.headers.get("Range")
        logline("GET %s Range=%s" % (self.path, rng or "-"))
        if self.path == "/file.bin":
            r = self._range()
            if r is not None:
                start, end = r
                if start >= SIZE:
                    self.send_response(416)
                    self.send_header("Content-Range", "bytes */%d" % SIZE)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                chunk = BODY[start:end + 1]
                self.send_response(206)
                self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, SIZE))
                self.send_header("Content-Length", str(len(chunk)))
                self.end_headers()
                self._send_body(chunk)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(SIZE))
            self.end_headers()
            self._send_body(BODY)
            return
        if self.path == "/norng.bin":
            self.send_response(200)
            self.send_header("Content-Length", str(SIZE))
            self.end_headers()
            self._send_body(BODY)
            return
        if self.path == "/slow.bin":
            self.send_response(200)
            self.send_header("Content-Length", str(SIZE))
            self.end_headers()
            sent = 0
            while sent < SIZE:
                try:
                    self.wfile.write(BODY[sent:sent + 1024])
                    self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError):
                    return
                sent += 1024
                time.sleep(0.05)
            return
        if self.path == "/wrong.bin":
            # Hostile resume answer: 206, but the range starts at
            # 0 and the body is the whole file. Appending it to a
            # partial would corrupt silently; the engine must
            # refuse it.
            if self.headers.get("Range"):
                self.send_response(206)
                self.send_header("Content-Range", "bytes 0-%d/%d" % (SIZE - 1, SIZE))
                self.send_header("Content-Length", str(SIZE))
                self.end_headers()
                self._send_body(BODY)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(SIZE))
            self.end_headers()
            self._send_body(BODY)
            return
        if self.path == "/b416.bin":
            r = self._range()
            if r is not None:
                start, end = r
                if start >= SIZE:
                    page = b"<html><body>416 Range Not Satisfiable</body></html>"
                    self.send_response(416)
                    self.send_header("Content-Range", "bytes */%d" % SIZE)
                    self.send_header("Content-Type", "text/html")
                    self.send_header("Content-Length", str(len(page)))
                    self.end_headers()
                    self._send_body(page)
                    return
                chunk = BODY[start:end + 1]
                self.send_response(206)
                self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, SIZE))
                self.send_header("Content-Length", str(len(chunk)))
                self.end_headers()
                self._send_body(chunk)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(SIZE))
            self.end_headers()
            self._send_body(BODY)
            return
        if self.path == "/chunk.bin":
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            try:
                off = 0
                while off < SIZE:
                    piece = BODY[off:off + 65536]
                    self.wfile.write(b"%x\r\n" % len(piece))
                    self.wfile.write(piece)
                    self.wfile.write(b"\r\n")
                    off += len(piece)
                self.wfile.write(b"0\r\n\r\n")
                self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        self.send_response(404)
        body = b"not here"
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self._send_body(body)


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 18741
    ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
