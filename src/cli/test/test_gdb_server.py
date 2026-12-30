#!/usr/bin/env python3
"""Integration tests for the GDB Remote Serial Protocol server."""

import subprocess
import json
import socket
import time
import sys
import struct

GDB_PORT = 12345

class GdbRspClient:
    """Minimal GDB RSP client for testing."""

    def __init__(self, host='127.0.0.1', port=GDB_PORT):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.settimeout(5)
        self.sock.connect((host, port))

    def send(self, data):
        """Send a GDB RSP packet: $data#checksum"""
        cksum = sum(ord(c) for c in data) & 0xFF
        pkt = f'${data}#{cksum:02x}'
        self.sock.sendall(pkt.encode())

    def recv(self):
        """Receive a GDB RSP packet, return the payload string."""
        buf = b''
        # Read until '$'
        while True:
            c = self.sock.recv(1)
            if not c:
                raise ConnectionError("Connection closed")
            if c == b'$':
                break

        # Up to '#' and the 2-char checksum: peek ahead, then take exactly
        # the packet (tests read what follows from the socket themselves)
        while True:
            ahead = self.sock.recv(65536, socket.MSG_PEEK)
            if not ahead:
                raise ConnectionError("Connection closed")
            end = ahead.find(b'#')
            if end >= 0 and len(ahead) >= end + 3:
                buf += self._take(end)
                self._take(3)
                break
            if end < 0:
                buf += self._take(len(ahead))

        # Send ACK
        self.sock.sendall(b'+')

        return buf.decode('latin-1')    # binary replies (qXfer) keep their bytes

    def _take(self, n):
        out = b''
        while len(out) < n:
            chunk = self.sock.recv(n - len(out))
            if not chunk:
                raise ConnectionError("Connection closed")
            out += chunk
        return out

    def command(self, data):
        """Send a command and return the response."""
        self.send(data)
        return self.recv()

    def close(self):
        self.sock.close()


def wait_for_port(port, timeout=5):
    """Wait until a TCP port is accepting connections."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            s.settimeout(0.5)
            s.connect(('127.0.0.1', port))
            s.close()
            return True
        except (ConnectionRefusedError, OSError):
            time.sleep(0.1)
    return False


def run_tests():
    # Start CLI with a raw6502 machine and GDB server
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'raw6502', '--gdb-port', str(GDB_PORT)],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        bufsize=1
    )

    try:
        # Wait for GDB server to be ready
        if not wait_for_port(GDB_PORT):
            raise RuntimeError("GDB server did not start in time")

        client = GdbRspClient()

        # --- Test 1: Halt reason ---
        print("--- GDB RSP Tests ---")
        reply = client.command('?')
        assert reply == 'S05', f"Expected S05 (halted), got: {reply}"
        print("  ✓ Halt reason OK (S05)")

        # --- Test 2: qSupported ---
        reply = client.command('qSupported')
        assert 'PacketSize' in reply, f"Expected PacketSize in qSupported, got: {reply}"
        print("  ✓ qSupported OK")

        # PacketSize is hex and covers the largest `m` reply, framing included
        size = int(next(f for f in reply.split(';') if f.startswith('PacketSize=')).split('=')[1], 16)
        big = client.command('m0,10000')
        assert len(big) == 0x20000 and size >= len(big) + 4, (size, len(big))
        assert len(client.command('m0,20000')) == 0x20000, "m past the limit should return less"
        print("  ✓ PacketSize covers m replies OK")

        # A '-' gets the reply again; the '$' of a packet sent before the ack,
        # or a Ctrl-C crossing the reply, is not taken for the ack
        client.send('m0,1')
        time.sleep(0.2)
        first = client.sock.recv(16).lstrip(b'+')    # the server's ack, then the reply
        client.sock.sendall(b'-')
        again = client.sock.recv(16)
        assert again == first and first.startswith(b'$'), (first, again)
        client.sock.sendall(b'\x03+')
        assert client.command('?') == 'S05'
        client.send('m0,1')
        time.sleep(0.2)
        client.sock.recv(16)
        client.send('?')          # no '+' before it
        assert client.recv() == 'S05', "a packet sent before the ack was lost"
        print("  ✓ Acks OK")

        # --- Test 3: Read registers ---
        reply = client.command('g')
        # 6502 regs: A(2) X(2) Y(2) SP(2) PC(4) P(2) = 14 hex chars
        assert len(reply) == 14, f"Expected 14 hex chars for regs, got {len(reply)}: {reply}"
        print(f"  ✓ Read registers OK (g -> {reply})")

        # --- Test 4: Write memory ---
        # Write NOP; NOP; NOP; LDA #$42; RTS at $0200
        # EA EA EA A9 42 60
        reply = client.command('M0200,6:eaeaeaa94260')
        assert reply == 'OK', f"Memory write failed: {reply}"
        print("  ✓ Write memory OK")

        # --- Test 5: Read memory ---
        reply = client.command('m0200,6')
        assert reply == 'eaeaeaa94260', f"Memory read mismatch: {reply}"
        print("  ✓ Read memory OK")

        # --- Test 6: Write registers (set PC to $0200) ---
        # Layout: A(2) X(2) Y(2) SP(2) PC(4 LE) P(2) = 14 hex chars
        # A=00 X=00 Y=00 SP=FD PC=$0200(LE=0002) P=$24
        reply = client.command('G000000fd000224')
        assert reply == 'OK', f"Register write failed: {reply}"
        # Verify PC was set
        reply = client.command('g')
        pc_hex = reply[8:12]  # Offset 8 = after A,X,Y,SP (2+2+2+2=8)
        assert pc_hex == '0002', f"Expected PC=0002, got: {pc_hex} (full: {reply})"
        print("  ✓ Write registers OK")

        # --- Test 7: Single step ---
        reply = client.command('s')
        assert reply == 'S05', f"Step should return S05, got: {reply}"
        # PC should have advanced by 1 (NOP = 1 byte): $0201 LE = 0102
        reply = client.command('g')
        pc_hex = reply[8:12]
        assert pc_hex == '0102', f"After step, expected PC=$0201 (LE=0102), got: {pc_hex} (full: {reply})"
        print("  ✓ Single step OK")

        # --- Test 8: Set breakpoint and continue ---
        # Set breakpoint at $0203 (LDA #$42)
        reply = client.command('Z0,0203,1')
        assert reply == 'OK', f"Set breakpoint failed: {reply}"
        print("  ✓ Set breakpoint OK")

        # Continue — should hit breakpoint at $0203
        reply = client.command('c')
        assert reply == 'S05', f"Continue should hit breakpoint (S05), got: {reply}"
        reply = client.command('g')
        pc_hex = reply[8:12]
        # $0203 LE = 0302
        assert pc_hex == '0302', f"Expected breakpoint at PC=$0203 (LE=0302), got: {pc_hex} (full: {reply})"
        print("  ✓ Continue + breakpoint OK")

        # --- Test 9: Remove breakpoint ---
        reply = client.command('z0,0203,1')
        assert reply == 'OK', f"Remove breakpoint failed: {reply}"
        print("  ✓ Remove breakpoint OK")

        # --- Test 10: Step through LDA #$42, verify A register ---
        reply = client.command('s')  # Execute LDA #$42
        assert reply == 'S05'
        reply = client.command('g')
        a_hex = reply[0:2]
        assert a_hex == '42', f"After LDA #$42, expected A=$42, got: {a_hex} (full: {reply})"
        print("  ✓ Register verification OK (A=$42 after LDA #$42)")

        # --- Test 11: Detach ---
        reply = client.command('D')
        assert reply == 'OK', f"Detach failed: {reply}"
        print("  ✓ Detach OK")

        client.close()

        print("\n" + "=" * 50)
        print("ALL GDB RSP TESTS PASSED")
        print("=" * 50)

    finally:
        proc.stdin.write('quit\n')
        proc.stdin.flush()
        proc.terminate()
        proc.wait(timeout=3)


def run_sm83_tests():
    """The Game Boy's SM83: AF BC DE HL SP PC (16-bit each, GDB's Z80 order), a target description,
    p/P, and `c` not stopping on $00 (NOP here, BRK only on the 6502)."""
    port = GDB_PORT + 1
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'gameboy', '--speed', 'max', '--gdb-port', str(port)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
    try:
        if not wait_for_port(port):
            raise RuntimeError("GDB server did not start in time")
        client = GdbRspClient(port=port)
        print("--- GDB RSP Tests (Game Boy, SM83) ---")

        reply = client.command('qSupported')
        assert 'qXfer:features:read+' in reply, f"Expected qXfer in qSupported, got: {reply}"
        xml = client.command('qXfer:features:read:target.xml:0,1000')
        assert xml.startswith('l<?xml') and '<reg name="af" bitsize="16"/>' in xml and 'name="pc" bitsize="16" type="code_ptr"' in xml, xml
        part = client.command('qXfer:features:read:target.xml:0,10')
        assert part == 'm' + xml[1:17], f"Expected the first $10 bytes, got: {part}"
        print("  ✓ Target description OK")

        # After the boot ROM (none: its hand-off state): AF=$01B0 BC=$0013 DE=$00D8 HL=$014D SP=$FFFE PC=$0100
        reply = client.command('g')
        assert reply == 'b0011300d8004d01feff0001', f"Unexpected SM83 registers: {reply}"
        assert client.command('p5') == '0001', "p5 (PC) should be $0100"
        print(f"  ✓ Read registers OK (g -> {reply})")

        # In work RAM: NOP x4; LD A,$42; JR -2
        assert client.command('Mc000,8:000000003e4218fe') == 'OK'
        assert client.command('mc000,8') == '000000003e4218fe'
        assert client.command('P5=00c0') == 'OK'
        assert client.command('p5') == '00c0'
        print("  ✓ Write memory and PC OK")

        assert client.command('s') == 'S05'
        assert client.command('p5') == '01c0', "After a NOP, PC should be $C001"
        assert client.command('Z0,c004,1') == 'OK'
        assert client.command('c') == 'S05'
        assert client.command('p5') == '04c0', "Continue should run past the NOPs to the breakpoint at $C004"
        assert client.command('z0,c004,1') == 'OK'
        print("  ✓ Step, breakpoint and continue past $00 OK")

        assert client.command('s') == 'S05'
        af = client.command('p0')
        assert af[2:4] == '42', f"After LD A,$42, expected A=$42, got AF (LE) {af}"
        reply = client.command('G' + 'b0ff' + '3412' + '7856' + 'bc9a' + 'f0df' + '00c0')
        assert reply == 'OK'
        assert client.command('g') == 'b0ff34127856bc9af0df00c0'
        print("  ✓ Register verification and G OK")

        assert client.command('D') == 'OK'
        client.close()
        print("ALL SM83 GDB RSP TESTS PASSED")
    finally:
        proc.stdin.write('quit\n')
        proc.stdin.flush()
        proc.terminate()
        proc.wait(timeout=3)


def run_8085_tests():
    """The 8085 (raw8085): AF BC DE HL SP PC in GDB's Z80 order, a target description, p/P/G,
    and `c` not stopping on $00 (NOP)."""
    port = GDB_PORT + 2
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'raw8085', '--speed', 'max', '--gdb-port', str(port)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
    try:
        if not wait_for_port(port):
            raise RuntimeError("GDB server did not start in time")
        client = GdbRspClient(port=port)
        print("--- GDB RSP Tests (raw8085) ---")

        assert 'qXfer:features:read+' in client.command('qSupported')
        xml = client.command('qXfer:features:read:target.xml:0,1000')
        assert xml.startswith('l<?xml') and 'org.mmemu.8085' in xml and '<reg name="af" bitsize="16"/>' in xml, xml
        assert 'name="pc" bitsize="16" type="code_ptr"' in xml and '"im"' not in xml, xml
        print("  ✓ Target description OK")

        # NOP x4; MVI A,$42; JMP $1004
        assert client.command('M1000,9:000000003e42c30410') == 'OK'
        assert client.command('P5=0010') == 'OK'
        assert client.command('s') == 'S05'
        assert client.command('p5') == '0110', "After a NOP, PC should be $1001"
        assert client.command('Z0,1004,1') == 'OK'
        assert client.command('c') == 'S05'
        assert client.command('p5') == '0410', "Continue should run past the NOPs to $1004"
        assert client.command('z0,1004,1') == 'OK'
        assert client.command('s') == 'S05'
        assert client.command('p0')[2:4] == '42', "After MVI A,$42, A should be $42"
        print("  ✓ Step, breakpoint and continue past $00 OK")

        assert client.command('G' + 'd5ff' + '3412' + '7856' + 'bc9a' + 'f0df' + '0010') == 'OK'
        assert client.command('g') == 'd5ff34127856bc9af0df0010'
        print("  ✓ Register verification and G OK")

        assert client.command('D') == 'OK'
        client.close()
        print("ALL 8085 GDB RSP TESTS PASSED")
    finally:
        proc.stdin.write('quit\n')
        proc.stdin.flush()
        proc.terminate()
        proc.wait(timeout=3)


def run_scheduler_tests(machine, port):
    """Step and continue go through the machine's scheduler, so the VIC keeps
    counting raster lines under GDB: a loop waiting on $D012 ends (#439)."""
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', machine, '--speed', 'max', '--gdb-port', str(port)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
    try:
        if not wait_for_port(port):
            raise RuntimeError("GDB server did not start in time")
        client = GdbRspClient(port=port)
        client.sock.settimeout(20)
        print(f"--- GDB RSP Tests ({machine}, scheduler) ---")

        # $2000: LDA $D012 / CMP #$80 / BNE $2000 / NOP
        assert client.command('M2000,8:ad12d0c980d0f9ea') == 'OK'
        assert client.command('P4=0020') == 'OK'
        start = client.command('md012,1')
        for _ in range(200):
            assert client.command('s') == 'S05'
        assert client.command('md012,1') != start, "Stepping should advance the raster ($D012)"
        print("  ✓ Step advances the raster OK")

        assert client.command('P4=0020') == 'OK'
        assert client.command('Z0,2007,1') == 'OK'
        try:
            assert client.command('c') == 'S05'
        except socket.timeout:
            client.sock.sendall(b'\x03')
            raise AssertionError("Continue never left the $D012 wait: the raster stood still")
        assert client.command('p4') == '0720', "Continue should stop at $2007 after the wait"
        assert client.command('md012,1') == '80', "The loop ends on raster line $80"
        print("  ✓ Continue through a raster wait OK")

        assert client.command('D') == 'OK'
        client.close()
        print(f"ALL {machine} SCHEDULER GDB RSP TESTS PASSED")
    finally:
        proc.stdin.write('quit\n')
        proc.stdin.flush()
        proc.terminate()
        proc.wait(timeout=3)


def run_mega65_ide_tests(port):
    """What an IDE needs from the MEGA65 over GDB: quick exchanges (#445),
    physical memory (#442) and breakpoints (#443), `s` past a breakpoint
    (#444) and the 45GS02's Z, B and SPH (#446)."""
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'mega65', '--speed', 'max', '--gdb-port', str(port)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
    try:
        if not wait_for_port(port):
            raise RuntimeError("GDB server did not start in time")
        client = GdbRspClient(port=port)
        client.sock.settimeout(30)
        print("--- GDB RSP Tests (mega65, IDE) ---")

        features = client.command('qSupported')
        assert 'mmemu-physical+' in features and 'QStartNoAckMode+' in features, features
        start = time.time()
        for _ in range(50):
            client.command('g')
        elapsed = time.time() - start
        assert elapsed < 1.0, f"50 exchanges took {elapsed:.2f} s (Nagle + delayed ACK?)"
        print(f"  ✓ 50 exchanges in {elapsed * 1000:.0f} ms OK")

        # 45GS02 registers: A X Y SP PC P, then Z B SPH
        regs = client.command('g')
        assert len(regs) == 20, regs
        xml = client.command('qXfer:features:read:target.xml:0,1000')
        assert '<reg name="z" bitsize="8"/>' in xml and '<reg name="sph" bitsize="8"/>' in xml, xml
        assert client.command('P6=5a') == 'OK' and client.command('P7=1b') == 'OK'
        assert client.command('P8=02') == 'OK' and client.command('P3=f0') == 'OK'
        assert client.command('g')[12:20] == client.command('p5') + '5a1b02', client.command('g')
        assert client.command('p3') == 'f0' and client.command('p8') == '02', "SP's low byte keeps SPH"
        assert client.command('G' + regs) == 'OK' and client.command('g') == regs
        print("  ✓ Z, B and SPH OK")

        # qMmemuFrame: SP is the core's (16 bits, SPH included), not Z (#498)
        frame = json.loads(bytes.fromhex(client.command('qMmemuFrame')).decode())
        sp = int(client.command('p8') + client.command('p3'), 16)
        assert int(frame['sp'], 16) == sp and len(frame['sp']) == 6, (frame, hex(sp))
        assert frame['frameSize'] == 0xFF - (sp & 0xFF), frame
        assert int(frame['pc'], 16) == int(client.command('p4')[2:] + client.command('p4')[:2], 16), frame
        print("  ✓ qMmemuFrame OK")

        # qMmemuSymbols: labels JSON-escaped, the pattern honoured (#499)
        for line in ('sym add we"ird\\lab $2000', 'sym add loop_top $2010', 'sym add LOOP_END $2020'):
            proc.stdin.write(line + '\n')
        proc.stdin.flush()
        def symbols(pattern):
            return json.loads(bytes.fromhex(client.command('qMmemuSymbols:' + pattern)).decode())['symbols']
        for _ in range(50):
            if len(symbols('')) >= 3:
                break
            time.sleep(0.1)
        names = {s['name']: s['addr'] for s in symbols('')}
        assert names.get('we"ird\\lab') == '0x2000', names
        assert sorted(s['name'] for s in symbols('loop')) == ['LOOP_END', 'loop_top'], symbols('loop')
        assert [s['name'] for s in symbols('*_top')] == ['loop_top'], symbols('*_top')
        assert symbols('nothing') == []
        print("  ✓ qMmemuSymbols OK")

        # Boot to BASIC 65, which maps its ROM at $2000-$3FFF
        for _ in range(15):
            client.send('c')
            time.sleep(2)
            client.sock.sendall(b'\x03')
            client.recv()
            if client.command('m2003,1') == '4c':
                break
        rom = client.command('m2001,8')
        assert rom == client.command('m80032001,8'), "BASIC's ROM ($32000) should show at $2000"
        assert client.command('M80002001,4:01020304') == 'OK'
        assert client.command('m80002001,4') == '01020304', "Physical $2001 is bank 0 RAM"
        assert client.command('m2001,8') == rom, "The CPU still sees the ROM there"
        assert client.command('M80010000,2:a55a') == 'OK'
        assert client.command('m80010000,2') == 'a55a' and client.command('m10000,2') == client.command('m0,2')
        print("  ✓ Physical memory OK")

        # qMmemuVideo (#497): the picture over GDB, skipped when unchanged
        assert 'mmemu-video+' in features, features
        def video(since=''):
            return json.loads(bytes.fromhex(client.command('qMmemuVideo' + (':' + since if since else ''))).decode())
        def pixels(size):
            data, off = bytearray(), 0
            while True:
                reply = client.command(f'qXfer:mmemu-video:read::{off:x},8000')
                assert reply[0] in 'ml', reply[:20]
                raw = reply[1:].encode('latin-1')
                i = 0
                while i < len(raw):
                    if raw[i] == 0x7d:
                        data.append(raw[i + 1] ^ 0x20); i += 2
                    else:
                        data.append(raw[i]); i += 1
                off = len(data)
                if reply[0] == 'l':
                    break
            assert len(data) == size, (len(data), size)
            return data
        head = video()
        assert head['format'] == 'rgb24' and head['size'] == head['width'] * head['height'] * 3, head
        assert head['frame'] > 0, head
        pixels(head['size'])
        assert video(str(head['frame'])).get('unchanged') is True, "a stopped machine has no new frame"
        # the border, top left: black, then white (240 a channel in the C65 palette)
        for colour, ok in ((0, lambda p: p == b'\x00\x00\x00'),
                           (1, lambda p: p[0] == p[1] == p[2] and p[0] >= 0xC0)):
            assert client.command(f'Md020,1:{colour:02x}') == 'OK'
            for _ in range(5):                        # a poke shows once the frame is redrawn
                head = video()
                if ok(bytes(pixels(head['size'])[:3])):
                    break
            assert ok(bytes(pixels(head['size'])[:3])), f"border {colour}"
        client.send('c')
        time.sleep(0.5)
        client.sock.sendall(b'\x03')
        client.recv()
        assert video()['frame'] > head['frame'], "frames went by"
        print("  ✓ qMmemuVideo OK")

        regs = client.command('g')
        assert client.command('P4=0320') == 'OK'         # the ROM's JMP $2011
        assert client.command('Z0,80002011,1') == 'OK'   # RAM at $2011: not reached
        assert client.command('Z0,80032011,1') == 'OK'   # the ROM at $2011
        assert client.command('c') == 'S05' and client.command('p4') == '1120'
        assert client.command('z0,80032011,1') == 'OK'
        assert client.command('G' + regs) == 'OK' and client.command('P4=0320') == 'OK'
        client.send('c')
        time.sleep(1)
        client.sock.sendall(b'\x03')
        assert client.recv() == 'S02', "A breakpoint on RAM at $2011 fired on BASIC's ROM"
        assert client.command('z0,80002011,1') == 'OK'
        print("  ✓ Physical breakpoints OK")

        # INC $D020 / JMP $1800: `s` at a breakpoint runs its instruction
        assert client.command('M1800,6:ee20d04c0018') == 'OK'
        assert client.command('P4=0018') == 'OK'
        assert client.command('Z0,1803,0') == 'OK'
        assert client.command('c') == 'S05' and client.command('p4') == '0318'
        assert client.command('s') == 'S05' and client.command('p4') == '0018', "s at a breakpoint should move"
        assert client.command('Z0,1800,0') == 'OK'      # set at the PC after the stop
        assert client.command('s') == 'S05' and client.command('p4') == '0318'
        assert client.command('c') == 'S05' and client.command('p4') == '0018'
        assert client.command('z0,1800,0') == 'OK' and client.command('z0,1803,0') == 'OK'
        print("  ✓ Step past a breakpoint OK")

        assert client.command('D') == 'OK'
        client.close()
        print("ALL mega65 IDE GDB RSP TESTS PASSED")
    finally:
        proc.stdin.write('quit\n')
        proc.stdin.flush()
        proc.terminate()
        proc.wait(timeout=3)


def run_long_continue_test(port):
    """`c` runs until something stops it: no step limit that ends a long run
    with an S05 for a breakpoint that isn't there (#449). The old limit, 100M
    steps, took about 11 s of a raw6502 JMP loop."""
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'raw6502', '--speed', 'max', '--gdb-port', str(port)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
    try:
        if not wait_for_port(port):
            raise RuntimeError("GDB server did not start in time")
        client = GdbRspClient(port=port)
        print("--- GDB RSP Tests (raw6502, long continue) ---")
        assert client.command('M1000,3:4c0010') == 'OK'   # JMP $1000
        assert client.command('P4=0010') == 'OK'
        client.send('c')
        client.sock.settimeout(15)
        try:
            reply = client.recv()
            raise AssertionError(f"Continue stopped by itself with {reply}")
        except socket.timeout:
            pass
        client.sock.settimeout(5)
        client.sock.sendall(b'\x03')
        assert client.recv() == 'S02', "Ctrl-C should stop it"
        assert client.command('p4') in ('0010',), client.command('p4')
        print("  ✓ Continue runs until Ctrl-C (15 s) OK")

        # A client that leaves during `c` neither keeps the server busy nor
        # kills the emulator with SIGPIPE when the stop reply goes out
        client.send('c')
        time.sleep(0.5)
        client.close()
        time.sleep(0.5)
        assert proc.poll() is None, f"mmemu-cli exited ({proc.poll()}) after the client left"
        client = GdbRspClient(port=port)
        client.sock.settimeout(5)
        assert len(client.command('g')) == 14
        print("  ✓ Client leaving during continue OK")
        assert client.command('D') == 'OK'
        client.close()
        print("ALL LONG CONTINUE GDB RSP TESTS PASSED")
    finally:
        proc.stdin.write('quit\n')
        proc.stdin.flush()
        proc.terminate()
        proc.wait(timeout=3)


def run_real_time_test(port):
    """`c` keeps real time unless --speed max, as the CLI's `run` does: a C64
    counting loop (8 cycles a pass at 985248 Hz) can't get ahead of the wall
    clock."""
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'c64', '--speed', 'real', '--gdb-port', str(port)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
    try:
        if not wait_for_port(port):
            raise RuntimeError("GDB server did not start in time")
        client = GdbRspClient(port=port)
        client.sock.settimeout(10)
        print("--- GDB RSP Tests (c64, real time) ---")
        # SEI; loop: INC $FB / BNE loop / INC $FC / BNE loop / INC $FD / JMP loop
        assert client.command('M1000,10:78e6fbd0fce6fcd0f8e6fd4c0110') == 'OK'
        assert client.command('Mfb,3:000000') == 'OK'
        assert client.command('P4=0010') == 'OK'
        client.send('c')
        start = time.time()
        time.sleep(2)
        client.sock.sendall(b'\x03')
        assert client.recv() == 'S02'
        elapsed = time.time() - start
        b = bytes.fromhex(client.command('mfb,3'))
        passes = b[0] | b[1] << 8 | b[2] << 16
        real = 985248 / 8 * elapsed
        assert 0 < passes < real * 1.2, f"{passes} passes in {elapsed:.2f} s: real time allows about {real:.0f}"
        print(f"  ✓ Continue keeps real time ({passes} passes, real time {real:.0f}) OK")
        assert client.command('D') == 'OK'
        client.close()
        print("ALL REAL TIME GDB RSP TESTS PASSED")
    finally:
        proc.stdin.write('quit\n')
        proc.stdin.flush()
        proc.terminate()
        proc.wait(timeout=3)


def run_machine_switch_test(port):
    """The CLI's `create` replaces the machine while a client is attached: the
    server follows it, keeps the client's breakpoints, and a running `c` stops
    for the switch (#453)."""
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', 'raw6502', '--speed', 'max', '--gdb-port', str(port)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
    try:
        if not wait_for_port(port):
            raise RuntimeError("GDB server did not start in time")
        client = GdbRspClient(port=port)
        client.sock.settimeout(10)
        print("--- GDB RSP Tests (machine switch) ---")
        assert client.command('Z0,1003,1') == 'OK'
        proc.stdin.write('create c64\n')
        proc.stdin.flush()
        time.sleep(1.5)
        assert proc.poll() is None, "mmemu-cli died on create"
        assert client.command('p4') == 'e2fc', "The server should serve the new C64 (reset at $FCE2)"
        assert client.command('M1000,7:eaeaeaea4c0010') == 'OK' and client.command('P4=0010') == 'OK'
        assert client.command('c') == 'S05' and client.command('p4') == '0310', \
            "The client's breakpoint should carry over to the new machine"
        print("  ✓ Follows create, keeps breakpoints OK")

        assert client.command('z0,1003,1') == 'OK'
        client.send('c')
        time.sleep(0.5)
        proc.stdin.write('create raw6502\n')
        proc.stdin.flush()
        assert client.recv() == 'S05', "A switch should stop a running continue"
        time.sleep(0.5)
        assert client.command('g') == '000000fd000024', "The server should serve the new raw6502"
        print("  ✓ Create during continue OK")
        assert client.command('D') == 'OK'
        client.close()
        print("ALL MACHINE SWITCH GDB RSP TESTS PASSED")
    finally:
        proc.stdin.write('quit\n')
        proc.stdin.flush()
        proc.terminate()
        proc.wait(timeout=3)


def run_watchpoint_test(machine, port):
    """Z2 / Z3 / Z4 (write / read / access watchpoints): the stop names the
    address as GDB's T05watch: / rwatch: / awatch:; on a C64 too (the 6510's
    port bus reports the CPU's accesses)."""
    proc = subprocess.Popen(
        ['./bin/mmemu-cli', '-m', machine, '--speed', 'max', '--gdb-port', str(port)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
    try:
        if not wait_for_port(port):
            raise RuntimeError("GDB server did not start in time")
        client = GdbRspClient(port=port)
        client.sock.settimeout(10)
        print(f"--- GDB RSP Tests (watchpoints, {machine}) ---")
        # $C000: INC $0401 ; LDA $0402 ; JMP $C000
        assert client.command('Mc000,9:ee0104ad02044c00c0') == 'OK'
        assert client.command('P4=00c0') == 'OK'
        assert client.command('Z2,401,1') == 'OK'
        assert client.command('c') == 'T05watch:401;', "A write watchpoint should name the address"
        assert client.command('p4') == '03c0', "The stop comes after the writing instruction"
        assert client.command('z2,401,1') == 'OK'
        assert client.command('Z3,402,1') == 'OK'
        assert client.command('c') == 'T05rwatch:402;', "A read watchpoint should name the address"
        assert client.command('z3,402,1') == 'OK'
        assert client.command('Z4,400,4') == 'OK'   # four bytes: $0400-$0403
        assert client.command('c') in ('T05awatch:401;', 'T05awatch:402;'), "An access watchpoint"
        assert client.command('z4,400,4') == 'OK'
        assert client.command('Z0,c006,1') == 'OK'
        assert client.command('c') == 'S05', "No watchpoint left: the breakpoint stops"
        print("  ✓ Write, read and access watchpoints OK")
        assert client.command('D') == 'OK'
        client.close()
        print(f"ALL WATCHPOINT GDB RSP TESTS PASSED ({machine})")
    finally:
        proc.stdin.write('quit\n')
        proc.stdin.flush()
        proc.terminate()
        proc.wait(timeout=3)


if __name__ == '__main__':
    try:
        run_tests()
        run_sm83_tests()
        run_8085_tests()
        run_scheduler_tests('mega65', GDB_PORT + 3)
        run_scheduler_tests('c64', GDB_PORT + 4)
        run_mega65_ide_tests(GDB_PORT + 5)
        run_long_continue_test(GDB_PORT + 6)
        run_real_time_test(GDB_PORT + 7)
        run_machine_switch_test(GDB_PORT + 8)
        run_watchpoint_test('raw6502', GDB_PORT + 9)
        run_watchpoint_test('c64', GDB_PORT + 10)
        run_watchpoint_test('mega65', GDB_PORT + 11)
    except Exception as e:
        print(f"TEST FAILED: {e}")
        import traceback
        traceback.print_exc()
        sys.exit(1)
