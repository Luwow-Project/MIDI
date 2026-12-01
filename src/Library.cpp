#include "Library.h"
#include "Input.h"
#include "Output.h"
#include "Platform.h"
#include "SignalCore.h"
#include "lualib.h"

#include <stdexcept>
#include <string>
#include <vector>

namespace Luwow::Midi {

namespace {

Library* getModuleInstance(lua_State* L) {
    Library* midi = static_cast<Library*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (!midi) throw std::runtime_error("MIDI module not found");
    return midi;
}

void pushDevices(lua_State* L, const std::vector<DeviceInfo>& devices) {
    lua_createtable(L, static_cast<int>(devices.size()), 0);
    for (size_t i = 0; i < devices.size(); ++i) {
        lua_createtable(L, 0, 2);
        lua_pushlstring(L, devices[i].id.data(), devices[i].id.size());
        lua_setfield(L, -2, "id");
        lua_pushlstring(L, devices[i].name.data(), devices[i].name.size());
        lua_setfield(L, -2, "name");
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
}

// midi.getInputs() -> { { id: string, name: string } }
int midi_getInputs(lua_State* L) {
    (void)getModuleInstance(L);
    pushDevices(L, listInputs());
    return 1;
}

// midi.getOutputs() -> { { id: string, name: string } }
int midi_getOutputs(lua_State* L) {
    (void)getModuleInstance(L);
    pushDevices(L, listOutputs());
    return 1;
}

// midi.openInput(id: string) -> MidiInput
int midi_openInput(lua_State* L) {
    Library* midi = getModuleInstance(L);
    std::string id = luaL_checkstring(L, 1);
    MidiInput::Open(L, midi->getHost(), id);
    return 1;
}

// midi.openOutput(id: string) -> MidiOutput
int midi_openOutput(lua_State* L) {
    Library* midi = getModuleInstance(L);
    std::string id = luaL_checkstring(L, 1);
    MidiOutput::Open(L, midi->getHost(), id);
    return 1;
}

LuauExport exports[] = {
    { "getInputs", midi_getInputs },
    { "getOutputs", midi_getOutputs },
    { "openInput", midi_openInput },
    { "openOutput", midi_openOutput },
    { nullptr, nullptr },
};

} // namespace

Luwow::Engine::ILuauModule* Library::initialize(Luwow::Engine::ILuauHost* host) {
    lua_State* state = host->getMainState();
    Signals::registerSignals(state, host);
    MidiInput::RegisterClass(state);
    MidiOutput::RegisterClass(state);

    Library* midi = new Library();
    midi->host = host;
    return midi;
}

Luwow::Engine::RunMode Library::getRunMode() const {
    return LUWOW_MODULE_RUN_MODE;
}

const char* Library::getModuleName() const {
    return "midi";
}

const char* Library::getModuleAlias() const {
    return "Luwow";
}

const LuauExport* Library::getExports() const {
    return exports;
}

} // namespace Luwow::Midi

LUWOW_REGISTER_MODULE(Luwow::Midi::Library)
