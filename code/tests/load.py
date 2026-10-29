"""Reproducible load measurements for the coursework HTTP server.

The script is test tooling, not part of the server.  It starts an isolated
server instance, generates a payload, and writes measured values to CSV.
"""

import argparse
import csv
import os
from pathlib import Path
import platform
import resource
import select
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time


MIB = 1024 * 1024
CSV_FIELDS = [
    "timestamp",
    "system",
    "kernel",
    "machine",
    "python",
    "rlimit_nofile",
    "mode",
    "repetition",
    "clients",
    "client_id",
    "threads",
    "max_connections",
    "server_timeout_seconds",
    "configured_duration_seconds",
    "warmup_seconds",
    "resource",
    "file_bytes",
    "elapsed_seconds",
    "completed",
    "errors",
    "body_bytes",
    "throughput_mib_s",
    "median_request_ms",
    "p95_request_ms",
    "accepted_connections",
]


def positive_int(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("expected a positive integer")
    return number


def nonnegative_int(value):
    number = int(value)
    if number < 0:
        raise argparse.ArgumentTypeError("expected a non-negative integer")
    return number


def positive_float(value):
    number = float(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("expected a positive number")
    return number


def int_list(value):
    try:
        result = [positive_int(item.strip()) for item in value.split(",")]
    except (ValueError, argparse.ArgumentTypeError) as error:
        raise argparse.ArgumentTypeError(
            "expected comma-separated positive integers"
        ) from error
    if not result:
        raise argparse.ArgumentTypeError("the list must not be empty")
    return result


def percentile(values, fraction):
    if not values:
        return 0.0
    ordered = sorted(values)
    index = min(len(ordered) - 1, int((len(ordered) - 1) * fraction + 0.5))
    return ordered[index]


def write_payload(path, size):
    block = bytes(range(256)) * 4096
    remaining = size
    with path.open("wb") as output:
        while remaining:
            part = block[: min(remaining, len(block))]
            output.write(part)
            remaining -= len(part)


class ManagedServer:
    def __init__(self, binary, site, args):
        self.temporary = tempfile.TemporaryDirectory(prefix="coursework-load-")
        temporary_path = Path(self.temporary.name)
        self.root = temporary_path / "www"
        shutil.copytree(site, self.root)
        self.log = temporary_path / "server.log"
        self.resource_path = "/"
        self.file_bytes = (self.root / "index.html").stat().st_size
        if args.file_size:
            payload = self.root / "load.bin"
            write_payload(payload, args.file_size)
            self.resource_path = "/load.bin"
            self.file_bytes = args.file_size

        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            self.port = reservation.getsockname()[1]

        command = [
            str(binary),
            "--root",
            str(self.root),
            "--address",
            "127.0.0.1",
            "--port",
            str(self.port),
            "--threads",
            str(args.threads),
            "--max-connections",
            str(args.max_connections),
            "--timeout",
            str(args.server_timeout),
            "--log",
            str(self.log),
        ]
        self.process = subprocess.Popen(
            command, stdout=subprocess.PIPE, stderr=subprocess.PIPE
        )
        readable, _, _ = select.select([self.process.stdout], [], [], 10)
        line = self.process.stdout.readline() if readable else b""
        if not line.startswith(b"Listening on"):
            self.process.kill()
            _, error = self.process.communicate()
            self.temporary.cleanup()
            raise RuntimeError(
                f"server did not start: {line!r} {error.decode(errors='replace')}"
            )

    def accepted_connections(self):
        sockets = 0
        for descriptor in Path(f"/proc/{self.process.pid}/fd").iterdir():
            try:
                if os.readlink(descriptor).startswith("socket:"):
                    sockets += 1
            except FileNotFoundError:
                pass
        return max(0, sockets - 1)  # Do not count the listening socket.

    def wait_until_idle(self, timeout):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.accepted_connections() == 0:
                return
            time.sleep(0.02)
        raise RuntimeError("server still owns client sockets after a measurement")

    def close(self):
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGTERM)
        try:
            _, error = self.process.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.communicate()
            self.temporary.cleanup()
            raise RuntimeError("server did not stop within 10 seconds")
        try:
            if self.process.returncode != 0 or error:
                raise RuntimeError(
                    f"server exited with {self.process.returncode}: "
                    f"{error.decode(errors='replace')}"
                )
        finally:
            self.temporary.cleanup()


def receive_response(sock):
    received = b""
    while b"\r\n\r\n" not in received:
        chunk = sock.recv(65536)
        if not chunk:
            raise RuntimeError("connection closed before response headers")
        received += chunk
        if len(received) > 65536:
            raise RuntimeError("response headers are too large")

    header, body = received.split(b"\r\n\r\n", 1)
    lines = header.decode("ascii").split("\r\n")
    status = int(lines[0].split()[1])
    fields = dict(line.split(": ", 1) for line in lines[1:])
    expected = int(fields["Content-Length"])
    body_bytes = len(body)
    while True:
        chunk = sock.recv(65536)
        if not chunk:
            break
        body_bytes += len(chunk)
    if status != 200:
        raise RuntimeError(f"unexpected HTTP status {status}")
    if body_bytes != expected:
        raise RuntimeError(f"received {body_bytes} body bytes, expected {expected}")
    return body_bytes


def fetch_once(port, path, timeout):
    started = time.monotonic()
    request = f"GET {path} HTTP/1.1\r\nHost: localhost\r\n\r\n".encode()
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as sock:
        sock.settimeout(timeout)
        sock.sendall(request)
        body_bytes = receive_response(sock)
    return body_bytes, time.monotonic() - started


def throughput_worker(server, args, barrier, start_time, deadline, result):
    barrier.wait()
    delay = start_time - time.monotonic()
    if delay > 0:
        time.sleep(delay)
    while time.monotonic() < deadline:
        try:
            body_bytes, elapsed = fetch_once(
                server.port, server.resource_path, args.socket_timeout
            )
            result["body_bytes"] += body_bytes
            result["completed"] += 1
            result["durations"].append(elapsed)
        except (OSError, RuntimeError, ValueError) as error:
            result["errors"] += 1
            if not result["first_error"]:
                result["first_error"] = str(error)


def run_throughput_once(server, args, clients):
    results = [
        {
            "body_bytes": 0,
            "completed": 0,
            "errors": 0,
            "durations": [],
            "first_error": "",
        }
        for _ in range(clients)
    ]
    barrier = threading.Barrier(clients + 1)
    start_time = time.monotonic() + 0.1
    deadline = start_time + args.duration
    workers = [
        threading.Thread(
            target=throughput_worker,
            args=(server, args, barrier, start_time, deadline, results[index]),
        )
        for index in range(clients)
    ]
    for worker in workers:
        worker.start()
    barrier.wait()
    for worker in workers:
        worker.join()
    elapsed = max(time.monotonic() - start_time, args.duration)
    return results, elapsed


def row_base(server, args, mode, repetition, clients):
    return {
        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "system": args.system,
        "kernel": args.kernel,
        "machine": args.machine,
        "python": args.python,
        "rlimit_nofile": args.rlimit_nofile,
        "mode": mode,
        "repetition": repetition,
        "clients": clients,
        "threads": args.threads,
        "max_connections": args.max_connections,
        "server_timeout_seconds": args.server_timeout,
        "configured_duration_seconds": args.duration if mode == "throughput" else "",
        "warmup_seconds": args.warmup if mode == "throughput" else "",
        "resource": server.resource_path,
        "file_bytes": server.file_bytes,
    }


def add_throughput_rows(rows, server, args, repetition, clients, results, elapsed):
    all_durations = []
    for client_id, result in enumerate(results, 1):
        all_durations.extend(result["durations"])
        row = row_base(server, args, "throughput", repetition, clients)
        row.update(
            {
                "client_id": client_id,
                "elapsed_seconds": f"{elapsed:.6f}",
                "completed": result["completed"],
                "errors": result["errors"],
                "body_bytes": result["body_bytes"],
                "throughput_mib_s": f"{result['body_bytes'] / MIB / elapsed:.6f}",
                "median_request_ms": (
                    f"{statistics.median(result['durations']) * 1000:.3f}"
                    if result["durations"]
                    else ""
                ),
                "p95_request_ms": (
                    f"{percentile(result['durations'], 0.95) * 1000:.3f}"
                    if result["durations"]
                    else ""
                ),
                "accepted_connections": "",
            }
        )
        rows.append(row)

    body_bytes = sum(result["body_bytes"] for result in results)
    completed = sum(result["completed"] for result in results)
    errors = sum(result["errors"] for result in results)
    total = row_base(server, args, "throughput", repetition, clients)
    total.update(
        {
            "client_id": "total",
            "elapsed_seconds": f"{elapsed:.6f}",
            "completed": completed,
            "errors": errors,
            "body_bytes": body_bytes,
            "throughput_mib_s": f"{body_bytes / MIB / elapsed:.6f}",
            "median_request_ms": (
                f"{statistics.median(all_durations) * 1000:.3f}"
                if all_durations
                else ""
            ),
            "p95_request_ms": (
                f"{percentile(all_durations, 0.95) * 1000:.3f}"
                if all_durations
                else ""
            ),
            "accepted_connections": "",
        }
    )
    rows.append(total)
    first_errors = [result["first_error"] for result in results if result["first_error"]]
    print(
        f"throughput clients={clients} repetition={repetition}: "
        f"{body_bytes / MIB / elapsed:.2f} MiB/s, "
        f"completed={completed}, errors={errors}"
    )
    if first_errors:
        print(f"  first error: {first_errors[0]}", file=sys.stderr)


def wait_for_accepted(server, expected, timeout):
    deadline = time.monotonic() + timeout
    maximum = 0
    unchanged_since = time.monotonic()
    while time.monotonic() < deadline:
        current = server.accepted_connections()
        if current > maximum:
            maximum = current
            unchanged_since = time.monotonic()
        if maximum >= expected or time.monotonic() - unchanged_since >= 0.3:
            break
        time.sleep(0.02)
    return maximum


def run_connections_once(server, args, clients):
    sockets = []
    started = time.monotonic()
    partial = b"GET / HTTP/1.1\r\nHost:"
    completion = b" localhost\r\n\r\n"
    try:
        for _ in range(clients):
            try:
                sock = socket.create_connection(
                    ("127.0.0.1", server.port), timeout=args.socket_timeout
                )
                sock.settimeout(args.socket_timeout)
                sock.sendall(partial)
                sockets.append(sock)
            except OSError:
                pass
        expected = min(len(sockets), args.max_connections)
        accepted = wait_for_accepted(server, expected, args.settle_timeout)
        for sock in sockets:
            try:
                sock.sendall(completion)
            except OSError:
                pass
        completed = 0
        body_bytes = 0
        for sock in sockets:
            try:
                body_bytes += receive_response(sock)
                completed += 1
            except (OSError, RuntimeError, ValueError):
                pass
        elapsed = time.monotonic() - started
    finally:
        for sock in sockets:
            sock.close()
    server.wait_until_idle(args.socket_timeout)
    errors = clients - completed
    return len(sockets), accepted, completed, errors, body_bytes, elapsed


def add_connection_row(rows, server, args, repetition, clients, result):
    opened, accepted, completed, errors, body_bytes, elapsed = result
    row = row_base(server, args, "connections", repetition, clients)
    row.update(
        {
            "client_id": "total",
            "elapsed_seconds": f"{elapsed:.6f}",
            "completed": completed,
            "errors": errors,
            "body_bytes": body_bytes,
            "throughput_mib_s": "",
            "median_request_ms": "",
            "p95_request_ms": "",
            "accepted_connections": accepted,
        }
    )
    rows.append(row)
    print(
        f"connections clients={clients} repetition={repetition}: "
        f"opened={opened}, accepted={accepted}, completed={completed}, errors={errors}"
    )


def parse_arguments():
    parser = argparse.ArgumentParser(
        description="Measure server throughput and accepted simultaneous connections."
    )
    parser.add_argument("binary", type=Path)
    parser.add_argument(
        "--mode", choices=("all", "throughput", "connections"), default="all"
    )
    parser.add_argument("--clients", type=int_list, default=[1, 8, 32])
    parser.add_argument(
        "--connection-counts", type=int_list, default=[32, 128, 256]
    )
    parser.add_argument("--duration", type=positive_float, default=3.0)
    parser.add_argument("--warmup", type=positive_float, default=1.0)
    parser.add_argument("--repetitions", type=positive_int, default=3)
    parser.add_argument("--file-size", type=nonnegative_int, default=MIB)
    parser.add_argument("--threads", type=positive_int, default=4)
    parser.add_argument("--max-connections", type=positive_int, default=512)
    parser.add_argument("--server-timeout", type=positive_int, default=15)
    parser.add_argument("--socket-timeout", type=positive_float, default=10.0)
    parser.add_argument("--settle-timeout", type=positive_float, default=2.0)
    parser.add_argument(
        "--output", type=Path, default=Path("build/load-results.csv")
    )
    return parser.parse_args()


def validate(args):
    if not args.binary.is_file():
        raise SystemExit(f"server binary does not exist: {args.binary}")
    if args.threads > 64:
        raise SystemExit("--threads must not exceed the server limit of 64")
    if args.max_connections > 992:
        raise SystemExit("--max-connections must not exceed the server limit of 992")
    if args.mode in ("all", "throughput") and max(args.clients) > args.max_connections:
        raise SystemExit("throughput client count exceeds --max-connections")


def main():
    args = parse_arguments()
    validate(args)
    binary = args.binary.resolve()
    site = Path(__file__).resolve().parents[1] / "www"
    soft_limit, hard_limit = resource.getrlimit(resource.RLIMIT_NOFILE)
    args.system = platform.system()
    args.kernel = platform.release()
    args.machine = platform.machine()
    args.python = platform.python_version()
    args.rlimit_nofile = f"{soft_limit}/{hard_limit}"
    print(
        f"system={args.system} {args.kernel}, machine={args.machine}, "
        f"python={args.python}, RLIMIT_NOFILE={args.rlimit_nofile}"
    )
    print(
        f"server threads={args.threads}, max_connections={args.max_connections}, "
        f"file_size={args.file_size}"
    )

    rows = []
    server = ManagedServer(binary, site, args)
    try:
        if args.mode in ("all", "throughput"):
            original_duration = args.duration
            for clients in args.clients:
                args.duration = args.warmup
                run_throughput_once(server, args, clients)
                args.duration = original_duration
                for repetition in range(1, args.repetitions + 1):
                    results, elapsed = run_throughput_once(server, args, clients)
                    add_throughput_rows(
                        rows, server, args, repetition, clients, results, elapsed
                    )
        if args.mode in ("all", "connections"):
            for clients in args.connection_counts:
                for repetition in range(1, args.repetitions + 1):
                    result = run_connections_once(server, args, clients)
                    add_connection_row(
                        rows, server, args, repetition, clients, result
                    )
    finally:
        server.close()

    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", newline="", encoding="utf-8") as output:
        writer = csv.DictWriter(output, fieldnames=CSV_FIELDS, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    print(f"results: {args.output.resolve()}")


if __name__ == "__main__":
    main()
