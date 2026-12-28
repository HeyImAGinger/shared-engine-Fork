"""Analyze private memory during the latest host run."""

from __future__ import annotations

import argparse
import csv
import math
from collections import defaultdict
from pathlib import Path
from statistics import linear_regression, median

Row = dict[str, float]

METRICS = (
    "private_mb", "private_min_mb", "private_ws_mb", "rss_mb",
    "gc_heap_mb", "gc_min_mb", "gc_used_mb", "unity_res_mb", "unity_used_mb",
    "gfx_mb", "tex_mb", "mesh_mb", "audio_mb", "obj_cnt", "handles",
    "unitask_current", "unitask_retired", "unitask_expired", "delegate_current",
    "delegate_retired", "delegate_expired", "delegate_capacity", "tween_current",
    "tween_retired", "tween_expired", "unitask_live", "delegate_entries", "delegate_live",
    "tween_live", "anim_deferred", "skins_pending", "entities_pending", "hidden_handles",
    "sprites_live", "fmod_tracked", "fmod_tracks", "fmod_instances",
)


def numeric(fields: dict) -> Row:
    row = {}
    for key, raw in fields.items():
        try:
            value = float(raw)
        except (ValueError, TypeError):
            continue
        if math.isfinite(value) and value >= 0:
            row[key] = value
    return row


def read_run(path: Path) -> list[Row]:
    rows: list[Row] = []

    def accept(row: Row) -> None:
        if not {"accounts", "uptime_s", "private_mb"} <= row.keys():
            return
        if rows and row["uptime_s"] < rows[-1]["uptime_s"]:
            rows.clear()
        if row["private_mb"] > 0:
            rows.append(row)

    if path.suffix.lower() == ".csv":
        with path.open(encoding="utf-8-sig", newline="") as stream:
            for fields in csv.DictReader(stream):
                accept(numeric(fields))
        return rows

    rotated = path.with_name(path.name + ".old")
    for source in ([rotated, path] if rotated.is_file() else [path]):
        with source.open(encoding="utf-8-sig", errors="replace") as stream:
            for line in stream:
                if not line.endswith("\n"):
                    continue
                tag, _, body = line.removeprefix("[single-window] ").partition(" ")
                if tag in ("memory_start", "host=init_begin"):
                    rows.clear()
                if tag not in ("memory_sample", "perf_heartbeat"):
                    continue
                fields = dict(pair.split("=", 1) for pair in body.split() if "=" in pair)
                row = numeric(fields)
                for key, raw in fields.items():
                    if not key.startswith("slot") or not key[4:].isdigit():
                        continue
                    parts = raw.split(",")
                    if len(parts) == 6 and all(item.isascii() and item.isdigit() and len(item) <= 20 for item in parts):
                        owner = f"{key}.{parts[0]}"
                        for label, value in zip(("tasks", "delegates", "tweens", "static", "maps"), parts[1:]):
                            row[f"{owner}.{label}"] = float(value)
                if tag == "memory_sample" and not {"stable_s", "pending", "starting", "closing"} <= row.keys():
                    continue
                if fields.get("action") == "close_unload" and row.get("applied") == 1:
                    row["close_unload"] = 1
                accept(row)
    return rows


def groups(rows: list[Row], since: float) -> dict[tuple, list[Row]]:
    result = defaultdict(list)
    for row in rows:
        if row["uptime_s"] < since or row.get("stable_s", 30) < 30:
            continue
        if any(row.get(key) for key in ("pending", "starting", "closing", "burst", "unloading")):
            continue
        result[row["accounts"], row.get("minimized")].append(row)
    return result


def trend(rows: list[Row], key: str) -> tuple[float, float, float] | None:
    points = [(row["uptime_s"], row[key]) for row in rows if key in row]
    if len(points) < 10 or points[-1][0] <= points[0][0]:
        return None
    times, values = zip(*points)
    slope = linear_regression(times, values).slope * 3600
    return median(values[:5]), median(values[-5:]), slope


def report(rows: list[Row], since: float) -> str:
    lines = []
    costs = sorted(row["probe_us"] for row in rows if row["uptime_s"] >= since and "probe_us" in row)
    if costs:
        lines.append(f"Collecte hors écriture, p95 {costs[math.ceil(0.95 * len(costs)) - 1]:g} µs, "
                     f"maximum {costs[-1]:g} µs.")
    for (accounts, minimized), samples in groups(rows, since).items():
        window = {0: "non réduite", 1: "réduite"}.get(minimized, "état inconnu")
        lines.append(f"{accounts:g} compte(s), fenêtre {window}, {len(samples)} points "
                     f"de {samples[0]['uptime_s']:g} à {samples[-1]['uptime_s']:g} s")
        if len(samples) < 10:
            lines.append(f"Privé engagé de {samples[0]['private_mb']:.1f} à {samples[-1]['private_mb']:.1f} Mio. "
                         "Série trop courte pour comparer deux groupes de cinq mesures.")
            continue
        lines.append("Médianes des 5 premiers et 5 derniers points disponibles, pente horaire (Mio ou nombre)")
        for key in METRICS:
            result = trend(samples, key)
            if result is None:
                continue
            start, end, rate = result
            lines.append(f"  {key:22} {start:10.1f} → {end:10.1f}   {rate:+10.1f}/h")
        # A slot can be reused. Compare observations only within one generation.
        owners = defaultdict(list)
        for sample in samples:
            for key in sample:
                if key.startswith("slot") and key.endswith(".tasks"):
                    owners[key.removesuffix(".tasks")].append(sample)
        for owner, points in sorted(owners.items()):
            if len(points) < 10:
                continue
            changes = []
            for label in ("tasks", "delegates", "tweens", "static", "maps"):
                key = f"{owner}.{label}"
                delta = median(p[key] for p in points[-5:]) - median(p[key] for p in points[:5])
                changes.append(f"{label} {delta:+g}")
            lines.append(f"  {owner} ({len(points)} points) — " + ", ".join(changes))
        lines.append("")

    # One observation per cleanup, even when a session stays idle for hours.
    plateaus = defaultdict(list)
    waiting = None
    for row in rows:
        if row.get("close_unload"):
            waiting = row["accounts"]
        elif row["accounts"] != waiting or row.get("starting") or row.get("closing"):
            waiting = None
        elif row.get("stable_s", 0) >= 30 and not any(row.get(k) for k in ("pending", "burst", "unloading")):
            if row["uptime_s"] >= since:
                plateaus[row["accounts"], row.get("minimized")].append(row["private_mb"])
            waiting = None
    for (accounts, minimized), values in plateaus.items():
        window = {0: "non réduite", 1: "réduite"}.get(minimized, "état inconnu")
        lines.append(f"Après déchargement de fermeture, {accounts:g} compte(s), fenêtre {window}, "
                     f"{len(values)} retour(s) au repos.")
        if len(values) >= 10:
            first, last = median(values[:5]), median(values[-5:])
            change = 100 * (last / first - 1)
            warning = " — alerte de rétention à vérifier" if change > 5 else ""
            lines.append(f"Privé médian des 5 premiers et 5 derniers retours "
                         f"{first:.1f} → {last:.1f} Mio ({change:+.1f} %){warning}.")

    # Keep consecutive pairs, including transient peaks, but never bridge a change of load.
    pairs = [(a, b) for a, b in zip(rows, rows[1:])
             if a["uptime_s"] >= since and a["accounts"] == b["accounts"]
             and a.get("minimized") == b.get("minimized") and b["uptime_s"] > a["uptime_s"]]
    if pairs:
        a, b = max(pairs, key=lambda pair: pair[1]["private_mb"] - pair[0]["private_mb"])
        if b["private_mb"] > a["private_mb"]:
            changes = ", ".join(f"{key} {b[key] - a[key]:+.1f}" for key in
                                ("private_mb", "gc_heap_mb", "unity_res_mb", "private_ws_mb", "rss_mb")
                                if key in a and key in b)
            lines.append(f"Plus forte hausse entre deux points, transitoires inclus, "
                         f"{a['uptime_s']:g} → {b['uptime_s']:g} s (Mio) — {changes}")
    if not lines:
        return "Aucune mesure comparable sur la période."
    lines.append("Les compteurs se recouvrent. Une hausse ne suffit pas à démontrer une fuite.")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description="Analyse de la mémoire privée de la dernière exécution de l’hôte.")
    parser.add_argument("path", type=Path, help="Journal mémoire, journal de l’hôte ou CSV de bilans")
    parser.add_argument("--since-s", type=int, default=0, help="Début en secondes depuis le démarrage")
    args = parser.parse_args()
    try:
        rows = read_run(args.path)
    except (OSError, UnicodeError, csv.Error):
        parser.error("Lecture impossible. Vérifiez le fichier de mesures.")
    if not rows:
        parser.error("Aucun échantillon de mémoire privée exploitable dans la dernière exécution.")
    print(report(rows, args.since_s))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
