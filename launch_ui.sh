#!/usr/bin/env bash
# Launch the local QuestAmbiPlayer Operator Console web UI.
#
# Usage: ./launch_ui.sh [--host <IP>] [--port <PORT>] [--no-browser]
set -euo pipefail

readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly OPERATOR_SCRIPT="${SCRIPT_DIR}/tools/operator_ui.py"

if ! command -v python3 >/dev/null 2>&1; then
  echo "Error: 'python3' is required to run the Operator Console." >&2
  exit 1
fi

if [[ ! -f "$OPERATOR_SCRIPT" ]]; then
  echo "Error: Operator Console script not found at: $OPERATOR_SCRIPT" >&2
  exit 1
fi

exec python3 "$OPERATOR_SCRIPT" "$@"
