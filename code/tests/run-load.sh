#!/usr/bin/env bash
# Полная серия; запускать внутри nix-shell из любого каталога проекта.
set -eu

cd "$(dirname "$0")/.."
output=${1:-build/load-experiment}
mkdir -p "$(dirname "$output")"
# Не заменяем ранее полученные измерения при повторном запуске.
mkdir "$output"
output=$(realpath "$output")
make

python3 - "$output/environment.txt" <<'PY'
import hashlib
import os
from pathlib import Path
import platform
import resource
import subprocess
import sys
import time

with Path(sys.argv[1]).open("w", encoding="utf-8") as out:
    def record(name, value):
        out.write(f"{name}: {value}\n")

    record("started", time.strftime("%Y-%m-%dT%H:%M:%S%z"))
    record("system", platform.platform())
    record("python", platform.python_version())
    record("cpu_affinity", sorted(os.sched_getaffinity(0)))
    record("rlimit_nofile", resource.getrlimit(resource.RLIMIT_NOFILE))
    for line in Path("/proc/cpuinfo").read_text().splitlines():
        if line.startswith("model name"):
            record("cpu", line.split(":", 1)[1].strip())
            break
    for line in Path("/proc/meminfo").read_text().splitlines():
        if line.startswith(("MemTotal:", "MemAvailable:")):
            out.write(line + "\n")
    record("loadavg_start", Path("/proc/loadavg").read_text().strip())
    governor = Path("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor")
    record("cpu_governor", governor.read_text().strip() if governor.exists() else "unknown")
    for command in (["gcc", "--version"], ["make", "--version"],
                    ["git", "rev-parse", "HEAD"], ["git", "rev-parse", "HEAD:code/src"],
                    ["git", "status", "--short"], ["df", "-T", "/tmp"]):
        record(" ".join(command), subprocess.check_output(command, text=True).strip())
    record("server_sha256", hashlib.sha256(Path("build/http-server").read_bytes()).hexdigest())
    record("html_bytes", Path("www/index.html").stat().st_size)
    record("server", "4 threads; max-connections=512 (throughput), 992 (connections); timeout=15 s")
    record("client", "127.0.0.1; Python threads; socket-timeout=10 s; no CPU pinning")
    record("series", "clients=1,8,32,128; 15 s; warmup=3 s per client count; repetitions=3")
    record("cache_and_log", "freshly written/copied files in /tmp, then warmup; normal file cache; synchronous log in /tmp; no fsync")
    record("instrumentation", "no sanitizers or strace during measurements")
PY

for size in 0 1048576 134217728; do
    python3 -u tests/load.py build/http-server \
        --mode throughput --clients 1,8,32,128 \
        --duration 15 --warmup 3 --repetitions 3 --file-size "$size" \
        --threads 4 --max-connections 512 --server-timeout 15 \
        --output "$output/throughput-$size.csv"
done

python3 -u tests/load.py build/http-server \
    --mode connections --connection-counts 128,256,512,768,992,1024 \
    --threads 4 --max-connections 992 --server-timeout 15 \
    --repetitions 3 --file-size 0 --output "$output/connections.csv"

python3 - "$output/environment.txt" <<'PY'
from pathlib import Path
import sys
import time

with Path(sys.argv[1]).open("a", encoding="utf-8") as out:
    out.write(f"finished: {time.strftime('%Y-%m-%dT%H:%M:%S%z')}\n")
    out.write(f"loadavg_end: {Path('/proc/loadavg').read_text().strip()}\n")
PY
