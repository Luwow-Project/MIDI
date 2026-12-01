#include "Platform.h"
#include "Messages.h"

#include <windows.h>
#include <mmsystem.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace Luwow::Midi {

namespace {

std::string wideToUtf8(const wchar_t* text) {
    if (!text || !*text) return {};
    int bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) return {};
    std::string utf8(static_cast<size_t>(bytes - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8.data(), bytes, nullptr, nullptr);
    return utf8;
}

std::string mmError(MMRESULT result, bool input) {
    char text[MAXERRORLENGTH] = {};
    MMRESULT looked = input ? midiInGetErrorTextA(result, text, MAXERRORLENGTH) : midiOutGetErrorTextA(result, text, MAXERRORLENGTH);
    if (looked == MMSYSERR_NOERROR && text[0] != '\0') return text;
    return "error " + std::to_string(result);
}

// Device ids are the indexes from the latest enumeration.
bool parseDeviceId(const std::string& id, UINT& device) {
    if (id.empty()) return false;
    char* end = nullptr;
    unsigned long value = std::strtoul(id.c_str(), &end, 10);
    if (end == id.c_str() || !end || *end != '\0') return false;
    device = static_cast<UINT>(value);
    return true;
}

class WinInput : public InputPort {
public:
    WinInput(UINT device, MessageHandler onMessage) : handler(std::move(onMessage)) {
        MMRESULT result = midiInOpen(&handle, device, reinterpret_cast<DWORD_PTR>(&WinInput::callback), reinterpret_cast<DWORD_PTR>(this), CALLBACK_FUNCTION);
        if (result != MMSYSERR_NOERROR) throw std::runtime_error(mmError(result, true));

        try {
            // Two buffers, so the driver can fill one while the other is handed back. 32KB covers a normal sysex.
            buffers.resize(2);
            for (SysexBuffer& buffer : buffers) {
                buffer.bytes.resize(32768);
                buffer.header.lpData = buffer.bytes.data();
                buffer.header.dwBufferLength = static_cast<DWORD>(buffer.bytes.size());
                result = midiInPrepareHeader(handle, &buffer.header, sizeof(MIDIHDR));
                if (result != MMSYSERR_NOERROR) throw std::runtime_error(mmError(result, true));
                result = midiInAddBuffer(handle, &buffer.header, sizeof(MIDIHDR));
                if (result != MMSYSERR_NOERROR) throw std::runtime_error(mmError(result, true));
            }
            result = midiInStart(handle);
            if (result != MMSYSERR_NOERROR) throw std::runtime_error(mmError(result, true));
        } catch (...) {
            stopping.store(true);
            midiInReset(handle);
            midiInClose(handle);
            handle = nullptr;
            throw;
        }
    }

    ~WinInput() override {
        // Set before reset so the buffers it returns aren't queued again.
        stopping.store(true);
        if (!handle) return;
        midiInReset(handle);
        midiInStop(handle);
        for (SysexBuffer& buffer : buffers) {
            midiInUnprepareHeader(handle, &buffer.header, sizeof(MIDIHDR));
        }
        midiInClose(handle);
        handle = nullptr;
    }

    static void CALLBACK callback(HMIDIIN, UINT message, DWORD_PTR instance, DWORD_PTR param, DWORD_PTR) {
        auto* self = reinterpret_cast<WinInput*>(instance);
        try {
            if (message == MIM_DATA) {
                if (self->stopping.load()) return;
                uint32_t packed = static_cast<uint32_t>(param);
                uint8_t status = static_cast<uint8_t>(packed & 0xFF);
                int length = fixedMessageLength(status);
                if (length <= 0) return;
                uint8_t bytes[3] = {
                    status,
                    static_cast<uint8_t>((packed >> 8) & 0xFF),
                    static_cast<uint8_t>((packed >> 16) & 0xFF),
                };
                self->handler(bytes, static_cast<size_t>(length));
            } else if (message == MIM_LONGDATA) {
                auto* header = reinterpret_cast<MIDIHDR*>(param);
                if (!header) return;
                if (header->dwBytesRecorded > 0 && !self->stopping.load()) {
                    self->handler(reinterpret_cast<const uint8_t*>(header->lpData), header->dwBytesRecorded);
                }
                if (!self->stopping.load()) midiInAddBuffer(self->handle, header, sizeof(MIDIHDR));
            }
        } catch (...) {
        }
    }

private:
    struct SysexBuffer {
        MIDIHDR header{};
        std::vector<char> bytes;
    };

    MessageHandler handler;
    HMIDIIN handle = nullptr;
    std::vector<SysexBuffer> buffers;
    std::atomic<bool> stopping{false};
};

// The bytes of a sysex stay allocated until the driver reports it finished.
struct LiveSysex {
    MIDIHDR header{};
    std::vector<char> bytes;
};

class WinOutput : public OutputPort {
public:
    explicit WinOutput(UINT device) {
        done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!done) throw std::runtime_error("could not create a MIDI event");
        MMRESULT result = midiOutOpen(&handle, device, reinterpret_cast<DWORD_PTR>(&WinOutput::callback), reinterpret_cast<DWORD_PTR>(this), CALLBACK_FUNCTION);
        if (result != MMSYSERR_NOERROR) {
            CloseHandle(done);
            done = nullptr;
            throw std::runtime_error(mmError(result, false));
        }
    }

    ~WinOutput() override {
        std::lock_guard<std::mutex> lock(mutex);
        finishSysex();
        if (active) abandon(std::move(active));
        if (handle) {
            midiOutReset(handle);
            midiOutClose(handle);
            handle = nullptr;
        }
        if (done) {
            CloseHandle(done);
            done = nullptr;
        }
    }

    void send(const uint8_t* data, size_t size) override {
        std::lock_guard<std::mutex> lock(mutex);
        if (size <= 3 && data[0] != 0xF0) {
            DWORD packed = data[0];
            if (size > 1) packed |= static_cast<DWORD>(data[1]) << 8;
            if (size > 2) packed |= static_cast<DWORD>(data[2]) << 16;
            MMRESULT result = midiOutShortMsg(handle, packed);
            if (result != MMSYSERR_NOERROR) throw std::runtime_error(mmError(result, false));
            return;
        }

        finishSysex();
        if (active) throw std::runtime_error("the previous sysex has not finished");

        active = std::make_unique<LiveSysex>();
        active->bytes.assign(reinterpret_cast<const char*>(data), reinterpret_cast<const char*>(data) + size);
        active->header.lpData = active->bytes.data();
        active->header.dwBufferLength = static_cast<DWORD>(size);
        active->header.dwBytesRecorded = static_cast<DWORD>(size);

        MMRESULT result = midiOutPrepareHeader(handle, &active->header, sizeof(MIDIHDR));
        if (result != MMSYSERR_NOERROR) {
            active.reset();
            throw std::runtime_error(mmError(result, false));
        }
        ResetEvent(done);
        result = midiOutLongMsg(handle, &active->header, sizeof(MIDIHDR));
        if (result != MMSYSERR_NOERROR) {
            midiOutUnprepareHeader(handle, &active->header, sizeof(MIDIHDR));
            active.reset();
            throw std::runtime_error(mmError(result, false));
        }
        if (WaitForSingleObject(done, 5000) != WAIT_OBJECT_0) {
            throw std::runtime_error("timed out sending sysex");
        }
        finishSysex();
    }

    static void CALLBACK callback(HMIDIOUT, UINT message, DWORD_PTR instance, DWORD_PTR, DWORD_PTR) {
        if (message != MOM_DONE) return;
        auto* self = reinterpret_cast<WinOutput*>(instance);
        if (self->done) SetEvent(self->done);
    }

private:
    // Unprepares a sysex the driver has finished. One that is still in flight stays put:
    // freeing it while the driver holds the pointer would crash.
    void finishSysex() {
        if (!active || (active->header.dwFlags & MHDR_DONE) == 0) return;
        midiOutUnprepareHeader(handle, &active->header, sizeof(MIDIHDR));
        active.reset();
    }

    static void abandon(std::unique_ptr<LiveSysex> sysex) {
        static std::mutex abandonedMutex;
        static std::vector<std::unique_ptr<LiveSysex>> abandoned;
        std::lock_guard<std::mutex> lock(abandonedMutex);
        abandoned.push_back(std::move(sysex));
    }

    HMIDIOUT handle = nullptr;
    HANDLE done = nullptr;
    std::mutex mutex;
    std::unique_ptr<LiveSysex> active;
};

template <typename Caps, typename Count, typename GetCaps>
std::vector<DeviceInfo> listDevices(Count count, GetCaps getCaps, const char* fallback) {
    std::vector<DeviceInfo> devices;
    UINT total = count();
    for (UINT index = 0; index < total; ++index) {
        Caps caps{};
        if (getCaps(index, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
        DeviceInfo device;
        device.id = std::to_string(index);
        device.name = wideToUtf8(caps.szPname);
        if (device.name.empty()) device.name = std::string(fallback) + " " + device.id;
        devices.push_back(std::move(device));
    }
    return devices;
}

} // namespace

std::vector<DeviceInfo> listInputs() {
    return listDevices<MIDIINCAPSW>(midiInGetNumDevs, midiInGetDevCapsW, "MIDI input");
}

std::vector<DeviceInfo> listOutputs() {
    return listDevices<MIDIOUTCAPSW>(midiOutGetNumDevs, midiOutGetDevCapsW, "MIDI output");
}

std::unique_ptr<InputPort> openInput(const std::string& id, MessageHandler handler) {
    UINT device = 0;
    if (!parseDeviceId(id, device) || device >= midiInGetNumDevs()) {
        throw std::runtime_error("device not found");
    }
    return std::make_unique<WinInput>(device, std::move(handler));
}

std::unique_ptr<OutputPort> openOutput(const std::string& id) {
    UINT device = 0;
    if (!parseDeviceId(id, device) || device >= midiOutGetNumDevs()) {
        throw std::runtime_error("device not found");
    }
    return std::make_unique<WinOutput>(device);
}

} // namespace Luwow::Midi
