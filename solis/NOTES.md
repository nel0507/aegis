# rosesp — aimbot stability, 2026-12-06

## Symptom

`Solis.exe` → `client_runtime.exe` during a match: the aim works for the first
engagement or two, then either does nothing while the key is held or reacts
late, weakly and inconsistently. Restarting the client clears it.

## Root cause 1 — the control loop ran at the overlay's rate, not the game's

`UpdateAimbot` was called once per overlay iteration, and the main loop paces
itself to **240 Hz** (`1.0 / 240.0`, rosesp.cpp ~8153). `SendInput` only takes
effect when the game consumes mouse input, which happens **once per rendered
frame** — 30 to 144 Hz. The loop never waited for an acknowledgement: it read
the camera, computed a correction from that reading, sent it, then read the
*same* camera again a few milliseconds later and computed another correction
from the same stale error.

With the shipped config (`aim_gain 3.000`, `aim_smooth 1.000`, converted base
`= 3.0 * alpha` with `alpha = 1.0`), the limiter in `rosesp_logic::Axis` clamps
the step to the full pixel gap, so **each** of up to four iterations per game
frame re-sent the entire gap. The view was asked to travel four times the
distance it measured, crossed the target, and the next sample reported a large
error on the *other* side. That is the same failure the comment above
`AimLoopStep` describes ("thrown out of the FOV a second into a fight") — the
earlier fix corrected the arithmetic inside one step but not the rate it was
stepped at.

Two consequences, both visible in the telemetry:

* the aim point leaves `aimFov`, `PickAimTarget` returns `nullptr`, the lock is
  dropped, and the aim goes silent until a target wanders back into the FOV —
  "it stopped working";
* every one of those sign flips halves the per-axis guard
  (`rosesp_logic::Axis`, `guard * 0.5f`), and the guard only recovers while the
  error shrinks on *every* sample, which a strafing target never allows. Within
  a fight or two the guard sat on its `0.10` floor: six times weaker than the
  configured gain, for the rest of the match — "it behaves inconsistently".

Second, smaller defect in the same loop: a sign flip was treated as overshoot
even when the previous step had commanded nothing. A target that walks across
the crosshair flips the sign on its own and was charging the guard for it.

## Root cause 2 — a single failed heartbeat killed the client

`StartPayloadHeartbeatThread` (rosesp.cpp, `ROS_REQUIRE_KEYAUTH`) posts
`/api/check` every 5 minutes and called `ExitProcess(0)` when the POST failed
**for any reason** — timeout, DNS, a tower handover, a Vercel cold start. The
shipped `client_runtime.exe` is built with `-Release`, so that code is live in
production. Five minutes into a match, one dropped POST and the process is
gone: no message, no log line, no crash report.

## Fixes

`rosesp_logic.hpp`

* `AimSampleGate` — admits **one control step per distinct camera sample**
  (bitwise compare of `eye[3] + basis[9]`), and one retry once the sample has
  not moved for `kAimStallMs` (40 ms). The stall path is what keeps a swallowed
  command from stalling the aim for the rest of the round.
* `Axis` only charges a flip to the guard when `lastMove != 0`, i.e. when the
  loop actually commanded movement on the previous step.
* `kMinAimGuard = 0.25f` replaces the `0.10` floor — a light touch still
  reaches the target, and the loop can never be left six times weaker than the
  configured gain.
* `AimLoopState::lastDx/lastDy` carry the previous command; `AimLoopIdle`
  clears them.

`rosesp.cpp`

* `UpdateAimbot` builds the view signature, gates on `g_aimGate.Accept(...)`,
  measures `dt` between *accepted samples* (so smoothing is per game frame, not
  per overlay frame), and resets the gate only when the aim key is released or
  the aim is disabled.
* Cursor clamp: a relative `SendInput` move is discarded once the hidden cursor
  reaches a desktop edge. When the gate takes a **stall** retry *and* the error
  has not shrunk (≥ 90 % of the previous magnitude), `RecenterGameCursor()`
  puts the cursor back in the middle of the game's client rect before resending.
  It can only fire while commands are provably being swallowed, at most once a
  second, so a game that reads the cursor position never sees it.
* Telemetry line now carries `gate ok/stall/skip` and `recenter`, so the next
  report is a number instead of a description.
* Heartbeat: transport failures are counted and tolerated
  (`kMaxHeartbeatTransportFails = 6`); only an explicit `success:false` from the
  server ends the payload immediately.

## Verification

* `tests/build-tests.ps1` — **62 checks, 0 failed** (13 new: gate admission,
  stall retry, gap clamp, guard floor, flip-without-command).
* `.\build.ps1` — `/W4 /permissive-` clean. `.\build.ps1 -Release` — clean.
* `bin\client_runtime.exe`
  sha256 `01b00edff03377c6db609ec00525396af00526796a3acc40fb437cc31fcc3e64`.

The payload now writes `client.log` beside itself when it has no console (the
loader starts it with `CREATE_NO_WINDOW`), which is `%LOCALAPPDATA%\SolisLoader\client.log`
on a normal install. A terminal run still prints to the terminal.

## Not proven without a live match

The gate is verified as pure logic; the in-game effect (one correction per game
frame) needs one run with the log open. Read the once-per-second line:

```
aim key 0x05 held 1  cand 3  hit 1  err 41.0px  sent 912  fails 0  guard 1.00
  gate ok 906 stall 0 skip 18422  recenter 0
```

* `skip` climbing while `ok` climbs slowly = the gate is doing its job (~4:1
  against 240 Hz).
* `stall` climbing with `recenter` climbing = mouse commands were being
  swallowed by the cursor edge; the recentre is covering it.
* `guard` pinned at `0.25` after a fight = the loop is still overshooting, which
  would mean the game's sensitivity is far lower than one count per pixel.

## Scene capture — F8 (2026-12-09)

The three remaining gaps are all evidence gaps, and two of them are visual: does
a box land on an enemy, and does `rider_head` hold inside a vehicle. A box is
computed from a projection and drawn from the result, so a screenshot alone
cannot say which half was wrong, and a log line alone has no pixels to check.

`F8` writes a pair, from the same frame, into the folder holding `solis.ini`:

| File | Contents |
|---|---|
| `solis_capture_<stamp>.bmp` | the composited desktop region the overlay covers — game **and** overlay, i.e. what the eye sees |
| `solis_capture_<stamp>.txt` | stamp, overlay size, projection source, eye, basis right/up/forward, `box_height` / `rider_head` / `crouch_scale`, local id, the aim telemetry line, and every drawn rect |

The rects are recorded inside the draw loop immediately after `++g_lastOnScreen`,
not recomputed by the capture. The numbers are therefore the ones that produced
the pixels, by construction. The BMP is taken after `Present`, so the image holds
the frame those rects belong to.

Bounds: `kCaptureMaxRects = 512`, `kCaptureCooldownMs = 750` — holding the key
cannot fill the disk. A 1440p BMP is ~6 MB. The write happens on the render
thread; expect one frame of stutter per capture.

Reading a capture against its image:

* a rect that is offset *horizontally* from the figure = projection or aspect
  mismatch, not a height problem;
* a rect whose bottom sits above the feet = `kOriginFraction` / body-height
  mismatch;
* a rect that is right at range but drifts as the target moves = stale sample,
  and the frame order is the suspect, not the maths;
* inside a vehicle, compare the rider's head against `rider_head` in the txt: a
  head dot above the helmet wants a larger value, one on the chest wants a
  smaller one.

Both files carry the same stamp, so a pair can never be mismatched.


## 2026-12-09 � launched on the loading screen: no menu at all

**Symptom.** Open the loader, open ros64.exe, click LAUNCH CLIENT while the game
is still on its first loading splash. The loader reports the client starting and
nothing appears � no menu, no overlay, ever.

**Cause.** `Run()` treated "camera chain does not resolve" as fatal:

```cpp
if (!ResolveCamera(cam)) { printf("camera chain does not resolve..."); return 1; }
```

The splash has no camera chain, so the payload exited ~200 ms after launch. The
loader accepted that as a successful start (it waits 1.2 s for an exit and the
handshake had already happened), marked the session Running and, with
`close_on_launch`, shut itself down. The user was left with a game and no cheat,
and no obvious way to tell that the payload was already dead.

**Fix.** Startup waits for the chain instead of dying on it � polls every 400 ms
for up to 10 s, aborts only if ros64.exe itself goes away, and then starts anyway.
The main loop already handles a missing camera: it renders an empty frame and
retries every 16 ms (`camOrEntFailSinceMs` / `pendingLoadingReset`), which is
exactly the code path that covers loading screens mid-match. A late camera is
harmless; a dead process is not.

**Consequence worth keeping.** The camera chain is a *match readiness* probe, not
a startup requirement. Anything that wants "is the game actually playable yet"
should ask the loop, not refuse to start.
