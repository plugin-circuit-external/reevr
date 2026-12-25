# REEV-R

A WCLAP port of [REEV-R](https://github.com/tiagolr/reevr) by tilr (GPL-3.0, release v1.4.0). It is not an official build.

Build: `scripts/build-port.sh ../reevr` in `circuit-forge`. No submodules are needed.

## The default impulse response is another one

The original's `Hall Quad.flac` names Samplicity and Deltaworks Holding BV as its owners and comes without a licence. Here
`wclap/tools/make-hall.py` makes a file of that name: filtered noise that decays, with four channels like the original's. The
default sound therefore differs from the original's, and so do the presets, which all use the default.

## What works

`check-port.sh` passes. Tried by script in the kit's test page, without threads, in Chromium and partly in Firefox and WebKit:

- drawing patterns, painting with own paint patterns, the sequencer, switching patterns, the send pattern, undo
- choosing a folder of impulse responses and loading them, also a pair for true stereo: they are heard, and are in the state
- presets, importing and exporting patterns, the menus, scaling, resizing, the EQ and band displays
- the sidechain as audio trigger and for monitoring, MIDI output of the pattern as a controller and of trigger hits as notes
- following the host's tempo, stopped and playing; without a transport from the host the original's default tempo
- "Pat. Sync": with "4 Beats" at 60 bpm, patterns chosen by MIDI note and by click change on the beat, in the editor and in the
  module at the same time, with sync and MIDI trigger; by MIDI note also with the editor closed. While the host has stopped the
  audio they change after 0.3 s
- saving and loading the state, closing and reopening the editor

The sound was compared with the original's in native builds, both with the new default impulse response: all presets, also with
the sidechain, MIDI output and parameters, tempo and impulse responses that change while it plays, are the same bit for bit. So is the version without
threads, if both treat denormals alike.

## What doesn't

- Files can't be dropped on the editor. The chosen folder is forgotten when the editor closes, the loaded file isn't.
- Undo steps are lost when the editor closes: they live in the page.
- Impulse responses above 32 MB aren't loaded.
- Without threads the host's audio waits while an impulse response is loaded or its knobs are turned: 5 to 7 ms each time for
  the default one on an M-series Mac, more for long ones.
- As in the original, switching patterns and the audio trigger lock or allocate on the audio thread.

Not tested: the page in a native host, long sessions, listening to the CV output.

## What was changed

- Impulse responses: the module can't open the user's files, so the editor sends them, and `Impulse` also loads from memory.
- Threads: where the system starts none, the convolvers compute their tails in the audio thread, one per block, and the main
  thread loads the impulse response.
- What a second thread read while the first wrote it is now kept apart: settings of an impulse response that is loading, and the
  points of a pattern the editor replaces.
- State: a child `Embedded` holds the loaded file, changed paint patterns and the editor's size, which the original keeps in files.
  The rest is the original's format, and it reads our states.
- Samples of an impulse response that are no numbers (NaN) are silent.
- `REEVR_HEADLESS` leaves out the editor and the file dialogs, for `module.wasm`.

Patterns and the settings in the menus aren't parameters. `sync.h` describes how they travel between editor and module.

## Licences in the source tree

- FFTConvolver and the convolver from KlangFalter are GPL-3.0-or-later, AudioFFT is MIT, both by HiFi-LoFi.
- `RBJ` is a port of a part of `Effects/Tale/rbj_filter.jsfx-inc` in [TaleTN/JSFX](https://github.com/TaleTN/JSFX), Copyright (C)
  2012-2022 Theo Niessink (WTFPL 2).
- The band splitter is ported from a JSFX by LOSER and lewloiwc, the curves from SimpleSide, as the sources say.
