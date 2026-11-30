# Changelog

All notable changes to freesp16, newest first. The release notes and the files of each version are on the
[releases page](https://github.com/freesp16/freesp16/releases). Releases are built from the `v<version>` tags.

## [0.2.1] - 2026-11-29

Needs [boot menu 1.3.0](https://github.com/freesp16/bootmenu/releases/tag/v1.3.0) or later for the POWER key and
AUTO STANDBY.

### Added
- **TAPE delay:** a new MODE option, DIGITAL or TAPE, on every delay slot (the Insert Delay and the SEND / MASTER
  Delay). With TAPE, a TIME change glides the read head to the new time, so the echo bends in pitch, and every repeat
  gets darker. It is kept in the slot's memory and saved with the project.
- **MUTE LED BRIGHTNESS** in UTILITY › PADS & STRIP: how bright a muted pad stays, from OFF (the default) through
  FAINT, LOW and MEDIUM to HIGH, in its track colour.

### Changed
- **POWER and AUTO STANDBY save first, and only then switch the unit off.** freesp16 writes the project, the
  preferences and the resume state and checks each write. The boot menu then unmounts the stick before it cuts the
  power. If a write fails, the project stays open and unsaved, the screen says why and the unit stays on. With a boot
  menu older than 1.3.0, POWER shows "Update Boot menu to enable safe power-off" and the unit stays on.
- **DIGITAL delay:** turning TIME crossfades to the new time over 16 ms instead of fading the echo out and back in, so
  a live TIME sweep no longer goes quiet.
- **Pads:** every track's pad lights, empty or not, and a muted track's pad is off in every pad mode, soloed or not. A
  pad that a solo elsewhere silences keeps a faint light, so a solo reads differently from a mute. The pads now flash
  as the sequencer plays them: the track's pad in PLAY / TRACK / MUTE, the pad of the step's note in SCALE and of its
  slice in SLICE.
- **TRACK pad mode** plays the pad's track as PLAY does, so a fill across several tracks with the strip's REPEAT works
  there too.
- **TRACKS** goes to HOME from every screen. On HOME it still opens TRACK SETTING.
- **HOME on a MIDI or AS-1 track** shows the MIDI NOTE row (NOTE, VELOCITY, LENGTH, NOTE2–4; the AS-1 plays one note,
  so it shows the first three). MOTION no longer lists NOTE2–4 lanes on AS-1 tracks.
- **Step and BAR keys:** the bar the step keys show is the same on every screen. SCENE, PATTERN and length modes take
  the step and BAR keys on SEQUENCE too. The BAR keys show the length and the playing bar in every key mode. In step
  entry, a step with locks breathes in the track colour and locks without a trigger show dim white.
- **SET SCALE AREA** moves one degree at a time, from −24 to +12, as the stock software stores it, instead of pages
  of 16. SET SCALE draws the whole map of 52 degrees with the 16 pads outlined; touch or drag it to move AREA. An AREA
  saved by 0.2.0 opens as no area.
- **Amp envelope:** ATTACK, HOLD and RELEASE follow the stock software's time table (HOLD 18 is 112.5 ms, ATTACK 127 is
  8 s). With sync on they count 1/16 notes ("2 ST"). The same knob positions give other times than in 0.2.0.
- **Screens:** the knob strip is 120 lpx tall and the content above it 24 lpx taller. The MIXER strips have compact
  OUT ASSIGN, SEND, PAN, MUTE and SOLO controls, so their meters are 336 lpx tall (204 before), for a finer fader.
  OUTPUT SETTING draws the same strip.

### Fixed
- **Live sampling takes are protected.** Swapping, pasting, deleting or importing a track or scene, or undoing and
  redoing one of these, can no longer replace a track that holds an unsaved take or a take still being recorded; a
  toast says why. OPEN and CREATE NEW wait until the live take is saved or discarded. UNLOAD takes the take off its own
  track and puts back the sample from before it. The UNSAVED TAKE badge and HOME's swap guard now work.
- SCALE pads recorded on a MIDI or AS-1 track replay the notes played, not NOTE 1.
- Holding a step key and turning a knob outside SEQUENCE, with bar 2 shown, locked a step of bar 1.
- Imported stock projects:
  - a hand-sliced sample keeps its manual slice points;
  - a MIDI step's VELOCITY is a lock (0 = OFF): a step with velocity 0 played at 100;
  - OFFSET counts 1/48 steps: a stock 1 was a whole 1/24 step late;
  - RETRIGGER SPEED uses the stock's nine speeds: 1/8 step played 1/4 (the three speeds freesp16 lacks go to the
    nearest one);
  - step locks 8 and 9 are LFO SPEED and LFO DEPTH, and the LFO, OFFSET and RETRIGGER locks also apply to MIDI and
    AS-1 tracks;
  - LFO destinations on track parameters (PLAYBACK, AMP, MIXER, MIDI NOTE / CC1 / CC2) are kept;
  - SCALE AREA and the amp envelope times are read as the stock stores them.

## [0.2.0] - 2026-11-29

The rewritten app. To update, copy the new `freesp16` over the old one: `freesp16-data/` stays, and OPEN imports
0.1.0 projects.

### Added
- **Projects:** OPEN lists and imports stock projects from the internal disk, a stock USB stick and 0.1.0 folders.
  SAVE AS PACKAGE writes a stock `.tpkg`, OPEN imports packages, and EXPORT SCENE / IMPORT SCENE copy a scene through
  stock `.scn` files.
- **AUDIO INPUT BPM:** BPM/QUANTIZE detects the tempo of the audio input. In UTILITY › SYNC, AUDIO IN SOURCE lets the
  transport follow the beat of the input.
- **PRO DJ LINK sync** and MIDI ports in UTILITY, as in the stock software.
- **SOURCE picker:** THRU and LIVE SAMPLING choose their input from a popup. A chip shows the source, and a ⚠ marks a
  source that is missing.
- **UTILITY pages:** TOUCH PANEL CALIBRATION and KEYBOARD MAP (desktop).
- **Patterns** can be 4 steps long. RENDER TO TRACK puts the rendered files on the free tracks.
- **External USB audio interface (experimental):** chosen by hand; the app always starts on the INTERNAL audio.
- **Linux desktop:** Wayland and X11 windows, touch screens (XInput2), JACK audio and MIDI, real-time through rtkit,
  and the window sized to the screen. A logind delay saves the project before the computer shuts down.

### Changed
- **A new core:** the engine, screens and hardware layer are rewritten.
- **Bigger text:** bigger, bolder text on every screen.
- **UTILITY:** a panel of category tiles, each opening its own settings page.
- **Mixer:** the touch fader reaches volume 127. FX SETTING › TYPE opens the MASTER/SEND FX page.
- **REPEAT:** a pad press plays on the pattern's grid. REC records pad hits on the step you heard.
- **Licence:** AGPL-3.0-only, or a commercial licence for those who cannot meet the AGPL's terms (see `LICENSING.md`).
  The CLAP SDK in `sdk/sp16-clap` is MIT. 0.1.0 stays GPL-3.0-or-later.

### Fixed
- **Analog filter:** the analog filter works, through its send/return loop.

### Not available yet
- PLUGIN tracks (CLAP plug-ins): built, but switched off until they are ready.
- A ready-made Linux build: build it from source.

## [0.1.0] - 2026-11-24

First release: a free replacement app for the TORAIZ SP-16, started from a USB stick through the boot menu, with
nothing written to the instrument's firmware. It follows the SP-16's workflow as described in the operating
instructions and the firmware 1.60 addendum: tracks, SLICE / SCALE pads, the step sequencer, scenes and patterns, the
ARRANGER, LIVE SAMPLING, RENDER AUDIO, the LFO, the touch strip, the effects (FX1 / FX2, SEND, MASTER), MIDI IN / OUT
and TORAIZ AS-1 tracks. It also opens SP-16 projects.

### Added (compared with the stock software)
- **The screen:** redrawn at 60 fps on the graphics chip, with live meters and playheads. The pads flash with every
  hit, sequencer hits included, and there is an optional CPU meter.
- **Motion:** with MOTION RECORD on, knob and touch strip moves are recorded into the pattern step by step. The MOTION
  page shows one lane per parameter: push the selector on a lane to zoom it, then redraw it with a finger or edit it
  step by step.
- **BYPASS:** in BYPASS mode, a tap on playback, the amp envelope or an effect switches it off and on, and the module
  keeps its BYPASS mark.
- **Mixer:** wider strips, with a live meter under every fader and a compact SEND / MASTER pair.
- **Mute and solo:** solo from the pads (hold MUTE and hit a pad). MUTE MODE is set per track: a mute stops either the
  sound or the steps. Every pattern keeps its own mutes, and a MUTE / SOLO badge shows in the status row.
- **Touch strip:** with REC armed, REPEAT hits are recorded onto the steps, at the pad's pitch for a SCALE pad. Strip
  moves are recorded as motion.
- **REC QUANTIZE (SAMPLING / EDIT):** a pad hit starts recording on the next beat or bar, and the same pad again drops
  the take.
- **Effects:** VINTAGE PITCH, a late-1970s harmonizer, works in every FX slot. A new, denser reverb works on the track
  inserts too.
- **Encoders:** a fast turn moves in bigger steps, a slow turn stays exact, and values never drift.
- **POWER button:** saves your work (unsaved changes too), mutes and switches the unit off. The next start reopens the
  project.
- **Projects:** saved without risk of a half-written file, autosaved in the background, and reopened at start.
- **Performance:** audio, MIDI and the pads run on their own CPU cores, ahead of the display.
- **Linux desktop:** the same app runs in an 800 × 480 window, built from source.

### Not available yet
- PRO DJ LINK sync, SAVE AS PACKAGE, EXPORT / IMPORT SCENE, AUDIO INPUT BPM, and a ready-made Linux build.

[0.2.1]: https://github.com/freesp16/freesp16/releases/tag/v0.2.1
[0.2.0]: https://github.com/freesp16/freesp16/releases/tag/v0.2.0
[0.1.0]: https://github.com/freesp16/freesp16/releases/tag/v0.1.0
