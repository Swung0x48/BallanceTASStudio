# Differences from the original game

This file lists the places where a headless engine computes something other than the 2002 game does, each with
its mechanism, its scope, what is done about it today and what exact agreement would take. It is the list from which
an accuracy switch (`docs/engine.md` 10) takes its candidates: an entry with a measured retail value can become a
switch, an entry without one cannot.

Every statement says whether it was measured or inferred. A new difference is appended; an existing entry's
conclusion is not rewritten without a date.

## What agrees and what does not

Measured on 2026-12-30 against the original DLLs: the 30 records of the plain 2002 environment (the `Env_A` files of
the public collection at `misiroqwq/ballance_misc`, `TAS_Resources/TAS_Files/Official_Levels`; the five records whose
playback environment is not the plain 2002 game are left out), each played in the
original game (248 runs in all) and in a headless engine built from the upstream libraries with reCK2's script
execution (prebuilt code, stitched code and the interpreter agree with one another).

| Compared | Result |
|---|---|
| The ball's motion (position, orientation, velocity), every frame, bit for bit, through the finish | 30 of 30 equal |
| The finish frame, the level time, the final Points and lives | 30 of 30 equal |
| Points on every frame | 16 of 30 equal: entry 1 |
| The camera's position and direction, when pictures are wanted | 7 of 30 equal: entry 2 |

Not compared: the split of forces, contact points and normals, the collision pieces, CK ids, the whole script state
and event stream, pictures, sound.

The headless gates compare an engine with reference outputs made by the upstream CK2 interpreter and the upstream
building blocks. A difference between those libraries and the original game is therefore invisible to the gates;
only a comparison with the game itself shows it. Entry 1 is such a difference. It was first seen in retail playback
(`docs/retail.md`, the `points` row; `docs/engine.md` 7) with the retail value unknown; the value is measured here.

---

## 1. Test with an unconnected float operand

**Known; not changed** (decided 2026-12-30). A candidate for an accuracy switch.

### What is seen

On 14 of the 30 records, 17 frames in all, the engine takes a time point off **one frame before** the original game
does. On the next frame both agree again; the final Points are equal. Each of these frames is one where the level's
script timer stands exactly on a threshold (102,000, 144,000 or 166,500 ms). The ball is not affected.

### The 17 frames

Frames count from 1. Points are the original game's and the engine's on that frame; on the next frame both hold the
engine's value.

| Record | Frame | Timer threshold, ms | Original | Engine |
|---|---:|---:|---:|---:|
| `HS02_5885_1_57_481` | 28419 | 102000 | 3436 | 3435 |
| `HS04_6925_2_27_295` | 27832 | 102000 | 3196 | 3195 |
| `HS05_5046_2_26_749` | 35538 | 144000 | 3352 | 3351 |
| `HS06_5156_2_31_949` | 28300 | 102000 | 2556 | 2555 |
| `HS07_5008_2_35_802` | 28161 | 102000 | 2156 | 2155 |
| `HS08_5721_3_09_448` | 28861 | 102000 | 2336 | 2335 |
| `HS08_5721_3_09_448` | 46057 | 166500 | 3307 | 3306 |
| `HS10_5523_2_48_443` | 28772 | 102000 | 2776 | 2775 |
| `HS10_5523_2_48_443` | 45984 | 166500 | 3407 | 3406 |
| `HS11_6040_2_59_745` | 28203 | 102000 | 2636 | 2635 |
| `HS11_6040_2_59_745` | 45988 | 166500 | 3727 | 3726 |
| `HS12_9670_4_24_849` | 36022 | 144000 | 4892 | 4891 |
| `SR03_1_50_730_264` | 27833 | 102000 | 896 | 895 |
| `SR04_2_04_431_264` | 27832 | 102000 | 1436 | 1435 |
| `SR05_2_10_850_264` | 27839 | 102000 | 1436 | 1435 |
| `SR07_2_05_840_264` | 27829 | 102000 | 1116 | 1115 |
| `SR10_2_24_432_264` | 27944 | 102000 | 796 | 795 |

The other 16 records have no such frame: on them the timer never stands exactly on a threshold.

### Mechanism (measured)

`Gameplay_Energy`'s Timer subtracts the next threshold from the elapsed time and passes the result to a Test with
the operator `>=`. A is the difference; **B has no source**. The two sides differ only on the frame where A is
exactly +0.

| | B is taken as | `+0 >= B` | On that frame |
|---|---|---|---|
| The upstream block (and an engine that follows it) | 0: both float operands start at 0 | true | the point goes |
| The 2002 `Logics.dll` | what lies on the stack | false | it stays |

The 2002 Test (RVA 0x3A80) skips the write for an operand without a source in its float branch and then reads the
slot. The last write to that stack address is the preceding block's own: the subtraction saves a register on entry,
and that register holds **its behavior object's pointer**. The pointer differs from run to run, but this 32-bit
program's addresses have their top bit clear, so read as a float it is a positive number of the order of 1e-27 to
1e-31, and `+0 >= B` is false every time.

- Over the 30 records this Test runs about 940,000 times; B equals the subtraction block's pointer every time.
- The 17 frames, measured again 70 times: the point never goes early.
- The integer branch initializes its operands; it has no such difference.

### Not random, but it follows the path of execution (measured)

| Change | Outcome |
|---|---|
| A repeated run, another copy of the game | the same |
| Without the playback mod, another version of the mod loader, CK's profiling on | the same |
| Another call depth, another stack alignment | the same |
| The same graph run by CK's single-step debugging | **flips**: an allocation on that path pushes 0 onto the slot |
| Another block made to run before it (a Test whose B is connected to 0) | **flips** |

It is a stable property of this graph in ordinary play, not of one environment.

### Scope (measured)

The original game's files (the base composition and 51 level files) hold 104 Tests of this prototype; **only this
one has a B without a source**. Custom maps were not counted. There, what the original reads depends on which block
ran before.

Not examined: whether the other five float operators read their operand the same way (only `>=` was seen), and
what the original reads for an A without a source.

### What exact agreement would take

| Way | The original game | Custom maps | Cost |
|---|---|---|---|
| In the block: a float B without a source counts as a positive value smaller than any the game computes | equal | equal where the preceding block leaves a pointer; not where, say, another Test precedes | Small. The upstream block, and in an engine with compiled scripts the call site, the kernel, the printed code and the stencils; the reference outputs move on those 17 frames |
| Edit only the original's graph (the operator to `>`, or a tiny positive constant on B) | equal | untouched | Least; but the graph then differs from the file, and the difference is only hidden |
| Model the last write to that stack address | equal | equal, single-stepping aside | Large: every one of the original's blocks has to be read for what it leaves there |

On the value: not any nonzero number will do, and an engine's own uninitialized memory has nothing to do with it.
The smallest positive A over the 30 records is about 0.0007, more than twenty orders of magnitude above the largest
B seen (about 3e-27), so for this graph "B is a tiny positive value" and "A > 0" decide alike.

### As a switch

The first way fits a switch: off is the upstream behavior (0), on is the tiny positive value. It reaches only float
Tests whose B has no source; in the original game that is the Points display on those frames.

---

## 2. The camera differs in its last place when pictures are wanted

**Known; the cause was not looked for.**

With no picture wanted the camera's follow is skipped altogether and is not compared. With pictures wanted, 7 of
the 30 records have the camera's position and direction equal throughout; the other 23 differ from some frame on
**in the last place** of a float. The yaw that decides the direction of the controls is equal on all 30, so the
ball and the outcome are not affected.

Inferred: one operation of the render engine's entity transforms or of the camera scripts rounds differently from
the original. Which one is not known. (`docs/engine.md` 7 lists the other callers of the 2002 matrix-from-rotation
function that were never compared with the 2002 binaries.)

Exact agreement would start with finding the first differing operation.

---

## 3. The physics clock on the first frame

**Not a difference of results: the two sides sample at different moments.**

The original side's recorder samples right after the physics clock is reset on the first frame; the headless
engine's first row is taken after the fixed boot run and before that reset. Later frames agree. A comparison has to
align for it.

---

## 4. The original game's own second outcomes

**A property of the original game, not a difference. A comparison has to know it.**

Played many times, the original takes another path from a fixed frame on in rare runs (measured on four records,
between about 1 in 40 and 1 in 13; `docs/retail.md`). So the original is played several times before a difference
is called one, and the usual path is the reference. The engine's result equals the usual path.

---

## The records

All 30 are in the public collection `misiroqwq/ballance_misc` under `TAS_Resources/TAS_Files/Official_Levels`
(its README names each file's playback environment; these are the `Env_A` files). A `.tas` file is a 4-byte
little-endian length followed by a zlib stream; the unpacked bytes are one record per frame: a binary32 frame time in
milliseconds and a 32-bit key word (up, down, left, right, Shift, Space, Q, Esc, Enter from bit 0).

Left out because their playback environment is not the plain 2002 game: `HS09_6170_2_04_662`, `HS13_8484_4_17_833`,
`SR08_1_59_626_264`, `SR09_1_29_321_264`, `SR03_1_46_066_240`.

"Runs" is the number of the original game's runs that were byte-equal to that record's first run from the first
input to the stop of the timer, out of the runs made. The finish frame counts from 1; the level time is the SR timer
after its tail, in ms. The last column lists the frames of entry 1.

| Record | Runs | Finish frame | Level time, ms | Points / lives | Frames of entry 1 |
|---|---:|---:|---:|---:|---|
| `HS01_4736_1_32_258` | 3/3 | 23430 | 92187.496 | 2996 / 7 | — |
| `HS01_4738_1_31_317` | 3/3 | 23250 | 91324.997 | 2998 / 7 | — |
| `HS01_4740_1_30_344` | 3/3 | 25372 | 90329.545 | 3000 / 7 | — |
| `HS02_5874_2_02_751` | 3/3 | 30840 | 122779.162 | 3794 / 7 | — |
| `HS02_5885_1_57_481` | 3/3 | 32504 | 117462.120 | 3805 / 7 | 28419 |
| `HS03_4906_1_56_934` | 3/3 | 29497 | 116958.329 | 3406 / 6 | — |
| `HS04_6925_2_27_295` | 3/3 | 39793 | 147295.453 | 4005 / 6 | 27832 |
| `HS05_5046_2_26_749` | 3/3 | 36195 | 146762.494 | 3346 / 6 | 35538 |
| `HS06_5156_2_31_949` | 3/3 | 41492 | 151958.332 | 3196 / 5 | 28300 |
| `HS07_5008_2_35_802` | 3/3 | 42694 | 155818.180 | 3108 / 6 | 28161 |
| `HS08_5721_3_09_448` | 3/3 | 52566 | 189522.725 | 3681 / 5 | 28861, 46057 |
| `HS10_5523_2_48_443` | 40/40 | 46496 | 168481.059 | 3403 / 5 | 28772, 45984 |
| `HS11_6040_2_59_745` | 3/3 | 49489 | 179803.029 | 3820 / 5 | 28203, 45988 |
| `HS12_9670_4_24_849` | 3/3 | 65243 | 264724.990 | 6530 / 7 | 36022 |
| `SR01_1_14_457_264` | 3/3 | 20587 | 74446.969 | 852 / 3 | — |
| `SR01_1_15_797_240` | 3/3 | 19048 | 75795.830 | 1149 / 3 | — |
| `SR01_1_16_726_240` | 3/3 | 19441 | 76724.997 | 1147 / 3 | — |
| `SR02_1_28_992_264` | 40/40 | 24394 | 88977.272 | 822 / 3 | — |
| `SR02_1_33_070_240` | 3/3 | 23170 | 93079.163 | 813 / 4 | — |
| `SR03_1_36_884_264` | 3/3 | 26481 | 96867.423 | 1006 / 4 | — |
| `SR03_1_50_730_264` | 3/3 | 30135 | 110708.332 | 878 / 4 | 27833 |
| `SR04_2_04_431_264` | 3/3 | 33750 | 124405.302 | 1391 / 5 | 27832 |
| `SR05_2_10_850_264` | 3/3 | 35451 | 130821.968 | 1518 / 5 | 27839 |
| `SR06_1_29_838_264` | 3/3 | 24622 | 89825.757 | 1020 / 4 | — |
| `SR06_1_36_163_132` | 3/3 | 13205 | 96159.090 | 1247 / 4 | — |
| `SR06_1_36_602_132` | 46/50 | 13263 | 96598.484 | 1146 / 4 | — |
| `SR07_2_05_840_264` | 3/3 | 34119 | 125814.393 | 1288 / 4 | 27829 |
| `SR10_2_24_432_264` | 40/40 | 39148 | 144428.029 | 711 / 3 | 27944 |
| `SR11_2_00_382_132` | 3/3 | 16775 | 120371.211 | 1079 / 4 | — |
| `SR12_2_12_823_240` | 3/3 | 32753 | 132854.162 | 834 / 3 | — |

The four runs of `SR06_1_36_602_132` that are not counted took the original game's second outcome (entry 4): the
ball's state first differs on frame 10,368 and the level is not finished.

## Repeating the comparison

What was used on 2026-12-30. Nothing of it needs a file that is not public, except a copy of the game.

### The original side

1. A copy of the game with the 2002 engine files: `CK2.dll`, `VxMath.dll`, the building block DLLs (`Logics.dll`
   among them) and `physics_RT.dll` (512,000 bytes, sha256 `e72e4afc…`, the file `docs/engine.md` 8 names), the
   player BML+ supports, BML+ 0.3.12 and its TAS playback mod (TASSupport) in legacy mode.
2. A recorder inside the playback mod: in the mod's `OnProcess`, after the frame's execution, write one row with the
   frame number, the ball (taken from `CurrentLevel[0,1]`, as the engine host does), its world matrix (12 binary32),
   its physics core where it has one (the last PSI's position and quaternion, linear and angular velocity), the
   sector, Points and lives (the `Energy` array), the SR timer and the camera's position and direction. Row 0 is
   the callback before the first input; row F is the state after input F. `LevelFinish` is noted on its frame and
   the frame is kept. The output is flushed when playback stops, or a run that ends without a finish loses its
   last rows.
3. Start the game with the working directory at its `Bin` folder, hidden, with the mod set to load the record and
   the level by itself, drawing skipped and the frame rate unlocked. A crash in `d3d8.dll` at the start is an
   overlay's hook, not the game.
4. Play every record at least 3 times, and 40 to 50 times the four with a known second outcome
   (`SR06_1_36_602_132`, `SR10_2_24_432_264`, `HS10_5523_2_48_443`, `SR02_1_28_992_264`). Runs of one record that
   finish must be byte-equal from the first input on; that common result is the reference.

The Studio's own retail playback (`btstudio retail play --verify`, `scripts/gate_retail.py`, `docs/retail.md`)
records the same quantities through BTStudioIO and can stand in for steps 2 to 4.

### The engine side

The batch player on the same unpacked input, once for each way of executing scripts:

```
BallanceMMOSimTool --studio-host --batch --tas RAW --level N --root GAME --out OUT --trace --needs replay --kernels
```

with `--modules LIBRARIES` (prebuilt code), `--modules EMPTY --interpret` (stitched code) or
`--modules EMPTY --interpret-only` (the interpreter); `--trace-text FILE` adds the text form, and `--needs client`
in place of `replay` turns the camera's follow on for entry 2. The three ways gave byte-equal traces, events and
level blobs on all 30 records.

### Comparing

Row F of the original side is the engine's text row F (`trace.bin`'s frame + 1). Every common field is compared by
its IEEE bit pattern, without tolerance, +0 and -0 apart, with no shift of the time axis, from the first input to
the finish frame; then the finish frame and the level time. The first row's physics clock is left out (entry 3).

### Reading the operand of entry 1

In the original game, at one of the 17 frames (for example `HS02_5885_1_57_481`, frame 28,419: A goes -3.7890625,
+0, +3.7890625 over three frames and Points 3436, 3436, 3435):

1. Break in the 2002 `Logics.dll` at RVA 0x3C28, where the float branch of Test loads B: the operand is at
   `[ESP+0x18]`. The compare's result is read at RVA 0x3C4C.
2. Put a hardware write breakpoint on that stack address and run one frame back from it: the last writer is the
   `push esi` at `Logics.dll` RVA 0xC466, the entry of the subtraction block that runs just before (it writes to its
   entry ESP - 12), and ESI holds the block's behavior object, loaded at `CK2.dll` RVA 0x48D3. Nothing writes the
   address between that push and the load.
3. Read the 4 bytes: a heap address such as `0x0D2AD3B0`, which as a binary32 is about 5.3e-31. Another run gives
   another address and the same outcome.

To see it flip, run the same Timer graph through CK's single-step debugging (`ProcessDebugStep`): the debug path
allocates a node, a `push 0` in the C runtime lands on the same address, and the compare is true. Or call a Test
whose B is connected to 0 just before it: its float branch writes +0 there (RVA 0x3BD5).

To count the sites, load `base.cmo` and the level files and list the behaviors of the Test prototype whose second
input parameter has no source: 104 Tests, one without a source.
