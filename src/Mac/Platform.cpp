#include "Platform.h"
#include "Messages.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace Luwow::Midi {

namespace {

std::string cfToUtf8(CFStringRef value) {
    if (!value) return {};
    const char* fast = CFStringGetCStringPtr(value, kCFStringEncodingUTF8);
    if (fast) return fast;
    CFIndex length = CFStringGetLength(value);
    CFIndex bytes = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    if (bytes <= 1) return {};
    std::string text(static_cast<size_t>(bytes), '\0');
    if (!CFStringGetCString(value, text.data(), bytes, kCFStringEncodingUTF8)) return {};
    text.resize(std::strlen(text.c_str()));
    return text;
}

void checkStatus(OSStatus status, const char* action) {
    if (status == noErr) return;
    throw std::runtime_error(std::string(action) + " failed (OSStatus " + std::to_string(static_cast<int>(status)) + ")");
}

std::string endpointName(MIDIEndpointRef endpoint) {
    CFStringRef name = nullptr;
    OSStatus status = MIDIObjectGetStringProperty(endpoint, kMIDIPropertyDisplayName, &name);
    if (status != noErr || !name) {
        if (name) CFRelease(name);
        name = nullptr;
        MIDIObjectGetStringProperty(endpoint, kMIDIPropertyName, &name);
    }
    std::string text = cfToUtf8(name);
    if (name) CFRelease(name);
    return text;
}

// CoreMIDI unique ids stay with the endpoint across launches. Missing ones fall back to the index.
std::string endpointId(MIDIEndpointRef endpoint, ItemCount index) {
    SInt32 unique = 0;
    if (MIDIObjectGetIntegerProperty(endpoint, kMIDIPropertyUniqueID, &unique) == noErr) {
        return std::to_string(unique);
    }
    return "index:" + std::to_string(index);
}

bool sameId(MIDIEndpointRef endpoint, ItemCount index, const std::string& id) {
    return endpointId(endpoint, index) == id;
}

MIDIEndpointRef findEndpoint(const std::string& id, bool source) {
    ItemCount count = source ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations();
    for (ItemCount index = 0; index < count; ++index) {
        MIDIEndpointRef endpoint = source ? MIDIGetSource(index) : MIDIGetDestination(index);
        if (endpoint && sameId(endpoint, index, id)) return endpoint;
    }
    return 0;
}

std::vector<DeviceInfo> listEndpoints(bool source) {
    std::vector<DeviceInfo> devices;
    ItemCount count = source ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations();
    const char* fallback = source ? "MIDI input " : "MIDI output ";
    for (ItemCount index = 0; index < count; ++index) {
        MIDIEndpointRef endpoint = source ? MIDIGetSource(index) : MIDIGetDestination(index);
        if (!endpoint) continue;
        DeviceInfo device;
        device.id = endpointId(endpoint, index);
        device.name = endpointName(endpoint);
        if (device.name.empty()) device.name = fallback + device.id;
        devices.push_back(std::move(device));
    }
    return devices;
}

class MacInput : public InputPort {
public:
    MacInput(MIDIEndpointRef source, MessageHandler onMessage) : source(source), handler(std::move(onMessage)) {
        checkStatus(MIDIClientCreate(CFSTR("Luwow"), nullptr, nullptr, &client), "MIDIClientCreate");
        OSStatus status = MIDIInputPortCreate(client, CFSTR("input"), &MacInput::read, this, &port);
        if (status != noErr) {
            MIDIClientDispose(client);
            client = 0;
            checkStatus(status, "MIDIInputPortCreate");
        }
        status = MIDIPortConnectSource(port, source, nullptr);
        if (status != noErr) {
            MIDIPortDispose(port);
            MIDIClientDispose(client);
            port = 0;
            client = 0;
            checkStatus(status, "MIDIPortConnectSource");
        }
    }

    ~MacInput() override {
        stopped.store(true);
        if (port && source) MIDIPortDisconnectSource(port, source);
        {
            // An in-flight read uses the parser. Wait until it has returned.
            std::lock_guard<std::mutex> lock(callbackMutex);
        }
        if (port) MIDIPortDispose(port);
        if (client) MIDIClientDispose(client);
    }

    static void read(const MIDIPacketList* packets, void* refCon, void*) {
        auto* self = static_cast<MacInput*>(refCon);
        std::lock_guard<std::mutex> lock(self->callbackMutex);
        if (self->stopped.load()) return;
        const MIDIPacket* packet = &packets->packet[0];
        for (UInt32 i = 0; i < packets->numPackets; ++i) {
            self->parser.feed(packet->data, packet->length, [&](const uint8_t* data, size_t size) {
                try {
                    self->handler(data, size);
                } catch (...) {
                }
            });
            packet = MIDIPacketNext(packet);
        }
    }

private:
    MIDIEndpointRef source = 0;
    MIDIClientRef client = 0;
    MIDIPortRef port = 0;
    MessageHandler handler;
    StreamParser parser;
    std::mutex callbackMutex;
    std::atomic<bool> stopped{false};
};

class MacOutput : public OutputPort {
public:
    explicit MacOutput(MIDIEndpointRef destination) : destination(destination) {
        checkStatus(MIDIClientCreate(CFSTR("Luwow"), nullptr, nullptr, &client), "MIDIClientCreate");
        OSStatus status = MIDIOutputPortCreate(client, CFSTR("output"), &port);
        if (status != noErr) {
            MIDIClientDispose(client);
            client = 0;
            checkStatus(status, "MIDIOutputPortCreate");
        }
    }

    ~MacOutput() override {
        if (port) MIDIPortDispose(port);
        if (client) MIDIClientDispose(client);
    }

    void send(const uint8_t* data, size_t size) override {
        std::lock_guard<std::mutex> lock(mutex);
        // MIDIPacket's inline data is 256 bytes, so a long sysex needs a larger list than the struct.
        size_t listSize = offsetof(MIDIPacketList, packet) + offsetof(MIDIPacket, data) + size;
        std::vector<uint8_t> storage(listSize);
        auto* list = reinterpret_cast<MIDIPacketList*>(storage.data());
        MIDIPacket* packet = MIDIPacketListInit(list);
        packet = MIDIPacketListAdd(list, static_cast<ByteCount>(listSize), packet, 0, static_cast<ByteCount>(size), data);
        if (!packet) throw std::runtime_error("MIDI message is too large");
        checkStatus(MIDISend(port, destination, list), "MIDISend");
    }

private:
    MIDIEndpointRef destination = 0;
    MIDIClientRef client = 0;
    MIDIPortRef port = 0;
    std::mutex mutex;
};

} // namespace

std::vector<DeviceInfo> listInputs() {
    return listEndpoints(true);
}

std::vector<DeviceInfo> listOutputs() {
    return listEndpoints(false);
}

std::unique_ptr<InputPort> openInput(const std::string& id, MessageHandler handler) {
    MIDIEndpointRef source = findEndpoint(id, true);
    if (!source) throw std::runtime_error("device not found");
    return std::make_unique<MacInput>(source, std::move(handler));
}

std::unique_ptr<OutputPort> openOutput(const std::string& id) {
    MIDIEndpointRef destination = findEndpoint(id, false);
    if (!destination) throw std::runtime_error("device not found");
    return std::make_unique<MacOutput>(destination);
}

} // namespace Luwow::Midi
