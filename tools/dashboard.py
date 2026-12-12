#!/usr/bin/env python3
"""Live dashboard for Tether. Standard library only.

Listens for the telemetry the QNX processes send over UDP, shows it in a web
page, and lets that page start a replay or inject a fault on the guest.

    python3 tools/dashboard.py        then open http://localhost:8765

Everything binds to 127.0.0.1, so only this computer can reach it. The QEMU
guest reaches the UDP port through 10.0.2.2, which is the host's loopback.
"""
import collections
import glob
import json
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from verify_log import verify
VM = os.path.join(ROOT, "scripts", "vm.sh")
HTTP_PORT = int(os.environ.get("TETHER_DASH_PORT", "8765"))
UDP_PORT = int(os.environ.get("TETHER_UDP_PORT", "9000"))
GUEST_DIR = "/data/tether"
FAULTS = ("overdrive", "stale", "rogue", "crash", "hang", "flood")
SPEEDS = (1, 5, 20)
MODELS = ("chb01", "chb03", "chb05", "chb08")     # patients with their own trained weights
LEAD_S = 60                     # "skip" starts this long before the seizure
STOP_CMD = "slay -f supervisor detector guardian stim eeg >/dev/null 2>&1; rm -f /dev/shmem/tether_battery; true"

cond = threading.Condition()
history = collections.deque(maxlen=20000)   # (number, json text)
counter = 0
run_lock = threading.Lock()
current = {"running": False, "rec": None, "speed": 1, "detector": "ml"}


def publish(text):
    global counter
    with cond:
        counter += 1
        history.append((counter, text))
        cond.notify_all()


def udp_loop(sock):
    while True:
        data = sock.recv(2048)
        try:
            msg = json.loads(data)
        except ValueError:
            continue
        if isinstance(msg, dict) and "ev" in msg:
            publish(json.dumps(msg, separators=(",", ":")))


def guest(command, timeout=25):
    p = subprocess.run(["sh", VM, "ssh", command], stdin=subprocess.DEVNULL,
                       capture_output=True, text=True, timeout=timeout)
    if p.returncode != 0:
        raise RuntimeError((p.stderr or p.stdout or "the QNX machine did not answer").strip()[-300:])
    return p.stdout


def recordings():
    names = [os.path.basename(p)[:-5] for p in glob.glob(os.path.join(ROOT, "data", "*.teeg"))]
    return sorted(n for n in names if re.fullmatch(r"[A-Za-z0-9_]+", n))


def seizure_lead(name):
    """Seconds into the recording, LEAD_S before its first marked seizure."""
    with open(os.path.join(ROOT, "data", name + ".teeg"), "rb") as f:
        _, fs, _, _, nsz, first = struct.unpack("<6I", f.read(24))
    return max(0, first // fs - LEAD_S) if nsz else 0


def vm_up():
    subprocess.run(["sh", VM, "start"], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, timeout=30)
    subprocess.run(["sh", VM, "wait"], stdin=subprocess.DEVNULL, capture_output=True,
                   timeout=90, check=True)


def action(path, body):
    with run_lock:
        if path == "/start":
            rec, speed = body.get("rec"), body.get("speed")
            if rec not in recordings() or speed not in SPEEDS:
                raise ValueError("unknown recording or speed")
            kind = "rule" if body.get("detector") == "rule" else "ml"
            start = seizure_lead(rec) if body.get("skip") is True else 0
            model = rec.split("_")[0] if rec.split("_")[0] in MODELS else MODELS[0]
            vm_up()
            guest(STOP_CMD)
            have = guest(f"ls {GUEST_DIR}/data").split()
            if rec + ".teeg" not in have:
                subprocess.run(["sh", os.path.join(ROOT, "scripts", "deploy.sh")], cwd=ROOT,
                               stdin=subprocess.DEVNULL, capture_output=True, timeout=120, check=True)
            with cond:
                history.clear()
            current.update(running=True, rec=rec, speed=speed, detector=kind)
            publish(json.dumps({"ev": "run", **current}))
            guest(f"TETHER_DETECTOR={kind} TETHER_MODEL={model} TETHER_TELEM=10.0.2.2:{UDP_PORT} nohup {GUEST_DIR}/run.sh "
                  f"{GUEST_DIR}/data/{rec}.teeg {speed} {start} >{GUEST_DIR}/live.log 2>&1 </dev/null &")
        elif path == "/stop":
            guest(STOP_CMD)
            current["running"] = False
            publish(json.dumps({"ev": "run", **current}))
        elif path == "/fault":
            if body.get("kind") not in FAULTS:
                raise ValueError("unknown fault")
            guest(f"{GUEST_DIR}/faultctl {body['kind']}")
        elif path == "/verify":
            entries, problem = verify(guest(f"cat {GUEST_DIR}/decisions.log"))
            publish(json.dumps({"ev": "verified", "entries": entries, "problem": problem}))
        elif path == "/battery":
            if body.get("pct") not in (15, 100):
                raise ValueError("unknown battery level")
            # the guardian's simulated fuel gauge; it only believes a file root owns
            guest(f'echo "{body["pct"]} $(date +%s)$$" > /dev/shmem/tether_battery')
        else:
            raise ValueError("unknown action")


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def local(self):
        # Refuse other host names, so a website cannot reach us by DNS rebinding.
        return (self.headers.get("Host") or "").split(":")[0] in ("localhost", "127.0.0.1")

    def send(self, code, body, ctype="application/json"):
        data = body.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if not self.local():
            return self.send(403, "{}")
        if self.path == "/":
            with open(os.path.join(ROOT, "tools", "dashboard.html"), encoding="utf-8") as f:
                return self.send(200, f.read(), "text/html")
        if self.path == "/info":
            return self.send(200, json.dumps({"recordings": recordings(), "speeds": SPEEDS, "run": current}))
        if self.path == "/events":
            return self.stream()
        self.send(404, "{}")

    def stream(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True
        seen = 0
        try:
            while True:
                with cond:
                    cond.wait_for(lambda: counter > seen, timeout=10)
                    batch = [t for n, t in history if n > seen] if counter > seen else []
                    seen = counter
                self.wfile.write(("data: [" + ",".join(batch) + "]\n\n").encode())
                self.wfile.flush()
                time.sleep(0.05)                 # at most 20 batches a second
        except OSError:
            pass

    def do_POST(self):
        # The custom header forces a CORS preflight, which we never allow, so
        # other websites cannot press these buttons.
        if not self.local() or self.headers.get("X-Tether") != "1":
            return self.send(403, '{"error":"forbidden"}')
        try:
            n = min(int(self.headers.get("Content-Length") or 0), 4096)
            body = json.loads(self.rfile.read(n) or b"{}")
            action(self.path, body)
            self.send(200, '{"ok":true}')
        except ValueError as e:
            self.send(400, json.dumps({"error": str(e)}))
        except (RuntimeError, subprocess.SubprocessError, OSError) as e:
            self.send(502, json.dumps({"error": str(e)[:300]}))


def main():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
    sock.bind(("127.0.0.1", UDP_PORT))
    threading.Thread(target=udp_loop, args=(sock,), daemon=True).start()
    ThreadingHTTPServer.daemon_threads = True
    server = ThreadingHTTPServer(("127.0.0.1", HTTP_PORT), Handler)
    print(f"dashboard: http://localhost:{HTTP_PORT}  (Ctrl+C to stop)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        sys.exit(0)


if __name__ == "__main__":
    main()
