#!/usr/bin/env python3
"""Terminal-osu input probe. Run it INSIDE kitty:  python3 probe.py

For 12 seconds it asks the terminal for
  * SGR-pixel mouse (mode 1016)  -> sub-cell pointer position
  * any-motion mouse (1003)      -> hover/move events, we measure the rate
  * kitty keyboard protocol      -> key RELEASE events (needed for held z/x)
Move the mouse around, click a few times, press and HOLD z and x, then wait.
It prints a verdict at the end. Paste the verdict back.
"""
import os, re, select, struct, sys, termios, time, tty, fcntl

DUR = 12.0
out = sys.stdout


def w(s):
    out.write(s)
    out.flush()


fd = sys.stdin.fileno()
if not os.isatty(fd):
    sys.exit("run me in a real terminal")

ws = struct.unpack("HHHH", fcntl.ioctl(1, termios.TIOCGWINSZ, b"\0" * 8))
rows, cols, xpx, ypx = ws
old = termios.tcgetattr(fd)
tty.setcbreak(fd)

res = dict(decrqm=None, kitty_kbd=None, mouse=[], keys=[], other=0, max_x=0, max_y=0)
mouse_ts = []

# queries: DECRQM for 1016, kitty keyboard flags query, then a DA1 sentinel
w("\x1b[?1016$p\x1b[?u\x1b[c")
time.sleep(0.25)
# enable: any-motion, SGR, SGR-pixels, kitty keyboard (1=disambiguate 2=events 8=all keys as escapes)
w("\x1b[?1003h\x1b[?1006h\x1b[?1016h\x1b[>11u")
w(f"\r\nprobe running {DUR:.0f}s — grid {cols}x{rows} cells, window {xpx}x{ypx}px\r\n"
  "move mouse, click, HOLD z and x for a second...\r\n")

buf = b""
t0 = time.time()
RE_MOUSE = re.compile(rb"\x1b\[<(\d+);(\d+);(\d+)([Mm])")
RE_KEY = re.compile(rb"\x1b\[(\d+)(?::\d+)*(?:;(\d+)(?::(\d+))?)?(?:;[\d:]+)?u")
RE_DECRQM = re.compile(rb"\x1b\[\?(\d+);(\d)\$y")
RE_KFLAGS = re.compile(rb"\x1b\[\?(\d+)u")
RE_DA = re.compile(rb"\x1b\[\?[\d;]*c")

try:
    while time.time() - t0 < DUR:
        r, _, _ = select.select([fd], [], [], 0.05)
        if not r:
            continue
        now = time.time()
        buf += os.read(fd, 65536)
        while buf:
            m = RE_MOUSE.match(buf)
            if m:
                b, x, y, f = int(m[1]), int(m[2]), int(m[3]), m[4]
                res["mouse"].append((now, b, x, y, f))
                res["max_x"] = max(res["max_x"], x)
                res["max_y"] = max(res["max_y"], y)
                if b & 32:
                    mouse_ts.append(now)
                buf = buf[m.end():]
                continue
            m = RE_KEY.match(buf)
            if m:
                code = int(m[1]); ev = int(m[3] or 1)
                res["keys"].append((now, code, ev))
                buf = buf[m.end():]
                continue
            m = RE_DECRQM.match(buf)
            if m:
                res["decrqm"] = (int(m[1]), int(m[2])); buf = buf[m.end():]; continue
            m = RE_KFLAGS.match(buf)
            if m:
                res["kitty_kbd"] = int(m[1]); buf = buf[m.end():]; continue
            m = RE_DA.match(buf)
            if m:
                buf = buf[m.end():]; continue
            if buf[:1] == b"\x1b" and len(buf) < 24 and b"\x1b" not in buf[1:]:
                break  # partial sequence, wait for more
            res["other"] += 1
            buf = buf[1:]
finally:
    w("\x1b[<u\x1b[?1016l\x1b[?1006l\x1b[?1003l")
    termios.tcsetattr(fd, termios.TCSADRAIN, old)

# ---- verdict ----
mv = [m for m in res["mouse"] if m[1] & 32]
clicks = [m for m in res["mouse"] if not (m[1] & 32) and m[1] < 64]
rate_hz = 0.0
if len(mouse_ts) > 5:
    span = mouse_ts[-1] - mouse_ts[0]
    rate_hz = (len(mouse_ts) - 1) / span if span > 0 else 0
gaps = sorted(b - a for a, b in zip(mouse_ts, mouse_ts[1:]))
p50 = gaps[len(gaps) // 2] * 1000 if gaps else 0
p99 = gaps[int(len(gaps) * 0.99)] * 1000 if gaps else 0

pixel_mode = res["max_x"] > cols + 1 or res["max_y"] > rows + 1
zx = [k for k in res["keys"] if k[1] in (ord("z"), ord("x"))]
rel = [k for k in zx if k[2] == 3]
rep = [k for k in zx if k[2] == 2]

print("\n===== VERDICT (paste this) =====")
print(f"grid {cols}x{rows} cells, {xpx}x{ypx} px -> cell {xpx/max(cols,1):.1f}x{ypx/max(rows,1):.1f} px")
print(f"DECRQM ?1016 reply      : {res['decrqm']}   (2 = supported/off-at-query, 1 = on, 0 = unknown)")
print(f"kitty keyboard flags    : {res['kitty_kbd']}   (None = no reply = protocol unsupported)")
print(f"mouse events            : {len(res['mouse'])}  motion={len(mv)}  button={len(clicks)}")
print(f"max coordinate seen     : x={res['max_x']} y={res['max_y']}  -> {'PIXEL precision (1016 works)' if pixel_mode else 'cell precision only (or you did not move far)'}")
print(f"motion event rate       : {rate_hz:.0f} Hz   gap p50={p50:.1f}ms p99={p99:.1f}ms")
print(f"z/x key events          : {len(zx)}  releases={len(rel)}  repeats={len(rep)}  -> {'release events WORK' if rel else 'NO release events (hold z/x for 1s and rerun?)'}")
print(f"unparsed bytes          : {res['other']}")
