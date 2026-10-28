"""Black-box HTTP tests. Python is test tooling only, not part of the server."""

import concurrent.futures
import hashlib
import os
from pathlib import Path
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest


BINARY = Path(sys.argv.pop(1)).resolve()
SITE = Path(__file__).resolve().parents[1] / "www"


def request_bytes(path="/", method="GET", headers=""):
    return f"{method} {path} HTTP/1.1\r\nHost: localhost\r\n{headers}\r\n".encode()


def receive(sock):
    chunks = []
    while data := sock.recv(65536):
        chunks.append(data)
    response = b"".join(chunks)
    header, body = response.split(b"\r\n\r\n", 1)
    lines = header.decode("ascii").split("\r\n")
    status = int(lines[0].split()[1])
    headers = dict(line.split(": ", 1) for line in lines[1:])
    return status, headers, body


class Server:
    def __init__(self, root, *, threads=4, limit=128, timeout=3):
        self.directory = tempfile.TemporaryDirectory(prefix="coursework-server-")
        self.log = Path(self.directory.name) / "events.log"
        # A loopback ephemeral port; only this test process owns the reservation.
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            self.port = reservation.getsockname()[1]
        self.process = subprocess.Popen(
            [str(BINARY), "--root", str(root), "--port", str(self.port),
             "--threads", str(threads), "--max-connections", str(limit),
             "--timeout", str(timeout), "--log", str(self.log)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        readable, _, _ = select.select([self.process.stdout], [], [], 10)
        line = self.process.stdout.readline() if readable else b""
        if not line.startswith(b"Listening on"):
            self.process.kill()
            _, error = self.process.communicate()
            self.directory.cleanup()
            raise RuntimeError(f"Server did not start: {line!r} {error.decode()}")

    def connect(self):
        return socket.create_connection(("127.0.0.1", self.port), timeout=10)

    def request(self, path="/", method="GET", headers="", raw=None):
        with self.connect() as sock:
            sock.sendall(raw if raw is not None else request_bytes(path, method, headers))
            return receive(sock)

    def stop(self, sig=signal.SIGTERM):
        if self.process.poll() is None:
            self.process.send_signal(sig)
        try:
            out, err = self.process.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.communicate()
            raise AssertionError("Server failed to stop within 5 seconds")
        if self.process.returncode != 0 or err:
            raise AssertionError(f"Server exit={self.process.returncode}: {out!r} {err!r}")

    def close(self):
        try:
            self.stop()
        finally:
            self.directory.cleanup()


class HTTPTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="coursework-http-")
        cls.addClassCleanup(cls.directory.cleanup)
        cls.root = Path(cls.directory.name) / "www"
        shutil.copytree(SITE, cls.root)
        (cls.root / "empty.bin").touch()
        (cls.root / "hello world.txt").write_bytes(b"hello\x00world\xff\n")
        (cls.root / "nested").mkdir()
        (cls.root / "nested" / "index.html").write_bytes(b"nested page")
        (cls.root / "no-index").mkdir()
        (cls.root / ".secret").write_text("secret")
        (cls.root / "private.txt").write_text("private")
        (cls.root / "private.txt").chmod(0)
        (cls.root / "link").symlink_to("index.html")
        (cls.root / "escape").symlink_to(Path(cls.directory.name))
        (Path(cls.directory.name) / "secret.txt").write_text("outside root")
        os.mkfifo(cls.root / "pipe")
        cls.digest = hashlib.sha256()
        with (cls.root / "large.bin").open("wb") as large:
            for i in range(128):
                block = bytes([i]) * (1024 * 1024)
                large.write(block)
                cls.digest.update(block)
        cls.server = Server(cls.root)
        cls.addClassCleanup(cls.server.close)

    def assert_response(self, path, status, method="GET", headers="", raw=None):
        actual, fields, body = self.server.request(path, method, headers, raw)
        self.assertEqual(actual, status)
        self.assertEqual(fields["Connection"], "close")
        self.assertEqual(fields["X-Content-Type-Options"], "nosniff")
        self.assertIn("Date", fields)
        if method == "HEAD":
            self.assertEqual(body, b"")
        else:
            self.assertEqual(len(body), int(fields["Content-Length"]))
        return fields, body

    def test_home_and_styles(self):
        fields, body = self.assert_response("/", 200)
        self.assertEqual(body, (SITE / "index.html").read_bytes())
        self.assertEqual(fields["Content-Type"], "text/html; charset=utf-8")
        fields, body = self.assert_response("/style.css", 200)
        self.assertEqual(body, (SITE / "style.css").read_bytes())
        self.assertEqual(fields["Content-Type"], "text/css; charset=utf-8")

    def test_head_success_and_errors(self):
        for path, status in [("/", 200), ("/missing", 404), ("/.secret", 403),
                             ("/bad%zz", 400), ("/no-index", 403)]:
            with self.subTest(path=path):
                get_fields, _ = self.assert_response(path, status)
                head_fields, _ = self.assert_response(path, status, "HEAD")
                for name in ("Content-Length", "Content-Type", "Connection"):
                    self.assertEqual(get_fields[name], head_fields[name])

    def test_large_file_integrity(self):
        digest = hashlib.sha256()
        with self.server.connect() as sock:
            sock.sendall(request_bytes("/large.bin"))
            initial = b""
            while b"\r\n\r\n" not in initial:
                initial += sock.recv(65536)
            header, body = initial.split(b"\r\n\r\n", 1)
            self.assertTrue(header.startswith(b"HTTP/1.1 200 OK\r\n"))
            self.assertIn(b"Content-Length: 134217728\r\n", header)
            digest.update(body)
            count = len(body)
            while data := sock.recv(65536):
                digest.update(data)
                count += len(data)
        self.assertEqual(count, 128 * 1024 * 1024)
        self.assertEqual(digest.digest(), self.digest.digest())
        fields, _ = self.assert_response("/large.bin", 200, "HEAD")
        self.assertEqual(int(fields["Content-Length"]), count)

    def test_empty_file(self):
        fields, body = self.assert_response("/empty.bin", 200)
        self.assertEqual(fields["Content-Length"], "0")
        self.assertEqual(body, b"")

    def test_paths_query_and_binary(self):
        for path in ["/hello%20world.txt", "/hello%20world.txt?download=true"]:
            _, body = self.assert_response(path, 200)
            self.assertEqual(body, b"hello\x00world\xff\n")
        for path in ["/nested", "/nested/", "//nested//"]:
            _, body = self.assert_response(path, 200)
            self.assertEqual(body, b"nested page")

    def test_missing_and_forbidden(self):
        self.assert_response("/missing", 404)
        for path in ["/../secret.txt", "/%2e%2e/secret.txt", "/..%2fsecret.txt",
                     "/.secret", "/%2esecret", "/link", "/escape/secret.txt",
                     "/pipe", "/private.txt", "/no-index"]:
            with self.subTest(path=path):
                self.assert_response(path, 403)

    def test_invalid_url(self):
        for path in ["/bad%", "/bad%2", "/bad%gg", "/%00", "/%0d%0aINJECT",
                     "/a%5cb", "/a#fragment"]:
            with self.subTest(path=path):
                self.assert_response(path, 400)

    def test_unsupported_methods(self):
        for method in ["POST", "PUT", "DELETE", "OPTIONS", "PATCH", "CONNECT", "CUSTOM"]:
            with self.subTest(method=method):
                fields, _ = self.assert_response("/", 405, method)
                self.assertEqual(fields["Allow"], "GET, HEAD")
        self.assert_response("/", 405, raw=request_bytes(method="POST", headers="Content-Length: 4\r\n") + b"data")

    def test_http10(self):
        self.assert_response("/", 200, raw=b"GET / HTTP/1.0\r\n\r\n")

    def test_malformed_headers(self):
        requests = [b"GET / HTTP/1.1\r\n\r\n", b"GET / HTTP/9.9\r\nHost: x\r\n\r\n",
                    b"GET  HTTP/1.1\r\nHost: x\r\n\r\n",
                    b"GET / HTTP/1.1\r\nHost: x\r\nHost: x\r\n\r\n",
                    b"GET / HTTP/1.1\r\nHost : x\r\n\r\n",
                    b"GET / HTTP/1.1\r\nHost: x\r\nX: a\x00b\r\n\r\n",
                    b"GET / HTTP/1.1\r\nHost: x\r\nX: a\nb\r\n\r\n"]
        for raw in requests:
            with self.subTest(raw=raw):
                self.assert_response("/", 400, raw=raw)

    def test_request_bodies_and_expect(self):
        for headers in ["Content-Length: 1\r\n", "Content-Length: -1\r\n",
                        "Content-Length: 0\r\nContent-Length: 0\r\n",
                        "Transfer-Encoding: chunked\r\n",
                        "Transfer-Encoding: chunked\r\nContent-Length: 0\r\n"]:
            with self.subTest(headers=headers):
                self.assert_response("/", 400, headers=headers)
        self.assert_response("/", 200, headers="Content-Length: 0\r\n")
        self.assert_response("/", 417, headers="Expect: 100-continue\r\n")

    def test_header_and_target_limits(self):
        self.assert_response("/" + "a" * 4096, 414)
        for method in ["GET", "HEAD"]:
            base = f"{method} / HTTP/1.1\r\nHost: x\r\nX: ".encode()
            raw = base + b"a" * (8192 - len(base))
            self.assert_response("/", 431, method, raw=raw)

    def test_split_header_and_half_close(self):
        with self.server.connect() as sock:
            sock.sendall(b"GET / HT")
            time.sleep(0.03)
            sock.sendall(b"TP/1.1\r\nHost: local")
            time.sleep(0.03)
            sock.sendall(b"host\r\n\r\n")
            sock.shutdown(socket.SHUT_WR)
            self.assertEqual(receive(sock)[0], 200)

    def test_one_response_per_connection(self):
        raw = request_bytes() + request_bytes("/missing")
        _, body = self.assert_response("/", 200, raw=raw)
        self.assertEqual(body, (SITE / "index.html").read_bytes())

    def test_parallel_clients(self):
        def fetch(i):
            return self.server.request("/style.css" if i % 2 else "/")[0]
        with concurrent.futures.ThreadPoolExecutor(max_workers=32) as pool:
            self.assertEqual(list(pool.map(fetch, range(160))), [200] * 160)

    def test_single_worker_multiplexing(self):
        server = Server(self.root, threads=1, timeout=5)
        self.addCleanup(server.close)
        slow = [server.connect() for _ in range(20)]
        for sock in slow:
            self.addCleanup(sock.close)
            sock.sendall(b"GET / HTTP/1.1\r\nHost:")
        with server.connect() as download:
            download.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
            download.sendall(request_bytes("/large.bin"))
            # This download stops reading; the same worker must still serve others.
            time.sleep(0.1)
            start = time.monotonic()
            for _ in range(10):
                self.assertEqual(server.request("/style.css")[0], 200)
            self.assertLess(time.monotonic() - start, 2)
            for sock in slow:
                sock.sendall(b" localhost\r\n\r\n")
            for sock in slow:
                self.assertEqual(receive(sock)[0], 200)

    def test_header_deadline_is_absolute(self):
        server = Server(self.root, threads=1, timeout=1)
        self.addCleanup(server.close)
        with server.connect() as sock:
            sock.sendall(b"GET / HTTP/1.1\r\nHost: ")
            for _ in range(4):
                time.sleep(0.3)
                sock.sendall(b"a")
            self.assertEqual(receive(sock)[0], 408)
        with server.connect() as sock:
            sock.sendall(b"HEAD / HTTP/1.1\r\nHost:")
            status, _, body = receive(sock)
            self.assertEqual(status, 408)
            self.assertEqual(body, b"")

    def test_connection_limit_and_release(self):
        server = Server(self.root, threads=1, limit=4, timeout=5)
        self.addCleanup(server.close)
        held = [server.connect() for _ in range(4)]
        for sock in held:
            self.addCleanup(sock.close)
            sock.sendall(b"GET / HTTP/1.1\r\nHost:")
        # Wait until the listener plus exactly four client sockets are owned.
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            fds = Path(f"/proc/{server.process.pid}/fd")
            sockets = []
            for fd in fds.iterdir():
                try:
                    if os.readlink(fd).startswith("socket:"):
                        sockets.append(fd)
                except FileNotFoundError:
                    pass
            if len(sockets) == 5:
                break
            time.sleep(0.02)
        self.assertEqual(len(sockets), 5)
        with server.connect() as waiting:
            waiting.sendall(request_bytes())
            self.assertEqual(select.select([waiting], [], [], 0.15)[0], [])
            held[0].close()
            self.assertEqual(receive(waiting)[0], 200)

    def test_disconnects_do_not_kill_workers(self):
        for _ in range(12):
            with self.server.connect() as sock:
                sock.sendall(request_bytes("/large.bin"))
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        self.assert_response("/", 200)

    def test_shutdown_and_logging(self):
        for sig in [signal.SIGINT, signal.SIGTERM]:
            with self.subTest(signal=sig):
                server = Server(self.root, threads=2)
                self.addCleanup(server.close)
                server.request("/missing")
                with server.connect() as sock:
                    sock.sendall(b"GET /")
                    server.stop(sig)
                events = server.log.read_text()
                self.assertIn("status=404", events)
                self.assertIn("outcome=complete", events)
                self.assertIn("server stopped active=0", events)
                self.assertEqual(events.count(" stopped\n"), 2)

    def test_cli_rejects_bad_configuration(self):
        for args in [["--threads", "0"], ["--port", "-1"], ["--threads", "65"],
                     ["--max-connections", "1024"], ["--timeout", "no"],
                     ["--port", "123junk"], ["--unknown"], ["extra"]]:
            with self.subTest(args=args):
                result = subprocess.run([str(BINARY), *args], capture_output=True, timeout=3)
                self.assertNotEqual(result.returncode, 0)
        result = subprocess.run([str(BINARY), "--help"], capture_output=True, timeout=3)
        self.assertEqual(result.returncode, 0)
        self.assertIn(b"--max-connections", result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
