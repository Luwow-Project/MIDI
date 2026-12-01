# MIDI
A small MIDI library for Luwow-Project.

This repository is not stand-alone. You must build it externally from within another
repository like https://github.com/Luwow-Project/Release-Libraries

## Project Overview

This project contains the sources for the Luwow MIDI library.

It talks to the operating system's MIDI API directly: WinMM on Windows, CoreMIDI on macOS, and ALSA on Linux. There are no other dependencies. On Linux, building it needs ALSA's development package (`libasound2-dev` on Debian and Ubuntu, `alsa-lib-devel` on Fedora). Note that WSL requires some 

Device ids come from the latest call to `getInputs` or `getOutputs`. Plug or unplug a device and enumerate again before opening one. Opening, sending, and receiving raise a Luau error when the operating system refuses.

## Library Documentation

### `midi.getInputs() -> { MidiDevice }`

Every port this program can receive from. A device has `id` and `name`.

### `midi.getOutputs() -> { MidiDevice }`

Every port this program can send to.

### `midi.openInput(id: string) -> MidiInput`

Opens an input. `input.received` is a signal (see the [Signal](https://github.com/Luwow-Project/Signal) library) that fires with a `buffer` for each MIDI message. The buffer starts with the status byte. A sysex runs from `0xF0` through `0xF7`. Realtime bytes such as timing clock are their own messages.

Reading `received` needs the [task](https://github.com/Luwow-Project/Task) library. The program stays alive while the input is open and `received` has been read, so call `input:close()` when you're done. Messages that arrive before a handler is connected are kept and delivered to it. The input is also closed when it's garbage collected.

### `midi.openOutput(id: string) -> MidiOutput`

Opens an output. `output:send(message)` sends one message, a `buffer` or a string of the same bytes. A channel message is its status byte plus its data bytes (`0x90, 60, 100` is note on, middle C, velocity 100). A sysex starts with `0xF0` and ends with `0xF7`.
