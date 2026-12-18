# VI Emotes for PengVIn

A Fortnite-style emote wheel for GTA VI (build 1.0.2.1) on Linux, as a native
[PengVIn](https://iris.radicle.network/z2K8fticzSEZb5PF9YDFk2GHY3V3b.git) mod. It is a port of
[VI Emotes](https://github.com/skicarver522/VI-Emotes) by skicarver522, made for VISE on Windows: go
there for the Windows version.

The emotes' body animations are retargeted onto your character by the original's pose engine, with
their music, and the walking emotes let you move while dancing.

## Install

You need PengVIn, which brings the Rust and C++ compilers this builds with, and about 600 MB free.
Close the game, then:

```sh
./install.sh
```

It builds the mod, takes the animations, songs and icons from the original's v1.2 release (a 550 MB
download, checked against its checksum; a copy in `~/Downloads` or named by `VI_EMOTES_ZIP` is used
instead), and installs it into PengVIn's mods folder. Give another folder as its argument if you
keep mods elsewhere. Then switch **VI Emotes** on in the launcher's **Mods** page.

Running it again updates the mod and keeps its switch and settings. The download is kept in `~/.cache/vi-emotes-pengvin` for
that; delete it whenever you like.

## Controls

| Controller | Keyboard and mouse | |
| --- | --- | --- |
| Hold D-pad Left | Hold T | Open the wheel; let go to play |
| Right stick | Mouse, or 1-8 | Pick an emote |
| LB / RB | Mouse wheel, `,` `.` | Change page |
| B | 0 | Close without playing |
| X | R | Stop and reset, if your character gets stuck |
| Left stick | W A S D | Walk with the emotes marked W; other emotes end when you move |

The buttons, music volume and the other options are in **Pause > Settings > PengVIn > Mods**.

Not in this port yet: people nearby joining in, and the Office Chariot emote with its chair. The
mod hooks a game function that Villain Wear and Kerosene also hook, so use only one of them at a time.

## How it works

- `poseplug/src/plugin.cpp` and `scripts/` are the original's pose engine and wheel, changed where
  they are so updates from the original merge in. Changes in the script are marked `PengVIn:`.
- `pengvin/` runs the wheel script on Luau and gives it the game, input, drawing and music through
  PengVIn's mod interface. `pengvin/native/port.hpp` stands in for Windows and VISE when the pose
  engine is built, and `pengvin/vendor/pengvin-mod` is PengVIn's mod interface.
- `cd pengvin && cargo test --release` runs the tests. `pengvin/tests/plugin_test.cpp` checks the
  pose engine against your game file without starting it (see its first lines).
- `./release.sh <file.tar.gz>` writes the source release.

To take in an update of the original: `git fetch upstream && git merge upstream/main`, then change
`TAG` and `SHA256` in `install.sh` if it has a new release. Only `poseplug/src/plugin.cpp` and
`scripts/vi_emotes.luau` can conflict.

## Licence

The original is MIT (`LICENSE`). PengVIn's mod interface is GPL-3.0-or-later
(`pengvin/vendor/pengvin-mod/LICENSE`), so the built mod as a whole is GPL-3.0-or-later.
