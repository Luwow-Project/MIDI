-- This is the type system for the MIDI API as it exists in C++ code.

local signal = require("@Luwow/signal")
type Signal<T...> = signal.Signal<T...>

--[=[
	A MIDI port the operating system can open.
	`id` comes from the latest `getInputs` or `getOutputs` and can change when devices are plugged in.
]=]
export type MidiDevice = {
	-- Passed to `openInput` or `openOutput`.
	id: string,
	-- The name the operating system reports.
	name: string,
}

--[=[
	An open MIDI input, from `midi.openInput`.
	Closed automatically when garbage collected.
]=]
export type MidiInput = {
	read id: string,
	read name: string,
	-- Whether `close` has been called.
	read closed: boolean,

	--[=[
		Fires with each MIDI message, one complete message per fire. The buffer starts with the
		status byte. Realtime messages are separate buffers, including ones that arrived inside a sysex.

		Reading it keeps the program alive until the input is closed, and needs the task library.
		Messages that arrive before the handler is connected are kept and delivered to it.
	]=]
	read received: Signal<buffer>,

	--[=[
		Closes the input. Closing twice does nothing. Messages stop, and the program can exit.
	]=]
	close: (self: MidiInput) -> (),
}

--[=[
	An open MIDI output, from `midi.openOutput`.
	Closed automatically when garbage collected.
]=]
export type MidiOutput = {
	read id: string,
	read name: string,
	read closed: boolean,

	--[=[
		Sends one MIDI message. A channel or system message is its status byte plus data bytes.
		A sysex starts with `0xF0` and ends with `0xF7`.

		@param message The message bytes.
	]=]
	send: (self: MidiOutput, message: buffer | string) -> (),

	--[=[
		Closes the output. Closing twice does nothing.
	]=]
	close: (self: MidiOutput) -> (),
}

local midi = {}

--[=[
	Lists MIDI inputs. An input is a port this program can receive from.

	@return The inputs, in the operating system's order.
]=]
function midi.getInputs(): { MidiDevice }
	return nil :: any
end

--[=[
	Lists MIDI outputs. An output is a port this program can send to.

	@return The outputs, in the operating system's order.
]=]
function midi.getOutputs(): { MidiDevice }
	return nil :: any
end

--[=[
	Opens a MIDI input. Ids come from `getInputs`.

	@param id The device id.
	@return The open input.
]=]
function midi.openInput(id: string): MidiInput
	return nil :: any
end

--[=[
	Opens a MIDI output. Ids come from `getOutputs`.

	@param id The device id.
	@return The open output.
]=]
function midi.openOutput(id: string): MidiOutput
	return nil :: any
end

return table.freeze(midi)
