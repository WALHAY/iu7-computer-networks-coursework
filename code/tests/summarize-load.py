"""Сводка полных серий и данные таблиц/графика РПЗ из исходных CSV."""

import argparse
import csv
import math
from pathlib import Path
import statistics


MIB = 1024 * 1024


def number(value, precision=2):
    return f"{value:.{precision}f}".replace(".", ",")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path)
    parser.add_argument("--tex-dir", type=Path)
    args = parser.parse_args()
    summary = []
    speed_rows = []
    latency_rows = []
    plot_lines = []
    labels = {0: "HTML", MIB: "1 МиБ", 128 * MIB: "128 МиБ"}
    styles = {0: "black,solid", MIB: "blue!70!black,dashed",
              128 * MIB: "red!70!black,dash dot"}

    for size in (0, MIB, 128 * MIB):
        with (args.results / f"throughput-{size}.csv").open() as source:
            rows = list(csv.DictReader(source))
        coordinates = []
        for clients in (1, 8, 32, 128):
            totals = [row for row in rows if row["client_id"] == "total"
                      and int(row["clients"]) == clients]
            individuals = [row for row in rows if row["client_id"] != "total"
                           and int(row["clients"]) == clients]
            assert len(totals) == 3 and len(individuals) == 3 * clients
            for repetition in range(1, 4):
                total = next(row for row in totals if int(row["repetition"]) == repetition)
                group = [row for row in individuals if int(row["repetition"]) == repetition]
                assert len({row["client_id"] for row in group}) == clients
                for field in ("completed", "errors", "body_bytes"):
                    assert int(total[field]) == sum(int(row[field]) for row in group)
                for row in group + [total]:
                    assert int(row["body_bytes"]) == int(row["completed"]) * int(row["file_bytes"])
                    calculated = int(row["body_bytes"]) / MIB / float(row["elapsed_seconds"])
                    assert abs(calculated - float(row["throughput_mib_s"])) < 0.001

            speeds = [float(row["throughput_mib_s"]) for row in totals]
            client_speeds = [float(row["throughput_mib_s"]) for row in individuals]
            item = {
                "resource": labels[size], "file_bytes": totals[0]["file_bytes"],
                "clients": clients, "repetitions": len(totals),
                "mean_mib_s": statistics.mean(speeds),
                "min_mib_s": min(speeds), "max_mib_s": max(speeds),
                "client_min_mib_s": min(client_speeds), "client_max_mib_s": max(client_speeds),
                "mean_median_ms": statistics.mean(float(row["median_request_ms"]) for row in totals),
                "mean_p95_ms": statistics.mean(float(row["p95_request_ms"]) for row in totals),
                "completed": sum(int(row["completed"]) for row in totals),
                "errors": sum(int(row["errors"]) for row in totals),
                "min_elapsed_s": min(float(row["elapsed_seconds"]) for row in totals),
                "max_elapsed_s": max(float(row["elapsed_seconds"]) for row in totals),
            }
            summary.append(item)
            speed_rows.append(
                f"{labels[size]} & {clients} & {number(item['mean_mib_s'])} & "
                f"{number(item['min_mib_s'])}--{number(item['max_mib_s'])} & "
                f"{number(item['client_min_mib_s'])}--{number(item['client_max_mib_s'])} " + r"\\"
            )
            latency_rows.append(
                f"{labels[size]} & {clients} & {number(item['mean_median_ms'], 3)} & "
                f"{number(item['mean_p95_ms'], 3)} & {item['completed']} & {item['errors']} " + r"\\"
            )
            x = 11 * math.log2(clients) / 7
            y = (math.log10(item["mean_mib_s"]) - 1) * 1.7
            coordinates.append(f"({x:.6f},{y:.6f})")
            plot_lines.append(
                f"\\loadrange{{{clients}}}{{{item['min_mib_s']:.6f}}}"
                f"{{{item['max_mib_s']:.6f}}}{{{styles[size]}}}"
            )
        plot_lines.append(
            f"\\loadcurve{{{styles[size]}}}{{{' '.join(coordinates)}}}"
        )

    with (args.results / "summary.csv").open("w", newline="", encoding="utf-8") as out:
        writer = csv.DictWriter(out, fieldnames=list(summary[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(summary)

    with (args.results / "connections.csv").open() as source:
        connections = list(csv.DictReader(source))
    connection_rows = []
    for clients in (128, 256, 512, 768, 992, 1024):
        group = [row for row in connections if int(row["clients"]) == clients]
        assert len(group) == 3
        accepted = [int(row["accepted_connections"]) for row in group]
        errors = sum(int(row["errors"]) for row in group)
        completed = sum(int(row["completed"]) for row in group)
        assert completed + errors == clients * 3
        accepted_text = str(min(accepted)) if min(accepted) == max(accepted) else f"{min(accepted)}--{max(accepted)}"
        connection_rows.append(f"{clients} & {accepted_text} & {completed} & {errors} " + r"\\")

    if args.tex_dir:
        args.tex_dir.mkdir(parents=True, exist_ok=True)
        commands = {"load-speed-rows.tex": "loadspeedrows",
                    "load-latency-rows.tex": "loadlatencyrows",
                    "load-connection-rows.tex": "loadconnectionrows"}
        for name, lines in (("load-speed-rows.tex", speed_rows),
                            ("load-latency-rows.tex", latency_rows),
                            ("load-connection-rows.tex", connection_rows),
                            ("load-plot-data.tex", plot_lines)):
            contents = "\n".join(lines)
            if name in commands:
                contents = "\\newcommand{\\" + commands[name] + "}{%\n" + contents + "\n}"
            (args.tex_dir / name).write_text(
                "% Получено code/tests/summarize-load.py из CSV серии 2026-10-29.\n"
                + contents + "\n", encoding="utf-8"
            )
    for row in summary:
        print(f"{row['resource']:>7}, clients={row['clients']:3}: "
              f"mean={row['mean_mib_s']:.2f} MiB/s, "
              f"range={row['min_mib_s']:.2f}..{row['max_mib_s']:.2f}, "
              f"errors={row['errors']}")


if __name__ == "__main__":
    main()
