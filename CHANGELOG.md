# Changelog

Notable changes to VCD Player, release by release. Format loosely follows
[Keep a Changelog](https://keepachangelog.com/).

## [v1.2.0] - 2026-12-27

Video CDs play straight from a CD/DVD drive now, not just from their
images. That part is new and has mostly been tried on virtual drives so
far: if yours gives trouble, please open an issue.

This is everything that has changed since v1.1.0, the betas included.

### Added

- **File > Open from drive**: a disc in a CD/DVD drive plays with its
  menus, resume and disc information, like an image. Scratches are passed
  over, as a hardware player does, and for the next disc it's enough to
  put it in and press Play. The Flatpak has device access for this, and
  building VCD Player now takes libcdio (or `-DVCDPLAYER_CD_DRIVES=OFF`).
- When a disc goes missing in the middle of a video (taken out, or on a
  disk that was unplugged), playback stops and says so, and Play offers to
  go on from there once it's back.
- More discs and images play:
  - Video CD 1.0 discs (tracks named `MUSICnn.DAT`);
  - discs whose chapters or menus can't be read, or lead nowhere: their
    videos play one after the other;
  - whole-disc images whose `.cue` lists just `TRACK 01`;
  - images whose `.bin` was renamed, or is in a folder;
  - `.cue` files with an unquoted file name, with a `POSTGAP`, or saved in
    Windows' code page.

### Changed

- Menus and play lists follow the disc more closely:
  - a menu's clip whose loop count is 0 repeats until you choose, instead
    of freezing on its last frame after the first time;
  - a play list waits after each of its items, as slide shows need;
  - nothing goes on by itself under Pause.
- An item that can't be read is skipped, instead of leaving the player on
  a black screen, and a menu without its picture stays open to choose
  from.
- Without menus, playback goes on past tracks the `.cue` leaves out, and
  starts from the first one there is.
- A remote key that is held down counts once: it used to choose again in
  the menu that the first choice led to. Volume and zoom still go on.
- The digits work with Shift, as on a French keyboard.
- The remote panel's center ▶ ⏸ button can pause, too.
- Full screen is edge to edge on black, without the window's margins.
- Yes, No and OK are in Italian, too, when the program is.

### Fixed

- Playback:
  - small still pictures (a plain screen, a line of text) weren't shown,
    and the menu they belong to was black;
  - discs that measure their menus in another unit than usual were
    misread;
  - the old video went on playing behind a menu that has no picture, under
    "End of disc", or when another disc was opened;
  - a key pressed just as an item ended could skip the one it chose, and a
    digit typed just before a menu of ten choices or more timed out was
    lost;
  - a disc that ends in a play list or a clip stayed on "Playing", and
    Play did nothing; Prev after the end of a disc without menus still
    showed "End of disc".
- Opening something that isn't a `.cue` (the `.bin`, for one) read all of
  it into memory, and could crash.
- Recent discs on a disk that isn't plugged in were forgotten, and so was
  the place in a video if the window was closed while it was being opened.
- "CPU upscaling (sharpen)" did nothing.
- The picture was coarse after moving the window to a screen with another
  scale.
- The arrow keys stopped working as remote keys after a click on the
  remote panel or the seek bar.
- Full screen:
  - Escape didn't leave it after opening a menu from the keyboard;
  - going into it by the window manager's own shortcut left the menus and
    the panel showing;
  - a maximized window came back smaller from it, and quitting in it made
    the next launch start in it with the menus showing.
- A long disc name pushed half of the remote panel out of sight.
- The menu bar kept its colours when the system switched between light and
  dark, and the times by the progress bar were hard to read in light.
- "Screenshot saved" showed whether or not one was, and left an empty
  strip at the bottom of the window.
- The panel's status line stayed in the old language after switching.
- Disc information showed Video CD 1.1 as 1.0, and stray characters after
  names padded with zeros.
- Escape and the X in the title bar didn't close About.
- `DISC.CUE`, in capitals, didn't show in GNOME's open dialog.
- Linux: the desktop's media widget lost count after a seek, docks showed
  a generic icon, and the window could freeze for seconds when playback
  started, waiting for the desktop to keep the screen on.
- Packages:
  - the `.deb` couldn't be installed on Debian 13 and later Ubuntus;
  - Windows: menus and dialogs looked like Windows 95's, and uninstalling
    took `.cue` files away from the program they had belonged to;
  - the Flatpak couldn't be installed unless Flathub was set up already.
- Building on macOS failed to link with Homebrew's mpv 0.42.

## [v1.2.0-beta.3] - 2026-12-27

A third beta, with everything that a thorough review of the program
turned up. Playing from a drive still needs trying on real drives, with
real discs: problems with it are welcome as issues.

### Added

- The disc in a drive can be changed without opening it by hand: put the
  next one in and press Play. It used to be played with the chapters and
  menus of the one before.
- When a disc goes missing in the middle of a video (taken out, or on a
  disk that was unplugged), Play offers to go on from there once it's
  back.

### Changed

- "Open from drive" waits for a disc that was only just put in, instead of
  saying that there's none.
- A disc whose menus are damaged, or lead nowhere, plays its videos one
  after the other instead of ending.
- A remote key that is held down counts once: it used to choose again in
  the menu that the first choice led to. Volume and zoom still go on.
- The digits work with Shift, as on a French keyboard.
- Yes, No and OK are in Italian, too, when the program is.

### Fixed

- Discs in a drive:
  - a scratch that runs across the disc held playback up for minutes, and
    scratches where its chapters start had it take as long to open;
  - a drive that takes its time to get ready had parts of the disc left
    out, or all of it refused;
  - a scratch on the menu files or a directory cost all of it, not just
    what can't be read.
- Images: a `.bin` that was renamed, or is in a folder, is found from its
  `.cue`; `POSTGAP` is taken into account; `DISC.CUE` shows in the open
  dialog on every desktop.
- Menus: discs that measure their menus in another unit than usual were
  misread; Pause let some things go on by themselves; a disc that ends in
  a play list or a clip stayed on "Playing", and Play did nothing.
- A disc whose last or only video can't be read just said "End of disc".
- Where you left off was forgotten if you closed the window while the
  video was still being opened.
- "CPU upscaling (sharpen)" did nothing.
- The picture was coarse after moving the window to a screen with another
  scale.
- Escape didn't leave full screen after opening a menu from the keyboard,
  and going full screen by the window manager's own shortcut left the
  menus and the panel showing.
- A long disc name pushed half of the remote panel out of sight.
- The menu bar kept its colours when the system switched between light
  and dark, and the times by the progress bar were hard to read in light.
- Recent discs on a disk that isn't plugged in were forgotten.
- A screenshot that couldn't be saved was said to lack a picture, and a
  second one in the same second failed.
- Linux: the desktop's media widget lost count after a seek, docks showed
  a generic icon, and the window could freeze for seconds when playback
  started, waiting for the desktop to keep the screen on.
- Packages:
  - the `.deb` couldn't be installed on Debian 13 and later Ubuntus;
  - Windows: menus and dialogs looked like Windows 95's, and uninstalling
    took `.cue` files away from the program they had belonged to;
  - the Flatpak couldn't be installed unless Flathub was set up already.
- A beta says so in About, in its installer and in its package's version.

## [v1.2.0-beta.2] - 2026-12-26

A second beta, to replace the first: on Windows that one couldn't open any
disc in a drive. Playing from a drive is still being tried on real ones,
and problems with it are welcome as issues.

### Changed

- Menus and play lists follow the disc more closely:
  - a menu's clip whose loop count is 0 repeats until you choose, instead
    of freezing on its last frame after the first time;
  - a play list waits after each of its items, as slide shows need, and
    Pause holds that wait.
- Without menus, playback goes on past tracks the `.cue` leaves out, and
  starts from the first one there is.
- Full screen is edge to edge on black, without the window's margins.

### Fixed

- **Discs in a drive couldn't be opened at all on Windows** (nor on
  macOS) in v1.2.0-beta: every one was taken for a DVD, and would have
  been misread otherwise.
- Discs in a drive, everywhere:
  - opening one took far longer than needed, minutes with many tracks;
  - a wide scratch could hold playback up for minutes, with Stop and
    quitting waiting for it too, or end the track. It's now passed over in
    growing steps, and mpv reads 15 seconds ahead to cover for it;
  - after the computer was suspended, the video being played was cut short;
  - a scratch over the disc's chapters or menus had the whole disc
    refused: it now opens without them;
  - the drive menu froze the window while a drive was busy.
- Small still pictures (a plain screen, a line of text) weren't shown, and
  the menu they belong to was black.
- `.cue` files saved in Windows' code page, with an accented `.bin` name,
  failed to open. Opening something that isn't a `.cue` (the `.bin`, for
  one) read all of it into memory, and could crash.
- When nothing on the disc can be read, or it's taken out, playback stops
  and says so instead of staying on "Playing" over a black picture.
- A menu whose picture can't be read stays open to choose from.
- A video went on playing behind a menu that has no picture.
- Pressing a key just as an item ended could skip the one it chose. In a
  menu of ten choices or more, a digit typed just before it timed out was
  lost.
- A maximized window came back smaller from full screen, and quitting in
  full screen made the next launch start in it with the menus showing.
- "Screenshot saved" also showed when there was nothing to save, and left
  an empty strip at the bottom of the window. The screenshots folder is
  only created with the first one.
- The panel's status line stayed in the old language after switching.
- Disc information showed Video CD 1.1 as 1.0. Names padded with zeros
  showed stray characters.

## [v1.2.0-beta] - 2026-12-20

A beta: playing discs from a drive is new and still being tried on real
drives. Problems with it are welcome as issues.

### Added

- **File > Open from drive**: Video CDs played straight from a CD/DVD
  drive, through libcdio (a new build dependency). Resume and disc
  information work for them too; a scratched sector glitches the picture
  instead of skipping the rest of the track. The Flatpak now has device
  access for this.

### Removed

- CI: the optional automated PR review workflow (it needed an
  `ANTHROPIC_API_KEY` secret, which the repository never had).

### Fixed

- Whole-disc images with a minimal one-track `.cue` (just `TRACK 01`)
  played nothing; their video tracks are now found.
- Video CD 1.0 discs (tracks named `MUSICnn.DAT`) played nothing.
- `.cue` files naming the `.bin` without quotes failed to open.
- A disc item that can't be read no longer leaves the player stuck on a
  black screen: it's skipped and the disc carries on.
- Reaching the end of the disc from a menu or play list while a video was
  still playing left it playing under "End of disc".
- Opening another disc while one was playing let the old one play on
  behind the resume prompt, and for good if the new disc ended at once.
- Prev after the last track of a disc without menus started the previous
  track but still showed "End of disc".
- The remote panel's center ▶ ⏸ button can now pause.
- After clicking the remote panel or the seek bar, the arrow keys stopped
  working as remote keys.
- CI: the macOS build failed to link libmpv with Homebrew's mpv 0.42; the
  vendored libmpv fallback now also links on macOS.

## [v1.1.0] - 2026-11-14

### Added

- **Go to chapter** (Playback menu and right-click menu): every chapter of
  the disc with its real start time, read from the MPEG stream.
- **Resume where you left off**: reopening a disc closed in the middle of a
  video offers to continue from there.
- **File > Recent discs**.
- **Info > Disc information**: volume, album, format, PBC, tracks and their
  lengths, chapters.
- Karaoke channel selection under **Audio > Channels**: stereo, left only or
  right only (vocals on or off on karaoke discs).
- The screen no longer dims, locks or sleeps while a video plays.
- Media keys; on Linux, MPRIS integration (the desktop's media widget, lock
  screen, KDE Connect, `playerctl`).
- `.cue` file association on Linux (desktop entry) and Windows (installer).
- New packages: Windows installer, Linux Flatpak and `.deb` (Ubuntu 24.04+,
  Debian 13+), alongside the portable zip and the AppImage.

### Fixed

- A corrupt disc menu (PSD) whose nodes looped back on themselves with
  nothing to play crashed the player.
- Menu items pointing at a chapter past the end of its track (an
  inconsistent disc) were played as an empty stream; they're now skipped.
- Next/Previous did nothing on discs without PBC; they now change track.
- Discs without PBC never showed "Playing" in the remote panel.
- Windows: discs in folders with non-ASCII names (e.g. "Città") failed to
  open.
- Opening a disc that fails no longer blanks the title and status of the
  one still playing.
- A warning was logged on every item change.

## [v1.0.0] - 2026-11-14

### Added

- CI: CodeQL security analysis (every push/PR plus a weekly rescan),
  shellcheck for the `ci/` packaging scripts, and an optional automated
  PR review workflow (enabled by an `ANTHROPIC_API_KEY` secret).
- Disc images split into one `.bin` per track (multi-`FILE` `.cue`).
- Multi-digit menu numbers (menus with 10+ choices) and support for menus
  numbered from a base other than 1.
- Working Stop button; Play after Stop or at the end of the disc restarts
  it. Space toggles play/pause; clicking the seek bar jumps there.
- View toggles, volume and window size/position are remembered; the
  progress bar and time are shown by default.
- The UI starts in Italian on Italian systems.
- Unit tests for the disc-reading core, run in CI under ASan/UBSan.
- GPU upscaling presets under **Experimental > GPU upscaling**: Anime4K
  (cartoons, now with its artifact-removing Restore pass), FSRCNNX (live
  action), RAVU, AMD FSR and AMD CAS sharpening.

### Changed

- The window can be made much smaller (the remote panel scrolls when it
  doesn't fit), so it fits small or scaled laptop screens.
- Disc loading errors are shown in the UI language, with technical details
  underneath.

### Fixed

- PBC never advanced on its own: films didn't return to the menu, menu
  timeouts and play lists never moved on.
- Every video track started 2 seconds late and ran 2 seconds into the next
  one (and chapter points were off by as much) on images whose `.cue` has a
  `PREGAP`.
- Menus and play lists now follow the VCD timing rules: an item's repeat
  count, the wait before a timeout jumps, every item of a play list (only
  the first was played), and "play then continue" nodes that stopped
  playback instead of returning to the menu.
- Hardware (OpenGL) rendering showed the video upside down.
- Keyboard shortcuts stopped working in fullscreen.
- The menu bar could be unreadable (dark text on dark background) with the
  Breeze style when the KDE colour scheme couldn't be read.
- The picture stayed on screen after Stop.
- Corrupt or crafted disc images could crash the player or make it read
  past its buffers; they are now rejected with an error.
- `.cue` files saved with a UTF-8 BOM, naming the `.bin` with different
  case, or with a Windows path, failed to open; unsupported sector formats
  (e.g. `MODE2/2336`) are now reported instead of playing garbage.

- Linux/macOS: crash at startup (`mpv_create() failed`) on systems with a
  non-English locale that uses a decimal comma (Italian, German, French,
  ...).
- Linux AppImage: now runs natively on Wayland, with OpenGL, instead of
  falling back to XWayland.
- CI: macOS build moved off GitHub's retired `macos-14` runner; Windows x64
  build moved to MSYS2 UCRT64, since MSYS2 no longer ships mpv for MINGW64.

## [v0.1.0-alpha] - 2026-08-26

### Added

- About dialog (**Info** menu) and a dynamic window title showing the
  currently open disc/file.
- Multi-resolution app icon (16 to 512px), embedded as a Qt resource and
  used verbatim for the Linux AppImage's icon theme too.
- Hardware (OpenGL) render backend for mpv, alongside the existing
  Software one — GPU-accelerated decoding/scaling with automatic
  detection of known software rasterizers (llvmpipe, SwiftShader, ...) so
  "Automatic" never picks a backend known to misrender on them. Selectable
  under **Advanced > Rendering**.
- Experimental upscaling for VCD's low native resolution (352x288), under
  the **Experimental** menu:
  - AI upscaling via a bundled Anime4K GPU shader (MIT-licensed, GPU/OpenGL
    backend only).
  - CPU upscaling (sharpening pass on top of mpv's software scaler).
- Lint CI workflow: `clang-format`, `clang-tidy`, and `actionlint` checks
  on every PR, plus `.clang-format`/`.clang-tidy` configs (existing source
  reformatted to match).
- macOS CI job (build-only sanity check, not packaged/released).
- Issue templates, a PR template, and CODEOWNERS.
- Dependabot config to keep GitHub Actions versions current.

### Changed

- Remote-control panel simplified: zoom and screenshot moved out of it
  (they stay in the menu bar / right-click context menu, with their
  keyboard shortcuts) to keep the panel focused on disc navigation.
- CI/CD pipeline hardened: pinned action versions, least-privilege
  `permissions`, concurrency cancellation for superseded runs, per-job
  timeouts, `ccache` on Windows/Linux/macOS, cached `linuxdeploy` downloads,
  fail-loudly if packaging produces no artifact, auto-generated release
  notes.

### Fixed

- Windows arm64 packaging hanging indefinitely: `ldd` was actually
  executing the built GUI executable to resolve its imports, blocking on
  its event loop. Dependency resolution now reads the PE import table
  statically (`objdump -p`) instead.
- Linux AppImage packaging rejecting the app icon (wrong resolution) —
  now ships a proper multi-resolution hicolor icon set instead of a single
  resized image.
- Various earlier CI-only issues: missing `Qt6LinguistTools` CMake package
  on Ubuntu, lost executable bit on `ci/*.sh` after checkout, CI not
  triggering on pushes to `master`.

## [v0.0.1] - 2026-07-31

Initial public release: cross-platform (Windows x64/arm64, Linux
x86_64/arm64) VCD player with full PBC menu support, built with Qt6 and
libmpv.
