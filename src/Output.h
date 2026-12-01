#pragma once

#include "Platform.h"
#include "ILuauHost.h"
#include "Userdata.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>

struct lua_State;

namespace Luwow::Midi {

class MidiOutput : public Luwow::Engine::Userdata<MidiOutput> {
public:
    static constexpr const char* Name = "MidiOutput";

    MidiOutput(Luwow::Engine::ILuauHost* host, std::string id, std::string name, std::unique_ptr<OutputPort> port);
    ~MidiOutput();

    static void RegisterClass(lua_State* L);
    static void Open(lua_State* L, Luwow::Engine::ILuauHost* host, const std::string& id);

    int send(lua_State* L);
    int close(lua_State* L);
    int getId(lua_State* L);
    int getName(lua_State* L);
    int getClosed(lua_State* L);

private:
    Luwow::Engine::ILuauHost* host;
    std::string id;
    std::string name;
    std::mutex mutex;
    std::condition_variable idle;
    std::unique_ptr<OutputPort> port;
    int activeSends = 0;
    bool closed = false;
};

} // namespace Luwow::Midi
