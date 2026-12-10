# Solis loader — deck rebuild, 2026-12-06

Loader goes from `1.0.0` to `1.1.0`. Payload is untouched by this work.

## What the old loader was

`loader.cpp` was one 640-line file: a 460×340 OS-chrome window, a single column of
raw ImGui widgets, one global "status" string, and no history. Everything it knew
was on screen until it wasn't. Three concrete consequences:

* a failed `/api/init` was a dead end — no retry, no backoff, one button;
* every failure overwrote the last one, so a support report was "it said
  something and then closed";
* the login screen could not show the HWID, which is the one number a user with
  an activation problem has to send.

## What it is now

Frameless DWM window on the payload's own Neverlose shell (`nl_ui.hpp`), so the
loader and the client look like the same product.

**Structure**

| File | Role |
|---|---|
| `loader/loader_state.hpp` | `Stage`, `LoaderState`, `Snapshot`, `LogRing`, `Settings` + persistence |
| `loader/loader_ui.hpp` | the deck: shell, sidebar, five pages, returns `Action` |
| `loader/loader.cpp` | window, D3D11, workers, action handling |
| `loader/ui_smoke.cpp` | offscreen renderer for the deck (dev only) |
| `loader/build-ui-test.ps1` | builds + runs the renderer, writes `ui/*.bmp` |
| `loader/build-runtime-test.ps1` | same sources without the admin manifest |

`loader.cpp` no longer knows how anything looks; `loader_ui.hpp` no longer knows
how anything happens. The only shared surface is `solis::Snapshot` in and
`lui::Action` out.

**Behaviour added**

* Auto-login with the DPAPI-cached key (`auto_login`, on by default). The old
  loader pre-filled the field and waited for a click.
* Connection retry: 4 s steps, up to 5 attempts, countdown on screen, then a
  manual **Retry now**. Attempt counter resets on success.
* Auto-launch when the game process appears (`auto_launch`, off by default) and
  optional close-after-launch (`close_on_launch`, on by default).
* Activity page: 400-line ring, wall-clock stamps, copy-to-clipboard, clear.
* HWID on the login page, not just behind the Account tab, with a Copy button.
* Settings persisted to `%LOCALAPPDATA%\SolisLoader\loader.cfg`; window position
  and size restored, clamped so an unplugged monitor cannot strand the window.
* Single instance: a second launch focuses the first instead of opening a second
  session over the same cached payload.
* Per-monitor DPI (V2), fonts and style scaled with the monitor.
* `always_on_top` applied live through `SetWindowPos`.

**Still exactly as before**

* Payload update path: `/api/login` manifest → SHA-256 compare → authenticated
  `/api/download` → verify → swap. Unchanged.
* Session handoff through the inherited anonymous pipe. Unchanged.
* Self-update: upload a loader release whose version matches `kLoaderVersion` or
  the server answers `invalidver` and the loader replaces itself.

## Verification

* `.\build-loader.ps1` — `/W4 /permissive-`, zero warnings.
  `bin\Solis.exe`, sha256 `96ac2e17be7e9435b51421490401959c1a86d71b6c277f2e0be1332a67e17a01`.
* `loader\tests\build-version-tests.ps1` — comparator ordering (numeric, not
  lexicographic), used by the no-downgrade guard.
* No downgrade: if `/api/init` answers `invalidver` and the published loader
  release is *older* than the running build, the loader logs it and keeps
  running instead of replacing itself with the older binary.
* `.\loader\build-ui-test.ps1` — renders five deck states offscreen with ImGui's
  contract checks live; no assert, five BMPs in `loader/ui/`.
* `build-runtime-test.ps1` — the real `loader.cpp` launched as a normal process:
  window created, D3D11 swapchain up, deck rendered, process stable.
* `.\build.ps1` + `.\tests\build-tests.ps1` — payload unaffected, **62 checks,
  0 failed**.

## Release order (matters)

1. Build `bin\Solis.exe` (done above).
2. Upload it in `/admin` → Releases with **target `loader`** and version
   **exactly `1.1.0`** — the string in `loader_config.hpp`.
3. Existing `1.0.0` installs then get `invalidver`, download the new binary,
   verify the hash, replace themselves and relaunch.
4. Uploading it as `1.0.0` instead is a silent no-op for everyone already
   installed: `clientVer == srvVer` and `/api/init` returns success.

## Not proven here

No live licence run was performed on this machine (no key entered), so these are
unexercised: the post-login dashboard with real subscription data, the payload
download progress bar, auto-launch against a running game, and the self-update
swap. The rendering, layout, threading and startup path are verified.

## 1.1.1 — click and expiry fixes

* Drag band hands the window to the OS move loop once per press and clears the
  active id, so the button-up Windows eats inside that loop can no longer latch
  ImGui's left button down for the rest of the session. `ReconcileMouseButtons()`
  runs before `ImGui::NewFrame()` and reconciles held state against
  `GetAsyncKeyState`, so a focus change can no longer leave the deck dead.
* The page child no longer passes `NoScrollbar`: at the minimum window size the
  settings page is taller than the child, and a clipped child's widgets fall
  outside the clip rect and stop hit-testing.
* `detail::Expiry` mirrors the dashboard's `fmtDur` exactly — `Xd Yh`, `Xh Ym`,
  `Xm`, `Lifetime`, `Expired`. It printed hours only, so 27 minutes read `0h`.
* `clockSkewSec` is captured at login as `(expiry - timeleft) - localNow`, so the
  deck counts the same seconds the dashboard does.
* `CheckExpiryFormats()` in `ui_smoke.cpp` pins every shape the dashboard emits.

## 1.1.2 — accounts (reverted before release)

Built, deployed to `main` as `b38887b`, probe-verified on all four routes, then
reverted. Nothing in `1.2.0` depends on it; it is recorded here so the next person
does not rebuild it by accident.

What it added: `users` + `sessions.user_id`, `POST /api/register`,
`POST /api/account`, `/api/account/password`, `/api/account/revoke`, scrypt
password storage, per-account lockout, and a loader sign-in page with a
registration flow. The licence key was consumed once at signup and the account
authenticated every launch after.

Why it went: it replaced a single credential the user already had with two, and
the loader's job is to get out of the way of the client. The account layer also
made `/api/login` do two different things, which is the kind of branch that grows
a security bug in a year.

What was kept: `sessions.token` stores `sha256(raw token)` rather than the raw
token, so a database read yields nothing replayable. That came from the account
work and stays.

## 1.2.0 — licence-key only, premium deck

The account layer is gone. The key is the credential again, and the deck was
rebuilt around a single question: is this licence live, and can I launch?

**Server** (`solis-web`)

| Route | Role |
|---|---|
| `POST /api/init` | loader version gate + release metadata (unchanged) |
| `POST /api/login` | `key` + `hwid` only. `checkLicense()` rejects banned, expired and HWID-mismatched keys, then one session row is written and older sessions are revoked. Returns `app_version` / `app_sha256` / `download_url`. |
| `POST /api/check` | session heartbeat (unchanged) |
| `POST /api/logout` | revokes the session (unchanged) |
| `GET /api/download`, `/api/loader-download` | authenticated payload and loader bytes (unchanged) |

* `src/app/api/register/`, `src/app/api/account/`, `src/lib/account.ts`,
  `src/lib/account-schema.ts` deleted.
* `validateSession` in `src/lib/db.ts` is a digest lookup again — no `users` join,
  no suspension check, `ValidatedSession` lost `user_id` / `username` /
  `user_status`.
* `users` and `sessions.user_id` still exist in the live database. They are inert;
  dropping them needs the FK removed first, so `schema.sql` documents them as dead
  rather than migrating on a Friday.

**Loader**

Two shells, chosen by `view.authed`:

* **Activation** — full-bleed, no sidebar: emblem, `SOLIS` wordmark at 40 px, tracked
  `PRIVATE CLIENT ACCESS` tagline, key field, paste button, `ACTIVATE LICENSE`,
  remember toggle, and a status zone with a fixed height so the card never resizes
  between idle / working / failed. A radial accent bloom behind the wordmark is a
  stack of 13 concentric discs, because `ImDrawList` has no radial gradient.
* **Dashboard** — the Neverlose shell: three stat cards (plan, remaining time,
  client build), a status panel carrying the one control the page exists for, and
  a licence/machine strip. `LAUNCH CLIENT` is only ever enabled at
  `Stage::ReadyToLaunch` with the game running.

Everything else:

* `Snapshot` lost `username` and `AccountView`; gained `licenseKey` (masked),
  `savedKey`, `updateAvailable`, `latestVersion`. `loader_state.hpp` is still
  ImGui-free.
* `detail::MaskKey` — `SLS-7C41-90AE-2DD3-B186` → `SLS-****-****-****-B186`. The
  raw key never leaves the field: the worker copies it at start, the field is wiped
  on the frame after `/api/login` answers, and the deck only ever holds the mask.
  `CheckKeyMasking()` in `ui_smoke.cpp` pins the shapes.
* Cached key: DPAPI blob at `%LOCALAPPDATA%\SolisLoader\license.dat`. A rejected
  cached key deletes the blob so the next launch shows the form instead of failing
  twice. Sign-out deletes both `license.dat` and the `session.dat` leftover from
  the 1.1.2 build.
* `ClearSavedKey()` never touches `Settings::rememberKey`. "Use a different key" and
  "Clear saved key" mean forget *this* key; only the Settings toggle stops caching
  the next one. Early builds flipped the toggle too, which is how a machine ended up
  with `remember_key=0` and no key on relaunch.
* Settings are versioned: `loader.cfg` carries `settings_version`. `LoadSettings`
  leaves `version = 0` for a file written before the stamp existed, and
  `MigrateSettings` runs once on startup — it turns `rememberKey` back on (the old
  default-save bug could persist all-false), restamps the file, and writes it. Any
  future preference whose meaning changes gets its own branch there.
* `Stage::Launching` exists between `ReadyToLaunch` and `Running`. The launch worker
  reports three real steps through `progress` (0.15 session check, 0.55 spawn, 0.85
  window wait) and `LaunchOverlay` draws a blocking panel over the deck with those
  three ticked off, a spinner, a live status line and an elapsed counter. It is
  deliberately outside `StageIsBusy` so the page underneath does not also paint a
  working button.
* Restore state: with a cached key and `autoLogin` on, the activation screen shows
  a spinner and `Restoring your session` instead of flashing an empty field for the
  length of the round trip.
* Retry countdown now outranks the error text on the activation screen. It used to
  sit behind it, so the state that most needs a countdown showed only the raw
  WinHttp message.
* Page transitions: one transition clock drives both the activation→dashboard swap
  and sidebar page changes — a fade plus a 12 px slide, smoothstepped.
  `PrimaryButton` / `GhostButton` / `StatCard` / `StatusPill` / `Spinner` /
  `SweepBar` / `ProgressBar` are drawn, not composed from stock widgets.
* `lui::LoadDeckFonts` rasterises Museo 900 at 40 px and 18 px on top of the shell's
  faces, so the wordmark is not a stretched 26 px glyph.
* The shell window is pinned to `(0,0)`. `nl::BeginShell` draws its chrome from
  absolute coordinates, and a second window in the same context gets a cascaded
  position from ImGui — without the pin the topbar was clipped away and the sidebar
  nav overlapped the frame.
* `nl::Checkbox` puts its label at the left edge and its switch at the right edge of
  the available width, so the activation screen hosts it in a child the width of the
  card.
* Loader version `1.3.5`.

**Verified**

* `.\loader\build-loader.ps1` — `/W4 /permissive-`, zero warnings.
  `bin\Solis.exe`, 1681 KB, sha256
  `44340a8fa865be30897dd6f12bc7df1b6487d33d00640d8f2b31fdb672c66429`
  (1.3.5: settings migration, clear-key keeps remembering, launch overlay). Built
  but not uploaded — publish it in /admin → Releases (Target: Loader) when ready;
  `/api/init` still reports 1.3.4 until then.
* `.\build-loader-stage.ps1` — `/W4 /permissive-`, zero warnings.
  `bin\Solis-1.2.0.exe`, 1637.5 KB, sha256
  `d2704a5f4844a26dd0eff9c5e2f97a58c466e7d7f261fcf17797151c00310019`.
* `.\build-ui-test.ps1` — expiry and key-mask checks all pass; 15 deck states
  rendered offscreen with ImGui's contract checks live, including both shells at
  the 620x420 minimum, reviewed frame by frame.
* `solis-web` — `npx next build` clean after deleting `.next`; routes are
  `api/check`, `api/download`, `api/init`, `api/loader-download`, `api/login`,
  `api/logout`. Deployed (`e75d0eb`); `/api/register` and `/api/account` answer
  404, `/api/login` answers 401 to an unknown key.
* Payload untouched: `tests\build-tests.ps1`, 62 checks, 0 failed.

## 1.2.1 — activation screen trimmed

Two controls came off the activation screen.

* **Paste from clipboard removed.** Ctrl+V works in the field natively — ImGui's
  `InputText` handles the Windows paste message — so the button was a second door
  to the same room, and it was the only thing on the screen that could be wrong
  about the clipboard's contents. `Action::PasteKey` and `ReadClipboardText()` are
  gone with it.
* **HWID removed from the footer.** The machine id was the first thing a user
  screenshotted for support, which puts a persistent fingerprint of their PC on a
  public forum forever. It stays on Home behind the Copy button, where sharing it
  is a deliberate act.

Consequence, and it is deliberate: a user who cannot activate because the key is
bound to another machine no longer sees the id they need to send. If that turns
into support load, the fix is one line — append `v.hwid` to the error text only
when the server answers with an HWID mismatch, not unconditionally.

The footer is now the build number alone, and `kBlockH` dropped 355 → 325 so the
block stays centred without the paste row.

**Verified**: `build-loader-stage.ps1`, zero warnings, `bin\Solis-1.2.1.exe`
1634.5 KB, sha256 `7903597d6c014f6fd4bc65ac16c18156aaba504ffe88b401176a6b40ffeb0257`;
`build-ui-test.ps1`, all checks pass, 15 states re-rendered including 620x420.

## Release order (matters)

1. `solis-web` is already deployed, so `/api/login` is key-only again.
2. Upload `bin\Solis-1.2.1.exe` in `/admin` → Releases with **target `loader`**
   and version **exactly `1.2.1`** — the string in `loader_config.hpp`. `1.2.0`
   is already published; publishing over it with a new binary under the same
   version number would leave every install running a hash the server disagrees
   with.
3. Swap `bin\Solis.exe.next` into `bin\Solis.exe` only after the upload lands, so
   the binary kept locally is the one the server publishes.

**Deck notes worth keeping**

* `nl::BeginShell` draws from absolute coordinates and never sets a position. A
  second window in the same ImGui context gets a cascaded one from ImGui, so the
  shell is pinned to `(0,0)` before `BeginShell`. Without it the topbar is clipped
  away and the sidebar overlaps the frame.
* The page child must keep its scrollbar at 620x420: the settings page is taller
  than the child, and a clipped child's widgets fall outside the clip rect and stop
  hit-testing — the toggles simply stop accepting clicks.
* `nl::Checkbox` lays its label at the left edge and its switch at the right edge of
  `GetContentRegionAvail()`, so on the activation card it is hosted in a child the
  width of the card.
* The activation footer is dropped below 470 px of height. At the 420 px minimum
  the block runs to within 40 px of the frame and a footer would sit on the status
  line.

**Not proven here**: no live key was entered, so the first real activation is the
first end-to-end run of the key-only path — `/api/login`, payload sync, launch
gate. Rendering, layout, threading, masking and startup are verified.
