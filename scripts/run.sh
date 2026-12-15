#!/bin/sh
# Start Tether on the QNX target. Run as root from the deploy directory.
#   ./run.sh [recording] [speed] [start_seconds]
# Set TETHER_DETECTOR=rule to run the fixed-rule detector instead of the model.
# Set TETHER_MODEL=chb03 to use the model trained on that patient (default chb01).
# Set TETHER_TELEM=10.0.2.2:9000 to stream telemetry to the host dashboard
# (10.0.2.2 is the host as seen from a QEMU user-mode network guest).
DIR=$(cd "$(dirname "$0")" && pwd)
REC=${1:-$DIR/data/synth.teeg}
SPEED=${2:-1}
START=${3:-0}
# The guardian seals every decision into this log (tools/verify_log.py checks it).
export TETHER_LOG=${TETHER_LOG:-$DIR/decisions.log}
exec "$DIR/supervisor" -b "$DIR" -x "$SPEED" -s "$START" "$REC"
