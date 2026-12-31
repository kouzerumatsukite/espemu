#!/usr/bin/env python3
"""Local GUI for the ESP8266 emulator. Serves http://127.0.0.1:PORT/ on the loopback interface only.

Drop a firmware .bin (optionally with its .elf, and a .flash saved earlier) on the page and the emulated chip boots
it immediately.
The page shows the UART console (secrets masked), the pins (relay/LED/button roles per device profile),
the boot stage and what the firmware's UART says about Wi-Fi, and has button/reset/power controls.
When the network runner (esp8266emu-net, needs libslirp) builds, a .bin dropped with its .elf that is an
Arduino core 3.1.2/lwIP2 image runs on the experimental virtual network, local-only unless --internet:
every name resolves to this host and nothing leaves it. --net-profile binds a fixed set of images instead.

stdlib only (python3 >= 3.8). Runs where esp8266emu runs (WSL/Linux).
"""
import argparse, glob, hashlib, http.server, ipaddress, json, math, os, queue, re, shutil, signal, socket, socketserver
import subprocess, sys, tempfile, threading, time, urllib.parse, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
CHIP = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(CHIP, 'scripts'))
from mask import StreamMasker        # noqa: E402
from elfsyms import arduino_hooks    # noqa: E402
from profiles import load_profile   # noqa: E402
from network_profile import CORE_VERSION, build_profile, check_image   # noqa: E402

MAX_UPLOAD = 16 * 1024 * 1024
BACKLOG_LINES = 1500

ESP32_EXE = os.path.join(CHIP, 'build', 'esp32emu.exe' if os.name == 'nt' else 'esp32emu')
ESP32_MAX_MS = 20000.0
ESP32_CATS = ('interlock', 'branch', 'ifetch', 'dfetch', 'periph', 'div', 'exc', 'rom')


def parse_esp32_functions(text):
    """Rows of esp32emu --prof: self%, self/incl cycles, calls, insns, CPI, the stall cycles by cause, function."""
    rows = []
    for ln in text.splitlines():
        if not ln.strip() or ln.startswith('#'):
            continue
        left, _, right = ln.partition('|')
        head = left.split()
        mid, _, name = right.partition('|')
        stalls = mid.split()
        if len(head) != 6 or len(stalls) != len(ESP32_CATS):
            continue
        try:
            rows.append({'pct': float(head[0]), 'self': int(head[1]), 'incl': int(head[2]), 'calls': int(head[3]),
                         'insns': int(head[4]), 'cpi': float(head[5]),
                         'stall': dict(zip(ESP32_CATS, map(int, stalls))), 'name': name.strip()})
        except ValueError:
            continue
    return rows


def run_esp32_profile(image, elf, ms, cpenable, prof_from, flash_mhz):
    """Run esp32emu on one image and return the cycle profile as a dict (raises BodyError on bad input)."""
    if not os.path.exists(ESP32_EXE):
        raise BodyError(503, 'esp32emu is not built: run `make esp32`')
    with tempfile.TemporaryDirectory(prefix='esp32prof-') as d:
        img = os.path.join(d, 'image.bin')
        with open(img, 'wb') as f:
            f.write(image)
        out = {k: os.path.join(d, k) for k in ('prof', 'folded', 'lines', 'stats')}
        cmd = [ESP32_EXE, '--ms', repr(ms), '--prof', out['prof'], '--prof-folded', out['folded'],
               '--prof-lines', out['lines'], '--stats-json', out['stats']]
        if elf:
            ep = os.path.join(d, 'symbols.elf')
            with open(ep, 'wb') as f:
                f.write(elf)
            cmd += ['--elf', ep]
        if cpenable:
            cmd.append('--cpenable')
        if prof_from:
            cmd += ['--prof-from', prof_from]
        if flash_mhz:
            cmd += ['--flash-mhz', str(flash_mhz)]
        cmd.append(img)
        try:
            r = subprocess.run(cmd, capture_output=True, timeout=120)
        except subprocess.TimeoutExpired:
            raise BodyError(504, 'esp32emu ran longer than 120 s')

        def slurp(k):
            try:
                with open(out[k], errors='replace') as f:
                    return f.read()
            except OSError:
                return ''
        stats = {}
        try:
            stats = json.loads(slurp('stats') or '{}')
        except ValueError:
            pass
        funcs = parse_esp32_functions(slurp('prof'))
        if not stats and not funcs:
            msg = r.stderr.decode(errors='replace').strip().splitlines()
            raise BodyError(400, msg[-1] if msg else 'esp32emu produced no profile')
        folded = slurp('folded')
        out_app = {}
        if os.path.exists(out['prof'] + '.app'):       # the APP CPU ran: esp32emu wrote its profile beside the PRO CPU's
            with open(out['prof'] + '.app', errors='replace') as f:
                out_app = {'functions': parse_esp32_functions(f.read())[:200]}
            try:
                with open(out['folded'] + '.app', errors='replace') as f:
                    out_app['folded'] = f.read()[:2_000_000]
            except OSError:
                out_app['folded'] = ''
        return {'stats': stats, 'functions': funcs[:200], 'folded': folded[:2_000_000], 'app': out_app or None,
                'log': r.stderr.decode(errors='replace')[-2000:], 'exit': r.returncode,
                'uart': r.stdout.decode(errors='replace')[-4000:]}


PROFILES = {'generic': load_profile()}
DEFAULT_PROFILE = 'generic'

OFFLINE = 'unavailable: no host network bridge'
NO_RUNNER = ('offline: the network runner is not built. Install libslirp, then start the GUI again: '
             'sudo apt install -y libslirp-dev libglib2.0-dev pkg-config')
NEED_ELF = 'offline: drop the .elf together with the .bin to give this image a network'
NET_PROFILE_HEADER = 'esp8266-net-v2 arduino-3.1.2-lwip2'
NET_SPEED_ERROR = 'live networking needs a positive speed: the network runner refuses 0 (max)'
NET_MAX = 16  # forwards and DNS overrides the runner accepts


def net_profile_digests(path):
    """SHA-256 of every BIN a network profile binds. The runner halts on any other application image."""
    with open(path, 'rb') as f:
        data = f.read(1 << 20)
    lines = data.decode('utf-8', 'replace').splitlines()
    if not lines or lines[0].rstrip() != NET_PROFILE_HEADER:
        raise ValueError('not a version 2 network profile; make one with scripts/network_profile.py')
    digests = set()
    for line in lines:
        if line.startswith('sha256 '):
            digest = line[7:].strip().lower()
            if not re.fullmatch(r'[0-9a-f]{64}', digest):
                raise ValueError('invalid sha256 line in the network profile')
            digests.add(digest)
    if not digests:
        raise ValueError('the network profile binds no image')
    return digests


def net_forward(text):
    m = re.fullmatch(r'([0-9]{1,5}):([0-9]{1,5})', text)
    if not m or not all(1 <= int(p) <= 65535 for p in m.groups()):
        raise argparse.ArgumentTypeError('expected HOST_PORT:GUEST_PORT, both 1-65535')
    return int(m.group(1)), int(m.group(2))


def net_host(text):
    name, _, ip = text.partition('=')
    labels = name.rstrip('.').split('.')
    if not (0 < len(name.rstrip('.')) <= 253 and
            all(re.fullmatch(r'[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?', label) for label in labels)):
        raise argparse.ArgumentTypeError('expected NAME=IPv4 with a valid DNS name')
    try:
        ipaddress.IPv4Address(ip)
    except ValueError:
        raise argparse.ArgumentTypeError('expected NAME=IPv4 with a dotted IPv4 address')
    return name + '=' + ip


def free_port(start, avoid=()):
    """The first loopback port from start on that nothing listens on, or None."""
    for port in range(start, min(start + 100, 65536)):
        if port in avoid:
            continue
        with socket.socket() as s:
            try:
                s.bind(('127.0.0.1', port))
                return port
            except OSError:
                continue
    return None


def flash_size_from_header(b3):
    return {0: 0x80000, 1: 0x40000, 2: 0x100000, 3: 0x200000, 4: 0x400000, 5: 0x200000, 6: 0x400000,
            8: 0x800000, 9: 0x1000000}.get(b3 >> 4, 0x400000)


def size_text(n):
    return '%d KB' % (n >> 10) if n < 1 << 20 else '%g MB' % (n / (1 << 20))


def check_saved_flash(body):
    """None when body can be a saved flash (a whole flash image, as --flash-out writes it), else why not."""
    if len(body) < 16 or body[0] != 0xE9:
        return ('not a saved flash (first byte must be 0xE9): drop a .flash saved by this GUI, or a full flash '
                'read from address 0x0')
    if len(body) != flash_size_from_header(body[3]):    # the emulator sizes its flash from this header
        return ('a saved flash is the whole flash: this file is %d bytes, its header says %s'
                % (len(body), size_text(flash_size_from_header(body[3]))))
    return None


def download_name(name):
    base = re.sub(r'\.bin$', '', name or '', flags=re.I)
    return (re.sub(r'[^A-Za-z0-9._-]', '_', base).strip('.') or 'firmware') + '.flash'


def atomic_write(path, data):
    """Publish a complete file without truncating one a running child may read."""
    tmp = None
    try:
        with tempfile.NamedTemporaryFile(dir=os.path.dirname(path), prefix='.' + os.path.basename(path) + '.',
                                         suffix='.tmp', delete=False) as f:
            tmp = f.name
            f.write(data)
        os.replace(tmp, path)
        tmp = None
    finally:
        if tmp is not None:
            os.unlink(tmp)


class FirmwareState:
    """What the firmware's own UART output says (SDK messages are printed by release builds too).

    network is per process, not per boot: a string offline, or the virtual station's badges (dict)."""

    def __init__(self, network=OFFLINE):
        self.network = network
        self.reset()

    def reset(self):
        self.softap = None          # True/False/None (unknown)
        self.sta = 'idle'
        self.sta_mac = self.ap_mac = None
        self.ap_ip = None
        self.scans = 0
        self.ap_note = None

    def line(self, text):
        t = text.strip()
        m = re.search(r'mode : (?:sta\(([0-9a-f:]+)\))?(?: \+ )?(?:softAP\(([0-9a-f:]+)\))?', t)
        if m:
            self.sta_mac, self.ap_mac = m.group(1) or self.sta_mac, m.group(2) or self.ap_mac
            return True
        if t == 'add if1' or t.startswith('bcn 100'):
            self.softap = True
            self.ap_note = None
            return True
        if t == 'del if1' or t == 'bcn 0':
            self.ap_note = 'stopped by the SDK'
            self.softap = False
            self.ap_ip = None
            return True
        m = re.search(r'\bAP started, IP ([0-9.]+)', t)
        if m:
            self.softap = True
            self.ap_ip = m.group(1)
            self.ap_note = None
            return True
        m = re.search(r'dhcp server start:\(ip:([0-9.]+)', t)
        if m:
            self.ap_ip = m.group(1)
            return True
        if t == 'scandone':
            self.scans += 1
            self.sta = 'scanned (no access point: the emulator has no radio)'
            return True
        if t.startswith('connected with'):
            self.sta = t
            return True
        if t.startswith('ip:'):
            self.sta = 'got IP ' + t
            return True
        if t.startswith('state:') or t.startswith('reconnect') or t.startswith('no ') and 'found' in t:
            self.sta = t
            return True
        return False

    def snapshot(self):
        return {'t': 'fw', 'softap': self.softap, 'ap_note': self.ap_note, 'sta': self.sta, 'sta_mac': self.sta_mac, 'ap_mac': self.ap_mac,
                'ap_ip': self.ap_ip, 'scans': self.scans,
                'network': dict(self.network) if isinstance(self.network, dict) else self.network}

    def net_event(self, e):
        """Fold the network runner's periodic net event into the badges. True if anything shown changed."""
        if not isinstance(self.network, dict):
            return False
        net = dict(self.network)
        net['virtual station'] = ('connected' if e.get('connected') else 'not connected' if e.get('bound')
                                  else 'waiting for the application')
        ip = str(e.get('ip') or '')
        net['IP'] = ip if e.get('connected') and ip != '0.0.0.0' else '-'
        packets = 'tx %d · rx %d' % (int(e.get('tx', 0)), int(e.get('rx', 0)))
        lost = int(e.get('tx_rejected', 0)) + int(e.get('rx_dropped', 0))
        net['packets'] = packets + (' · %d dropped' % lost if lost else '')
        changed = net != self.network
        self.network = net
        return changed

    def net_stopped(self, why):
        if isinstance(self.network, dict):
            self.network = dict(self.network, **{'virtual station': why})


class Hub:
    """Fan-out of events to the connected pages, plus the snapshot a newly opened page needs."""

    def __init__(self):
        self.lock = threading.Lock()
        self.clients = []
        self.console = []
        self.snap = {}

    def add(self):
        q = queue.Queue(maxsize=4000)
        with self.lock:
            self.clients.append(q)
            snap = [self.snap[k] for k in ('image', 'profile', 'stat', 'pins', 'fw', 'stages', 'halt', 'prof', 'dbg') if k in self.snap]
            backlog = list(self.console)
        for e in snap:
            q.put(e)
        if backlog:
            q.put({'t': 'backlog', 'lines': backlog})
        return q

    def remove(self, q):
        with self.lock:
            if q in self.clients:
                self.clients.remove(q)

    def send(self, ev, key=None):
        with self.lock:
            if key:
                self.snap[key] = ev
            if ev['t'] == 'console':
                self.console.append(ev)
                del self.console[:-BACKLOG_LINES]
            for q in self.clients:
                try:
                    q.put_nowait(ev)
                except queue.Full:
                    pass

    def clear_console(self):
        with self.lock:
            self.console.clear()


# Bundled images that run the flash at 80 MHz without IO_MUX_CONF bit 8 (they misread flash on the measured board; no toolchain here to rebuild them).
LAX_FLASH80_IMAGES = {'tft_scroller_nosdk.bin'}


class Emulator:
    def __init__(self, hub, workdir, exe, speed, net=None, offline=OFFLINE, lax_non32=False, lax_flash80=False):
        self.hub, self.workdir, self.exe = hub, workdir, exe
        # None, or dict: exe, profile (None = made per image), forwards [(host, guest)], hosts [NAME=IP], capture,
        # local (--net-local), gui_port
        self.net = net
        self.offline = offline      # host-network badge when there is no network runner
        self.net_live = False       # the running process is the network runner
        self.net_checked = {}       # (bin sha, elf path) -> None when the image can use the network, else why not
        self.proc = None
        self.lock = threading.RLock()  # serializes process changes and commands
        self.event_lock = threading.Lock()
        self.image = None           # dict: sha, name, size, flash_size, elf, profile
        self.speed = speed
        self.lax_non32 = lax_non32
        self.lax_flash80 = lax_flash80
        self.gen = 0
        self.fw = FirmwareState()

    def network_for(self, image):
        """(args, badge): runner arguments, empty when offline. With --net-profile only for an image the profile
        binds by its exact SHA-256; otherwise for any uploaded image with an ELF that passes the profile checks."""
        if not self.net:
            return [], self.offline
        if self.net.get('profile'):
            profile = self.net['profile']
            try:
                digests = net_profile_digests(profile)   # read again: the profile may have been regenerated
            except (OSError, ValueError) as e:
                return [], 'offline: network profile unusable (%s)' % e
            if image['sha'] not in digests:
                return [], ('offline: this image (sha256 %s…) is not in the network profile; regenerate the profile '
                            'with scripts/network_profile.py for this BIN and its ELF' % image['sha'][:12])
        else:
            why = self.net_check(image)
            if why:
                return [], why
            try:
                profile = self.auto_profile(image)
            except (OSError, ValueError) as e:
                return [], 'offline: cannot write the network profile (%s)' % e
        forwards = self.net['forwards']
        if not forwards and not self.net.get('profile'):   # the guest's web server, on the first free port from 8080
            port = free_port(8080, {self.net.get('gui_port')})
            forwards = [(port, 80)] if port else []
        badges = {'virtual station': 'starting', 'IP': '-', 'packets': '-'}
        for host, guest in forwards:
            key = 'guest :%d' % guest
            badges[key if key not in badges else '%s via %d' % (key, host)] = 'http://127.0.0.1:%d/' % host
        if self.net.get('local'):
            badges['internet'] = 'off: every name leads to this PC (10.0.2.2)'
        return self.net_args(profile, forwards), badges

    def net_check(self, image):
        """None when an uploaded image can run on the virtual network, else the offline badge. Cached per BIN and ELF."""
        if not image.get('elf'):
            return NEED_ELF
        key = (image['sha'], image['elf'])
        if key not in self.net_checked:
            try:
                with open(self.paths(image['sha'])[0], 'rb') as b, open(image['elf'], 'rb') as e:
                    check_image(b.read(), e.read(), image.get('name', 'image'))
                self.net_checked[key] = None
            except (OSError, ValueError) as e:
                self.net_checked[key] = 'offline: not an Arduino core %s/lwIP2 network image (%s)' % (CORE_VERSION, e)
        return self.net_checked[key]

    def auto_profile(self, image):
        """A profile for this image and up to 7 other uploaded images that pass, newest first: an OTA from one to
        another keeps its network. Written to the work directory for every start."""
        d = os.path.join(self.workdir, 'images')
        pairs = [(image['sha'], image['elf'])]
        for meta in sorted(glob.glob(os.path.join(d, '*.json')), key=os.path.getmtime, reverse=True):
            if len(pairs) == 8:
                break
            try:
                with open(meta, encoding='utf-8') as f:
                    other = json.load(f)
            except (OSError, ValueError):
                continue
            if not isinstance(other, dict) or not re.fullmatch(r'[0-9a-f]{64}', str(other.get('sha'))):
                continue
            if other['sha'] == image['sha'] or not other.get('elf') or not os.path.exists(other['elf']):
                continue
            if self.net_check(other) is None:
                pairs.append((other['sha'], other['elf']))
        path = os.path.join(self.workdir, 'network-profile.txt')
        atomic_write(path, build_profile([(self.paths(sha)[0], elf) for sha, elf in pairs], CORE_VERSION).encode())
        return path

    def net_args(self, profile=None, forwards=None):
        args = ['--net-profile', profile or self.net['profile']]
        for host, guest in self.net['forwards'] if forwards is None else forwards:
            args += ['--net-forward', '%d:%d' % (host, guest)]
        for entry in self.net['hosts']:
            args += ['--net-host', entry]
        if self.net.get('capture'):
            args += ['--net-capture', self.net['capture']]
        if self.net.get('local'):
            args += ['--net-local']
        return args

    def paths(self, sha):
        d = os.path.join(self.workdir, 'images')
        os.makedirs(d, exist_ok=True)
        return os.path.join(d, sha + '.bin'), os.path.join(d, sha + '.flash'), os.path.join(d, sha + '.json')

    def stop(self):
        with self.lock:
            with self.event_lock:
                self.gen += 1
                p, self.proc = self.proc, None
            if p:
                if p.poll() is None:
                    try:
                        p.stdin.write(b'quit\n'); p.stdin.flush()
                        p.wait(timeout=2)
                    except (OSError, subprocess.TimeoutExpired):
                        p.kill()
                        p.wait()
                if p.stdin:
                    p.stdin.close()

    def start(self, image, fresh=False, flash=None):
        """flash: bytes of a saved flash to boot from, replacing the image's saved flash."""
        with self.lock:
            self.stop()
            self.image = image
            binp, flashp, _ = self.paths(image['sha'])
            # The outgoing process saves flash on exit. Erase or replace it only after it has exited.
            if flash is not None:
                atomic_write(flashp, flash)
            elif fresh and os.path.exists(flashp):
                os.remove(flashp)
            src = flashp if os.path.exists(flashp) else binp
            net_args, network = self.network_for(image)
            live = bool(net_args)
            note = None
            if live and not self.speed > 0:
                self.speed, note = 1.0, 'speed set to 1×: ' + NET_SPEED_ERROR
            self.net_live = live
            cmd = [self.net['exe'] if live else self.exe, '--flash', src, '--flash-out', flashp, '--speed', str(self.speed)]
            cmd += net_args
            if self.lax_non32:
                cmd.append('--lax-non32')
            if self.lax_flash80 or image.get('name') in LAX_FLASH80_IMAGES:
                cmd.append('--lax-flash-80')
            if image.get('name') in LAX_FLASH80_IMAGES:
                cmd += ['--lax-hspi', '--lax-gpio16']   # same old image: its HSPI clock and GPIO16 setup also predate the board findings
            if image.get('elf'):
                try:
                    st, lp = arduino_hooks(image['elf'])
                    if st:
                        cmd += ['--sym-setup', hex(st)]
                    if lp:
                        cmd += ['--sym-loop', hex(lp)]
                except Exception as e:
                    self.hub.send({'t': 'log', 'm': 'ELF not usable: %s' % e})
            self.fw = fw = FirmwareState(network)
            with self.hub.lock:
                self.hub.console.clear()
                self.hub.snap.clear()
            self.hub.send({'t': 'clear'})
            self.hub.send({'t': 'image', **{k: v for k, v in image.items() if k != 'elf'}, 'has_elf': bool(image.get('elf')),
                           'flash_persisted': src == flashp, 'net': live}, key='image')
            self.hub.send({'t': 'profile', 'name': image['profile'], **PROFILES[image['profile']]}, key='profile')
            self.hub.send(fw.snapshot(), key='fw')
            self.hub.send({'t': 'stages', 'list': []}, key='stages')
            if note:
                self.hub.send({'t': 'log', 'm': note})
            p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
            self.proc = p
            threading.Thread(target=self._reader, args=(p, self.gen, fw), daemon=True).start()
            threading.Thread(target=self._stderr, args=(p, self.gen, fw), daemon=True).start()

    def send(self, line):
        with self.lock:
            p = self.proc
            if p and p.poll() is None:
                try:
                    p.stdin.write((line + '\n').encode()); p.stdin.flush()
                    return True
                except OSError:
                    pass
        return False

    def _publish(self, gen, ev, key=None):
        with self.event_lock:
            if gen == self.gen:
                self.hub.send(ev, key=key)

    def _stderr(self, p, gen, fw=None):
        last = ''
        with p.stderr:
            for line in p.stderr:
                text = line.decode('utf-8', 'replace').rstrip()
                last = text or last
                self._publish(gen, {'t': 'log', 'm': 'emulator: ' + text})
        if fw is not None and isinstance(fw.network, dict) and p.wait() != 0:
            fw.net_stopped('stopped: ' + (last or 'exit status %d' % p.returncode))   # e.g. a rejected profile
            self._publish(gen, fw.snapshot(), key='fw')

    def _reader(self, p, gen, fw=None):
        fw = FirmwareState() if fw is None else fw  # state belongs to this process generation
        maskers = [StreamMasker(), StreamMasker()]
        fw_lines = ['', '']  # console chunks may end in the middle of an SDK message
        wire = [1, 1]
        pins_lock = threading.Lock()
        pins_box = {'ev': None}

        def pins_flusher():          # pin snapshots coalesced to at most one per 20 ms, never held back longer
            while gen == self.gen and p.poll() is None:
                time.sleep(0.02)
                with pins_lock:
                    ev, pins_box['ev'] = pins_box['ev'], None
                if ev:
                    self._publish(gen, ev, key='pins')
        threading.Thread(target=pins_flusher, daemon=True).start()
        last_uart = [0.0, 0.0]
        edge_counts = [0] * 17
        stages = []
        while True:
            line = p.stdout.readline()
            if not line:
                break
            if gen != self.gen:
                continue  # drain the old child while stop() waits for its flash save
            try:
                e = json.loads(line)
            except ValueError:
                continue
            t = e.get('t')
            if t == 'uart':
                u = e['u'] & 1
                wire[u] = e.get('w', 1)
                text = bytes.fromhex(e['d']).decode('latin-1')
                out = maskers[u].feed(text, partial=True)
                if out:
                    for piece in re.split(r'(?<=\n)', out):
                        if piece:
                            self._publish(gen, {'t': 'console', 'u': u, 'w': wire[u], 'text': piece})
                            fw_lines[u] += piece
                            if piece.endswith('\n'):
                                if fw.line(fw_lines[u]):
                                    self._publish(gen, fw.snapshot(), key='fw')
                                fw_lines[u] = ''
            elif t == 'pins':
                with pins_lock:
                    pins_box['ev'] = e
            elif t == 'edges':
                for _, pin, _, _ in e['e']:
                    edge_counts[pin] += 1
                self._publish(gen, {'t': 'edges', 'e': e['e'], 'dropped': e.get('dropped', 0), 'counts': edge_counts})
            elif t == 'stage':
                stages.append(e)
                if e['s'] == 'rom':
                    fw.reset()
                    fw_lines = ['', '']
                    self._publish(gen, fw.snapshot(), key='fw')
                self._publish(gen, {'t': 'stages', 'list': stages[-40:]}, key='stages')
            elif t == 'stat':
                self._publish(gen, e, key='stat')
            elif t == 'net':
                if fw.net_event(e):
                    self._publish(gen, fw.snapshot(), key='fw')
            elif t == 'disp':
                self._publish(gen, e, key='disp')
            elif t == 'buzz':
                self._publish(gen, e, key='buzz')
            elif t == 'extgpio':
                self._publish(gen, e, key='extgpio')
            elif t == 'la':
                self._publish(gen, e, key='la')
            elif t == 'prof':
                self._publish(gen, e, key='prof')
            elif t == 'dbg':
                self._publish(gen, e, key='dbg')
            elif t == 'powercut':
                self._publish(gen, e, key='powercut')
            elif t == 'halt':
                self._publish(gen, e, key='halt')
                if isinstance(fw.network, dict):
                    fw.net_stopped('halted')        # the next boot's net event brings it back
                    self._publish(gen, fw.snapshot(), key='fw')
            elif t == 'log':
                if 'romfunc' not in e.get('m', ''):
                    self._publish(gen, e)
        with pins_lock:
            if pins_box['ev']:
                self._publish(gen, pins_box['ev'], key='pins')
        if gen == self.gen:
            self._publish(gen, {'t': 'stopped'})

        p.stdout.close()

class BodyError(ValueError):
    def __init__(self, status, message):
        super().__init__(message)
        self.status = status



# Minespclone's ST7735 module: 128x128 glass at frame-memory column 2, row 31, mounted upside down
# (firmware setRotation(2) sends MADCTL MY|MX), so use a fixed window and turn the view 180 degrees.
MINESPCLONE_ST7735 = {'en': True, 'controller': 'st7735', 'bus': 0, 'res': '128x128', 'rot': 2, 'dc': 5, 'cs': 4,
                      'xOff': 2, 'yOff': 31, 'win': 1}

BUILTIN_EXAMPLES = [
    {
        'id': 'minespclone',
        'name': 'Minespclone (nonos8266)',
        'file': os.path.join('examples', 'minespclone', 'minespclone_nonos.bin'),
        'description': 'Voxel engine demo with ST7735 128x128 TFT, SSD1306 128x64 OLED, and Serial KB/Mouse',
        'preset': {
            'st': MINESPCLONE_ST7735,
            'ssd': {'en': True, 'bus': 0, 'res': '128x64', 'col': 0, 'sda': 2, 'scl': 12},
            'kb': 'minespclone',
        },
    },
    {
        'id': 'minespclone_nosdk',
        'name': 'Minespclone (nosdk8266)',
        'file': os.path.join('examples', 'minespclone', 'minespclone_nosdk.bin'),
        'description': 'Bare-metal voxel engine demo (160 MHz, no Wi-Fi) with .elf/.map symbols',
        'preset': {
            'st': MINESPCLONE_ST7735,
            'ssd': {'en': True, 'bus': 0, 'res': '128x64', 'col': 0, 'sda': 2, 'scl': 12},
            'kb': 'minespclone',
        },
    },
    {
        'id': 'tft_scroller',
        'name': 'TFT Scroller (ILI9341)',
        'file': os.path.join('examples', 'tft_scroller', 'tft_scroller_nosdk.bin'),
        'description': '4-layer parallax tile renderer on ILI9341 320x240 HSPI (DC=5, CS=15) with .elf/.map symbols',
        'preset': {
            'st': {'en': True, 'controller': 'ili9341', 'bus': 0, 'res': '320x240', 'rot': 0, 'dc': 5, 'cs': 15},
            'ssd': {'en': False, 'bus': 0, 'res': '128x64', 'col': 0, 'sda': 2, 'scl': 12},
            'kb': 'off',
        },
    },
]


def find_example_zip(ex, bin_path):
    if ex.get('zip'):
        zp = os.path.join(CHIP, ex['zip'])
        if os.path.isfile(zp):
            return zp
    stem_zip = os.path.splitext(bin_path)[0] + '.zip'
    if os.path.isfile(stem_zip):
        return stem_zip
    return None


def extract_example_symbols(ex, bin_path, want_elf=True, want_map=True):
    """Extract (elf_bytes, map_bytes) from an example's paired .zip or uncompressed sibling files."""
    elf_bytes = None
    map_bytes = None
    zp = find_example_zip(ex, bin_path)
    if zp:
        try:
            with zipfile.ZipFile(zp, 'r') as zf:
                for info in zf.infolist():
                    if info.is_dir() or info.file_size > 64 * 1024 * 1024:
                        continue
                    low = info.filename.lower()
                    if want_elf and elf_bytes is None and low.endswith('.elf'):
                        data = zf.read(info)
                        if data[:4] == b'\x7fELF':
                            elf_bytes = data
                    elif want_map and map_bytes is None and low.endswith('.map'):
                        data = zf.read(info)
                        if data:
                            map_bytes = data
                    if (not want_elf or elf_bytes is not None) and (not want_map or map_bytes is not None):
                        break
        except (OSError, zipfile.BadZipFile, RuntimeError):
            pass
    stem = os.path.splitext(bin_path)[0]
    if want_elf and elf_bytes is None and os.path.isfile(stem + '.elf'):
        with open(stem + '.elf', 'rb') as f:
            data = f.read(64 * 1024 * 1024)
        if data[:4] == b'\x7fELF':
            elf_bytes = data
    if want_map and map_bytes is None and os.path.isfile(stem + '.map'):
        with open(stem + '.map', 'rb') as f:
            map_bytes = f.read(32 * 1024 * 1024)
    return elf_bytes, map_bytes


def list_examples():
    out = []
    for ex in BUILTIN_EXAMPLES:
        p = os.path.join(CHIP, ex['file'])
        if os.path.isfile(p):
            zp = find_example_zip(ex, p)
            stem = os.path.splitext(p)[0]
            has_elf = bool(zp) or os.path.isfile(stem + '.elf')
            has_map = bool(zp) or os.path.isfile(stem + '.map')
            out.append({
                'id': ex['id'],
                'name': ex['name'],
                'description': ex['description'],
                'size': os.path.getsize(p),
                'has_zip': bool(zp),
                'has_elf': has_elf,
                'has_map': has_map,
                'preset': ex.get('preset'),
            })
    return out


def find_example(ex_id):
    for ex in BUILTIN_EXAMPLES:
        if ex['id'] == ex_id:
            p = os.path.join(CHIP, ex['file'])
            if os.path.isfile(p):
                return ex, p
    return None, None


def find_sigrok_cli():
    """Locate sigrok-cli on PATH or standard OS install locations."""
    found = shutil.which('sigrok-cli')
    if found:
        return found
    candidates = [
        '/usr/bin/sigrok-cli', '/usr/local/bin/sigrok-cli', '/opt/homebrew/bin/sigrok-cli',
        r'C:\Program Files\sigrok\sigrok-cli\sigrok-cli.exe',
        r'C:\Program Files (x86)\sigrok\sigrok-cli\sigrok-cli.exe',
        r'C:\Program Files\sigrok\PulseView\sigrok-cli.exe',
    ]
    for p in candidates:
        if os.path.isfile(p):
            return p
    return None


def fx2lafw_firmware_dirs():
    dirs = [
        os.path.join(CHIP, 'firmware'),
        os.path.join(HERE, 'firmware'),
        '/usr/share/sigrok-firmware',
        '/usr/local/share/sigrok-firmware',
        '/opt/homebrew/share/sigrok-firmware',
        r'C:\Program Files\sigrok\PulseView\share\sigrok-firmware',
        r'C:\Program Files\sigrok\sigrok-cli\share\sigrok-firmware',
        r'C:\Program Files (x86)\sigrok\PulseView\share\sigrok-firmware',
    ]
    return [d for d in dirs if os.path.isdir(d)]


def find_fx2lafw_firmware(name):
    if not re.fullmatch(r'fx2lafw-[a-z0-9-]+\.(fw|ihx)', name or ''):
        return None
    for d in fx2lafw_firmware_dirs():
        p = os.path.join(d, name)
        if os.path.isfile(p) and os.path.getsize(p) <= 65536:
            return p
    return None


def list_fx2lafw_firmwares():
    found = set()
    for d in fx2lafw_firmware_dirs():
        try:
            for fn in os.listdir(d):
                if re.fullmatch(r'fx2lafw-[a-z0-9-]+\.(fw|ihx)', fn):
                    found.add(fn)
        except OSError:
            pass
    return sorted(found)


def sigrok_scan(cli_path):
    """Run sigrok-cli --scan and return parsed device list."""
    proc = subprocess.run([cli_path, '--scan'], capture_output=True, text=True, timeout=10)
    devices = []
    for line in (proc.stdout or '').splitlines():
        line = line.strip()
        if not line or line.lower().startswith('the following devices'):
            continue
        m = re.match(r'^([^\s-]+)\s*-\s*(.+)$', line)
        if m:
            driver, desc = m.group(1), m.group(2).strip()
            if driver == 'demo':
                continue
            ch_m = re.search(r'with\s+(\d+)\s+channels?:\s*(.+)$', desc)
            channels = ch_m.group(2).strip().split() if ch_m else []
            devices.append({'driver': driver, 'desc': desc, 'channels': channels})
    return devices


def sigrok_capture(cli_path, driver, rate, samples, trigger=''):
    if not re.fullmatch(r'[A-Za-z0-9_.:=-]{1,96}', driver or ''):
        raise ValueError('invalid sigrok driver')
    rate = int(rate)
    samples = int(samples)
    if rate < 1 or rate > 100_000_000:
        raise ValueError('sample rate out of range')
    if samples < 1 or samples > 32_000_000:
        raise ValueError('sample count out of range (max 32M)')
    cmd = [cli_path, '-d', driver, '--config', 'samplerate=%d' % rate,
           '--samples', str(samples), '-O', 'binary']
    trig = (trigger or '').strip()
    if trig:
        if not re.fullmatch(r'[A-Za-z0-9_=,rfe01]{1,64}', trig):
            raise ValueError('invalid trigger specification')
        cmd += ['-t', trig]
    timeout = max(20.0, min(90.0, samples / max(1, rate) + 20.0))
    proc = subprocess.run(cmd, capture_output=True, timeout=timeout)
    if proc.returncode != 0:
        err = (proc.stderr or b'').decode('utf-8', 'replace').strip() or ('sigrok-cli exited %d' % proc.returncode)
        raise RuntimeError(err)
    return proc.stdout


def make_handler(hub, emu, port, workdir, allow_hosts=()):
    page = os.path.join(HERE, 'index.html')
    allowed_hosts = {'127.0.0.1:%d' % port, 'localhost:%d' % port, '[::1]:%d' % port}
    allowed_hosts.update('%s:%d' % (host, port) for host in allow_hosts)
    allowed_origins = {'http://' + h for h in allowed_hosts}

    class H(http.server.BaseHTTPRequestHandler):
        protocol_version = 'HTTP/1.1'
        server_version = 'esp8266emu-gui'

        def log_message(self, fmt, *args):
            pass

        def _check(self, post=False):
            if len(self.headers.get_all('Host', [])) != 1 or self.headers.get('Host', '') not in allowed_hosts:          # DNS rebinding guard
                self._send(403, b'forbidden host\n', 'text/plain')
                return False
            origin = self.headers.get('Origin')
            if len(self.headers.get_all('Origin', [])) > 1 or origin is not None and origin not in allowed_origins:
                self._send(403, b'forbidden origin\n', 'text/plain')
                return False
            return True

        def _send(self, code, body, ctype='application/json', headers=()):
            self.send_response(code)
            self.send_header('Content-Type', ctype)
            self.send_header('Content-Length', str(len(body)))
            self.send_header('Cache-Control', 'no-store')
            self.send_header('X-Content-Type-Options', 'nosniff')
            for key, value in headers:
                self.send_header(key, value)
            if code >= 400:
                self.close_connection = True  # unread rejected body must not become another request
                self.send_header('Connection', 'close')
            self.end_headers()
            self.wfile.write(body)

        def _json(self, code, obj):
            self._send(code, (json.dumps(obj) + '\n').encode())

        def do_GET(self):
            if not self._check():
                return
            u = urllib.parse.urlparse(self.path)
            path = u.path
            if path in ('/', '/index.html'):
                with open(page, 'rb') as f:
                    self._send(200, f.read(), 'text/html; charset=utf-8')
            elif path == '/flasher.html':
                with open(os.path.join(HERE, 'flasher.html'), 'rb') as f:
                    self._send(200, f.read(), 'text/html; charset=utf-8')
            elif path == '/analyzer.html':
                with open(os.path.join(HERE, 'analyzer.html'), 'rb') as f:
                    self._send(200, f.read(), 'text/html; charset=utf-8')
            elif path == '/vkz_api.js':
                with open(os.path.join(HERE, 'vkz_api.js'), 'rb') as f:
                    self._send(200, f.read(), 'application/javascript')
            elif path == '/api/rom':
                image = emu.image
                if not image:
                    self._json(404, {'error': 'no image loaded'})
                    return
                try:
                    with open(emu.paths(image['sha'])[0], 'rb') as f:
                        data = f.read()
                except FileNotFoundError:
                    self._json(404, {'error': 'image file missing'})
                    return
                self._send(200, data, 'application/octet-stream', [('Cross-Origin-Resource-Policy', 'same-origin')])
            elif path == '/events':
                self.send_response(200)
                self.send_header('Content-Type', 'text/event-stream')
                self.send_header('Cache-Control', 'no-store')
                self.send_header('Connection', 'keep-alive')
                self.end_headers()
                q = hub.add()
                try:
                    while True:
                        try:
                            ev = q.get(timeout=15)
                            data = 'data: ' + json.dumps(ev) + '\n\n'
                        except queue.Empty:
                            data = ': keep-alive\n\n'
                        self.wfile.write(data.encode())
                        self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError, OSError):
                    pass
                finally:
                    hub.remove(q)
                    self.close_connection = True
            elif path == '/api/state':
                self._json(200, {'image': hub.snap.get('image'), 'profiles': list(PROFILES), 'examples': list_examples()})
            elif path == '/api/esp32/status':
                self._json(200, {'esp32emu': os.path.exists(ESP32_EXE), 'max_ms': ESP32_MAX_MS})
            elif path == '/api/examples':
                self._json(200, {'examples': list_examples()})
            elif path == '/api/example_map':
                ex_id = urllib.parse.parse_qs(u.query).get('id', [''])[0]
                ex, ex_path = find_example(ex_id)
                if not ex:
                    self._json(404, {'error': 'unknown example'})
                    return
                _, map_bytes = extract_example_symbols(ex, ex_path, want_elf=False, want_map=True)
                if not map_bytes:
                    self._json(404, {'error': 'no .map available for this example'})
                    return
                self._send(200, map_bytes, 'text/plain; charset=utf-8')
            elif path == '/api/flash':
                self._download_flash(urllib.parse.parse_qs(u.query).get('sha', [''])[0])
            elif path == '/api/sigrok/status':
                cli = find_sigrok_cli()
                qs = urllib.parse.parse_qs(u.query)
                do_scan = qs.get('scan', ['0'])[0] == '1'
                devices, err = [], None
                if cli and do_scan:
                    try:
                        devices = sigrok_scan(cli)
                    except (OSError, subprocess.SubprocessError) as e:
                        err = str(e)
                self._json(200, {
                    'available': bool(cli),
                    'cli': cli,
                    'devices': devices,
                    'firmwares': list_fx2lafw_firmwares(),
                    'error': err,
                })
            elif path.startswith('/api/fx2lafw/'):
                fn = path[len('/api/fx2lafw/'):]
                p = find_fx2lafw_firmware(fn)
                if not p:
                    self._json(404, {'error': 'firmware not found locally'})
                    return
                with open(p, 'rb') as f:
                    data = f.read()
                self._send(200, data, 'application/octet-stream', [('Cross-Origin-Resource-Policy', 'same-origin')])
            else:
                self._send(404, b'not found\n', 'text/plain')

        def _download_flash(self, sha):
            """The image's saved flash as the emulator last wrote it (about every half second), or, before the
            firmware wrote any, the image padded with erased bytes: the emulated flash either way."""
            image = emu.image
            if not sha and image:
                sha = image['sha']
            if not sha:
                self._json(404, {'error': 'no image loaded'})
                return
            if not re.fullmatch(r'[0-9a-f]{64}', sha):
                self._json(400, {'error': 'invalid sha'})
                return
            binp, flashp, metap = emu.paths(sha)
            try:
                with open(flashp, 'rb') as f:
                    data = f.read()
            except FileNotFoundError:
                try:
                    with open(binp, 'rb') as f:
                        data = f.read()
                except FileNotFoundError:
                    self._json(404, {'error': 'no image with that sha'})
                    return
                data += b'\xff' * max(0, flash_size_from_header(data[3]) - len(data))
            name = image['name'] if image and image['sha'] == sha else ''
            if not name:
                try:
                    with open(metap, encoding='utf-8') as f:
                        name = str(json.load(f).get('name', ''))
                except (OSError, ValueError, AttributeError):
                    pass
            self._send(200, data, 'application/octet-stream',
                       [('Content-Disposition', 'attachment; filename="%s"' % download_name(name)),
                        ('Cross-Origin-Resource-Policy', 'same-origin')])

        def _body(self):
            lengths = self.headers.get_all('Content-Length', [])
            if self.headers.get('Transfer-Encoding') is not None:
                raise BodyError(400, 'Transfer-Encoding is not supported')
            if len(lengths) != 1 or not re.fullmatch(r'[0-9]+', lengths[0]):
                raise BodyError(400, 'one nonnegative Content-Length is required')
            try:
                n = int(lengths[0])
            except ValueError:
                raise BodyError(400, 'invalid Content-Length')
            if n > MAX_UPLOAD:
                raise BodyError(413, 'upload larger than %d bytes' % MAX_UPLOAD)
            body = self.rfile.read(n)
            if len(body) != n:
                raise BodyError(400, 'incomplete request body')
            return body

        def do_POST(self):
            if not self._check(post=True):
                return
            u = urllib.parse.urlparse(self.path)
            qs = urllib.parse.parse_qs(u.query)
            try:
                body = self._body()
            except BodyError as e:
                self._json(e.status, {'error': str(e)})
                return
            if u.path == '/api/elf':
                if body[:4] != b'\x7fELF':
                    self._json(400, {'error': 'not an ELF file'})
                    return
                sha = hashlib.sha256(body).hexdigest()
                d = os.path.join(workdir, 'images')
                os.makedirs(d, exist_ok=True)
                atomic_write(os.path.join(d, sha + '.elf'), body)
                self._json(200, {'elf': sha})
            elif u.path == '/api/flash':
                # A saved flash waits here until /api/image?flash=<sha> boots it with its BIN.
                why = check_saved_flash(body)
                if why:
                    self._json(400, {'error': why})
                    return
                sha = hashlib.sha256(body).hexdigest()
                d = os.path.join(workdir, 'images')
                os.makedirs(d, exist_ok=True)
                staged = os.path.join(d, sha + '.flash-upload')
                for old in glob.glob(os.path.join(d, '*.flash-upload')):   # one waits at a time
                    if old != staged:
                        try:
                            os.remove(old)
                        except OSError:
                            pass
                atomic_write(staged, body)
                self._json(200, {'flash': sha})
            elif u.path == '/api/image':
                if len(body) < 16 or body[0] != 0xE9:
                    self._json(400, {'error': 'not an ESP8266 flash image (first byte must be 0xE9): drop the '
                                              'firmware.bin that goes to flash address 0x0'})
                    return
                fsize = flash_size_from_header(body[3])
                flash, warning = None, None
                if 'flash' in qs:
                    flash_sha = qs['flash'][0]
                    if re.fullmatch(r'[0-9a-f]{64}', flash_sha):
                        staged = os.path.join(workdir, 'images', flash_sha + '.flash-upload')
                        try:
                            with open(staged, 'rb') as f:
                                flash = f.read()
                            os.remove(staged)
                        except FileNotFoundError:
                            pass
                    if flash is None:
                        self._json(400, {'error': 'the saved flash was not uploaded, or another one replaced it: '
                                                  'drop the files again'})
                        return
                    if len(flash) != fsize:
                        self._json(400, {'error': 'the saved flash is %s, but this image is built for %s of flash: '
                                                  'drop the flash saved with this firmware'
                                                  % (size_text(len(flash)), size_text(fsize))})
                        return
                    if flash[:2] != body[:2] or flash[3:len(body)] != body[3:]:    # byte 2, the flash mode, may differ
                        warning = ('The saved flash does not start with this .bin: it comes from another build or an '
                                   'OTA update, or esptool rewrote its header. The chip boots what the flash holds. '
                                   'On the virtual network it halts unless that exact build was loaded with its .elf '
                                   'before.')
                name = os.path.basename(qs.get('name', ['firmware.bin'])[0])[:80]
                sha = hashlib.sha256(body).hexdigest()
                binp, flashp, metap = emu.paths(sha)
                atomic_write(binp, body)
                prof = qs.get('profile', [''])[0]
                if prof not in PROFILES:
                    prof = DEFAULT_PROFILE
                elf_sha = qs.get('elf', [''])[0]
                elf = os.path.join(workdir, 'images', elf_sha + '.elf') if re.fullmatch(r'[0-9a-f]{64}', elf_sha or '') else None
                if elf and not os.path.exists(elf):
                    elf = None
                image = {'sha': sha, 'name': name, 'size': len(body), 'flash_size': fsize, 'profile': prof, 'elf': elf}
                atomic_write(metap, json.dumps(image).encode('utf-8'))
                emu.start(image, fresh=qs.get('fresh', ['0'])[0] == '1', flash=flash)
                reply = {'ok': True, 'sha': sha, 'profile': prof}
                if warning:
                    reply['warning'] = warning
                self._json(200, reply)
            elif u.path == '/api/example':
                try:
                    req = json.loads(body or b'{}')
                except ValueError:
                    self._json(400, {'error': 'bad json'})
                    return
                ex, ex_path = find_example(str(req.get('id', '')))
                if not ex:
                    self._json(404, {'error': 'unknown example firmware'})
                    return
                with open(ex_path, 'rb') as f:
                    fw = f.read()
                if len(fw) < 16 or fw[0] != 0xE9:
                    self._json(500, {'error': 'invalid example binary'})
                    return
                fsize = flash_size_from_header(fw[3])
                sha = hashlib.sha256(fw).hexdigest()
                binp, _, metap = emu.paths(sha)
                atomic_write(binp, fw)
                elf_bytes, map_bytes = extract_example_symbols(ex, ex_path, want_elf=True, want_map=True)
                elf_path = None
                if elf_bytes:
                    elf_sha = hashlib.sha256(elf_bytes).hexdigest()
                    d = os.path.join(workdir, 'images')
                    os.makedirs(d, exist_ok=True)
                    elf_path = os.path.join(d, elf_sha + '.elf')
                    atomic_write(elf_path, elf_bytes)
                image = {'sha': sha, 'name': os.path.basename(ex_path), 'size': len(fw),
                         'flash_size': fsize, 'profile': DEFAULT_PROFILE, 'elf': elf_path}
                atomic_write(metap, json.dumps(image).encode('utf-8'))
                emu.start(image, fresh=bool(req.get('fresh', False)), flash=None)
                if map_bytes:
                    d = os.path.join(workdir, 'images')
                    os.makedirs(d, exist_ok=True)
                    mp = os.path.join(d, 'symbols.map')
                    atomic_write(mp, map_bytes)
                    emu.send('symmap ' + mp)
                self._json(200, {
                    'ok': True, 'id': ex['id'], 'sha': sha, 'name': ex['name'],
                    'preset': ex.get('preset'), 'has_elf': bool(elf_path), 'has_map': bool(map_bytes),
                })
            elif u.path == '/api/cmd':
                try:
                    c = json.loads(body or b'{}')
                except ValueError:
                    self._json(400, {'error': 'bad json'})
                    return
                try:
                    ok = run_cmd(c)
                except BodyError as e:
                    self._json(e.status, {'error': str(e)})
                    return
                except (AttributeError, KeyError, TypeError, ValueError, OverflowError):
                    self._json(400, {'error': 'invalid command fields'})
                    return
                self._json(200, {'ok': ok})
            elif u.path == '/api/sigrok/capture':
                cli = find_sigrok_cli()
                if not cli:
                    self._json(503, {'error': 'sigrok-cli is not installed on this machine'})
                    return
                try:
                    req = json.loads(body or b'{}')
                except ValueError:
                    self._json(400, {'error': 'bad json'})
                    return
                driver = str(req.get('driver', 'fx2lafw'))
                rate = int(req.get('rate', 1000000))
                samples = int(req.get('samples', 1000000))
                trigger = str(req.get('trigger', ''))
                try:
                    raw = sigrok_capture(cli, driver, rate, samples, trigger)
                except ValueError as e:
                    self._json(400, {'error': str(e)})
                    return
                except (OSError, RuntimeError, subprocess.SubprocessError) as e:
                    self._json(500, {'error': str(e)})
                    return
                self._send(200, raw, 'application/octet-stream',
                           [('X-Sample-Rate', str(rate)),
                            ('Cross-Origin-Resource-Policy', 'same-origin')])
            elif u.path == '/api/esp32/profile':
                # Cycle profile of a classic ESP32 image (esp32emu): body = image (flash image, app image or ELF).
                # ?elf=<sha> uses an ELF uploaded with /api/elf for the symbols.
                if len(body) < 16:
                    self._json(400, {'error': 'empty or too small ESP32 image'})
                    return
                try:
                    ms = float(qs.get('ms', ['1000'])[0])
                    flash_mhz = int(qs.get('flash_mhz', ['0'])[0])
                except ValueError:
                    self._json(400, {'error': 'invalid ms or flash_mhz'})
                    return
                if not 0 < ms <= ESP32_MAX_MS or flash_mhz not in (0, 20, 26, 40, 80):
                    self._json(400, {'error': 'ms must be 1..%d, flash_mhz 0, 20, 26, 40 or 80' % ESP32_MAX_MS})
                    return
                elf = None
                sha = qs.get('elf', [''])[0]
                if sha:
                    if not re.fullmatch(r'[0-9a-f]{64}', sha):
                        self._json(400, {'error': 'invalid elf id'})
                        return
                    try:
                        with open(os.path.join(workdir, 'images', sha + '.elf'), 'rb') as f:
                            elf = f.read()
                    except OSError:
                        self._json(404, {'error': 'unknown elf id; upload it with /api/elf first'})
                        return
                frm = qs.get('from', [''])[0]
                if frm and not re.fullmatch(r'[A-Za-z0-9_.$]{1,80}', frm):
                    self._json(400, {'error': 'invalid symbol'})
                    return
                try:
                    res = run_esp32_profile(body, elf, ms, qs.get('cpenable', ['0'])[0] == '1', frm, flash_mhz)
                except BodyError as e:
                    self._json(e.status, {'error': str(e)})
                    return
                self._json(200, res)
            elif u.path == '/api/map':
                if not body:
                    self._json(400, {'error': 'empty .map file'})
                    return
                d = os.path.join(workdir, 'images')
                os.makedirs(d, exist_ok=True)
                mp = os.path.join(d, 'symbols.map')
                atomic_write(mp, body)
                ok = emu.send('symmap ' + mp)
                self._json(200, {'ok': ok, 'bytes': len(body)})
            else:
                self._json(404, {'error': 'not found'})

    def run_cmd(c):
        cmd = c.get('cmd')
        if cmd == 'pin':
            pin, lv = int(c['pin']), int(c['level'])
            if 0 <= pin <= 16 and lv in (-1, 0, 1):
                return emu.send('in %d %d' % (pin, lv))
        elif cmd in ('reset', 'power'):
            return emu.send(cmd)
        elif cmd == 'powercut':
            mode = c.get('mode')
            if mode in ('off', 'status'):
                return emu.send('powercut ' + mode)
            if mode == 'arm':
                count, limit = c.get('operations'), c.get('bytes')
                if (type(count) is not int or not 1 <= count <= 0xFFFFFFFF or
                    (limit != 'after' and (type(limit) is not int or not 0 <= limit <= 0xFFFFFFFF))):
                    raise BodyError(400, 'Invalid power-cut operation count or byte limit')
                return emu.send('powercut %d %s' % (count, limit))
            raise BodyError(400, 'Invalid power-cut mode')
        elif cmd == 'speed':
            with emu.lock:
                speed = max(0.0, min(float(c['value']), 4.0))
                if emu.net_live and not speed > 0:
                    raise BodyError(409, NET_SPEED_ERROR)
                emu.speed = speed
                return emu.send('speed %g' % emu.speed)
        elif cmd == 'rx':
            data = str(c.get('text', ''))[:512].encode('latin-1', 'replace')
            return emu.send('rx 0 %s' % data.hex()) if data else False
        elif cmd == 'profile':
            with emu.lock:
                name = c.get('name')
                if not emu.image or name not in PROFILES:
                    return False
                emu.image = dict(emu.image, profile=name)
                hub.send({'t': 'profile', **PROFILES[name]}, key='profile')
                return True
        elif cmd == 'st7735':
            ctrl_map = {'st7735': 0, 'st7789': 1, 'ili9341': 2, 'ili9488': 3, 'gc9a01': 4, 'st7796': 5}
            ctrl = ctrl_map.get(str(c.get('controller', 'st7735')).lower(), 0)
            bl = c.get('bl', -1)
            gram = str(c.get('gramInit', 'auto'))
            grand = (1 if c.get('winFixed') else 0) if gram == 'auto' else (1 if gram == 'random' else 0)
            return emu.send('st7735 %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d' % (
                1 if c.get('enabled') else 0, int(c.get('bus', 0)),
                int(c.get('dc', 5)), int(c.get('cs', 4)),
                int(c.get('mosi', 13)), int(c.get('sck', 14)),
                int(c.get('w', 160)), int(c.get('h', 128)), int(c.get('rot', 0)) & 3,
                ctrl, int(c.get('xOff', 0)), int(c.get('yOff', 0)),
                1 if c.get('bgr', True) else 0, 1 if c.get('inv', False) else 0,
                1 if c.get('winFixed') else 0, int(c.get('flip', 0)) & 3,
                -1 if bl is None else int(bl), 1 if c.get('blLow') else 0,
                int(c.get('gramW', 0)), int(c.get('gramH', 0)),
                grand, int(c.get('gramSeed', 0x7F7135))))
        elif cmd == 'ssd1306':
            sctrl_map = {'ssd1306': 0, 'sh1106': 1, 'ssd1309': 2}
            sctrl = sctrl_map.get(str(c.get('controller', 'ssd1306')).lower(), 0)
            return emu.send('ssd1306 %d %d %d %d %x %d %d %d %d %d %d %d %d %d' % (
                1 if c.get('enabled') else 0, int(c.get('bus', 0)),
                int(c.get('sda', 2)), int(c.get('scl', 12)), int(c.get('addr', 0x3c)) & 0x7f,
                int(c.get('mosi', 13)), int(c.get('sck', 14)),
                int(c.get('dc', 5)), int(c.get('cs', 15)),
                int(c.get('w', 128)), int(c.get('h', 64)),
                int(c.get('color', 0)), int(c.get('rot', 0)) & 3, sctrl))
        elif cmd == 'prof':
            sub = str(c.get('sub', '')).strip()
            if sub == 'reset':
                arg = str(c.get('arg', 'all')).strip() or 'all'
                return emu.send(f'prof reset {arg}')
            if sub in ('cpu', 'icache', 'lines'):
                arg = ('1' if c.get('on') else '0') if c.get('arg') is None else str(c.get('arg')).strip()
                return emu.send(f'prof {sub} {arg}'.strip())
        elif cmd == 'dbg':
            sub = str(c.get('sub', '')).strip()
            if sub == 'pause':
                return emu.send('dbg pause %d' % (1 if c.get('on') else 0))
            if sub == 'step':
                n = max(1, min(100000, int(c.get('count', 1))))
                return emu.send('dbg step %d' % n)
            if sub == 'bp':
                act = str(c.get('act', '')).strip()
                if act == 'clear':
                    return emu.send('dbg bp clear')
                if act in ('add', 'del', 'toggle'):
                    addr = int(c.get('addr', 0)) & 0xFFFFFFFF
                    return emu.send('dbg bp %s %x' % (act, addr))
            if sub == 'dis':
                addr = int(c.get('addr', 0)) & 0xFFFFFFFF
                return emu.send('dbg dis %x' % addr)
            if sub == 'follow':
                return emu.send('dbg follow %d' % (1 if c.get('on') else 0))
            if sub == 'mem':
                addr = int(c.get('addr', 0)) & 0xFFFFFFFF
                return emu.send('dbg mem %x' % addr)
            if sub == 'poke':
                addr = int(c.get('addr', 0)) & 0xFFFFFFFF
                val = int(c.get('val', 0)) & 0xFF
                return emu.send('dbg poke %x %02x' % (addr, val))
            if sub == 'stack':
                off = max(-65536, min(65536, int(c.get('off', 0))))
                return emu.send('dbg stack %d' % off)
            if sub == 'snap':
                return emu.send('dbg snap')
        elif cmd == 'sym':
            sub = str(c.get('sub', '')).strip()
            if sub == 'clear':
                return emu.send('symclear')
            if sub == 'done':
                return emu.send('symdone')
            if sub == 'batch':
                items = c.get('items') or []
                parts = []
                for it in items[:128]:
                    addr = int(it[0]) & 0xFFFFFFFF
                    nm = re.sub(r'[\r\n;]+', '_', str(it[1]))[:47].strip()
                    if nm:
                        parts.append('%x %s' % (addr, nm))
                if parts:
                    return emu.send('symbatch ' + ';'.join(parts))
                return True
        elif cmd == 'watch':
            sub = str(c.get('sub', '')).strip()
            if sub in ('pins', 'serial', 'buzz', 'net', 'dbg', 'all'):
                return emu.send(f'watch {sub} {1 if c.get("on") else 0}')
        elif cmd == 'hc595':
            bus = 'hspi' if str(c.get('bus', 'spi')).lower() == 'hspi' else 'spi'
            return emu.send('hc595 %d %s %d %d %d %d %d' % (
                1 if c.get('enabled') else 0, bus,
                int(c.get('data', 13)), int(c.get('clk', 14)),
                int(c.get('latch', 15)), int(c.get('oe', -1)),
                max(1, min(4, int(c.get('count', 1))))))
        elif cmd == 'pcf8574':
            return emu.send('pcf8574 %d %d %d 0x%02x' % (
                1 if c.get('enabled') else 0,
                int(c.get('sda', 4)), int(c.get('scl', 5)),
                int(c.get('addr', 0x20)) & 0x7f))
        elif cmd == 'pcf_in':
            pin = int(c.get('pin', -1))
            if 0 <= pin <= 7:
                lv = c.get('level', -1)
                lvs = 'z' if (lv is None or lv == 'z' or (isinstance(lv, int) and lv < 0)) else ('1' if lv else '0')
                return emu.send(f'pcf_in {pin} {lvs}')
        elif cmd == 'extgpio_snap':
            return emu.send('extgpio_snap')
        elif cmd == 'buzzer':
            idx = int(c.get('idx', 0))
            if 0 <= idx < 4:
                return emu.send('buzzer %d %d %d %d %d %d' % (
                    idx, 1 if c.get('enabled') else 0, int(c.get('type', 0)),
                    max(0, min(16, int(c.get('pin', 15)))),
                    1 if c.get('active_high', True) else 0,
                    max(100, min(18000, int(c.get('freq', 2300))))))
        elif cmd == 'la_en':
            return emu.send('la_en %d' % (1 if c.get('enabled') else 0))
        elif cmd == 'la_div':
            return emu.send('la_div %d' % max(1, min(8192, int(c.get('div', 1)))))
        elif cmd == 'la_trig':
            return emu.send('la_trig %d %d' % (int(c.get('mode', 0)) & 3, max(0, min(16, int(c.get('pin', 14))))))
        elif cmd == 'la_arm':
            return emu.send('la_arm')
        elif cmd == 'la_clr':
            return emu.send('la_clr')
        elif cmd == 'la_cap':
            return emu.send('la_cap %d %d' % (max(0, int(c.get('edges', 0))), max(0, int(c.get('dur_us', 0)))))
        elif cmd in ('la_snap', 'disp_snap', 'buzz_snap'):
            return emu.send(cmd)
        elif cmd in ('erase', 'restart'):
            with emu.lock:
                if not emu.image:
                    return False
                img = dict(emu.image)
                emu.start(img, fresh=cmd == 'erase')
                return True
        return False

    return H


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, server_address, RequestHandlerClass):
        self.address_family = socket.AF_INET6 if ':' in server_address[0] else socket.AF_INET
        super().__init__(server_address, RequestHandlerClass)


def gui_host(text):
    """Validate a hostname/IP allowed by the GUI Host and Origin checks."""
    if text.startswith('[') and text.endswith(']'):
        try:
            ipaddress.IPv6Address(text[1:-1])
        except ValueError:
            raise argparse.ArgumentTypeError('expected a hostname, IPv4 address, or bracketed IPv6 address')
        return text.lower()
    if ':' in text:
        raise argparse.ArgumentTypeError('IPv6 addresses must be bracketed')
    try:
        ipaddress.IPv4Address(text)
    except ValueError:
        labels = text.rstrip('.').split('.')
        if not (0 < len(text.rstrip('.')) <= 253 and
                all(re.fullmatch(r'[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?', label)
                    for label in labels)):
            raise argparse.ArgumentTypeError('expected a hostname, IPv4 address, or bracketed IPv6 address')
    return text.lower()


def check_net_options(ap, a):
    """Refuse at launch what the network runner would refuse each time it starts."""
    if a.net_profile:
        if not (math.isfinite(a.speed) and a.speed > 0):
            ap.error('--net-profile needs a positive --speed (1 = real time): the network runner refuses 0')
        a.net_profile = os.path.abspath(a.net_profile)
        try:
            net_profile_digests(a.net_profile)
        except (OSError, ValueError) as error:
            ap.error('--net-profile %s: %s' % (a.net_profile, error))
    hosts = [h for h, _ in a.net_forward]
    if len(a.net_forward) > NET_MAX or len(a.net_host) > NET_MAX:
        ap.error('at most %d --net-forward and %d --net-host options' % (NET_MAX, NET_MAX))
    if len(set(hosts)) != len(hosts) or a.port in hosts:
        ap.error('each --net-forward needs its own host port, other than the GUI port %d' % a.port)
    names = [h.split('=')[0].rstrip('.').lower() for h in a.net_host]
    if len(set(names)) != len(names):
        ap.error('duplicate --net-host name')
    if a.net_capture:
        a.net_capture = os.path.abspath(a.net_capture)
        if not os.path.isdir(os.path.dirname(a.net_capture)):
            ap.error('--net-capture: no such directory %s' % os.path.dirname(a.net_capture))


def build_net_runner(required=True):
    """make build/esp8266emu-net (a no-op when current). Without libslirp: exit with what to install, or None
    when the network is optional."""
    exe = os.path.join(CHIP, 'build', 'esp8266emu-net.exe' if os.name == 'nt' else 'esp8266emu-net')
    try:
        code = subprocess.run(['make', '-s', '-C', CHIP, 'network'],
                              stderr=None if required else subprocess.DEVNULL).returncode
    except OSError as error:
        if not required:
            return None
        sys.exit('cannot run make to build %s: %s' % (exe, error))
    if code or not os.path.exists(exe):
        if not required:
            return None
        sys.exit('--net-profile needs the network runner %s, and building it needs libslirp.\n'
                 'Install it, then start again:  sudo apt install -y libslirp-dev libglib2.0-dev pkg-config' % exe)
    return exe


def main():
    global DEFAULT_PROFILE
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--port', type=int, default=8266)
    ap.add_argument('--listen', default='127.0.0.1', help='interface address to bind (default: loopback only)')
    ap.add_argument('--allow-host', type=gui_host, action='append', default=[],
                    metavar='HOST', help='allow this hostname/IP in browser Host and Origin headers (repeatable)')
    ap.add_argument('--bin', help='boot this image at start')
    ap.add_argument('--elf', help='its ELF (setup()/loop() counting)')
    ap.add_argument('--profile-file', help='optional JSON GPIO labels and display panel')
    ap.add_argument('--speed', type=float, default=1.0,
                    help='1 = real time (default), 0 = as fast as possible (offline only)')
    ap.add_argument('--lax-non32', action='store_true',
                    help='allow 8/16-bit access to IRAM/flash (default: fault with EXCCAUSE 3 like real silicon)')
    ap.add_argument('--lax-flash-80', action='store_true',
                    help='80 MHz flash reads right even without IO_MUX_CONF bit 8 (default: wrong words, as measured on a real board)')
    ap.add_argument('--workdir', default=os.path.join(os.path.expanduser('~'), '.cache', 'esp8266-emulator'))
    net = ap.add_argument_group('experimental virtual network (Arduino core 3.1.2/lwIP2, needs libslirp)')
    net.add_argument('--offline', action='store_true', help='never use the virtual network')
    net.add_argument('--internet', action='store_true',
                     help='let networked images reach the internet (default: local only, every name leads to this host)')
    net.add_argument('--net-profile', metavar='FILE',
                     help='run only the images this profile binds (scripts/network_profile.py) on the network')
    net.add_argument('--net-forward', metavar='HOST:GUEST', type=net_forward, action='append', default=[],
                     help='forward 127.0.0.1:HOST to guest port GUEST (repeatable)')
    net.add_argument('--net-host', metavar='NAME=IP', type=net_host, action='append', default=[],
                     help='answer the guest\'s DNS query for NAME with IP, e.g. 10.0.2.2 for this host (repeatable)')
    net.add_argument('--net-capture', metavar='FILE', help='write guest Ethernet frames to a PCAP file')
    a = ap.parse_args()
    if a.offline:
        if a.net_profile or a.internet or a.net_forward or a.net_host or a.net_capture:
            ap.error('--offline cannot be combined with --internet or the --net- options')
    else:
        check_net_options(ap, a)
    if a.profile_file:
        try:
            profile = load_profile(a.profile_file)
        except (OSError, ValueError) as error:
            ap.error(str(error))
        if profile['name'] == 'generic':
            ap.error('custom profile name must differ from generic')
        PROFILES[profile['name']] = profile
        DEFAULT_PROFILE = profile['name']

    exe_candidates = (
        [os.path.join(CHIP, 'build', 'esp8266emu.exe'), os.path.join(CHIP, 'build', 'esp8266emu')]
        if os.name == 'nt' else
        [os.path.join(CHIP, 'build', 'esp8266emu'), os.path.join(CHIP, 'build', 'esp8266emu.exe')]
    )
    exe = next((p for p in exe_candidates if os.path.exists(p)), exe_candidates[0])
    if not os.path.exists(exe):
        hint = 'build-win.bat' if os.name == 'nt' else 'make -C %s' % CHIP
        sys.exit('build the emulator first: %s' % hint)
    netcfg, offline = None, OFFLINE
    if a.net_profile:
        netcfg = {'exe': build_net_runner(), 'profile': a.net_profile, 'forwards': a.net_forward,
                  'hosts': a.net_host, 'capture': a.net_capture, 'local': not a.internet}
    elif not a.offline:
        net_exe = build_net_runner(required=False)
        if net_exe:
            netcfg = {'exe': net_exe, 'profile': None, 'forwards': a.net_forward, 'hosts': a.net_host,
                      'capture': a.net_capture, 'local': not a.internet, 'gui_port': a.port}
        else:
            offline = NO_RUNNER
    os.makedirs(a.workdir, exist_ok=True)
    hub = Hub()
    emu = Emulator(hub, a.workdir, exe, a.speed, netcfg, offline, a.lax_non32, a.lax_flash_80)
    httpd = Server((a.listen, a.port), make_handler(hub, emu, a.port, a.workdir, a.allow_host))

    def bye(*_):
        emu.stop()
        os._exit(0)
    signal.signal(signal.SIGINT, bye)
    signal.signal(signal.SIGTERM, bye)

    if a.bin:
        body = open(a.bin, 'rb').read()
        sha = hashlib.sha256(body).hexdigest()
        binp, _, _ = emu.paths(sha)
        atomic_write(binp, body)
        elf = None
        if a.elf:
            elf_body = open(a.elf, 'rb').read()
            elf = os.path.join(a.workdir, 'images', hashlib.sha256(elf_body).hexdigest() + '.elf')
            atomic_write(elf, elf_body)
        fsize = flash_size_from_header(body[3])
        emu.start({'sha': sha, 'name': os.path.basename(a.bin), 'size': len(body), 'flash_size': fsize,
                   'profile': DEFAULT_PROFILE, 'elf': elf})
    display_host = '[%s]' % a.listen if ':' in a.listen else a.listen
    print('ESP8266 emulator GUI: http://%s:%d/  (Ctrl+C to stop)' % (display_host, a.port), flush=True)
    if a.listen not in ('127.0.0.1', '::1', 'localhost'):
        print('WARNING: non-loopback access exposes the emulator GUI; use only on trusted networks.', flush=True)
    if netcfg and netcfg['profile']:
        print('virtual network: images bound by %s run on %s%s' % (
            netcfg['profile'], netcfg['exe'], ''.join('; http://127.0.0.1:%d/ -> guest port %d' % f for f in netcfg['forwards'])),
            flush=True)
    elif netcfg:
        print('virtual network: on for a .bin dropped with its .elf (Arduino core %s/lwIP2); %s' % (
            CORE_VERSION, 'internet allowed' if a.internet else 'local only: every name leads to this PC'), flush=True)
    elif not a.offline:
        print('virtual network: off, libslirp is missing. To turn it on: '
              'sudo apt install -y libslirp-dev libglib2.0-dev pkg-config', flush=True)
    httpd.serve_forever()


if __name__ == '__main__':
    main()
