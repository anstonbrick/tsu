#!/usr/bin/env python3
"""Record the real ./osu through a pty + terminal emulator (pyte) and save PNG frames.

usage: python3 record.py SCENARIO OUTDIR      (run with: nix-shell -p 'python3.withPackages (ps:[ps.pyte ps.pillow])')
Scenarios: menu | game | results
The emulator state is what a real terminal would display, so presenter/diff bugs show up here.
"""
import fcntl, os, pty, re, struct, sys, termios, threading, time, glob
import pyte
from PIL import Image, ImageDraw, ImageFont

COLS, ROWS = int(os.environ.get('REC_COLS', 202)), int(os.environ.get('REC_ROWS', 60))
XPX, YPX = int(os.environ.get('REC_XPX', 2828)), int(os.environ.get('REC_YPX', 1740))
CW, CH = 10, 20  # render cell size (downscaled from 14x29)

FONT = glob.glob('/nix/store/*-dejavu-fonts-2.37/share/fonts/truetype/DejaVuSansMono.ttf')[0]
BOLD = glob.glob('/nix/store/*-dejavu-fonts-2.37/share/fonts/truetype/DejaVuSansMono-Bold.ttf')[0]
F = ImageFont.truetype(FONT, 15)
FB = ImageFont.truetype(BOLD, 15)

NAMED = {'black': (0, 0, 0), 'red': (205, 49, 49), 'green': (13, 188, 121), 'brown': (229, 229, 16), 'blue': (36, 114, 200),
         'magenta': (188, 63, 188), 'cyan': (17, 168, 205), 'white': (229, 229, 229)}
DEF_FG, DEF_BG = (229, 229, 229), (0, 0, 0)


def col(c, default):
    if c == 'default':
        return default
    if re.fullmatch(r'[0-9a-fA-F]{6}', c):
        return tuple(int(c[i:i + 2], 16) for i in (0, 2, 4))
    return NAMED.get(c, default)


def sextant_bits(ch):
    if ch == ' ': return 0
    if ch == '█': return 63
    if ch == '▌': return 21
    if ch == '▐': return 42
    cp = ord(ch)
    if 0x1FB00 <= cp <= 0x1FB3B:
        n = cp - 0x1FB00 + 1
        if n >= 21: n += 1
        if n >= 42: n += 1
        return n
    return None


def render(screen):
    img = Image.new('RGB', (COLS * CW, ROWS * CH), DEF_BG)
    d = ImageDraw.Draw(img)
    for y in range(ROWS):
        line = screen.buffer[y]
        for x in range(COLS):
            c = line[x]
            fg, bg = col(c.fg, DEF_FG), col(c.bg, DEF_BG)
            if c.reverse:
                fg, bg = bg, fg
            x0, y0 = x * CW, y * CH
            bits = sextant_bits(c.data) if c.data else 0
            if bits is not None:
                if bits == 0:
                    d.rectangle([x0, y0, x0 + CW - 1, y0 + CH - 1], fill=bg)
                else:
                    d.rectangle([x0, y0, x0 + CW - 1, y0 + CH - 1], fill=bg)
                    for i in range(6):
                        if bits & (1 << i):
                            sx, sy = i % 2, i // 2
                            d.rectangle([x0 + sx * CW // 2, y0 + sy * CH // 3, x0 + (sx + 1) * CW // 2 - 1, y0 + (sy + 1) * CH // 3 - 1], fill=fg)
            else:
                d.rectangle([x0, y0, x0 + CW - 1, y0 + CH - 1], fill=bg)
                if c.data.strip():
                    d.text((x0, y0 + 1), c.data, font=FB if c.bold else F, fill=fg)
    return img


class Rec:
    def __init__(self, outdir, args):
        self.out = outdir
        os.makedirs(outdir, exist_ok=True)
        self.screen = pyte.Screen(COLS, ROWS)
        self.stream = pyte.ByteStream(self.screen)
        self.lock = threading.Lock()
        self.n = 0
        self.bytes_total = 0
        pid, fd = pty.fork()
        if pid == 0:
            os.environ['HOME'] = os.environ.get('REC_HOME', '/tmp/rec-home')
            os.makedirs(os.environ['HOME'], exist_ok=True)
            os.chdir(os.path.dirname(os.path.abspath(__file__)))
            os.execv('./tsu', ['./tsu'] + args)
        self.pid, self.fd = pid, fd
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack('HHHH', ROWS, COLS, XPX, YPX))
        os.kill(pid, 28)  # SIGWINCH, in case it started before the size was set
        threading.Thread(target=self.pump, daemon=True).start()
        self.t0 = time.time()

    def pump(self):
        junk = re.compile(rb'\x1b\[[<>=]\d*u|\x1b\[\?\d+\$p|\x1b\[\?(?:1003|1006|1016|2026|1049)[hl]')
        while True:
            try:
                b = os.read(self.fd, 65536)
            except OSError:
                break
            if not b:
                break
            # pyte doesn't know the alt screen / sync-update / kitty sequences: strip them
            b2 = junk.sub(b'', b)
            with self.lock:
                self.bytes_total += len(b)
                try:
                    self.stream.feed(b2)
                except Exception as e:
                    print('pyte error', e)

    def send(self, s):
        os.write(self.fd, s.encode() if isinstance(s, str) else s)

    def snap(self, name):
        with self.lock:
            img = render(self.screen)
        p = f'{self.out}/{self.n:02d}_{name}.png'
        img.save(p)
        self.n += 1
        print('saved', p)
        return img

    def wait(self, s): time.sleep(s)

    def close(self):
        try:
            os.kill(self.pid, 9)
        except Exception:
            pass


def mouse_motion(r, x0, y0, x1, y1, n=40, dt=0.004):
    for i in range(n):
        x = int(x0 + (x1 - x0) * i / n); y = int(y0 + (y1 - y0) * i / n)
        r.send(f'\x1b[<35;{x};{y}M')
        time.sleep(dt)


def main():
    scen, out = sys.argv[1], sys.argv[2]
    extra = sys.argv[3:]
    if scen in ('select', 'scroll', 'replay', 'filters', 'delete', 'settings', 'mods', 'search', 'game', 'results'):
        extra = ['--select'] + extra
    if scen in ('browse', 'browse_dl'):
        extra = ['--browse'] + extra
    r = Rec(out, ([] if os.environ.get('REC_AUDIO') else ['--no-audio']) + extra)
    r.wait(0.4)
    r.send('\x1b[?1016;2$y\x1b[?0u\x1b[?62;c')
    r.wait(1.2)
    r.snap('start')
    if scen == 'mainmenu':
        r.send('\x1b[13u'); r.wait(1.0); r.snap('top')
        r.send('\x1b[13u'); r.wait(1.0); r.snap('play')
        r.send('\x1b[27u'); r.wait(0.6); r.send('b'); r.wait(0.8); r.snap('browse')
    elif scen == 'browse':
        r.wait(float(os.environ.get('NET_WAIT', '4.0'))); r.snap('listing')
        for i in range(2):
            r.send('\x1b[B'); r.wait(0.5)
        r.wait(float(os.environ.get('NET_WAIT', '4.0'))); r.snap('down2')
        for ch in os.environ.get('BROWSE_Q', 'god-ish'):
            r.send(f'\x1b[{ord(ch)}u'); r.wait(0.08)
        r.wait(float(os.environ.get('NET_WAIT', '4.0'))); r.snap('searched')
        r.send('\x1b[C'); r.wait(0.5); r.snap('diff_right')
        r.send('\x1b[14~'); r.wait(0.5); r.snap('local_tab')
    elif scen == 'browse_dl':
        r.wait(float(os.environ.get('NET_WAIT', '4.0')))
        for ch in os.environ.get('BROWSE_Q', ''):
            r.send(f'\x1b[{ord(ch)}u'); r.wait(0.08)
        r.wait(float(os.environ.get('NET_WAIT', '4.0'))); r.snap('listing')
        r.send('\x1b[12~'); r.wait(0.3)  # F2: no video (smaller download)
        r.send('\x1b[13u'); r.wait(0.6); r.snap('dl_start')
        for i in range(int(os.environ.get('DL_SNAPS', '6'))):
            r.wait(float(os.environ.get('DL_STEP', '1.5'))); r.snap(f'dl{i}')
        r.send('\x1b[13u'); r.wait(2.0); r.snap('in_select')
    elif scen == 'select':
        for i in range(3):
            r.send('\x1b[B'); r.wait(0.5)
        r.snap('down3')
        mouse_motion(r, 2200, 900, 2300, 640, n=30)
        r.wait(0.3); r.snap('hover')
        r.send('\x1b[C'); r.wait(0.5); r.snap('right')
    elif scen == 'scroll':
        for i in range(int(os.environ.get('SCROLL_N', '30'))):
            r.send('\x1b[C'); r.wait(0.12)
        r.wait(0.5); r.snap('scrolled')
    elif scen == 'replay':   # needs a replay + score in REC_HOME for the "toumeika" Normal map
        for ch in 'toumeika':
            r.send(f'\x1b[{ord(ch)}u'); r.wait(0.08)
        r.send('\x1b[B'); r.wait(1.0); r.snap('board')
        x, y = int(os.environ.get('REPLAY_X', '500')), int(os.environ.get('REPLAY_Y', '900'))
        r.send(f'\x1b[<35;{x};{y}M'); r.wait(0.3); r.snap('hover')
        r.send(f'\x1b[<0;{x};{y}M'); r.send(f'\x1b[<0;{x};{y}m'); r.wait(4.0); r.snap('watching')
        r.wait(2.0); r.snap('watching2')
        r.send('\x1b[27u'); r.wait(0.5); r.snap('paused')
    elif scen == 'relaxrun':   # map path as arg; conf has mods=RX|AP so the run plays itself, then watch the replay
        r.wait(2.0); r.snap('play')
        r.wait(float(os.environ.get('RUN_WAIT', '48'))); r.snap('results')
        r.send('\x1b[119u'); r.wait(6.0); r.snap('replay_play')
        r.wait(float(os.environ.get('RUN_WAIT', '48'))); r.snap('replay_results')
    elif scen == 'filters':   # search filters, grouping, favourites
        for ch in 'stars>3.5': r.send(f'\x1b[{ord(ch)}u'); r.wait(0.05)
        r.wait(0.8); r.snap('stars')
        r.send('\x1b[103;5u'); r.wait(0.6); r.send('\x1b[103;5u'); r.wait(0.8); r.snap('group')   # Ctrl+G x2 -> Title initials
        r.send('\x1b[102;5u'); r.wait(0.8); r.snap('fav')                                          # Ctrl+F
        r.send('\x1b[57349u'); r.wait(0.6)
        r.send('\x1b[3~'); r.wait(0.8); r.snap('delete')                                           # Delete -> confirm dialog
        r.send('\x1b[27u'); r.wait(0.4)
    elif scen == 'delete':    # run with --maps <scratch copy>: Delete then Y removes the set from disk
        r.send('\x1b[3~'); r.wait(0.6); r.snap('ask')
        r.send('y'); r.wait(1.0); r.snap('deleted')
    elif scen == 'player':    # menu music: next / pause / resume / previous (run with REC_AUDIO=1 on a null sink)
        r.send('\x1b[13u'); r.wait(3.0); r.snap('playing')
        r.send('\x1b[C'); r.wait(3.0); r.snap('next')
        r.send('\x1b[32u'); r.wait(2.5); r.snap('paused')
        r.send('\x1b[32u'); r.wait(3.0); r.snap('resumed')
        r.send('\x1b[D'); r.wait(3.0); r.snap('prev')
    elif scen == 'skip':   # args: map path --auto ; checks the intro skip
        r.wait(1.2); r.snap('before')
        r.send('\x1b[32u'); r.wait(0.8); r.snap('after_skip')
        r.wait(2.0); r.snap('later')
    elif scen == 'settings':
        r.send('\x1b[R'); r.wait(0.7); r.snap('settings')
        r.send('\x1b[D'); r.wait(0.2); r.send('\x1b[D'); r.wait(0.2); r.send('\x1b[B'); r.send('\x1b[B'); r.wait(0.2)
        r.send('\x1b[1;5A'); r.wait(0.4); r.snap('after_keys')
        r.send('\x1b[27u'); r.wait(0.5); r.snap('back_in_select')
    elif scen == 'mods':
        r.send('\x1b[P'); r.wait(0.6); r.snap('mods')
        r.send('\x1b[32u'); r.wait(0.3); r.send('\x1b[C'); r.send('\x1b[32u'); r.wait(0.4); r.snap('mods_toggled')
        r.send('\x1b[27u'); r.wait(0.4); r.send('\x1b[R'); r.wait(0.5); r.snap('options')
    elif scen == 'search':
        for ch in 'exp':
            r.send(f'\x1b[{ord(ch)}u'); r.wait(0.15)
        r.wait(0.5); r.snap('search_exp')
        for ch in 'zzz':
            r.send(f'\x1b[{ord(ch)}u'); r.wait(0.1)
        r.wait(0.5); r.snap('search_none')
    elif scen == 'results':
        r.wait(17.0); r.snap('results')
        r.send('\x1b[<35;900;500M'); r.wait(0.3); r.snap('results_after_mouse')
        r.send('\x1b[32u'); r.wait(1.0); r.snap('results_stats')
        r.send('\x1b[13u'); r.wait(0.8); r.snap('back')
    elif scen == 'game':
        for _ in range(int(os.environ.get('REC_DOWN', '0'))):
            r.send('\x1b[B'); r.wait(0.2)
        r.send('\x1b[13u')  # Enter -> play (use --auto in extra)
        r.wait(float(os.environ.get('GAME_WAIT', '3.0')))
        for i in range(6):
            r.wait(0.6); r.snap(f'game{i}')
        r.send('\x1b[27u'); r.wait(0.4); r.snap('paused')
        r.send('\x1b[113u'); r.wait(0.8); r.snap('back_to_select')
    r.close()


if __name__ == '__main__':
    main()
