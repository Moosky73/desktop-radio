# Desktop Radio

Your own music as a station on the radio wheel, played through the game's own car audio. It works with any music
player that has media controls on Linux (MPRIS): Spotify, YouTube or any site in a browser, QBZ, Strawberry, VLC,
Elisa, and so on. Local files play too, through whichever of those players you use for them.

A mod for **PengVIn** (native Linux mods), for the Xbox build 1.0.2.1 of the game.

## Features

* **A station on the wheel**, "Desktop Radio", with the song's cover as its icon, and the song name and artist like
  the game's own stations.
* **Through the game's audio.** Your music comes out of the car's speakers like any station: the game's radio
  volume, the car's sound, ducking under dialogue, and when you get out with the engine running, the radio keeps
  playing in the car and fades as you walk away.
* **As loud as the game's stations.** Each song is measured while it plays and matched to the game's loudness, so
  a quiet YouTube video or a loud local file both sit level with the other stations. The player's own volume
  slider doesn't matter while the station plays.
* **Follows the radio.** Tune in and your player starts; tune away or turn the radio off and it pauses.
* **Player selection.** It follows whichever player is playing when you tune in (Automatic). **Ctrl+Alt+M** in game
  switches: Automatic, then each open player by name. The choice is remembered.
* **Skipping songs** while the station plays: **Ctrl+Shift+L** for the next song and **Ctrl+Shift+J** for the
  previous one on the keyboard, or hold d-pad left and press B / X on a controller (Circle / Square on a
  DualSense).
* **Leaves your desktop audio alone.** Nothing is re-routed: while the station plays, your player's own stream is
  turned down to -80 dB (silent) and recorded directly, then turned back up when you leave the station or quit the
  game. EasyEffects and other audio tools keep working as before.

## Install

1. Copy the `desktop-radio` folder into PengVIn's `mods` folder (`~/.local/share/PengVIn/mods/`).
2. In the PengVIn launcher, **Mods** tab: turn **Desktop Radio** on, and turn off any other radio mod (Spotify Radio,
   QBZ Radio and the like). Only one radio mod can be on at a time: they replace the same station.
3. Start your music player, then the game. Get in a car and tune to **Desktop Radio**.

Needs PipeWire (with WirePlumber) and D-Bus, which every current desktop has.

## Settings

`desktop_radio.toml` in the mod folder (every line explained there): album covers, loudness matching and its
target, controller skipping, and radios in the world.

The player choice is kept in PengVIn's data folder for the mod (`mods/.pengvin/data/desktop-radio/player.txt`):
`player = auto` or a player's id (`spotify`, `chromium`, `qbz`, `vlc`, ...).

## If something's wrong

* The mod's log: `desktop_radio.log` in the mod folder. Lines starting with `player:` are about your music player.
* **No sound in game, but the player plays:** check that the player shows up in your desktop's media controls (it
  needs MPRIS). Browsers need their media controls on (Chromium-based: on by default; Firefox:
  `media.hardwaremediakeys.enabled`).
* **The player stays very quiet after a crash:** start the game again (it puts the player's volume back from its
  journal), or pause and play in the player (a new stream starts at its normal volume).

## How it works

* **The station** is a copy of one of the game's stations, added to the wheel with its own name and icon.
* **The audio:** the game still streams one of its own songs for the copy (the "carrier"). The mod hooks the game's
  song decoder and, every audio tick (256 samples), replaces the carrier's freshly decoded audio with your
  player's. Everything after that is the game's own mixing: car, distance, volume, effects.
* **Your player's sound:** while the station plays, the mod clamps your player's PipeWire stream to -80 dB with
  PipeWire's channel-mix limits (which the desktop does not remember), links the stream to a private recording
  stream of its own and raises the recording back by 80 dB. The limits are written to a journal first, so a crash
  can be undone on the next start.
* **Loudness:** every game song carries a headroom value that the game takes off; the mod adds it back, then
  matches your song to -14 LUFS from its live measurement.

## Building from source

```bash
cd asi
cargo build --release --offline --features pengvin --target x86_64-unknown-linux-gnu
```

Needs Rust, a C++20 compiler and the development files of dbus-1, libpipewire-0.3, libcurl and OpenSSL. The
engine's tests use a private PipeWire and D-Bus, so nothing touches your desktop:

```bash
cmake -S asi/tests/backend -B build-tests -G Ninja && cmake --build build-tests && (cd build-tests && ctest)
```

The package to share is `package/` plus the built `libdesktop_radio.so` and this README, in a folder named
`desktop-radio`.

## Credits

* [GTA VI Spotify Radio](https://github.com/c4k3ss/GTA-VI-Spotify-Radio) by c4k3ss: the station, the audio hook,
  the song text, covers, dancing and loudness work. MIT license (`LICENSE`).
* Its QBZ fork for Linux, and Spotify Radio's player engine for PengVIn (`asi/backend`), GPL-3.0-or-later.

## License

Desktop Radio as a whole is distributed under the GNU General Public License, version 3 or later (`LICENSE-GPL`).
The parts from GTA VI Spotify Radio keep their MIT notice (`LICENSE`).
