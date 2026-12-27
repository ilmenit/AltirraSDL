#!/usr/bin/env python3
"""altirra-macro — run a macro file against a running AltirraSDL /
AltirraBridgeServer instance via AltirraBridge.macro().

A macro file is JSON: either a bare list of step objects,

    [
        {"mount":      {"drive": 0, "path": "/path/to/dos.atr"}},
        {"config":     {"machine": "800XL", "basic": "false"}},
        {"cold_reset": {}},
        {"wait_text":  {"text": "Ready", "timeout_frames": 600}},
        {"type":       {"text": "dir"}},
        {"key":        {"name": "RETURN"}}
    ]

or an object with a required "steps" key and an optional
"stop_on_error" key (defaults to true either way):

    {"steps": [...], "stop_on_error": true}

See altirra_bridge/macro.py for the full step-type reference.

Run:
    1. start a bridge server (either GUI or headless):
         ./AltirraSDL --bridge=tcp:127.0.0.1:0
       or
         ./AltirraBridgeServer --bridge=tcp:127.0.0.1:0
       It logs a token-file path on stderr, e.g.
         [bridge] token-file: /tmp/altirra-bridge-12345.token

    2. altirra-macro /tmp/altirra-bridge-12345.token my-macro.json
"""

import argparse
import base64
from dataclasses import asdict, is_dataclass
import json
import math
import sys

from altirra_bridge import AltirraBridge, BridgeError


def json_result(value):
    """Represent binary SDK values and frame metadata without losing data."""
    if isinstance(value, bytes):
        return {"encoding": "base64", "data": base64.b64encode(value).decode("ascii")}
    if is_dataclass(value) and not isinstance(value, type):
        return asdict(value)
    raise TypeError(f"Object of type {type(value).__name__} is not JSON serializable")


def load_macro(path):
    """Return (steps, stop_on_error) from a macro file."""
    with open(path, "r", encoding="utf-8") as f:
        data = json.load(f)

    if isinstance(data, list):
        return data, True

    if isinstance(data, dict):
        if "steps" not in data:
            raise BridgeError(f'{path}: macro object must have a "steps" key')
        steps = data["steps"]
        if not isinstance(steps, list):
            raise BridgeError(f'{path}: "steps" must be a list')
        return steps, bool(data.get("stop_on_error", True))

    raise BridgeError(
        f"{path}: macro file must be a JSON list of steps, or an "
        'object with a "steps" key'
    )


def main() -> int:
    parser = argparse.ArgumentParser(description="Run a JSON macro against AltirraBridge.")
    parser.add_argument("--timeout", type=float, default=30.0,
                        help="seconds per request (default 30, 0 disables)")
    parser.add_argument("--compact", action="store_true",
                        help="emit minified JSON on one line")
    parser.add_argument("token_file", help="token file logged by the Bridge server")
    parser.add_argument("macro_file", help="JSON file of macro steps")
    try:
        args = parser.parse_args()
        if not math.isfinite(args.timeout) or args.timeout < 0:
            parser.error("--timeout must be finite and non-negative")
    except SystemExit as error:
        return int(error.code)

    try:
        steps, stop_on_error = load_macro(args.macro_file)
    except (OSError, json.JSONDecodeError, BridgeError) as e:
        print(f"altirra-macro: {e}", file=sys.stderr)
        return 2

    try:
        with AltirraBridge.from_token_file(args.token_file, timeout=args.timeout or None) as bridge:
            result = bridge.macro(steps, stop_on_error=stop_on_error)
    except BridgeError as e:
        print(f"altirra-macro: {e}", file=sys.stderr)
        return 1

    formatting = {"separators": (",", ":")} if args.compact else {"indent": 2}
    print(json.dumps(result, default=json_result, **formatting))
    return 0 if result.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())
