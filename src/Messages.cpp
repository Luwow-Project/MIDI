#include "Messages.h"

namespace Luwow::Midi {

int fixedMessageLength(unsigned status) {
    if (status < 0x80 || status == 0xF0) return 0;
    if (status >= 0xF8) {
        // 0xF9 and 0xFD are undefined.
        if (status == 0xF9 || status == 0xFD) return 0;
        return 1;
    }
    if (status >= 0xF0) {
        switch (status) {
            case 0xF1: return 2; // MIDI time code quarter frame
            case 0xF2: return 3; // Song position
            case 0xF3: return 2; // Song select
            case 0xF6: return 1; // Tune request
            case 0xF7: return 1; // End of sysex, on its own
            default: return 0;   // 0xF4 and 0xF5 are undefined
        }
    }
    unsigned kind = status & 0xF0;
    if (kind == 0xC0 || kind == 0xD0) return 2;
    return 3;
}

std::string validateMessage(const uint8_t* data, size_t size) {
    if (!data || size == 0) return "MIDI message is empty";
    if (size > 1024 * 1024) return "MIDI message is larger than 1MB";

    unsigned status = data[0];
    if (status < 0x80) return "MIDI message must start with a status byte";

    if (status == 0xF0) {
        if (size < 2 || data[size - 1] != 0xF7) return "sysex must start with F0 and end with F7";
        for (size_t i = 1; i + 1 < size; ++i) {
            if (data[i] >= 0x80) return "sysex data bytes must be below 128";
        }
        return {};
    }

    int length = fixedMessageLength(status);
    if (length <= 0) return "unknown MIDI status";
    if (static_cast<int>(size) != length) return "MIDI message has the wrong number of bytes";
    for (size_t i = 1; i < size; ++i) {
        if (data[i] >= 0x80) return "MIDI data bytes must be below 128";
    }
    return {};
}

} // namespace Luwow::Midi
