#!/usr/bin/env python3
"""Run a shell command on the TV over telnet; returns as soon as the end marker arrives."""
import os, re, socket, sys, time
HOST_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".tv-host")
HOST = os.environ.get("TV_HOST") or (open(HOST_FILE).read().strip() if os.path.exists(HOST_FILE) else "")
if not HOST:
    sys.exit("Set TV_HOST=<address> or write the address of the TV to the file .tv-host")
cmd = sys.argv[1]
limit = float(sys.argv[2]) if len(sys.argv) > 2 else 30
s = socket.create_connection((HOST, 23), 5)
raw = b""
def pump(until, deadline):
    global raw
    while not re.search(until, raw):
        left = deadline - time.time()
        if left <= 0:
            return False
        s.settimeout(left)
        try:
            d = s.recv(65536)
        except socket.timeout:
            return False
        if not d:
            return False
        out = b""; i = 0
        while i < len(d):
            if d[i] == 255 and i + 2 < len(d) and d[i+1] in (251, 252, 253, 254):
                s.sendall(bytes([255, 254 if d[i+1] in (251, 252) else 252, d[i+2]])); i += 3
            else:
                out += d[i:i+1]; i += 1
        raw += out
    return True
end = time.time() + limit
if not pump(rb"[#$>] ?$|ogin: ?$", min(end, time.time() + 8)):
    sys.exit("no prompt, got: " + repr(raw[-400:]))
if re.search(rb"ogin: ?$", raw):
    sys.exit("login prompt: " + repr(raw[-400:]))
tag = "%x" % int(time.time() * 1000)
raw = b""
# Tags are split in the sent text so the echoed command line never matches.
s.sendall(("stty -echo 2>/dev/null; echo B''EG%s; { %s\n} 2>&1; echo E''ND%s $?\n" % (tag, cmd, tag)).encode())
ok = pump(("END%s \\d+" % tag).encode(), end)
t = raw.decode("utf-8", "replace").replace("\r", "")
t = t.split("BEG" + tag, 1)[-1].lstrip("\n")
m = re.search("END%s (\\d+)" % tag, t)
print(t[:m.start()] if m else t)
if not ok:
    sys.exit("TIMEOUT waiting for command")
sys.exit(int(m.group(1)))
