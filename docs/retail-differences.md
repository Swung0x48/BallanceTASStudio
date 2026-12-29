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

## Repeating the comparison

- The original side: the record played in the game with the 2002 DLLs through the playback mod; after each frame's
  execution the ball's matrix, velocities, Points, lives, the timers and the camera are read. Playback can skip
  drawing and unlock the frame rate.
- The engine side: the batch player with its trace, once for each way of executing scripts.
- Compared field by field by IEEE bit pattern, without tolerance, +0 and -0 apart, the time axis not shifted.
- The original at least three times per record; tens of times for the records with a known second outcome.
