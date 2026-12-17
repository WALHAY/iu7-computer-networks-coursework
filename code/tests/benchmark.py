"""Локальные измерения для главы 4. Запуск после make."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from http.client import HTTPConnection
from pathlib import Path
from select import select
from socket import socket, SOL_SOCKET, SO_RCVBUF
from statistics import median
from subprocess import Popen
from tempfile import TemporaryDirectory
from threading import Barrier
from time import perf_counter, sleep

SERVER = Path(__file__).resolve().parents[1] / 'build/http-server'
SIZE = 64 * 1024 * 1024


def download(port, barrier):
    client = HTTPConnection('127.0.0.1', port, timeout=15)
    try:
        barrier.wait(timeout=10)
        start = perf_counter()
        client.request('GET', '/data')
        response = client.getresponse()
        size = 0
        while chunk := response.read(65536):
            size += len(chunk)
        end = perf_counter()
        if response.status != 200 or size != SIZE:
            raise ValueError((response.status, size))
        return start, end
    finally:
        client.close()


def speed(port, count):
    totals, rates = [], []
    with ThreadPoolExecutor(count) as pool:
        for iteration in range(6):
            barrier = Barrier(count)
            times = list(pool.map(download, [port] * count, [barrier] * count))
            if iteration == 0:
                continue
            elapsed = max(b for a, b in times) - min(a for a, b in times)
            totals.append(count * SIZE / elapsed / 1e6)
            rates.extend(SIZE / (b - a) / 1e6 for a, b in times)
    print(count, *(round(x, 2) for x in
                   (median(totals), min(rates), median(rates), max(rates))))


def capacity(port, count):
    # Малое окно удерживает ответы в процессе передачи до конца проверки.
    with ExitStack() as stack:
        clients = []
        for _ in range(count):
            sock = stack.enter_context(socket())
            sock.settimeout(5)
            sock.setsockopt(SOL_SOCKET, SO_RCVBUF, 8192)
            sock.connect(('127.0.0.1', port))
            sock.sendall(b'GET /data HTTP/1.0\r\n\r\n')
            clients.append(sock)
        sleep(2)
        ready, _, _ = select(clients, [], [], 0)
        for sock in ready:
            if b' 200 ' not in sock.makefile('rb').readline():
                raise ValueError('Ожидался ответ 200')
        print(count, len(ready))


def main():
    with TemporaryDirectory() as directory:
        root = Path(directory)
        (root / 'data').write_bytes(b'x' * SIZE)
        with socket() as probe:
            probe.bind(('127.0.0.1', 0))
            port = probe.getsockname()[1]
        server = Popen([SERVER, '--root', root, '--port', str(port),
                        '--log', root / 'server.log'])
        try:
            sleep(1)
            if server.poll() is not None:
                raise RuntimeError('Сервер не запустился')
            print('Клиенты, суммарная медиана, минимум, медиана, максимум (МБ/с)')
            for count in (1, 4, 8, 16, 32):
                speed(port, count)
            print('Подключения, начатые ответы')
            for count in (64, 128, 256, 320):
                capacity(port, count)
                sleep(1)
        finally:
            server.terminate()
            server.wait()


if __name__ == '__main__':
    main()
