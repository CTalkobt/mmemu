#!/usr/bin/env python3
"""The serial (MEGA65) and VICE monitor servers follow the CLI's machine: a
`create` or `cpu` switch while a client is attached serves the new machine
instead of the deleted one's freed CPU, bus and debugger."""
import socket
import subprocess
import sys
import time

SERIAL_PORT = 4710
VICE_PORT = 4711


def wait_for_port(port, timeout=10.0):
    end = time.time() + timeout
    while time.time() < end:
        try:
            socket.create_connection(('127.0.0.1', port), timeout=0.5).close()
            return True
        except OSError:
            time.sleep(0.1)
    return False


class LineClient:
    """One command per line; a reply is what arrives until the line goes quiet."""

    def __init__(self, port):
        self.sock = socket.create_connection(('127.0.0.1', port), timeout=5)
        self.read_reply(0.5)               # the VICE server's banner

    def read_reply(self, quiet=0.3):
        data = b''
        self.sock.settimeout(quiet)
        try:
            while True:
                chunk = self.sock.recv(4096)
                if not chunk:
                    break
                data += chunk
        except socket.timeout:
            pass
        self.sock.settimeout(5)
        return data.decode(errors='replace')

    def command(self, line, quiet=0.3):
        self.sock.sendall((line + '\n').encode())
        end = time.time() + 5
        reply = ''
        while not reply and time.time() < end:
            reply = self.read_reply(quiet)
        return reply.strip()

    def close(self):
        self.sock.close()


def cli_command(proc, line, settle=1.5):
    proc.stdin.write(line + '\n')
    proc.stdin.flush()
    time.sleep(settle)
    assert proc.poll() is None, f"mmemu-cli died on '{line}' (exit {proc.returncode})"


def run_tests():
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'raw6502', '--speed', 'max',
         '--serial-monitor-port', str(SERIAL_PORT), '--vice-monitor-port', str(VICE_PORT)],
        stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, text=True, bufsize=1)
    try:
        if not wait_for_port(SERIAL_PORT) or not wait_for_port(VICE_PORT):
            raise RuntimeError("The monitor servers did not start in time")
        serial = LineClient(SERIAL_PORT)
        vice = LineClient(VICE_PORT)
        print("--- Monitor servers (machine switch) ---")

        # A breakpoint in the raw6502's debugger
        assert serial.command('B 1003') == 'OK'
        assert serial.command('R').startswith('PC=0000'), "raw6502 starts at $0000"

        cli_command(proc, 'create c64')
        r = serial.command('R')
        assert r.startswith('PC=FCE2'), f"Serial: should serve the new C64 (reset at $FCE2), got {r!r}"
        assert 'PC = FCE2' in vice.command('reg'), "VICE: should serve the new C64"
        m = serial.command('M FFFC')
        assert 'E2 FC' in m.upper(), f"Serial: memory should be the C64's (reset vector $FCE2), got {m!r}"
        assert serial.command('B 1003') == 'OK', "Serial: breakpoints go to the new debugger"
        assert serial.command('N 3').startswith('OK PC='), "Serial: steps the new CPU"
        print("  ✓ Follows create OK")

        cli_command(proc, 'create raw6502')
        assert serial.command('R').startswith('PC=0000'), "Serial: should serve the new raw6502"
        assert 'PC = 0000' in vice.command('reg'), "VICE: should serve the new raw6502"
        assert vice.command('step 2'), "VICE: steps the new CPU"
        print("  ✓ Follows a second create OK")

        serial.close()
        vice.close()
        print("ALL MONITOR SERVER TESTS PASSED")
    finally:
        try:
            proc.stdin.write('quit\n')
            proc.stdin.flush()
        except OSError:
            pass
        proc.terminate()
        proc.wait(timeout=3)


def run_step_test(serial_port=SERIAL_PORT + 3, vice_port=VICE_PORT + 3):
    """Steps go through the machine's scheduler: on a C64 the VIC-II's raster
    moves with the CPU, and history entries carry the CPU's cycle count."""
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'c64', '--speed', 'max',
         '--serial-monitor-port', str(serial_port), '--vice-monitor-port', str(vice_port)],
        stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, text=True, bufsize=1)
    try:
        if not wait_for_port(serial_port) or not wait_for_port(vice_port):
            raise RuntimeError("The monitor servers did not start in time")
        serial = LineClient(serial_port)
        vice = LineClient(vice_port)
        print("--- Monitor servers (stepping) ---")

        def raster():
            line = serial.command('M D011').split('\n')[0]          # "D011: hh hh ..."
            b = [int(x, 16) for x in line.split(':')[1].split()[:2]]
            return ((b[0] & 0x80) << 1) | b[1]

        r0 = raster()
        assert serial.command('N 2000').startswith('OK PC='), "Serial: N steps"
        r1 = raster()
        assert r1 != r0, f"Serial: the raster should move with the CPU (stayed at {r0})"
        assert 'PC = ' in vice.command('step 3000'), "VICE: step answers with the registers"
        r2 = raster()
        assert r2 != r1, f"VICE: the raster should move with the CPU (stayed at {r1})"
        print("  ✓ N and step run the machine OK")

        assert serial.command('T on').startswith('Trace ON')
        assert serial.command('N 3').startswith('OK PC=')
        cycles = [int(l.split('Cycles=')[1].split()[0]) for l in serial.command('Z').split('\n') if 'Cycles=' in l]
        assert len(cycles) >= 3 and cycles[0] > 0 and cycles == sorted(cycles), \
            f"Serial: history cycles should count up in decimal, got {cycles}"
        print("  ✓ History cycles OK")
        serial.close()
        vice.close()
    finally:
        try:
            proc.stdin.write('quit\n')
            proc.stdin.flush()
        except OSError:
            pass
        proc.terminate()
        proc.wait(timeout=3)


def run_integration_test(port=SERIAL_PORT + 2):
    """tests/serial_monitor_integration_test.py against a MEGA65's serial monitor."""
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'mega65', '--speed', 'max', '--serial-monitor-port', str(port)],
        stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, text=True, bufsize=1)
    try:
        if not wait_for_port(port):
            raise RuntimeError("The serial monitor server did not start in time")
        print("--- Serial monitor protocol (tests/serial_monitor_integration_test.py) ---")
        result = subprocess.run([sys.executable, 'tests/serial_monitor_integration_test.py', '--port', str(port)],
                                capture_output=True, text=True, timeout=60)
        if result.returncode != 0:
            print(result.stdout)
            raise RuntimeError("serial_monitor_integration_test.py failed")
        print("  ✓ All protocol checks OK")
    finally:
        try:
            proc.stdin.write('quit\n')
            proc.stdin.flush()
        except OSError:
            pass
        proc.terminate()
        proc.wait(timeout=3)


if __name__ == '__main__':
    try:
        run_tests()
        run_step_test()
        run_integration_test()
    except Exception as e:
        print(f"TEST FAILED: {e}")
        sys.exit(1)
