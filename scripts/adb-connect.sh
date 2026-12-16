#!/usr/bin/env bash
set -euo pipefail

TCP_PORT="${1:-29290}"
WEB_PORT="${2:-29292}"
SERIAL="${ADB_SERIAL:-}"

ADB_CMD=(adb)
if [[ -n "${SERIAL}" ]]; then
  ADB_CMD+=(-s "${SERIAL}")
fi

"${ADB_CMD[@]}" wait-for-device
"${ADB_CMD[@]}" reverse "tcp:${TCP_PORT}" "tcp:${TCP_PORT}"
"${ADB_CMD[@]}" reverse "tcp:${WEB_PORT}" "tcp:${WEB_PORT}"

echo "ADB reverse active:"
echo "  - Native Android TCP: 127.0.0.1:${TCP_PORT} -> host:${TCP_PORT}"
echo "  - Web Client HTTP/WS: http://127.0.0.1:${WEB_PORT} -> host:${WEB_PORT}"
"${ADB_CMD[@]}" reverse --list
