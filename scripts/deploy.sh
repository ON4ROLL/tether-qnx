#!/bin/sh
# Copy the binaries, scripts and recordings to the QNX guest over SSH.
# Run on the build host (WSL2). Assumes QEMU forwards host port 2222 to the
# guest's SSH port; override with TETHER_SSH_PORT / TETHER_SSH_HOST.
set -e
PORT=${TETHER_SSH_PORT:-2222}
HOST=${TETHER_SSH_HOST:-root@localhost}
ARCH=${QNX_ARCH:-x86_64}
DEST=${TETHER_DEST:-/data/tether}
ssh -p "$PORT" "$HOST" "mkdir -p $DEST/data && chmod 755 $DEST"
scp -P "$PORT" build/"$ARCH"/eeg build/"$ARCH"/stim build/"$ARCH"/guardian \
    build/"$ARCH"/detector build/"$ARCH"/supervisor scripts/faultctl scripts/run.sh "$HOST:$DEST/"
scp -P "$PORT" data/*.teeg "$HOST:$DEST/data/"
ssh -p "$PORT" "$HOST" "chmod 755 $DEST/*"
echo "deployed to $HOST:$DEST"
