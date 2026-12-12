#!/bin/sh
# Build and run the QNX guest under QEMU on the host (WSL2 or Linux).
#   vm.sh build | start | wait | stop | ssh [command...]
# Uses QEMU user-mode networking, so it needs no root and no bridge: the
# guest's SSH port appears on localhost:2222, and the guest sees the host
# as 10.0.2.2. SSH is bound to 127.0.0.1 only.
set -e
VM=${TETHER_VM:-$HOME/qnxvm}
KEY=${TETHER_SSH_KEY:-$HOME/.ssh/tether_qnx}
PORT=${TETHER_SSH_PORT:-2222}
SSHOPT="-i $KEY -p $PORT -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=3"
case "$1" in
build)
    command -v mkqnximage >/dev/null || . "$HOME/qnx800/qnxsdp-env.sh" >/dev/null
    [ -f "$KEY" ] || ssh-keygen -q -t ed25519 -N '' -C tether-qnx-vm -f "$KEY"
    mkdir -p "$VM"; cd "$VM"
    mkqnximage --noprompt --type=qemu --arch=x86_64 --cpu=2 --ram=1G --hostname=tether \
        --data-size=512 --data-inodes=8000 --ssh-ident="$KEY.pub" --build </dev/null
    ;;
start)
    cd "$VM"
    if [ -f qemu.pid ] && kill -0 "$(cat qemu.pid)" 2>/dev/null; then echo "already running"; exit 0; fi
    ACCEL="-cpu max"; [ -w /dev/kvm ] && ACCEL="-enable-kvm -cpu host"
    # shellcheck disable=SC2086
    qemu-system-x86_64 $ACCEL -smp 2 -m 1G \
        -kernel output/ifs.bin \
        -drive file=output/disk-qemu,format=raw,if=ide,id=drv0 \
        -netdev user,id=net0,hostfwd=tcp:127.0.0.1:"$PORT"-:22 -device virtio-net-pci,netdev=net0 \
        -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
        -display none -serial file:console.log -pidfile qemu.pid -daemonize
    echo "started; console log: $VM/console.log"
    ;;
wait)
    i=0
    until ssh $SSHOPT root@localhost true 2>/dev/null; do
        i=$((i + 1)); [ $i -ge 40 ] && { echo "guest did not answer on SSH"; tail -20 "$VM/console.log"; exit 1; }
        sleep 1
    done
    echo "guest is up"
    ;;
stop)
    cd "$VM"; [ -f qemu.pid ] && kill "$(cat qemu.pid)" 2>/dev/null; rm -f qemu.pid; echo stopped ;;
ssh)
    shift; exec ssh $SSHOPT root@localhost "$@" ;;
*)  echo "usage: vm.sh build|start|wait|stop|ssh [command...]" >&2; exit 2 ;;
esac
