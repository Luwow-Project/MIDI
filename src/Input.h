#pragma once

#include "Platform.h"
#include "ILuauHost.h"
#include "Userdata.h"

#include <memory>
#include <string>

struct lua_State;

namespace Luwow::Midi {

class InputState;

// An open MIDI input. Messages are queued as they arrive and delivered on `received`.
class MidiInput : public Luwow::Engine::Userdata<MidiInput> {
public:
    static constexpr const char* Name = "MidiInput";

    MidiInput(Luwow::Engine::ILuauHost* host, std::string id, std::string name, std::shared_ptr<InputState> state, std::unique_ptr<InputPort> port);
    ~MidiInput();

    static void RegisterClass(lua_State* L);
    static void Open(lua_State* L, Luwow::Engine::ILuauHost* host, const std::string& id);

    int close(lua_State* L);
    int getId(lua_State* L);
    int getName(lua_State* L);
    int getClosed(lua_State* L);
    int getReceived(lua_State* L);

private:
    // Closes the port and wakes the receiver. `from` is the thread calling it, or null from the destructor.
    void shutdown(lua_State* from);
    void startWatcher(lua_State* L, int eventsIndex);
    void stopWatching(lua_State* L);

    // The receiver parks before the first message, so the caller can connect a handler first.
    static int watchStart(lua_State* L);
    static int watchContinue(lua_State* L, int status);
    static int drain(lua_State* L);

    Luwow::Engine::ILuauHost* host;
    std::string id;
    std::string name;
    std::shared_ptr<InputState> state;
    std::unique_ptr<InputPort> port;
};

} // namespace Luwow::Midi
