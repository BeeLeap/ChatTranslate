"""Small local OpenAI-compatible endpoint for testing ChatTranslate's real HTTP adapter.

This script is test tooling only.  It is not bundled with the mod, makes no external
requests, and never logs chat content, request bodies, or credentials.
"""

from __future__ import annotations

import argparse
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any


class ServerState:
    def __init__(self, fail_first: int) -> None:
        self.fail_first = fail_first
        self.lock = threading.Lock()
        self.request_count = 0

    def next_index(self) -> int:
        with self.lock:
            index = self.request_count
            self.request_count += 1
            return index


class MockServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def make_handler(args: argparse.Namespace, state: ServerState) -> type[BaseHTTPRequestHandler]:
    class Handler(BaseHTTPRequestHandler):
        server_version = "ChatTranslateMock/0.2.0"

        def log_message(self, format: str, *values: Any) -> None:  # noqa: A002
            return

        def send_json(self, status: int, payload: dict[str, Any]) -> None:
            body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self) -> None:  # noqa: N802
            path = self.path.split("?", 1)[0]
            if path != "/v1/chat/completions":
                self.send_json(404, {"error": {"message": "unknown path"}})
                return

            try:
                content_length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                content_length = 0
            if content_length < 0 or content_length > 1_048_576:
                self.send_json(400, {"error": {"message": "invalid content length"}})
                return

            raw = self.rfile.read(content_length)
            try:
                payload = json.loads(raw.decode("utf-8"))
                messages = payload["messages"]
                source = messages[-1]["content"]
                if not isinstance(source, str):
                    raise ValueError("message content is not a string")
                model = str(payload.get("model", ""))
            except (UnicodeDecodeError, json.JSONDecodeError, KeyError, IndexError, TypeError, ValueError):
                self.send_json(400, {"error": {"message": "invalid chat completions request"}})
                print(json.dumps({"event": "request", "status": 400, "message": "invalid request"}), flush=True)
                return

            index = state.next_index()
            auth_ok = args.expected_key is None or self.headers.get("Authorization") == (
                f"Bearer {args.expected_key}"
            )
            if not auth_ok:
                status = 401
                response = {"error": {"message": "mock unauthorized"}}
            elif index < args.fail_first:
                status = args.failure_status
                response = {"error": {"message": f"mock injected status {status}"}}
            else:
                status = 200
                response = {
                    "choices": [
                        {
                            "index": 0,
                            "message": {
                                "role": "assistant",
                                "content": f"{args.prefix}{source}",
                            },
                        }
                    ]
                }

            if args.delay_ms > 0:
                time.sleep(args.delay_ms / 1000.0)
            try:
                self.send_json(status, response)
            except (BrokenPipeError, ConnectionResetError):
                pass
            print(
                json.dumps(
                    {
                        "event": "request",
                        "index": index + 1,
                        "status": status,
                        "model": model,
                        "sourceBytes": len(source.encode("utf-8")),
                        "authorized": auth_ok,
                    },
                    ensure_ascii=False,
                ),
                flush=True,
            )

    return Handler


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=18080)
    parser.add_argument("--fail-first", type=int, default=0, help="fail this many requests before succeeding")
    parser.add_argument("--failure-status", type=int, default=429)
    parser.add_argument("--delay-ms", type=int, default=0)
    parser.add_argument("--prefix", default="Mock译: ")
    parser.add_argument("--expected-key", default=None)
    args = parser.parse_args()
    if args.fail_first < 0 or args.delay_ms < 0:
        parser.error("counts and delays must be non-negative")

    state = ServerState(args.fail_first)
    server = MockServer((args.host, args.port), make_handler(args, state))
    print(
        json.dumps(
            {
                "event": "listening",
                "url": f"http://{args.host}:{server.server_address[1]}/v1/chat/completions",
                "failFirst": args.fail_first,
                "failureStatus": args.failure_status,
                "delayMs": args.delay_ms,
                "keyRequired": args.expected_key is not None,
            }
        ),
        flush=True,
    )
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
