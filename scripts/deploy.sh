#!/bin/sh
# Copy the binaries, scripts and recordings to the QNX guest over SSH.
# Run on the build host (WSL2) after scripts/vm.sh start. Override the target
# with TETHER_SSH_PORT / TETHER_SSH_HOST / TETHER_SSH_KEY.
set -e
PORT=${TETHER_SSH_PORT:-2222}
HOST=${TETHER_SSH_HOST:-root@localhost}
KEY=${TETHER_SSH_KEY:-$HOME/.ssh/tether_qnx}
ARCH=${QNX_ARCH:-x86_64}
DEST=${TETHER_DEST:-/data/tether}
# The guest is a throwaway local VM whose host key changes on rebuild.
OPT="-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR"
[ -f "$KEY" ] && OPT="-i $KEY $OPT"
ssh $OPT -p "$PORT" "$HOST" "mkdir -p $DEST/data && chmod 755 $DEST"
# A running program cannot be overwritten, so stop Tether and wait for it to go.
ssh $OPT -p "$PORT" "$HOST" 'slay -f supervisor detector guardian stim eeg >/dev/null 2>&1
n=0
while pidin -f n | grep -E "(supervisor|detector|guardian|stim|eeg)" >/dev/null; do
    n=$((n+1)); [ $n -gt 10 ] && { echo "deploy: Tether is still running" >&2; exit 1; }
    sleep 1
done'
scp $OPT -P "$PORT" build/"$ARCH"/eeg build/"$ARCH"/stim build/"$ARCH"/guardian \
    build/"$ARCH"/detector build/"$ARCH"/supervisor scripts/faultctl scripts/run.sh "$HOST:$DEST/"
scp $OPT -P "$PORT" data/*.teeg "$HOST:$DEST/data/"
ssh $OPT -p "$PORT" "$HOST" "chmod 755 $DEST/*"
echo "deployed to $HOST:$DEST"
