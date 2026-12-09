# A native draw path for still lit objects (plan)

Why: on the Switch the main thread is the limit (about 64 ms a frame outdoors at Goodsprings, about
100 ms in the Prospector Saloon), and about a third of it outdoors and most of it indoors is the world
draw's per-draw set-up. Measured 2026-12-08/09 on a console (release build, `NV_SETUP_TIME`, finer
parts) and on a PC (same save, `NV_STAGE_TIME`, `NV_CALL_COUNT`, `NV_PROFILE`).

## What the measurements say

| | Console | PC (play) |
| --- | --- | --- |
| Frame, outdoors (grid -17,0) | 64 ms | 10.9 ms |
| Frame, Saloon | about 100 ms | 7.0 ms |
| A standard draw's set-up and draw | 24 us (about 43,000 cycles) | about 3.5 us |
| of it the constants (`00b7dab0`) | 9.7 us | 1.4 us |
| of it textures, own set-ups, streams, the draw | 12.3 us | 1.9 us |
| Standard draws a frame | about 920 outdoors, about 1,750 in the Saloon | the same |
| Keepable by the kept records (`NV_DRAW_ITEMS`) | 53% outdoors (63% of the set-up time), 91% in the Saloon | |

The constants by part, console, a draw: world-view upload 1.97 us, lights 2.54 (each light's set-up
1.24, vector maths 0.54), constant maps 1.26, the model matrix's inverse 0.70, the rest about 3.2. No
part dominates: the cost is the translated set-up's way of working (every value through guest
memory, the packet and record bookkeeping on each read and write, the modelled device), spread
over many small steps. Ruled out as the limit, each measured with no frame-rate change: four cores,
thread placement, ThinLTO and Cortex-A57 tuning, anisotropy, ambient occlusion, sun shadows,
presenting without vsync, the game's threaded AI and morpher, shorter fade distances, and calls by
address (about 30,000 a frame in play, 1-2 ms on the console).

So shaving the set-up's parts gains a few milliseconds (about 4-5 ms if the constants were halved).
The draw path has to stop running the translated set-up for the draws that do not need it.

## The idea

The kept records (`crates/engine-typed/src/draw/keep.rs`) already prove, per draw, that nothing a
plain lit geometry's set-up reads has changed since it was recorded, and `NV_DRAW_ITEMS=check`
compares a replay with the real set-up. What they do not do is make a replay cheap: measured on the
console (2026-12-07) a replay costs 28.5 us against 23 us for the set-up (look-up and compares
3.7 us; its ops 24.8 us: 16.3 guest writes, 15.8 kept calls, 7.2 device calls a replay). The kept
calls (`Leaf::WorldView`, `EyePos`, `Lights`, `Entry15/16/17/19/21`, `Ambient`, `ObjToCube`,
`ClipPlanes`, `Tint` and the state setters) run the same translated code again on every replay.

The native path keeps the records' proof and replaces the replay:

- a **draw item** per record: the geometry's vertex and index buffers, shaders, declaration, the
  textures and sampler and render states it ends with, and its constant registers split into those
  that never change while the record holds and those that follow the camera, the lights or time;
- the camera- and light-dependent registers made **natively in registers** from a per-frame
  camera block and the record's few inputs (transform, scale, the lights' data), written straight
  into the item's constant patch, with no guest writes and no modelled device in between;
- the item handed to the renderer as one native packet (native drawing's executor already draws
  packets; the backend already has `DrawPatched`).

Target: a kept draw in **4 us or less on the console** (from about 25). Outdoors that frees about
10 ms a frame, in the Saloon about 30 ms.

## Stage 1's measurement (console, 2026-12-09)

`NV_DRAW_ITEMS=1` with native drawing, Goodsprings then the Prospector Saloon:

| A draw, microseconds | |
| --- | --- |
| a replay | 31.0 (look-up and compares 3.8; its ops 27.2: 16.9 writes, 16.4 kept calls, 7.4 device calls) |
| a plain draw with the records on | 46.6 (against about 23 with them off: the records' bookkeeping) |
| a plain draw while its key rests | 35.2 |
| a build | 508 |

Of the first million draws, 826,000 were replays, 32,000 builds (6,435 new records) and 129,000
plain while resting. The Saloon ran at about 12 fps (8-13 without the records), but entering it
froze the game for several seconds: each of its records was built at once, at about 0.5 ms each
(frames of 585, 708 and 760 ms). Stage 2 onwards has to make builds cheap too, or spread them over
frames, before the records can be on in play.

## Why no single part is worth shaving

Two candidates were read through after stage 1 and dropped. The world-view split would keep only
the camera-free world matrix, which is 12 products; the rest of its 1.97 us is the key, the multiply
by the view, the model directions and the upload. A device call through the writer (0.35 us on the
console, about 12 a draw) is, with native drawing, a readiness check, a look-up of the open section
and a copy into the recorder: a few dozen simple instructions, about 600 cycles on the console.

Every part of the set-up is about 7 times slower on the console than on the PC, whatever it does.
The likeliest reading (not proven on the console): a draw's set-up runs through hundreds of small
functions spread over a 123 MB program, which the Cortex-A57's small instruction cache and simple
branch prediction pay for at every step, where a desktop's caches hide it; LTO and A57 tuning did not
change it. So the gain has to come from running far less code a draw (stages 2-5), not from making
any one part faster.

## Stages (each one pull request, each with a console measurement)

1. **Measure a replay on the console as it is.** `NV_DRAW_ITEMS=1` with native drawing,
   `NV_SETUP_TIME=1`: the summary's part-by-part replay timing, the records' break causes
   (`011f91e0` read by `00b66520` led on the PC), and how many draws the records cover outdoors and
   in the Saloon. Gives the baseline each stage below is held to.
2. **Cheaper verdict.** Today each replay compares every input span byte by byte (3.7 us). Group a
   record's spans by owner (the geometry, its properties, the renderer's statics, the frame's
   globals) and compare each owner's bytes once a frame for all its records, or keep a generation
   per owner bumped by the writes the platform already sees; a record checks generations.
   Verified by `check` mode (0 differed) and the build counters staying as they are.
3. **Native camera set-ups.** One by one, `WorldView`, `EyePos`, `Lights`, `ObjToCube`, `Entry15`,
   `Entry16`, `Entry21`, the constant maps' camera and time registers: a native function of the
   frame's camera block and the record's inputs that gives the same bits (`f64` rounded where the
   exe stores a float, as the typed code does), writing the item's patch. Each is checked against
   the typed call in `check` mode and by a unit test that runs both on recorded inputs.
   The world-view split comes first and helps without records too: the camera-free world matrix
   kept per transform (hits like the inverse's 70%), only the multiply by the view made per draw.
4. **Writes only where read.** Of a replay's 16 guest writes, keep those a later set-up or the
   frame's tail reads (the census in `capture` names readers); the rest go into the record only.
   Proven by `check` mode and by the stepped picture comparison (`NV_SHOT`, `record_compare`).
5. **The item straight to the renderer.** With 2-4 done a replay is: verdict, patch, one packet.
   Join it to native drawing's executor so it skips the modelled device and the state cache, the
   setters' net effect stored in the item.
6. **Wider coverage.** Today's keepable set leaves out skinned geometry (actors, creatures) and
   the pass types with their own set-ups (0xfc, 0xfd, 0x102, 0xca, 0xd1: 4.8 us a draw outdoors).
   Each gets the same treatment once its inputs are known.

Then measure where the main thread stands. The world draw being cheaper also changes what the
drawing thread (`NV_DRAW_THREAD`) can win: it moved the draw off main but showed no gain on the
console; with cheap draws, look again at whether main waited for it and why.

## Risks

- Correctness: the records' proof is what keeps the game looking the same. Every stage keeps
  `NV_DRAW_ITEMS=check` at 0 differed over the Goodsprings route and the Saloon, and the stepped
  picture comparison against off.
- Upstream: the renderer stages in `HANDOVER.md` section 4 and the records are the maintainers'
  design; stages 2-5 build on them and should be proposed upstream, not kept on the Switch branch.
- The estimate: 4 us a kept draw is a target, not a measurement. Stage 1 says whether the replay's
  remaining costs (the platform's item, the device calls) allow it.
