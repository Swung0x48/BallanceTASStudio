#!/usr/bin/env python3
"""Drive the Studio engine host over its IPC protocol (proto/bts_proto.h and proto/bts_snapshot.h), standard library
only.

    python engine/tools/drive_host.py --exe ENGINE --root GAME --tas RAW --level N --batch DIR [--name PREFIX]
        [--restore-at F] [--no-snapshots] [--host-args "ARGS"] [--view WxH]

DIR is a batch run of the same record (gate_host.py's OUT/<record>: trace.bin, events.bin, level.bin). Five or six sessions,
each in its own engine process, as the core does it: create the shared block and the control stream, launch the
engine, HELLO, LOAD, LOADED, RUN, (LEVEL,) DONE, BYE.
  1. straight: the whole record in the block, RUN with STOP_AT_FINISH; the trace records, the events and the level
     blob must equal the batch run's byte for byte.
  2. edit ahead: frames [0, K) written correctly and [K, end) wrong, input_count K, RUN with WAIT_FOR_INPUT (and the
     record's length as end_frame, for a record that does not finish); once the
     engine waits at K the wrong frames are rewritten under the page seqlock (all at or after frames_consumed) and
     input_count raised: the result must again equal the batch run.
  3. cancel: RUN without a stop; a CANCEL once the engine passes frame C: DONE must say cancelled, and the records it
     wrote must equal the batch run's prefix.
  4. a RUN to an end frame and a second RUN that continues; a LOAD with another ball order and a second LOAD refused.
  5. snapshots, on an engine that sets BTS_ENGINE_SNAPSHOTS in HELLO: CONFIG (a state every 2 s, written as files
     into a store folder), a RUN cancelled at C, RESTORE of the newest state at or before --restore-at (the block's
     trace_count, frames_consumed and event_bytes are those of that state), the run to the end equal to the batch
     run; a RESTORE after FINISH, input_count lowered (the run ends there) and raised again (the run continues to
     the end); a RESTORE of a file that is not there (REFUSED, the block's counters unchanged, the next RUN
     refused), then a RESTORE that succeeds and the run to the end; a CONFIG without the verify (a RESTORE and the
     run to the end, equal); then a second engine process that has only loaded the level restores a file the
     first wrote (it plays the level's first frames itself) and plays to the end, equal; BYE and exit code 0.
     On an engine without the bit (x86p2002): CONFIG ignored, RESTORE answered REFUSED with "this engine keeps no
     snapshots", and the next RUN plays to the end equal to the batch run.
     On an engine that sets BTS_ENGINE_SNAPSHOTS_HELD: held_session below.
  6. (--view WxH, the render engine) a picture of frame --view-frame drawn in a straight run with a view block, and
     the same frame drawn by another engine after a restore to a state before it, nothing drawn before in either:
     the view block's engine_frame is s - 1 right after the restore, and the two pictures are equal byte for byte.
     Then once more with ghosts and a freely placed camera, where the restored engine has drawn another picture with
     other ghosts and another camera before.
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

HELLO, LOADED, LEVEL, DONE, LOG, PIECE = 1, 2, 3, 4, 5, 6
LOAD, RUN, CANCEL, BYE = 0x101, 0x102, 0x103, 0x104
STOP_AT_FINISH, WAIT_FOR_INPUT = 1, 4
LEGACY_EDIT, EXPORT_LEVEL, EXTRA_X87, DEFAULT_MAT = 1, 8, 16, 32
END_NAMES = {0: "input", 1: "finish", 2: "gameover", 3: "end_frame", 4: "cancelled", 5: "error"}
SHM_MAGIC, PROTO = 0x4D535442, 5   # BTS_PROTO_VERSION
# proto/bts_snapshot.h
SAVED, RESTORED, SS_CONFIG, RESTORE = 0x301, 0x302, 0x381, 0x382
ENGINE_SNAPSHOTS, SS_VERIFY, SNAPSHOT_VERSION = 1 << 4, 1, 2
SAVED_FMT = struct.Struct("<qQII64s")           # bts_msg_saved, 88 bytes
RESTORED_FMT = struct.Struct("<IIqQQ256s")      # bts_msg_restored, 288 bytes
CONFIG_FMT = struct.Struct("<IIII1024s32s")     # bts_msg_snapshot_config, 1072 bytes
RESTORE_FMT = struct.Struct("<qII64s")          # bts_msg_restore, 80 bytes
OUTCOMES = {0: "ok", 1: "refused", 2: "lost"}
# the snapshots an engine holds
SNAP_SAVED, SNAP_RESTORED, SNAP_USAGE = 0x311, 0x312, 0x313
SNAP_CONFIG, SNAP_RESTORE, SNAP_DROP = 0x391, 0x392, 0x393
ENGINE_SNAPSHOTS_HELD, HELD_VERSION = 1 << 5, 3
USAGE_FMT = struct.Struct("<QQII")              # bts_snap_usage, then the dropped frames
SNAP_SAVED_FMT = struct.Struct("<qQII")         # bts_msg_snap_saved before its usage
SNAP_RESTORED_FMT = struct.Struct("<IIqQ256s")  # bts_msg_snap_restored, 280 bytes
SNAP_CONFIG_FMT = struct.Struct("<IIQII")       # bts_msg_snap_config, 24 bytes
RECORD, PAGE = 696, 4096                         # sizeof(bts_trace_record)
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

    def close(self):
        """Releases the block (POSIX: also its name, so blocks do not pile up in /dev/shm)."""
        if WIN:
            self.mem.close()
        else:
            self.mem = None
            self.shm.close()
            self.shm.unlink()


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

    def receive(self, timeout=600, on_saved=None, quiet=False):
        """The next message other than PIECE, LOG (printed unless quiet) and SAVED (handed to on_saved)."""
        while True:
            kind, payload = self.queue.get(timeout=timeout)
            if kind is None:
                raise EOFError("the engine closed the stream")
            if kind in (SAVED, SNAP_SAVED) and on_saved is not None:
                on_saved(kind, payload)
                continue
            if kind == PIECE:
                continue
            if kind != LOG:
                return kind, payload
            if not quiet:
                print("  engine log:", payload[8:].decode("utf-8", "replace"))

    def close(self):
        if WIN:
            _winapi.CloseHandle(self.h)
        else:
            if hasattr(self, "sock"):
                self.sock.close()
            self.server.close()
            os.unlink(self.name)


def engine_args(a):
    return (["--physics", a.physics] if a.physics else []) + a.host_args.split()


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
    physics = engine_args(a)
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


class Engine:
    """One engine process driven message by message (the snapshot sessions): the shared block holds `frames`, the
    first `initial_count` of them counted. SAVED messages are collected in `saved` whenever a message is awaited."""

    def __init__(self, exe, root, tag, frames, log_dir, name="bts-drive", initial_count=None, args=(), quiet=True):
        self.name = f"{name}-{os.getpid()}-{tag}"
        self.block = Block(self.name, frames)
        self.block.write_frames(0, frames)
        self.block.counter(C_INPUT, len(frames) if initial_count is None else initial_count)
        self.stream = Stream(self.name)
        self.saved = []   # (frame, bytes, file): the states this engine wrote into the store folder
        self.held = {}    # frame -> bytes: the snapshots the engine holds, by what its messages said
        self.evicted = []   # the frames it dropped for the budget
        self.usage = None   # the last (total bytes, budget, count)
        self.store = Path(log_dir) / "store"   # one folder for the engines of a session
        self.store.mkdir(parents=True, exist_ok=True)
        self.tag = f"e{os.getpid()}-{tag}"[:31]
        self.quiet = quiet
        self.proc = subprocess.Popen([exe, "--studio-host", "--pipe", self.stream.name, "--shm", self.block.name,
                                      "--root", root] + list(args), stdout=subprocess.DEVNULL,
                                     stderr=open(Path(log_dir) / f"ipc-{tag}.log", "w"))
        self.stream.accept()
        kind, hello = self.receive()
        assert kind == HELLO, kind
        self.hello_build = hello[16:144].split(b"\0")[0].decode()
        _, self.engine_flags, _, _ = struct.unpack_from("<IIII", hello)
        self.level = b""

    def _usage(self, payload, at):
        total, budget, count, dropped = USAGE_FMT.unpack_from(payload, at)
        gone = struct.unpack_from(f"<{dropped}q", payload, at + USAGE_FMT.size)
        for f in gone:
            del self.held[f]
        self.evicted += gone
        self.usage = (total, budget, count)
        return gone

    def usage_fits(self):
        """What the engine says it holds is what its messages add up to, within the budget."""
        total, budget, count = self.usage
        return (sum(self.held.values()), len(self.held)) == (total, count) and (total <= budget or count <= 2)

    def ask_usage(self, kind, payload):
        """A SNAP_CONFIG or SNAP_DROP and the frames its USAGE names."""
        self.stream.send(kind, payload)
        kind, payload = self.receive()
        assert kind == SNAP_USAGE, kind
        return self._usage(payload, 0)

    def hold(self, interval_ms, budget=0, verify=True):
        if not interval_ms:
            self.held = {}
        return self.ask_usage(SNAP_CONFIG, SNAP_CONFIG_FMT.pack(HELD_VERSION, interval_ms, budget, int(verify), 0))

    def drop(self, first_changed):
        self.held = {f: b for f, b in self.held.items() if first_changed < 0 or f <= first_changed}
        return self.ask_usage(SNAP_DROP, struct.pack("<q", first_changed))

    def go_back(self, frame, timeout=600):
        """A SNAP_RESTORE and its answer."""
        self.stream.send(SNAP_RESTORE, struct.pack("<q", frame))
        kind, payload = self.receive(timeout)
        assert kind == SNAP_RESTORED, kind
        outcome, us, at, event_bytes, reason = SNAP_RESTORED_FMT.unpack(payload)
        return {"outcome": OUTCOMES.get(outcome, outcome), "restore_us": us, "frame": at, "event_bytes": event_bytes,
                "reason": reason.split(b"\0")[0].decode()}

    def _saved(self, kind, payload):
        if kind == SNAP_SAVED:
            f, b, _, _ = SNAP_SAVED_FMT.unpack_from(payload)
            self.saved.append((f, b, ""))
            self.held[f] = b
            self._usage(payload, SNAP_SAVED_FMT.size)
            return
        f, b, us, _, name = SAVED_FMT.unpack_from(payload)
        self.saved.append((f, b, name.split(b"\0")[0].decode()))

    def receive(self, timeout=600):
        return self.stream.receive(timeout, self._saved, self.quiet)

    @property
    def holds(self):
        return bool(self.engine_flags & ENGINE_SNAPSHOTS_HELD)

    @property
    def snapshots(self):
        return bool(self.engine_flags & ENGINE_SNAPSHOTS)

    def load(self, level, ball_order=b"ckid"):
        flags = LEGACY_EDIT | EXPORT_LEVEL | EXTRA_X87 | DEFAULT_MAT   # the default switches (docs/engine.md 10)
        self.stream.send(LOAD, struct.pack("<iiiiiIIIiI128s", level, -1, -1, -1, -1, 0, flags, 0, -1, 0, ball_order))
        kind, loaded = self.receive()
        assert kind == LOADED, kind
        ok, _ = struct.unpack_from("<II", loaded)
        return ok, loaded[8:].split(b"\0")[0].decode()

    def config(self, interval_ms, flags=SS_VERIFY, version=SNAPSHOT_VERSION, reserved=0):
        self.stream.send(SS_CONFIG, CONFIG_FMT.pack(version, int(interval_ms), flags, reserved,
                                                    str(self.store.resolve()).encode(), self.tag.encode()))

    def run(self, run_id, flags, end_frame=-1, during=None, timeout=3600):
        """A RUN and its DONE (fields as a dict); a LEVEL on the way is kept in self.level."""
        self.stream.send(RUN, struct.pack("<IIq", run_id, flags, end_frame))
        if during:
            during(self)
        kind, done = self.receive(timeout)
        if kind == LEVEL:
            self.level = done
            kind, done = self.receive(timeout)
        assert kind == DONE, kind
        run_id, reason, played, finish, sr, trace_hash, err = DONE_FMT.unpack(done)
        return {"run_id": run_id, "end": END_NAMES.get(reason, reason), "frames_played": played,
                "finish_frame": finish, "sr_ms": sr, "trace_hash": f"{trace_hash:016x}",
                "error": err.split(b"\0")[0].decode()}

    def restore(self, frame_max, saved=None, flags=0, timeout=600):
        """Restores the newest state at or before frame_max among `saved` (default: this engine's own files; another
        engine's list restores its files). With none there, a file that does not exist is asked for, which the
        engine refuses."""
        fit = [x for x in (self.saved if saved is None else saved) if x[0] <= frame_max]
        frame, name = (max(fit)[0], max(fit)[2]) if fit else (max(frame_max, 0), "none.snap")
        self.stream.send(RESTORE, RESTORE_FMT.pack(frame, flags, 0, name.encode()))
        kind, payload = self.receive(timeout)
        if kind == LEVEL:   # an engine that had not run yet plays the level's first frames before it restores
            self.level = payload
            kind, payload = self.receive(timeout)
        assert kind == RESTORED, kind
        outcome, us, frame, event_bytes, _, reason = RESTORED_FMT.unpack(payload)
        return {"outcome": OUTCOMES.get(outcome, outcome), "restore_us": us, "frame": frame,
                "event_bytes": event_bytes, "reason": reason.split(b"\0")[0].decode()}

    def counters(self):
        return {"trace_count": self.block.counter(C_TRACE), "frames_consumed": self.block.counter(C_CONSUMED),
                "event_bytes": self.block.counter(C_EVENTS)}

    def write_input(self, first, frames, count):
        """Rewrites input frames from `first` under the page seqlock and sets input_count (between runs)."""
        if frames:
            self.block.write_frames(first, frames)
        self.block.counter(C_INPUT, count)

    def bye(self, timeout=120):
        self.stream.send(BYE)
        return self.proc.wait(timeout=timeout)

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()   # only the engine this session launched, by its handle
        self.proc.wait()
        self.stream.close()
        self.block.close()


class ViewBlock:
    """The Game View's block (bts_proto.h, bts_view_header) as core/src/view.cpp makes it: the header, then two picture
    slots of width x height x 4 bytes. Windows only (a named file mapping)."""
    VIEW_MAGIC, VIEW_VERSION = 0x57565442, 3
    TARGET, ENGINE_FRAME, PUBLISHED, SLOTS = 64, 136, 144, 192   # offsets of the fields read and written here

    def __init__(self, name, width, height):
        self.width, self.height = width, height
        pixels = width * height * 4
        self.ghosts_at = align(448 + RECORD)            # BTS_VIEW_GHOST_OFFSET: after the header
        first, slot = align(self.ghosts_at + 528), align(pixels)   # sizeof(bts_view_ghost_block) is 528
        self.size = first + 2 * slot
        self.name = name
        self.mem = mmap.mmap(-1, self.size, tagname=name)
        self.mem[:first] = bytes(first)
        struct.pack_into("<IIQII", self.mem, 0, self.VIEW_MAGIC, self.VIEW_VERSION, self.size, width, height)
        struct.pack_into("<q", self.mem, self.TARGET, -1)
        struct.pack_into("<q", self.mem, self.ENGINE_FRAME, -1)
        for i in range(2):
            struct.pack_into("<Q", self.mem, self.SLOTS + 48 * i + 32, first + slot * i)   # the slot's offset
        struct.pack_into("<II", self.mem, self.ghosts_at, 0x54534847, 2)   # the engine looks for it once, at LOAD

    def target(self, frame):
        struct.pack_into("<q", self.mem, self.TARGET, frame)

    def extras(self, serial, ghosts, camera, yaw, pitch, distance, pos):
        """The ghosts [(ball type, color, matrix)] and the view's own camera (bts_view_ghosts.h)."""
        if not struct.unpack_from("<I", self.mem, self.ghosts_at + 28)[0]:
            raise RuntimeError("the engine does not read the ghosts")
        body = b"".join(struct.pack("<II12f", t, c, *m) for t, c, m in ghosts).ljust(8 * 56, b"\0")
        struct.pack_into("<QI", self.mem, self.ghosts_at + 16, serial, len(ghosts))
        self.mem[self.ghosts_at + 32:self.ghosts_at + 32 + len(body)] = body
        struct.pack_into("<I6fI", self.mem, self.ghosts_at + 32 + len(body), camera, yaw, pitch, distance, *pos, 0)

    def engine_frame(self):
        return struct.unpack_from("<q", self.mem, self.ENGINE_FRAME)[0]

    def published(self):
        return struct.unpack_from("<Q", self.mem, self.PUBLISHED)[0]

    def picture(self):
        """(frame, pixels) of the newest picture, or None."""
        n = self.published()
        if not n:
            return None
        at = self.SLOTS + 48 * ((n - 1) % 2)
        seq, frame, w, h, _, _, offset = struct.unpack_from("<QqIIIIQ", self.mem, at)
        if seq & 1:
            return None
        return frame, bytes(self.mem[offset:offset + w * h * 4])


def view_session(a, frames, trace_bin, check, extras=False):
    """The render engine with a view block: a picture of frame t drawn in a straight run, and the same frame drawn
    after a restore to a state before it: the pictures are equal byte for byte, and the view block's engine_frame is
    s - 1 right after the restore. Nothing is drawn before either; with `extras` both show ghosts from a freely placed
    camera, and the engine that is restored has drawn a frame with other ghosts from another camera before."""
    w, h = (int(x) for x in a.view.split("x"))
    n = len(trace_bin) // RECORD
    t = a.view_frame
    ball = struct.unpack_from("<12f", trace_bin, RECORD * t + 72)   # ball_matrix
    pics = []

    def ghosts(count, color):
        return [(1 + i % 3, color + i, ball[:9] + (ball[9] + 3 * (i + 1), ball[10] + 1, ball[11])) for i in range(count)]

    def shown(vb):
        if extras:   # FREE: behind and above the ball, looking down on it
            vb.extras(7, ghosts(4, 0x30A0FF), 2, 0, 25, 1, (ball[9], ball[10] + 15, ball[11] - 30))

    name = "ghosts and free camera, " if extras else ""
    for tag in ("view-straight", "view-restore"):
        full_tag = tag + ("-extras" if extras else "")
        vb = ViewBlock(f"{a.name}-{os.getpid()}-{full_tag}-v", w, h)
        e = Engine(a.exe, a.root, full_tag, frames, a.batch, a.name,
                   args=["--render", a.view, "--view-shm", vb.name] + engine_args(a))
        try:
            ok, error = e.load(a.level)
            if not ok:
                raise RuntimeError("LOAD failed: " + error)
            if tag == "view-straight":
                shown(vb)
                vb.target(t)
                d = e.run(1, STOP_AT_FINISH)
                check(f"{name}straight run with a view block ends as the batch run", d["frames_played"] == n and
                      e.block.trace() == trace_bin, str(d))
            else:
                e.hold(2000) if e.holds else e.config(2000)
                if extras:
                    vb.extras(5, ghosts(7, 0xFF4020), 1, 70, 10, 2, (0, 0, 0))   # ORBIT
                    vb.target(t + 700)
                d = e.run(1, STOP_AT_FINISH)
                if extras:
                    pic = vb.picture()
                    check(f"{name}a picture was drawn before the restore", pic is not None and pic[0] == t + 700)
                # the SR tail's frames after the finish are ticked as well
                check(f"{name}engine_frame at the end of the run", vb.engine_frame() >= n - 1, str(vb.engine_frame()))
                r = e.go_back(t - 1) if e.holds else e.restore(t - 1)
                at = r["frame"]
                check(f"{name}RESTORE before frame t", r["outcome"] == "ok", str(r))
                check(f"{name}engine_frame is s - 1 right after the restore", vb.engine_frame() == at - 1,
                      f"{vb.engine_frame()} (s {at})")
                shown(vb)
                vb.target(t)
                d = e.run(2, STOP_AT_FINISH, t + 1)
                check(f"{name}the run from s draws frame t and stops after it", d["end"] == "end_frame" and
                      vb.engine_frame() == t, f"{d['end']} engine_frame {vb.engine_frame()}")
                check(f"{name}its records equal the batch run's", e.block.trace() == trace_bin[:RECORD * (t + 1)])
            pic = vb.picture()
            check(f"{full_tag}: a picture of frame {t}", pic is not None and pic[0] == t, str(pic and pic[0]))
            # a drawn scene, not a blank picture: many distinct pixel values
            colors = len({pic[1][i:i + 4] for i in range(0, len(pic[1]), 4 * 97)}) if pic else 0
            check(f"{full_tag}: the picture is not blank", colors >= 64, f"{colors} distinct pixels in a sample")
            pics.append(pic[1] if pic else None)
            check(f"{full_tag}: exit code 0", e.bye() == 0)
        finally:
            e.close()
            vb.mem.close()
    check(f"{name}the picture of frame {t} after the restore equals the straight run's", pics[0] is not None and
          pics[0] == pics[1], f"{sum(x != y for x, y in zip(pics[0] or b'', pics[1] or b''))} bytes differ")
    return pics[0]


def event_bytes_before(events, frame):
    """The length of the events of frames before `frame` in an events.bin (the event area at state `frame`)."""
    at = 0
    while at + 16 <= len(events):
        size, _, f = struct.unpack_from("<IIq", events, at)
        if f >= frame or size < 32:
            break
        at += size
    return at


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
    ap.add_argument("--restore-at", type=int, default=2000, help="the frame of the first RESTORE of session 5")
    ap.add_argument("--no-snapshots", action="store_true", help="skip session 5")
    ap.add_argument("--host-args", default="", help="more engine arguments for every engine")
    ap.add_argument("--view", help="WxH: session 6, the render engine with a view block (Windows)")
    ap.add_argument("--view-frame", type=int, default=5000, help="the frame session 6 draws")
    a = ap.parse_args()
    a.exe = str(Path(a.exe).resolve())
    raw = Path(a.tas).read_bytes()
    frames = [raw[i:i + 8] for i in range(0, len(raw), 8)]
    batch = Path(a.batch)
    trace_bin = (batch / "trace.bin").read_bytes()
    assert struct.unpack_from("<I", trace_bin, 16)[0] == RECORD, "the batch run's records have another size"
    trace_bin = trace_bin[TRACE_HEADER:]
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
    check("HELLO's physics equals the batch run's", (d["engine_flags"] & 0xF, d["physics_sha256"]) == want,
          f"flags {d['engine_flags']}, {d['pointer_bits']}-bit, sha256 '{d['physics_sha256'][:16]}'")
    # the snapshot capability: the x87-soft engines (with and without drawing), never the 2002 physics; and never both
    both = d["engine_flags"] & (ENGINE_SNAPSHOTS | ENGINE_SNAPSHOTS_HELD)
    check("HELLO's snapshot bits", not both if done["physics"] == "2002" or "x86p2002" in d["build"]
          else both in (0, ENGINE_SNAPSHOTS, ENGINE_SNAPSHOTS_HELD), f"flags {d['engine_flags']}")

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
    # end_frame at the record's end: a record that does not finish would otherwise wait for more input for ever
    (d,), trace, events, _ = session(a, "edit", mixed, k, [(STOP_AT_FINISH | WAIT_FOR_INPUT, len(frames))], edit)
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
    # (a record that does not finish ends with its input)
    check("second RUN continues to the end", d2["end"] in ("finish", "input") and
          d2["frames_played"] == len(trace_bin) // RECORD)
    check("records, events and level blob equal the batch run's",
          trace == trace_bin and events == events_bin and level == level_bin)
    if not a.no_snapshots:
        print("5. snapshots")
        snapshot_session(a, frames, trace_bin, events_bin, level_bin, check)
    if a.view:
        print("6. the view block after a restore")
        plain = view_session(a, frames, trace_bin, check)
        check("ghosts and the camera change the picture", view_session(a, frames, trace_bin, check, True) != plain)
    print("drive_host:", "PASS" if failures == 0 else f"FAIL ({failures})")
    return 1 if failures else 0


def snapshot_session(a, frames, trace_bin, events_bin, level_bin, check):
    physics = engine_args(a)
    e = Engine(a.exe, a.root, "snapshots", frames, a.batch, a.name, args=physics, quiet=False)
    try:
        ok, error = e.load(a.level)
        if not ok:
            raise RuntimeError("LOAD failed: " + error)
        n = len(trace_bin) // RECORD
        if e.holds:
            held_session(a, e, frames, trace_bin, events_bin, level_bin, check)
            return
        if not e.snapshots:
            print("   no snapshots in HELLO: a RESTORE must be refused and change nothing")
            e.config(2000)
            r = e.restore(a.restore_at)
            print("  ", r)
            check("RESTORE refused: this engine keeps no snapshots",
                  r["outcome"] == "refused" and r["reason"] == "this engine keeps no snapshots", r["reason"])
            d = e.run(1, STOP_AT_FINISH)
            print("  ", d)
            check("the next RUN plays to the end", d["end"] in ("finish", "input") and d["frames_played"] == n)
            check("records, events and level blob equal the batch run's",
                  e.block.trace() == trace_bin and e.block.events() == events_bin and e.level == level_bin)
            check("no SAVED message", not e.saved)
            check("exit code 0", e.bye() == 0)
            return
        e.config(2000)
        c = a.cancel_at

        def cancel(eng):
            while eng.block.counter(C_TRACE) < c:
                time.sleep(0.001)
            eng.stream.send(CANCEL, struct.pack("<II", 1, 0))

        d = e.run(1, 0, -1, cancel)
        print("  ", d)
        check("first RUN cancelled after C", d["end"] == "cancelled" and d["frames_played"] >= c, str(d["frames_played"]))
        states = [x[0] for x in e.saved]
        check("SAVED during the run, each after its frame's record", bool(states) and states == sorted(states)
              and states[-1] <= d["frames_played"], f"{len(states)} states, {states[:4]}...")
        want = max((f for f in states if f <= a.restore_at), default=None)
        r = e.restore(a.restore_at)
        print("  ", r, e.counters())
        k = e.counters()
        check("RESTORE at or before the frame asked: the newest state there", r["outcome"] == "ok" and r["frame"] == want,
              f"{r['outcome']} {r['frame']} (want {want}) {r['reason']}")
        s = r["frame"]
        check("the block's counters are the state's", k["trace_count"] == s and k["frames_consumed"] == s and
              k["event_bytes"] == r["event_bytes"] == event_bytes_before(events_bin, s),
              f"{k}, RESTORED event_bytes {r['event_bytes']}, batch {event_bytes_before(events_bin, s)}")
        d = e.run(2, STOP_AT_FINISH)
        print("  ", d)
        check("the run from the state ends as the batch run", d["frames_played"] == n and d["end"] in ("finish", "input"))
        check("records, events and level blob equal the batch run's",
              e.block.trace() == trace_bin and e.block.events() == events_bin and e.level == level_bin)
        held = sorted(set(x[0] for x in e.saved))
        mid = held[len(held) // 2]
        r = e.restore(mid)
        print("  ", r)
        check("RESTORE after FINISH", r["outcome"] == "ok" and r["frame"] == mid, f"{r['outcome']} {r['reason']}")
        # between DONE and RUN the input belongs to the core, which may lower input_count (and raise it again)
        e.write_input(0, [], mid + 100)
        d = e.run(3, STOP_AT_FINISH)
        check("with input_count lowered to s + 100 the run ends there", d["end"] == "input" and
              d["frames_played"] == mid + 100, str(d))
        e.write_input(0, [], len(frames))
        d = e.run(30, STOP_AT_FINISH)
        check("the run from it equals the batch run again", d["frames_played"] == n and
              e.block.trace() == trace_bin and e.block.events() == events_bin, str(d))
        before = e.counters()
        r = e.restore(held[0] - 1)   # no state there: a file that does not exist is asked for
        print("  ", r)
        check("RESTORE of a file that is not there refused, nothing changed",
              r["outcome"] == "refused" and r["frame"] == -1 and e.counters() == before,
              f"{r['reason']}; {e.counters()}")
        d = e.run(4, STOP_AT_FINISH)
        check("the next RUN refused", d["end"] == "error" and e.counters() == before, d["error"])
        r = e.restore(n)
        check("a RESTORE that succeeds unlocks the engine", r["outcome"] == "ok" and r["frame"] == held[-1],
              f"{r['outcome']} {r['frame']} {r['reason']}")
        d = e.run(5, STOP_AT_FINISH)
        check("and the run to the end equals the batch run", d["frames_played"] == n and
              e.block.trace() == trace_bin and e.block.events() == events_bin, str(d))
        # a CONFIG without the verify: a restore still restores (its verify capture is skipped)
        e.config(2000, 0)
        third = held[len(held) // 3]
        r = e.restore(third)
        d = e.run(6, STOP_AT_FINISH)
        check("CONFIG without the verify: RESTORE and the run to the end equal the batch run",
              r["outcome"] == "ok" and r["frame"] == third and d["frames_played"] == n and
              e.block.trace() == trace_bin and e.block.events() == events_bin, f"{r['outcome']} {r['frame']} {d}")
        # any engine restores a file: a second process, which has only loaded the level, takes one the first wrote
        # (it plays the level's first frames itself, then restores) and plays to the end
        e2 = Engine(a.exe, a.root, "snapshots-2", frames, a.batch, a.name, args=physics, quiet=False)
        try:
            ok, error = e2.load(a.level)
            check("the second engine loads", ok, error)
            e2.config(2000)
            r = e2.restore(mid, saved=e.saved)
            print("  ", r, e2.counters())
            k = e2.counters()
            check("a second engine process restores the first's file", r["outcome"] == "ok" and r["frame"] == mid,
                  f"{r['outcome']} {r['frame']} {r['reason']}")
            check("its block's counters are the state's", k["trace_count"] == mid and k["frames_consumed"] == mid and
                  k["event_bytes"] == r["event_bytes"] == event_bytes_before(events_bin, mid), str(k))
            d = e2.run(1, STOP_AT_FINISH)
            print("  ", d)
            size = len(trace_bin) // n
            check("its run from the state ends as the batch run, with the records from the state on and every event",
                  d["frames_played"] == n and d["end"] in ("finish", "input") and
                  e2.block.trace()[mid * size:] == trace_bin[mid * size:] and e2.block.events() == events_bin, str(d))
            check("the second engine's exit code 0", e2.bye() == 0)
        finally:
            e2.close()
        check("exit code 0", e.bye() == 0)
    finally:
        e.close()


def held_session(a, e, frames, trace_bin, events_bin, level_bin, check):
    """The snapshots an engine holds: the messages about files are refused; CONFIG, a cancelled run, RESTORE and the run
    to the end; a refused RESTORE after which the engine plays on; the input changed at a snapshot's own frame and
    between two, DROP, RESTORE and a run equal to a straight run of the changed input in another process; a smaller
    budget, between runs and during one; interval 0."""
    n = len(trace_bin) // RECORD

    def equal(d):
        return d["frames_played"] == n and e.block.trace() == trace_bin and e.block.events() == events_bin

    e.config(2000)
    r = e.restore(a.restore_at)
    check("the messages about files: RESTORE refused", r["outcome"] == "refused" and
          r["reason"] == "this engine keeps no snapshots", r["reason"])
    r = e.go_back(a.restore_at)
    check("RESTORE with no snapshot refused", r["outcome"] == "refused" and bool(r["reason"]), r["reason"])
    e.hold(2000)
    check("CONFIG answered: none held, 512 MiB", e.usage == (0, 512 << 20, 0), str(e.usage))
    e.stream.send(SNAP_CONFIG, SNAP_CONFIG_FMT.pack(HELD_VERSION + 1, 0, 1, 0, 0))
    e.drop(-1)
    check("a CONFIG of another version changes nothing", e.usage == (0, 512 << 20, 0), str(e.usage))

    def cancel(eng):
        while eng.block.counter(C_TRACE) < a.cancel_at:
            time.sleep(0.001)
        eng.stream.send(CANCEL, struct.pack("<II", 1, 0))

    d = e.run(1, 0, -1, cancel)
    states = [x[0] for x in e.saved]
    check("SAVED during the run", d["end"] == "cancelled" and bool(states) and states == sorted(set(states)) and
          states[-1] <= d["frames_played"] and e.usage_fits(), f"{states}, usage {e.usage}")
    before = e.counters()
    r = e.go_back(states[0] - 1)
    check("RESTORE before the first snapshot refused, nothing changed", r["outcome"] == "refused" and r["frame"] == -1 and
          bool(r["reason"]) and e.counters() == before, r["reason"])
    d = e.run(2, 0, before["trace_count"] + 200)
    check("and the engine plays on", d["end"] == "end_frame" and
          e.block.trace() == trace_bin[:RECORD * (before["trace_count"] + 200)], str(d))
    want = max(f for f in e.held if f <= a.restore_at)
    r, k = e.go_back(a.restore_at), e.counters()
    print("  ", r, k)
    check("RESTORE: the newest at or before the frame, and the block's counters", r["outcome"] == "ok" and
          r["frame"] == want == k["trace_count"] == k["frames_consumed"] and
          k["event_bytes"] == r["event_bytes"] == event_bytes_before(events_bin, want), f"want {want}")
    d = e.run(3, STOP_AT_FINISH)
    check("the run to the end equals the batch run", equal(d) and e.level == level_bin, str(d))
    check("the usage adds up", e.usage_fits(), str(e.usage))

    held = sorted(e.held)
    for i, k in enumerate((held[len(held) // 2], held[len(held) // 2] + 137)):
        changed = list(frames)
        for f in range(k, min(k + 50, len(frames))):
            delta, keys = struct.unpack("<fI", frames[f])
            changed[f] = struct.pack("<fI", delta, keys ^ 0x4)
        plain = Engine(a.exe, a.root, f"edited-{i}", changed, a.batch, a.name, args=engine_args(a))
        try:
            plain.load(a.level)
            want_d = plain.run(1, STOP_AT_FINISH)
            want_out = plain.block.trace(), plain.block.events()
            plain.bye()
        finally:
            plain.close()
        for what, input_, out in (("changed", changed, want_out), ("changed back", frames, (trace_bin, events_bin))):
            newest = max(f for f in e.held if f <= k)
            e.write_input(0, input_, len(input_))
            e.drop(k)
            fits = e.usage_fits() and max(e.held) == newest
            r = e.go_back(k)
            d = e.run(10 + i, STOP_AT_FINISH)
            check(f"input {what} from frame {k}: DROP, RESTORE of {newest} and the run equal a straight run",
                  fits and r["outcome"] == "ok" and r["frame"] == newest and
                  (e.block.trace(), e.block.events()) == out, f"{r['outcome']} {r['frame']}, {d['end']} {d['frames_played']}")
        check("the change changed the run", want_out[0] != trace_bin, str(want_d["frames_played"]))

    def rule(held, budget):
        """What the budget leaves: the snapshot goes whose neighbors are then the closest, of equals the older."""
        held = dict(held)
        while len(held) > 2 and sum(held.values()) > budget:
            fs = sorted(held)
            del held[min((c - a_, b) for a_, b, c in zip(fs, fs[1:], fs[2:]))[1]]
        return held

    budget = e.usage[0] // 3
    first, want = min(e.held), rule(e.held, budget)
    gone = e.hold(2000, budget)
    check("a smaller budget drops at once, by the rule", bool(gone) and e.held == want and e.usage_fits() and
          min(e.held) == first, f"{len(gone)} dropped, {e.usage}")
    e.drop(first)
    r = e.go_back(n)
    e.evicted = []
    d = e.run(20, STOP_AT_FINISH)
    check("and during a run: the run is equal, the first stays", r["frame"] == first and equal(d) and
          bool(e.evicted) and e.usage_fits() and min(e.held) == first, f"{len(e.evicted)} dropped, {e.usage}")
    r = e.go_back(n // 2)
    d = e.run(21, STOP_AT_FINISH)
    check("a RESTORE of one that is left and the run", r["outcome"] == "ok" and equal(d), str(r))
    e.hold(0)
    r = e.go_back(n)
    check("interval 0 drops all", e.usage[0] == 0 and e.usage[2] == 0 and r["outcome"] == "refused", r["reason"])
    check("exit code 0", e.bye() == 0)


if __name__ == "__main__":
    sys.exit(main())
