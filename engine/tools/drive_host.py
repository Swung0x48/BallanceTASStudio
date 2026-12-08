#!/usr/bin/env python3
"""Drive the Studio engine host over its IPC protocol (proto/bts_proto.h), standard library only.

    python engine/tools/drive_host.py --exe ENGINE --root GAME --tas RAW --level N --batch DIR [--name PREFIX]

DIR is a batch run of the same record (gate_host.py's OUT/<record>: trace.bin, events.bin, level.bin). Three runs,
each in its own engine process, as the core does it: create the shared block and the control stream, launch the
engine, HELLO, LOAD, LOADED, RUN, (LEVEL,) DONE, BYE.
  1. straight: the whole record in the block, RUN with STOP_AT_FINISH; the trace records, the events and the level
     blob must equal the batch run's byte for byte.
  2. edit ahead: frames [0, K) written correctly and [K, end) wrong, input_count K, RUN with WAIT_FOR_INPUT; once the
     engine waits at K the wrong frames are rewritten under the page seqlock (all at or after frames_consumed) and
     input_count raised: the result must again equal the batch run.
  3. cancel: RUN without a stop; a CANCEL once the engine passes frame C: DONE must say cancelled, and the records it
     wrote must equal the batch run's prefix.
Windows: a named pipe \\\\.\\pipe\\NAME and a named file mapping. Elsewhere: a Unix socket and POSIX shared memory
(written, not yet run on those platforms).
"""
import argparse
import json
import mmap
import queue
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

WIN = os.name == "nt"
if WIN:
    import _winapi
else:
    from multiprocessing import shared_memory

HELLO, LOADED, LEVEL, DONE, LOG = 1, 2, 3, 4, 5
LOAD, RUN, CANCEL, BYE = 0x101, 0x102, 0x103, 0x104
STOP_AT_FINISH, WAIT_FOR_INPUT = 1, 4
LEGACY_EDIT, EXPORT_LEVEL, EXTRA_X87, DEFAULT_MAT = 1, 8, 16, 32
END_NAMES = {0: "input", 1: "finish", 2: "gameover", 3: "end_frame", 4: "cancelled", 5: "error"}
SHM_MAGIC, PROTO = 0x4D535442, 2
RECORD, PAGE = 392, 4096
HEADER = struct.Struct("<IIQQQQQQIIQQ48x")             # bts_shm_header up to the counters (128 bytes)
C_INPUT, C_CONSUMED, C_TRACE, C_EVENTS, C_CANCEL = 128, 192, 256, 320, 384
DONE_FMT = struct.Struct("<IiqqdQ256s")
TRACE_HEADER = 32


def align(n):
    return (n + 63) & ~63


class Block:
    """The shared block: [header][input][page generations][trace][events], offsets 64-byte aligned."""

    def __init__(self, name, frames, event_capacity=8 << 20):
        self.n = len(frames)
        self.input_off = 448
        self.gen_off = align(self.input_off + 8 * self.n)
        pages = (self.n + PAGE - 1) // PAGE
        self.trace_off = align(self.gen_off + 4 * pages)
        self.event_off = align(self.trace_off + RECORD * self.n)
        self.size = align(self.event_off + event_capacity)
        if WIN:
            self.name = name
            self.mem = mmap.mmap(-1, self.size, tagname=name)
        else:
            self.shm = shared_memory.SharedMemory(name=name, create=True, size=self.size)
            self.name = "/" + self.shm.name.lstrip("/")
            self.mem = self.shm.buf
        self.mem[:448] = bytes(448)
        self.mem[:128] = HEADER.pack(SHM_MAGIC, PROTO, self.size, self.input_off, self.n, self.gen_off,
                                     self.trace_off, self.n, RECORD, 0, self.event_off, event_capacity)
        self.mem[self.gen_off:self.gen_off + 4 * pages] = bytes(4 * pages)

    def counter(self, off, value=None):
        if value is None:
            return struct.unpack_from("<Q", self.mem, off)[0]
        struct.pack_into("<Q", self.mem, off, value)

    def write_frames(self, first, frames):
        """Rewrites frames under the page seqlock: generation odd, write, generation even."""
        pages = range(first // PAGE, (first + len(frames) - 1) // PAGE + 1)
        for p in pages:
            g = struct.unpack_from("<I", self.mem, self.gen_off + 4 * p)[0]
            struct.pack_into("<I", self.mem, self.gen_off + 4 * p, g + 1)
        self.mem[self.input_off + 8 * first:self.input_off + 8 * (first + len(frames))] = b"".join(frames)
        for p in pages:
            g = struct.unpack_from("<I", self.mem, self.gen_off + 4 * p)[0]
            struct.pack_into("<I", self.mem, self.gen_off + 4 * p, g + 1)

    def trace(self):
        return bytes(self.mem[self.trace_off:self.trace_off + RECORD * self.counter(C_TRACE)])

    def events(self):
        return bytes(self.mem[self.event_off:self.event_off + self.counter(C_EVENTS)])


class Stream:
    """The control stream the core creates: a named pipe (Windows) or a listening Unix socket."""

    def __init__(self, name):
        if WIN:
            self.name = name
            self.h = _winapi.CreateNamedPipe(r"\\.\pipe" + "\\" + name, _winapi.PIPE_ACCESS_DUPLEX,
                                             _winapi.PIPE_WAIT,  # byte type and read mode (0)
                                             1, 1 << 16, 1 << 16, 0, _winapi.NULL)
        else:
            self.name = os.path.join(tempfile.gettempdir(), name + ".sock")
            self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.server.bind(self.name)
            self.server.listen(1)

    def accept(self):
        if WIN:
            _winapi.ConnectNamedPipe(self.h, _winapi.NULL)
        else:
            self.sock, _ = self.server.accept()
        # The engine blocks while a large message (LEVEL) waits in the stream, so read it all the time, as the core
        # must; messages queue up for receive().
        self.queue = queue.Queue()
        threading.Thread(target=self._reader, daemon=True).start()

    def _read(self, n):
        out = b""
        while len(out) < n:
            if WIN:
                # A blocking ReadFile would hold up WriteFile on the same synchronous handle: peek, then read
                # what is there.
                avail = _winapi.PeekNamedPipe(self.h, 0)[0]
                if not avail:
                    time.sleep(0.001)
                    continue
                chunk, err = _winapi.ReadFile(self.h, min(avail, n - len(out)))
            else:
                chunk = self.sock.recv(n - len(out))
            if not chunk:
                raise EOFError("the engine closed the stream")
            out += chunk
        return out

    def _reader(self):
        try:
            while True:
                kind, length = struct.unpack("<II", self._read(8))
                self.queue.put((kind, self._read(length) if length else b""))
        except (OSError, EOFError):
            self.queue.put((None, b""))

    def send(self, kind, payload=b""):
        data = struct.pack("<II", kind, len(payload)) + payload
        if WIN:
            _winapi.WriteFile(self.h, data)
        else:
            self.sock.sendall(data)

    def receive(self):
        """The next message other than LOG (logs are printed)."""
        while True:
            kind, payload = self.queue.get(timeout=600)
            if kind is None:
                raise EOFError("the engine closed the stream")
            if kind != LOG:
                return kind, payload
            print("  engine log:", payload[8:].decode("utf-8", "replace"))

    def close(self):
        if WIN:
            _winapi.CloseHandle(self.h)
        else:
            self.sock.close()
            self.server.close()
            os.unlink(self.name)


def session(a, tag, frames, initial_count, runs, during=None, around_load=None):
    """One engine process. runs: [(run flags, end frame)], sent one after another (a later RUN continues where the
    last stopped); during(block, stream) runs while the first one plays; around_load(stream, when) runs "before" and
    "after" the real LOAD. Returns (the DONE fields of every run, trace bytes, event bytes, level bytes)."""
    name = f"{a.name}-{os.getpid()}-{tag}"
    block = Block(name, frames)
    block.write_frames(0, frames)
    block.counter(C_INPUT, initial_count)
    stream = Stream(name)
    t0 = time.perf_counter()
    physics = ["--physics", a.physics] if a.physics else []
    proc = subprocess.Popen([a.exe, "--studio-host", "--pipe", stream.name, "--shm", block.name, "--root", a.root] + physics,
                            stdout=subprocess.DEVNULL, stderr=open(Path(a.batch) / f"ipc-{tag}.log", "w"))
    try:
        stream.accept()
        kind, hello = stream.receive()
        assert kind == HELLO, kind
        build = hello[16:144].split(b"\0")[0].decode()
        _, engine_flags, pointer_bits, _ = struct.unpack_from("<IIII", hello)
        sha = hello[144:216].split(b"\0")[0].decode()
        if around_load:
            around_load(stream, "before")
        ok, error = load(stream, a.level)
        if not ok:
            raise RuntimeError("LOAD failed: " + error)
        t_loaded = time.perf_counter() - t0
        level, dones = b"", []
        for i, (flags, end_frame) in enumerate(runs):
            t_run = time.perf_counter()
            stream.send(RUN, struct.pack("<IIq", i + 1, flags, end_frame))
            if during and i == 0:
                during(block, stream)
            # The level is complete only some frames into the level, so LEVEL comes during the first run.
            kind, done = stream.receive()
            if kind == LEVEL:
                level = done
                kind, done = stream.receive()
            assert kind == DONE, kind
            run_id, reason, played, finish, sr, trace_hash, err = DONE_FMT.unpack(done)
            dones.append({"build": build, "engine_flags": engine_flags, "pointer_bits": pointer_bits,
                          "physics_sha256": sha, "run_id": run_id, "end": END_NAMES.get(reason, reason),
                          "frames_played": played, "finish_frame": finish, "sr_ms": sr,
                          "trace_hash": f"{trace_hash:016x}", "error": err.split(b"\0")[0].decode(),
                          "boot_to_loaded_s": round(t_loaded, 3), "run_s": round(time.perf_counter() - t_run, 3)})
        if around_load:
            around_load(stream, "after")
        stream.send(BYE)
        dones[-1]["exit_code"] = proc.wait(timeout=60)
        return dones, block.trace(), block.events(), level
    finally:
        if proc.poll() is None:
            proc.kill()   # only the engine this session launched, by its handle
        stream.close()


def load(stream, level, ball_order=b"ckid"):
    flags = LEGACY_EDIT | EXPORT_LEVEL | EXTRA_X87 | DEFAULT_MAT   # the default switches (docs/engine.md 10)
    stream.send(LOAD, struct.pack("<iiiiiIIIiI128s", level, -1, -1, -1, -1, 0, flags, 0, -1, 0, ball_order))
    kind, loaded = stream.receive()
    assert kind == LOADED, kind
    ok, level_bytes = struct.unpack_from("<II", loaded)
    assert level_bytes == 0   # the blob follows during the first run
    return ok, loaded[8:].split(b"\0")[0].decode()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("--tas", required=True, help="raw frames (tas_raw.py)")
    ap.add_argument("--level", type=int, required=True)
    ap.add_argument("--batch", required=True, help="the batch run's output directory")
    ap.add_argument("--name", default="bts-drive")
    ap.add_argument("--edit-at", type=int, default=5000, help="K of the edit-ahead run")
    ap.add_argument("--cancel-at", type=int, default=3000, help="C of the cancel run")
    ap.add_argument("--physics", choices=["source", "2002"], help="passed to the engine (x86p2002 build)")
    a = ap.parse_args()
    a.exe = str(Path(a.exe).resolve())
    raw = Path(a.tas).read_bytes()
    frames = [raw[i:i + 8] for i in range(0, len(raw), 8)]
    batch = Path(a.batch)
    trace_bin = (batch / "trace.bin").read_bytes()[TRACE_HEADER:]
    events_bin = (batch / "events.bin").read_bytes()
    level_bin = (batch / "level.bin").read_bytes()
    failures = 0

    def check(label, cond, detail=""):
        nonlocal failures
        failures += not cond
        print(f"  {'PASS' if cond else 'FAIL'} {label}{(': ' + detail) if detail else ''}")

    print("1. straight run")
    (d,), trace, events, level = session(a, "straight", frames, len(frames), [(STOP_AT_FINISH, -1)])
    print("  ", d)
    check("trace records equal the batch run's", trace == trace_bin, f"{len(trace) // RECORD} records")
    check("events equal", events == events_bin, f"{len(events)} bytes")
    check("level blob equal", level == level_bin, f"{len(level)} bytes")
    check("exit code 0", d["exit_code"] == 0)
    # HELLO names the physics of the batch run (done.json): the flag and the DLL's sha256
    done = json.loads((batch / "done.json").read_text())
    want = (2, done["physics_sha256"]) if done["physics"] == "2002" else (1, "")
    check("HELLO's physics equals the batch run's", (d["engine_flags"], d["physics_sha256"]) == want,
          f"flags {d['engine_flags']}, {d['pointer_bits']}-bit, sha256 '{d['physics_sha256'][:16]}'")

    print("2. edit ahead of the playhead (WAIT_FOR_INPUT)")
    k = a.edit_at
    wrong = [struct.pack("<fI", struct.unpack("<f", f[:4])[0], 0x1) for f in frames]   # up held, every frame

    def edit(block, stream):
        deadline = time.time() + 120
        while block.counter(C_CONSUMED) < k and time.time() < deadline:
            time.sleep(0.01)
        time.sleep(0.2)   # the engine is waiting at K now
        consumed = block.counter(C_CONSUMED)
        check("engine waits at the end of the written input", consumed == k, f"frames_consumed {consumed}")
        block.write_frames(k, frames[k:])   # every rewritten frame is at or after frames_consumed
        block.counter(C_INPUT, len(frames))

    mixed = frames[:k] + wrong[k:]
    (d,), trace, events, _ = session(a, "edit", mixed, k, [(STOP_AT_FINISH | WAIT_FOR_INPUT, -1)], edit)
    print("  ", d)
    check("trace after the edit equals the batch run's", trace == trace_bin, f"{len(trace) // RECORD} records")
    check("events equal", events == events_bin)

    print("3. cancel")
    c = a.cancel_at

    def cancel(block, stream):
        while block.counter(C_TRACE) < c:
            time.sleep(0.001)
        stream.send(CANCEL, struct.pack("<II", 1, 0))

    (d,), trace, _, _ = session(a, "cancel", frames, len(frames), [(0, -1)], cancel)
    print("  ", d)
    n = len(trace) // RECORD
    check("DONE says cancelled", d["end"] == "cancelled")
    check("stopped after C and before the end", c <= d["frames_played"] < len(frames), f"{d['frames_played']}")
    check("records written equal the batch run's prefix", n == d["frames_played"] and trace == trace_bin[:len(trace)])

    print("4. RUN to an end frame, then a second RUN; LOAD refusals")
    stop = a.cancel_at

    def refusals(stream, when):
        ok, error = load(stream, a.level, b"reverse") if when == "before" else load(stream, a.level)
        what = "a ball order other than ckid" if when == "before" else "a second LOAD"
        check(f"{what} is refused", not ok and error, error)

    (d1, d2), trace, events, level = session(a, "continue", frames, len(frames),
                                             [(0, stop), (STOP_AT_FINISH, -1)], around_load=refusals)
    print("  ", d1)
    print("  ", d2)
    check("first RUN ends at end_frame", d1["end"] == "end_frame" and d1["frames_played"] == stop)
    check("second RUN continues to the finish", d2["end"] == "finish" and d2["frames_played"] == len(trace_bin) // RECORD)
    check("records, events and level blob equal the batch run's",
          trace == trace_bin and events == events_bin and level == level_bin)
    print("drive_host:", "PASS" if failures == 0 else f"FAIL ({failures})")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
