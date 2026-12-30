#!/usr/bin/env python3
"""Read the host's batch outputs (docs/engine.md): trace.bin records, events.bin, level.bin.

    python engine/tools/read_trace.py DIR [--frame N]... [--level]

Used by gate_host.py and for checking fields by hand.
"""
import argparse
import struct
import sys
from pathlib import Path

TRACE_HEADER = struct.Struct("<8sIIIIQ")
RECORD = struct.Struct("<qfIdddIHHBBBBiiiiI12f3d4d3f3f3f3fff" + "II3f3fff" * 4 + "3f3fff3ff" +
                       "Q4H12f" * 4)
assert RECORD.size == 696
FIELDS = ("frame delta_ms keys game_time_ms sr_ms ivp_time psi_count psis_this_frame flags ball_type contact_count "
          "contact_total followers sector points lives life_bonus ball_name").split()
CONTACT_KINDS = {0: "unknown", 1: "floor", 2: "rail", 3: "stopper", 4: "wood", 5: "module", 6: "ball"}
LEVEL_HEADER = struct.Struct("<IIiIIIII")
OBJECT = struct.Struct("<IIiI12f3f3f")
MESH = struct.Struct("<IIiIII")
OBJECT_KINDS = {0: "other", 1: "spawn", 2: "checkpoint", 3: "reset_point", 4: "airship", 5: "extra_point",
                6: "extra_life", 7: "trafo_wood", 8: "trafo_stone", 9: "trafo_paper", 10: "fan", 11: "prop_ball",
                12: "module", 13: "death_zone", 14: "player_ball"}
MESH_CLASSES = {0: "other", 1: "floor", 2: "rail", 3: "stopper", 4: "wood", 5: "death_zone"}


def record(values):
    r = dict(zip(FIELDS, values[:18]))
    v = values[18:]
    r["ball_matrix"], v = v[:12], v[12:]
    r["ivp_pos"], r["ivp_quat"], v = v[:3], v[3:7], v[7:]
    r["velocity"], r["angular_velocity"], v = v[:3], v[3:6], v[6:]
    r["camera_pos"], r["camera_dir"], r["camera_yaw"], v = v[:3], v[3:6], v[6], v[8:]
    r["contacts"] = []
    for i in range(r["contact_count"]):
        c = v[i * 10:(i + 1) * 10]
        r["contacts"].append({"other": c[0], "kind": CONTACT_KINDS.get(c[1], c[1]), "normal": c[2:5],
                              "point": c[5:8], "pressure": c[8], "gap": c[9]})
    r["forces"], r["pieces"] = v[40:52], v[52:]
    return r


def read_trace(path):
    data = Path(path).read_bytes()
    magic, version, proto, size, _, count = TRACE_HEADER.unpack_from(data)
    assert magic == b"BTSTRACE" and size == RECORD.size, (magic, size)
    return [record(RECORD.unpack_from(data, TRACE_HEADER.size + i * size)) for i in range(count)]


def read_level(path):
    data = Path(path).read_bytes()
    magic, version, level, n_names, names_bytes, n_objects, n_meshes, _ = LEVEL_HEADER.unpack_from(data)
    at = LEVEL_HEADER.size
    names = []
    for _ in range(n_names):
        (n,) = struct.unpack_from("<I", data, at)
        names.append(data[at + 4:at + 4 + n].decode("utf-8", "replace"))
        at += 4 + n
    objects = []
    for _ in range(n_objects):
        o = OBJECT.unpack_from(data, at)
        objects.append({"name": names[o[0]], "kind": OBJECT_KINDS.get(o[1], o[1]), "sector": o[2],
                        "pos": o[13:16], "bbox": (o[16:19], o[19:22])})
        at += OBJECT.size
    meshes = []
    for _ in range(n_meshes):
        name, cls, sector, nv, nt, _ = MESH.unpack_from(data, at)
        at += MESH.size
        verts = struct.unpack_from(f"<{3 * nv}f", data, at)
        at += 12 * nv
        tris = struct.unpack_from(f"<{3 * nt}I", data, at)
        at += 12 * nt
        meshes.append({"name": names[name], "class": MESH_CLASSES.get(cls, cls), "sector": sector,
                       "vertices": nv, "triangles": nt, "max_index": max(tris) if tris else -1})
    assert at == len(data), (at, len(data))
    return {"level": level, "names": names, "objects": objects, "meshes": meshes}


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("dir", type=Path)
    ap.add_argument("--frame", type=int, action="append", default=[])
    ap.add_argument("--level", action="store_true", help="print the level blob's objects and meshes")
    a = ap.parse_args()
    if a.level:
        lv = read_level(a.dir / "level.bin")
        print(f"level {lv['level']}: {len(lv['names'])} names, {len(lv['objects'])} objects, {len(lv['meshes'])} meshes")
        for o in lv["objects"]:
            print(f"  {o['kind']:<12} s{o['sector']} {o['name']:<28} pos {tuple(round(x, 2) for x in o['pos'])}")
        for m in lv["meshes"]:
            print(f"  mesh {m['class']:<10} s{m['sector']} {m['name']:<28} {m['vertices']} v {m['triangles']} t")
    trace = read_trace(a.dir / "trace.bin")
    for f in a.frame:
        print(trace[f])
    sys.exit(0)
