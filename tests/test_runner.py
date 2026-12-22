"""Runner host I/O: stdin commands after a reset or power cycle must not be lost."""
import functools
import json
from pathlib import Path
import queue
import struct
import subprocess
import tempfile
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / 'build/esp8266emu'


def idle_image():
    """A boot image whose only code is J to itself at 0x40100000."""
    segments = [(0x40100000, bytes.fromhex('06ffff00'))]
    body = struct.pack('<BBBBI', 0xe9, len(segments), 0, 0x20, 0x40100000)
    checksum = 0xef
    for address, data in segments:
        body += struct.pack('<II', address, len(data)) + data
        checksum = functools.reduce(lambda a, b: a ^ b, data, checksum)
    return body + bytes((-len(body) - 1) % 16) + bytes([checksum])


class RunnerStdinTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='esp8266-stdin-')
        image = Path(self.tmp.name) / 'idle.bin'
        image.write_bytes(idle_image())
        self.proc = subprocess.Popen([str(EXE), '--flash', str(image), '--speed', '1'],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
        self.lines = queue.Queue()
        self.events = []
        threading.Thread(target=self.read_events, daemon=True).start()

    def tearDown(self):
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait()
        self.proc.stdin.close()
        self.proc.stdout.close()
        self.tmp.cleanup()

    def read_events(self):
        for line in self.proc.stdout:
            self.lines.put(json.loads(line))
        self.lines.put(None)

    def send(self, data):
        self.proc.stdin.write(data)          # one write: a single read() in the runner sees all of it

    def wait_for(self, what, match, timeout=10):
        deadline = time.monotonic() + timeout
        while True:
            try:
                event = self.lines.get(timeout=max(0, deadline - time.monotonic()))
            except queue.Empty:
                self.fail(f'no {what} within {timeout} s; boots: {self.boots()}')
            if event is None:
                self.fail(f'runner exited before {what}; boots: {self.boots()}')
            self.events.append(event)
            if match(event):
                return event

    def wait_boot(self, boot):
        return self.wait_for(f'boot {boot}', lambda e: e['t'] == 'stage' and e['s'] == 'rom' and e['boot'] == boot)

    def wait_low_edge(self, pin):
        return self.wait_for(f'GPIO{pin} edge to 0', lambda e: e['t'] == 'edges' and
                             any(edge[1] == pin and edge[2] == 0 for edge in e['e']))

    def boots(self):
        return [(e['boot'], e['reason']) for e in self.events if e['t'] == 'stage' and e['s'] == 'rom']

    def quit(self):
        self.send(b'quit\n')
        self.assertEqual(self.proc.wait(timeout=10), 0)

    def test_commands_after_reset_and_power_cycle_take_effect(self):
        self.wait_boot(1)
        self.send(b'reset\n')
        self.wait_boot(2)
        self.send(b'power\n')
        self.wait_boot(3)
        self.send(b'in 5 0\n')
        self.wait_low_edge(5)
        self.send(b'in 4 0\n')
        self.wait_low_edge(4)
        self.assertEqual(self.boots(), [(1, 1), (2, 2), (3, 1)])
        self.quit()

    def test_command_read_together_with_reset_runs_after_reboot(self):
        self.wait_boot(1)
        self.send(b'reset\nin 4 0\n')
        self.wait_boot(2)
        self.wait_low_edge(4)                # no further input: the buffered line must not wait for more
        self.assertEqual(self.boots(), [(1, 1), (2, 2)])
        self.quit()

    def test_powercut_arm_cancel_and_reboot(self):
        self.wait_boot(1)
        source = Path(self.tmp.name) / 'test.bin'
        source.write_bytes(b'\0'*8)
        self.send(b'powercut 1 1\n')
        self.wait_for('arm', lambda e: e['t'] == 'powercut' and e['state'] == 'armed')
        self.send(b'powercut off\n')
        self.wait_for('cancel', lambda e: e['t'] == 'powercut' and e['state'] == 'off')
        self.send(f'flashw 6000 {source}\n'.encode())
        self.wait_for('write', lambda e: e['t'] == 'log' and 'flashw: 8 bytes' in e['m'])
        self.send(f'powercut 2 3\nflashw 7000 {source}\n'.encode())
        cut = self.wait_for('cut', lambda e: e['t'] == 'powercut' and e['state'] == 'cut')
        self.assertEqual((cut['operation'], cut['address'], cut['done']), ('program', 0x7000, 3))
        self.wait_boot(2)
        self.assertEqual(self.boots(), [(1, 1), (2, 1)])
        self.quit()


class PowerCutTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='esp8266-powercut-')
        self.work = Path(self.tmp.name)
        self.image = self.work / 'fixture.bin'
        raw = bytes.fromhex(' '.join(line for line in
                            (ROOT / 'tests/powercut_fixture.hex').read_text().splitlines()
                            if not line.startswith('#')))
        image = bytearray(b'\xff' * 0x8000)
        image[:len(raw)] = raw
        image[0x7000:0x8000] = bytes(0x1000)
        self.image.write_bytes(image)

    def tearDown(self):
        self.tmp.cleanup()

    def run_cut(self, cut, stop=True, source=None, latency=None):
        out = self.work / 'cut.flash'
        out.unlink(missing_ok=True)
        args = [str(EXE), '--flash', str(source or self.image),
                '--flash-out', str(out), '--speed', '0', '--max-seconds', '0.1' if latency else '0.02', '--no-stdin']
        if latency:
            args += ['--flash-latency', latency]
        if cut is not None:
            args += ['--power-cut', cut]
            if stop:
                args += ['--power-cut-stop']
        proc = subprocess.run(args, capture_output=True, check=True, timeout=10)
        events = [json.loads(line) for line in proc.stdout.splitlines()]
        cuts = [event for event in events if event['t'] == 'powercut' and event['state'] == 'cut']
        boots = [e['reason'] for e in events if e['t'] == 'stage' and e['s'] == 'rom']
        self.assertFalse(any(e['t'] == 'halt' for e in events))
        return cuts, boots, out.read_bytes() if out.exists() else None

    def test_rom_program_prefix_and_stop(self):
        for count in (0, 1, 2, 3, 4, 900, 'after'):
            with self.subTest(prefix=count):
                applied = 4 if count == 'after' else min(count, 4)
                cuts, boots, image = self.run_cut(f'1:{count}')
                self.assertEqual(boots, [1])
                self.assertEqual(len(cuts), 1)
                self.assertEqual((cuts[0]['operation'], cuts[0]['address'], cuts[0]['size'], cuts[0]['done']),
                                 ('program', 0x6000, 4, applied))
                self.assertEqual(image[0x6000:0x6005], bytes.fromhex('11223344')[:applied] + b'\xff' * (5-applied))
                self.assertEqual(image[0x7000:0x8000], bytes(0x1000)) # later erase never ran
                self.assertEqual(image[0x8000:0x8004], b'\xff' * 4)

    def test_rom_erase_prefix_and_cold_recovery(self):
        cuts, boots, image = self.run_cut('2:123')
        self.assertEqual(boots, [1])
        self.assertEqual(len(cuts), 1)
        self.assertEqual((cuts[0]['operation'], cuts[0]['address'], cuts[0]['size'], cuts[0]['done']),
                         ('erase', 0x7000, 4096, 123))
        self.assertEqual(image[0x6000:0x6004], bytes.fromhex('11223344'))
        self.assertEqual(image[0x7000:0x8000], b'\xff' * 123 + bytes(4096-123))
        self.assertEqual(image[0x8000:0x8004], b'\xff' * 4)
        recovered = self.work / 'recovery.bin'; recovered.write_bytes(image)
        cuts, boots, changed = self.run_cut(None, source=recovered)
        self.assertEqual((cuts, boots, changed), ([], [1], None)) # no further flash write

    def test_measured_profile_preserves_power_cut_prefix(self):
        for latency in ('hwtest18-28', 'hwtest18-59'):
            with self.subTest(latency=latency):
                cuts, boots, image = self.run_cut('2:123', latency=latency)
                self.assertEqual(boots, [1])
                self.assertEqual(len(cuts), 1)
                self.assertEqual((cuts[0]['operation'], cuts[0]['address'], cuts[0]['done']),
                                 ('erase', 0x7000, 123))
                self.assertEqual(image[0x7000:0x8000], b'\xff' * 123 + bytes(4096-123))

    def test_automatic_power_cycle_is_one_shot(self):
        cuts, boots, image = self.run_cut('1:2', stop=False)
        self.assertEqual(boots, [1, 1])
        self.assertEqual(len(cuts), 1)
        self.assertEqual(image[0x6000:0x6004], bytes.fromhex('1122ffff'))
        self.assertEqual(image[0x7000:0x8000], bytes(0x1000))

    def test_third_operation_and_invalid_options(self):
        cuts, boots, image = self.run_cut('3:after')
        self.assertEqual(boots, [1])
        self.assertEqual(len(cuts), 1)
        self.assertEqual(cuts[0]['address'], 0x8000)
        self.assertEqual(image[0x7000:0x8000], b'\xff' * 4096)
        self.assertEqual(image[0x8000:0x8004], bytes.fromhex('11223344'))
        for invalid in ('0:2', '-1:2', '1:-1', '1:4294967296', '4294967296:0', '1:2:3', 'a:2'):
            proc = subprocess.run([str(EXE), '--flash', str(self.image), '--power-cut', invalid],
                                  capture_output=True, timeout=10)
            self.assertEqual(proc.returncode, 2, invalid)
        proc = subprocess.run([str(EXE), '--flash', str(self.image), '--power-cut', '9:0',
                               '--power-cut-stop', '--flash-out', str(self.work / 'never.flash'),
                               '--max-seconds', '0.01', '--speed', '0', '--no-stdin'],
                              capture_output=True, timeout=10)
        self.assertEqual(proc.returncode, 2)
        self.assertIn(b'power cut was not reached', proc.stderr)


if __name__ == '__main__':
    unittest.main()
