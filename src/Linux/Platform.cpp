#include "Platform.h"

#include <alsa/asoundlib.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace Luwow::Midi {

namespace {

std::string alsaError(int code) {
    return snd_strerror(code);
}

void checkAlsa(int result, const char* action) {
    if (result >= 0) return;
    throw std::runtime_error(std::string(action) + ": " + alsaError(result));
}

class Sequencer {
public:
    Sequencer(int mode, int flags) {
        checkAlsa(snd_seq_open(&handle, "default", mode, flags), "could not open the ALSA sequencer");
        snd_seq_set_client_name(handle, "Luwow");
    }

    ~Sequencer() {
        if (handle) snd_seq_close(handle);
    }

    Sequencer(const Sequencer&) = delete;
    Sequencer& operator=(const Sequencer&) = delete;

    snd_seq_t* get() const { return handle; }

private:
    snd_seq_t* handle = nullptr;
};

// "client:port", the ALSA address of a port other programs can subscribe to.
bool parseAddress(const std::string& id, int& client, int& port) {
    auto colon = id.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= id.size()) return false;
    auto number = [](const std::string& text, int& value) {
        char* end = nullptr;
        long parsed = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || !end || *end != '\0' || parsed < 0 || parsed > 65535) return false;
        value = static_cast<int>(parsed);
        return true;
    };
    return number(id.substr(0, colon), client) && number(id.substr(colon + 1), port);
}

// Inputs are ports we can subscribe to and read. Outputs are ports we can subscribe to and write.
std::vector<DeviceInfo> listPorts(unsigned capability) {
    Sequencer sequencer(SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK);
    snd_seq_t* seq = sequencer.get();
    int self = snd_seq_client_id(seq);

    snd_seq_client_info_t* clientInfo;
    snd_seq_port_info_t* portInfo;
    snd_seq_client_info_alloca(&clientInfo);
    snd_seq_port_info_alloca(&portInfo);

    const unsigned midiType = SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_SYNTHESIZER
        | SND_SEQ_PORT_TYPE_APPLICATION | SND_SEQ_PORT_TYPE_SOFTWARE | SND_SEQ_PORT_TYPE_PORT
        | SND_SEQ_PORT_TYPE_HARDWARE;

    std::vector<DeviceInfo> devices;
    snd_seq_client_info_set_client(clientInfo, -1);
    while (snd_seq_query_next_client(seq, clientInfo) >= 0) {
        int client = snd_seq_client_info_get_client(clientInfo);
        if (client == SND_SEQ_CLIENT_SYSTEM || client == self) continue;

        snd_seq_port_info_set_client(portInfo, client);
        snd_seq_port_info_set_port(portInfo, -1);
        while (snd_seq_query_next_port(seq, portInfo) >= 0) {
            unsigned caps = snd_seq_port_info_get_capability(portInfo);
            if ((caps & capability) != capability || (caps & SND_SEQ_PORT_CAP_NO_EXPORT) != 0) continue;
            if ((snd_seq_port_info_get_type(portInfo) & midiType) == 0) continue;

            DeviceInfo device;
            device.id = std::to_string(client) + ":" + std::to_string(snd_seq_port_info_get_port(portInfo));
            const char* clientName = snd_seq_client_info_get_name(clientInfo);
            const char* portName = snd_seq_port_info_get_name(portInfo);
            device.name = std::string(clientName ? clientName : "MIDI") + ": " + (portName ? portName : device.id);
            devices.push_back(std::move(device));
        }
    }
    return devices;
}

void emitByte(const MessageHandler& handler, uint8_t status) {
    handler(&status, 1);
}

void emitChannel(const MessageHandler& handler, uint8_t status, int data1, int data2, int size) {
    uint8_t bytes[3] = {
        status,
        static_cast<uint8_t>(data1 & 0x7F),
        static_cast<uint8_t>(data2 & 0x7F),
    };
    handler(bytes, static_cast<size_t>(size));
}

void dispatch(const snd_seq_event_t* event, const MessageHandler& handler) {
    unsigned channel = event->data.note.channel & 0x0F;
    switch (event->type) {
        case SND_SEQ_EVENT_NOTEON:
            emitChannel(handler, static_cast<uint8_t>(0x90 | channel), event->data.note.note, event->data.note.velocity, 3);
            break;
        case SND_SEQ_EVENT_NOTEOFF:
            emitChannel(handler, static_cast<uint8_t>(0x80 | channel), event->data.note.note, event->data.note.velocity, 3);
            break;
        case SND_SEQ_EVENT_KEYPRESS:
            emitChannel(handler, static_cast<uint8_t>(0xA0 | channel), event->data.note.note, event->data.note.velocity, 3);
            break;
        case SND_SEQ_EVENT_CONTROLLER:
            emitChannel(handler, static_cast<uint8_t>(0xB0 | channel), event->data.control.param, event->data.control.value, 3);
            break;
        case SND_SEQ_EVENT_PGMCHANGE:
            emitChannel(handler, static_cast<uint8_t>(0xC0 | channel), event->data.control.value, 0, 2);
            break;
        case SND_SEQ_EVENT_CHANPRESS:
            emitChannel(handler, static_cast<uint8_t>(0xD0 | channel), event->data.control.value, 0, 2);
            break;
        case SND_SEQ_EVENT_PITCHBEND: {
            int bend = event->data.control.value + 8192;
            if (bend < 0) bend = 0;
            if (bend > 16383) bend = 16383;
            emitChannel(handler, static_cast<uint8_t>(0xE0 | channel), bend & 0x7F, (bend >> 7) & 0x7F, 3);
            break;
        }
        case SND_SEQ_EVENT_SYSEX:
            if (event->data.ext.ptr && event->data.ext.len > 0) {
                handler(static_cast<const uint8_t*>(event->data.ext.ptr), static_cast<size_t>(event->data.ext.len));
            }
            break;
        case SND_SEQ_EVENT_QFRAME:
            emitChannel(handler, 0xF1, event->data.control.value, 0, 2);
            break;
        case SND_SEQ_EVENT_SONGPOS: {
            int position = event->data.control.value;
            emitChannel(handler, 0xF2, position & 0x7F, (position >> 7) & 0x7F, 3);
            break;
        }
        case SND_SEQ_EVENT_SONGSEL:
            emitChannel(handler, 0xF3, event->data.control.value, 0, 2);
            break;
        case SND_SEQ_EVENT_TUNE_REQUEST: emitByte(handler, 0xF6); break;
        case SND_SEQ_EVENT_CLOCK: emitByte(handler, 0xF8); break;
        case SND_SEQ_EVENT_START: emitByte(handler, 0xFA); break;
        case SND_SEQ_EVENT_CONTINUE: emitByte(handler, 0xFB); break;
        case SND_SEQ_EVENT_STOP: emitByte(handler, 0xFC); break;
        case SND_SEQ_EVENT_SENSING: emitByte(handler, 0xFE); break;
        case SND_SEQ_EVENT_RESET: emitByte(handler, 0xFF); break;
        default: break;
    }
}

// Closed when the owner is destroyed, including when a constructor fails after creating it.
struct WakePipe {
    int fds[2] = {-1, -1};

    WakePipe() {
        if (pipe(fds) != 0) throw std::runtime_error("could not create a MIDI wake pipe");
        fcntl(fds[0], F_SETFD, FD_CLOEXEC);
        fcntl(fds[1], F_SETFD, FD_CLOEXEC);
        fcntl(fds[1], F_SETFL, O_NONBLOCK);
    }

    ~WakePipe() {
        if (fds[0] >= 0) ::close(fds[0]);
        if (fds[1] >= 0) ::close(fds[1]);
    }

    WakePipe(const WakePipe&) = delete;
    WakePipe& operator=(const WakePipe&) = delete;
};

class AlsaInput : public InputPort {
public:
    AlsaInput(int client, int devicePort, MessageHandler onMessage)
        : sequencer(SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK), handler(std::move(onMessage)) {
        snd_seq_t* seq = sequencer.get();
        port = snd_seq_create_simple_port(seq, "input",
            SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (port < 0) throw std::runtime_error(std::string("could not create an ALSA port: ") + alsaError(port));
        checkAlsa(snd_seq_connect_from(seq, port, client, devicePort), "could not connect to the MIDI port");
        if (snd_seq_poll_descriptors_count(seq, POLLIN) <= 0) {
            throw std::runtime_error("the ALSA sequencer has no input descriptor");
        }
        reader = std::thread([this] { loop(); });
    }

    ~AlsaInput() override {
        running.store(false);
        char wake = 1;
        ssize_t wrote = ::write(wakePipe.fds[1], &wake, 1);
        (void)wrote;
        if (reader.joinable()) reader.join();
    }

    void loop() {
        snd_seq_t* seq = sequencer.get();
        int descriptors = snd_seq_poll_descriptors_count(seq, POLLIN);
        std::vector<pollfd> polls(static_cast<size_t>(descriptors) + 1);
        while (running.load()) {
            int filled = snd_seq_poll_descriptors(seq, polls.data(), descriptors, POLLIN);
            if (filled < 0) filled = 0;
            size_t wakeIndex = static_cast<size_t>(filled);
            polls[wakeIndex].fd = wakePipe.fds[0];
            polls[wakeIndex].events = POLLIN;
            polls[wakeIndex].revents = 0;

            int result = ::poll(polls.data(), static_cast<nfds_t>(filled) + 1, -1);
            if (result < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if ((polls[wakeIndex].revents & POLLIN) != 0) break;

            while (running.load()) {
                snd_seq_event_t* event = nullptr;
                int read = snd_seq_event_input(seq, &event);
                if (read < 0 || !event) break;
                try {
                    dispatch(event, handler);
                } catch (...) {
                }
                snd_seq_free_event(event);
            }
        }
    }

private:
    Sequencer sequencer;
    MessageHandler handler;
    WakePipe wakePipe;
    int port = -1;
    std::atomic<bool> running{true};
    std::thread reader;
};

class AlsaOutput : public OutputPort {
public:
    AlsaOutput(int client, int devicePort) : sequencer(SND_SEQ_OPEN_DUPLEX, 0) {
        snd_seq_t* seq = sequencer.get();
        port = snd_seq_create_simple_port(seq, "output",
            SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (port < 0) throw std::runtime_error(std::string("could not create an ALSA port: ") + alsaError(port));
        checkAlsa(snd_seq_connect_to(seq, port, client, devicePort), "could not connect to the MIDI port");
    }

    void send(const uint8_t* data, size_t size) override {
        std::lock_guard<std::mutex> lock(mutex);
        snd_seq_event_t event;
        snd_seq_ev_clear(&event);
        snd_seq_ev_set_source(&event, port);
        snd_seq_ev_set_subs(&event);
        snd_seq_ev_set_direct(&event);
        encode(data, size, event);

        snd_seq_t* seq = sequencer.get();
        checkAlsa(snd_seq_event_output(seq, &event), "could not send a MIDI message");
        checkAlsa(snd_seq_drain_output(seq), "could not send a MIDI message");
    }

private:
    static void encode(const uint8_t* data, size_t size, snd_seq_event_t& event) {
        uint8_t status = data[0];
        if (status == 0xF0) {
            snd_seq_ev_set_sysex(&event, static_cast<int>(size), const_cast<uint8_t*>(data));
            return;
        }
        if (status >= 0xF8) {
            switch (status) {
                case 0xF8: event.type = SND_SEQ_EVENT_CLOCK; break;
                case 0xFA: event.type = SND_SEQ_EVENT_START; break;
                case 0xFB: event.type = SND_SEQ_EVENT_CONTINUE; break;
                case 0xFC: event.type = SND_SEQ_EVENT_STOP; break;
                case 0xFE: event.type = SND_SEQ_EVENT_SENSING; break;
                case 0xFF: event.type = SND_SEQ_EVENT_RESET; break;
                default: break;
            }
            return;
        }
        if (status >= 0xF0) {
            switch (status) {
                case 0xF1:
                    event.type = SND_SEQ_EVENT_QFRAME;
                    event.data.control.value = data[1] & 0x7F;
                    break;
                case 0xF2:
                    event.type = SND_SEQ_EVENT_SONGPOS;
                    event.data.control.value = (data[1] & 0x7F) | ((data[2] & 0x7F) << 7);
                    break;
                case 0xF3:
                    event.type = SND_SEQ_EVENT_SONGSEL;
                    event.data.control.value = data[1] & 0x7F;
                    break;
                case 0xF6: event.type = SND_SEQ_EVENT_TUNE_REQUEST; break;
                default: break;
            }
            return;
        }

        unsigned channel = status & 0x0F;
        switch (status & 0xF0) {
            case 0x80: snd_seq_ev_set_noteoff(&event, channel, data[1], data[2]); break;
            case 0x90: snd_seq_ev_set_noteon(&event, channel, data[1], data[2]); break;
            case 0xA0: snd_seq_ev_set_keypress(&event, channel, data[1], data[2]); break;
            case 0xB0: snd_seq_ev_set_controller(&event, channel, data[1], data[2]); break;
            case 0xC0: snd_seq_ev_set_pgmchange(&event, channel, data[1]); break;
            case 0xD0: snd_seq_ev_set_chanpress(&event, channel, data[1]); break;
            case 0xE0: {
                int bend = ((data[1] & 0x7F) | ((data[2] & 0x7F) << 7)) - 8192;
                snd_seq_ev_set_pitchbend(&event, channel, bend);
                break;
            }
            default: break;
        }
    }

    Sequencer sequencer;
    int port = -1;
    std::mutex mutex;
};

void requirePort(snd_seq_t* seq, int client, int port, unsigned capability) {
    snd_seq_port_info_t* info;
    snd_seq_port_info_alloca(&info);
    int result = snd_seq_get_any_port_info(seq, client, port, info);
    if (result < 0) throw std::runtime_error("device not found");
    unsigned caps = snd_seq_port_info_get_capability(info);
    if ((caps & capability) != capability) throw std::runtime_error("device not found");
}

} // namespace

std::vector<DeviceInfo> listInputs() {
    return listPorts(SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ);
}

std::vector<DeviceInfo> listOutputs() {
    return listPorts(SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE);
}

std::unique_ptr<InputPort> openInput(const std::string& id, MessageHandler handler) {
    int client = 0;
    int port = 0;
    if (!parseAddress(id, client, port)) throw std::runtime_error("device not found");
    Sequencer probe(SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK);
    requirePort(probe.get(), client, port, SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ);
    return std::make_unique<AlsaInput>(client, port, std::move(handler));
}

std::unique_ptr<OutputPort> openOutput(const std::string& id) {
    int client = 0;
    int port = 0;
    if (!parseAddress(id, client, port)) throw std::runtime_error("device not found");
    Sequencer probe(SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK);
    requirePort(probe.get(), client, port, SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE);
    return std::make_unique<AlsaOutput>(client, port);
}

} // namespace Luwow::Midi
