"""Summarize ChatTranslate 0.2.0 runtime evidence without reading chat bodies."""

from __future__ import annotations

import argparse
import json
import re
from collections import Counter
from pathlib import Path
from typing import Any


FIELD_RE = re.compile(r"([A-Za-z][A-Za-z0-9_]*)=(\"(?:[^\"\\]|\\.)*\"|\S+)")
STOP_MARKER = "[CT][hook] stopped:"


def fields(line: str) -> dict[str, str]:
    result: dict[str, str] = {}
    for match in FIELD_RE.finditer(line):
        value = match.group(2)
        if len(value) >= 2 and value.startswith('"') and value.endswith('"'):
            value = value[1:-1]
        result[match.group(1)] = value
    return result


def read_lines(path: Path) -> list[str]:
    if not path.is_file():
        raise SystemExit(f"Log file does not exist: {path}")
    return path.read_text(encoding="utf-8-sig", errors="replace").splitlines()


def stopped_lines(lines: list[str]) -> list[str]:
    result: list[str] = []
    for line in lines:
        position = line.find(STOP_MARKER)
        if position >= 0:
            result.append(line[position:].strip())
    return result


def analyze(latest: Path, shutdown: Path) -> dict[str, Any]:
    latest_lines = read_lines(latest)
    shutdown_lines = read_lines(shutdown)
    installed: list[dict[str, str]] = []
    displays: list[dict[str, str]] = []
    skipped_displays: list[dict[str, str]] = []
    provider_failures: Counter[str] = Counter()
    sessions: list[dict[str, Any]] = []

    for line in latest_lines:
        if "[CT][hook] installed:" in line:
            installed.append(fields(line))
        elif "[CT][display]" in line:
            entry = fields(line)
            if entry.get("shown") == "true":
                displays.append(entry)
            elif entry.get("shown") == "false":
                skipped_displays.append(entry)
        elif "[CT][provider] failure=" in line:
            provider_failures[fields(line).get("failure", "unknown")] += 1
        elif "[CT][session]" in line:
            sessions.append({"kind": "begin" if "begin " in line else "end", **fields(line)})

    per_session: dict[str, dict[str, Any]] = {}
    for entry in displays:
        session = entry.get("session", "unknown")
        bucket = per_session.setdefault(session, {"sequences": [], "tids": set()})
        if entry.get("seq", "").isdigit():
            bucket["sequences"].append(int(entry["seq"]))
        if entry.get("tid"):
            bucket["tids"].add(entry["tid"])
    session_summaries = []
    for session, bucket in sorted(per_session.items(), key=lambda pair: pair[0]):
        sequences = bucket["sequences"]
        counts = Counter(sequences)
        session_summaries.append(
            {
                "session": session,
                "displayedTrue": len(sequences),
                "uniqueSeq": len(counts),
                "duplicateSeq": sorted(seq for seq, count in counts.items() if count > 1),
                "minSeq": min(sequences) if sequences else None,
                "maxSeq": max(sequences) if sequences else None,
                "tids": sorted(bucket["tids"]),
            }
        )

    latest_stops = stopped_lines(latest_lines)
    shutdown_stops = stopped_lines(shutdown_lines)
    latest_stop = latest_stops[-1] if latest_stops else None
    shutdown_stop = shutdown_stops[-1] if shutdown_stops else None
    return {
        "latest": str(latest),
        "shutdownLog": str(shutdown),
        "installedCount": len(installed),
        "installed": installed,
        "displayShownCount": len(displays),
        "displaySkippedCount": len(skipped_displays),
        "displaySessions": session_summaries,
        "providerFailureLogCounts": dict(provider_failures),
        "sessionEvents": sessions,
        "latestStop": latest_stop,
        "shutdownStop": shutdown_stop,
        "stopLinesExactlyEqual": bool(latest_stop and shutdown_stop and latest_stop == shutdown_stop),
        "latestStopFields": fields(latest_stop) if latest_stop else {},
        "shutdownStopFields": fields(shutdown_stop) if shutdown_stop else {},
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--latest", required=True, type=Path)
    parser.add_argument("--shutdown", required=True, type=Path)
    parser.add_argument("--json-out", type=Path)
    args = parser.parse_args()
    result = analyze(args.latest, args.shutdown)
    text = json.dumps(result, ensure_ascii=False, indent=2)
    if args.json_out:
        args.json_out.write_text(text + "\n", encoding="utf-8")
    print(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
