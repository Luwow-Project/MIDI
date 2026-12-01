#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Luwow::Midi {

// Bytes in a complete channel or system message that starts with `status`, status included.
// 0 when `status` is not a message this library sends. Sysex (0xF0) is variable and also returns 0.
int fixedMessageLength(unsigned status);

// Empty when `data` is one message send() accepts: a channel or system message with its data bytes,
// or a sysex from 0xF0 through 0xF7. Otherwise a description of what's wrong with it.
std::string validateMessage(const uint8_t* data, size_t size);

// Splits a MIDI byte stream into complete messages. Realtime bytes (0xF8-0xFF) are their own
// messages even when they arrive inside a sysex. Running status is expanded, so every message
// this emits starts with a status byte.
class StreamParser {
public:
    template <typename Emit>
    void feed(const uint8_t* data, size_t size, Emit&& emit) {
        for (size_t i = 0; i < size; ++i) {
            uint8_t byte = data[i];

            // Realtime messages are one byte and don't change whatever message is in progress.
            if (byte >= 0xF8) {
                emit(&byte, 1);
                continue;
            }

            if (inSysex) {
                if (byte == 0xF7) {
                    pending.push_back(byte);
                    emit(pending.data(), pending.size());
                    pending.clear();
                    inSysex = false;
                    continue;
                }
                // A new status abandons the sysex. Feed it again as the start of the next message.
                if (byte >= 0x80) {
                    pending.clear();
                    inSysex = false;
                    --i;
                    continue;
                }
                pending.push_back(byte);
                if (pending.size() > MaxSysex) {
                    pending.clear();
                    inSysex = false;
                }
                continue;
            }

            if (byte == 0xF0) {
                inSysex = true;
                running = 0;
                pending.assign(1, byte);
                continue;
            }

            if (byte >= 0x80) {
                running = byte < 0xF0 ? byte : 0;
                begin(byte, emit);
                continue;
            }

            // A data byte continues the current message, or repeats the last channel status.
            if (pending.empty()) {
                if (running == 0) continue;
                begin(static_cast<uint8_t>(running), emit);
            }
            pending.push_back(byte);
            if (expected > 0 && static_cast<int>(pending.size()) >= expected) {
                emit(pending.data(), pending.size());
                pending.clear();
            }
        }
    }

private:
    static constexpr size_t MaxSysex = 1024 * 1024;

    template <typename Emit>
    void begin(uint8_t status, Emit&& emit) {
        pending.assign(1, status);
        expected = fixedMessageLength(status);
        if (expected <= 0) expected = 1;
        if (expected == 1) {
            emit(pending.data(), pending.size());
            pending.clear();
        }
    }

    int running = 0;
    int expected = 0;
    bool inSysex = false;
    std::vector<uint8_t> pending;
};

} // namespace Luwow::Midi
