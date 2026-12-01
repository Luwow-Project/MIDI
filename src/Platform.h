#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Luwow::Midi {

// A MIDI port the operating system can open. `id` is passed back to openInput or openOutput.
// Ids come from the latest enumeration and can change when devices are plugged in.
struct DeviceInfo {
    std::string id;
    std::string name;
};

// One complete MIDI message, including its status byte. Called on an operating-system thread.
// The bytes are only valid until the handler returns. The handler must not use the port.
using MessageHandler = std::function<void(const uint8_t* data, size_t size)>;

// An open input. Destroying it stops the stream and does not return until no handler is running.
class InputPort {
public:
    virtual ~InputPort() = default;
};

// An open output. send takes one complete message, status byte included.
class OutputPort {
public:
    virtual ~OutputPort() = default;
    virtual void send(const uint8_t* data, size_t size) = 0;
};

// Throws std::runtime_error when the operating system's MIDI API can't be used.
std::vector<DeviceInfo> listInputs();
std::vector<DeviceInfo> listOutputs();
std::unique_ptr<InputPort> openInput(const std::string& id, MessageHandler handler);
std::unique_ptr<OutputPort> openOutput(const std::string& id);

} // namespace Luwow::Midi
