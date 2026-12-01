#include "Output.h"
#include "Messages.h"
#include "lualib.h"

#include <stdexcept>
#include <utility>

namespace Luwow::Midi {
    using ILuauHost = Luwow::Engine::ILuauHost;

    static const uint8_t* checkMessage(lua_State* L, int index, size_t* length) {
        const uint8_t* data = nullptr;
        if (lua_isbuffer(L, index)) data = static_cast<const uint8_t*>(lua_tobuffer(L, index, length));
        else data = reinterpret_cast<const uint8_t*>(luaL_checklstring(L, index, length));

        std::string problem = validateMessage(data, *length);
        if (!problem.empty()) luaL_argerror(L, index, problem.c_str());
        return data;
    }

    MidiOutput::MidiOutput(ILuauHost* host, std::string id, std::string name, std::unique_ptr<OutputPort> port)
        : host(host), id(std::move(id)), name(std::move(name)), port(std::move(port)) {}

    MidiOutput::~MidiOutput() {
        // Sends keep this userdata on their stack, so none are in progress when it's collected.
        std::lock_guard<std::mutex> lock(mutex);
        closed = true;
        port.reset();
    }

    void MidiOutput::RegisterClass(lua_State* L) {
        luaL_getmetatable(L, Name);
        bool registered = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (registered) return;

        Register(L, {
            { "send", &MidiOutput::send },
            { "close", &MidiOutput::close },
        }, {
            { "id", &MidiOutput::getId, nullptr },
            { "name", &MidiOutput::getName, nullptr },
            { "closed", &MidiOutput::getClosed, nullptr },
        });
    }

    void MidiOutput::Open(lua_State* L, ILuauHost* host, const std::string& id) {
        std::string name;
        for (const DeviceInfo& device : listOutputs()) {
            if (device.id == id) name = device.name;
        }

        std::unique_ptr<OutputPort> port;
        try {
            port = openOutput(id);
        } catch (const std::exception& error) {
            throw std::runtime_error("could not open MIDI output \"" + id + "\": " + error.what());
        }
        if (name.empty()) name = id;
        Push(L, host, id, std::move(name), std::move(port));
    }

    int MidiOutput::send(lua_State* L) {
        size_t length = 0;
        const uint8_t* data = checkMessage(L, 2, &length);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (closed || !port) luaL_error(L, "MIDI output is closed");
            ++activeSends;
        }

        // The bytes stay on this call's stack. Sysex can wait on the driver, so other scripts run meanwhile.
        // activeSends keeps close from destroying the port until this returns.
        std::string error;
        {
            Luwow::Engine::StateRelease release(host);
            try {
                port->send(data, length);
            } catch (const std::exception& failure) {
                error = failure.what();
            }
        }

        {
            std::lock_guard<std::mutex> lock(mutex);
            if (--activeSends == 0) idle.notify_all();
        }
        if (!error.empty()) luaL_error(L, "could not send MIDI message: %s", error.c_str());
        return 0;
    }

    int MidiOutput::close(lua_State* L) {
        (void)L;
        std::unique_lock<std::mutex> lock(mutex);
        if (closed) return 0;
        closed = true;
        if (activeSends > 0) {
            // A send is in the driver with the state lock released. Waiting without the state lock
            // lets that send record that it finished.
            lock.unlock();
            Luwow::Engine::StateRelease release(host);
            lock.lock();
            idle.wait(lock, [&] { return activeSends == 0; });
        }
        port.reset();
        return 0;
    }

    int MidiOutput::getId(lua_State* L) {
        lua_pushlstring(L, id.data(), id.size());
        return 1;
    }

    int MidiOutput::getName(lua_State* L) {
        lua_pushlstring(L, name.data(), name.size());
        return 1;
    }

    int MidiOutput::getClosed(lua_State* L) {
        std::lock_guard<std::mutex> lock(mutex);
        lua_pushboolean(L, closed);
        return 1;
    }

} // namespace Luwow::Midi
