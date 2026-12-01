#include "Input.h"
#include "SignalCore.h"
#include "ILuauHost.h"
#include "lualib.h"

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

/*
    Messages arrive on an operating-system thread, which only queues them. A worker thread then
    asks the scheduler to resume the receiver, which fires `received`. The operating-system thread
    never takes the Luau state lock: close waits for it while a script may still hold that lock.

    The receiver parks before firing, so a handler connected to the signal it just returned is
    in place for messages that were already queued. Reading `received` holds the scheduler, and
    the program stays alive, until the input is closed.
*/
namespace Luwow::Midi {
    using ILuauHost = Luwow::Engine::ILuauHost;
    using Message = Luwow::Engine::Message;
    namespace Topics = Luwow::Engine::Topics;

    static constexpr const char* EventsKey = "Luwow.MidiEvents";
    static constexpr size_t MaxQueued = 512;

    struct InputState {
        explicit InputState(ILuauHost* host) : host(host) {}

        ~InputState() {
            {
                std::lock_guard<std::mutex> lock(mutex);
                closed.store(true);
                wakePosted = true;
            }
            wake.notify_all();
            // Joined from shutdown before the last reference is dropped. Joining here covers a
            // receiver that never started, where the thread was never launched.
            if (worker.joinable()) worker.join();
        }

        // Wakes the parked receiver once per batch. Runs until the input is closed.
        void deliver() {
            while (true) {
                lua_State* thread = nullptr;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    wake.wait(lock, [&] { return closed.load() || wakePosted; });
                    if (closed.load()) return;
                    wakePosted = false;
                    thread = watcher;
                    watcher = nullptr;
                    parked = false;
                }
                if (!thread) continue;

                // The thread was taken off `watcher`, so close won't resume it too. Resume it
                // even if the input closes before the state lock is free, or it stays parked.
                try {
                    Luwow::Engine::StateLock stateLock(host);
                    Message resume;
                    resume.topic = Topics::SchedulerDefer;
                    resume.state = thread;
                    resume.result = 0;
                    host->request(resume);
                } catch (...) {
                }
            }
        }

        void enqueue(const uint8_t* data, size_t size) {
            if (!data || size == 0 || closed.load()) return;
            std::lock_guard<std::mutex> lock(mutex);
            if (closed.load()) return;
            if (messages.size() >= MaxQueued) messages.erase(messages.begin());
            messages.emplace_back(data, data + size);
            if (!parked) return;
            parked = false;
            wakePosted = true;
            wake.notify_one();
        }

        ILuauHost* host;
        std::mutex mutex;
        std::condition_variable wake;
        std::vector<std::vector<uint8_t>> messages;
        std::thread worker;
        lua_State* watcher = nullptr;
        int anchor = LUA_NOREF;
        bool parked = false;
        bool wakePosted = false;
        bool watcherStarted = false;
        bool holding = false;
        std::atomic<bool> closed{false};
    };

    MidiInput::MidiInput(ILuauHost* host, std::string id, std::string name, std::shared_ptr<InputState> state, std::unique_ptr<InputPort> port)
        : host(host), id(std::move(id)), name(std::move(name)), state(std::move(state)), port(std::move(port)) {}

    MidiInput::~MidiInput() {
        shutdown(nullptr);
    }

    void MidiInput::RegisterClass(lua_State* L) {
        luaL_getmetatable(L, Name);
        bool registered = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (registered) return;

        Register(L, {
            { "close", &MidiInput::close },
        }, {
            { "id", &MidiInput::getId, nullptr },
            { "name", &MidiInput::getName, nullptr },
            { "closed", &MidiInput::getClosed, nullptr },
            { "received", &MidiInput::getReceived, nullptr },
        });
    }

    void MidiInput::Open(lua_State* L, ILuauHost* host, const std::string& id) {
        std::string name;
        for (const DeviceInfo& device : listInputs()) {
            if (device.id == id) name = device.name;
        }

        auto state = std::make_shared<InputState>(host);
        std::unique_ptr<InputPort> port;
        try {
            port = openInput(id, [state](const uint8_t* data, size_t size) {
                state->enqueue(data, size);
            });
        } catch (const std::exception& error) {
            throw std::runtime_error("could not open MIDI input \"" + id + "\": " + error.what());
        }
        if (name.empty()) name = id;
        Push(L, host, id, std::move(name), std::move(state), std::move(port));
    }

    int MidiInput::close(lua_State* L) {
        shutdown(L);
        return 0;
    }

    int MidiInput::getId(lua_State* L) {
        lua_pushlstring(L, id.data(), id.size());
        return 1;
    }

    int MidiInput::getName(lua_State* L) {
        lua_pushlstring(L, name.data(), name.size());
        return 1;
    }

    int MidiInput::getClosed(lua_State* L) {
        lua_pushboolean(L, state->closed.load());
        return 1;
    }

    void MidiInput::shutdown(lua_State* from) {
        lua_State* thread = nullptr;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->closed.load()) return;
            state->closed.store(true);
            thread = state->watcher;
            state->watcher = nullptr;
            state->parked = false;
            state->wakePosted = true;
            state->wake.notify_all();
        }

        // The worker takes the state lock to resume the receiver. Release it or the join waits forever.
        if (state->worker.joinable()) {
            Luwow::Engine::StateRelease release(host);
            state->worker.join();
        }
        port.reset();

        // A receiver that's inside a handler notices the input closed when the handler returns.
        if (thread && from && lua_costatus(from, thread) == LUA_COSUS) {
            Message resume;
            resume.topic = Topics::SchedulerDefer;
            resume.state = thread;
            resume.result = 0;
            host->request(resume);
        }
    }

    void MidiInput::stopWatching(lua_State* L) {
        if (state->holding) {
            Message hold;
            hold.topic = Topics::SchedulerHold;
            hold.result = -1;
            host->request(hold);
            state->holding = false;
        }
        if (state->anchor != LUA_NOREF) {
            lua_unref(L, state->anchor);
            state->anchor = LUA_NOREF;
        }

        lua_getfield(L, lua_upvalueindex(2), "received");
        if (Signals::isSignal(L, -1)) Signals::disconnectAll(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, LUA_REGISTRYINDEX, EventsKey);
        if (lua_istable(L, -1)) {
            lua_pushvalue(L, lua_upvalueindex(1));
            lua_pushnil(L);
            lua_rawset(L, -3);
        }
        lua_pop(L, 1);
    }

    void MidiInput::startWatcher(lua_State* L, int eventsIndex) {
        if (state->watcherStarted) return;

        Message hold;
        hold.topic = Topics::SchedulerHold;
        hold.result = 1;
        if (!host->request(hold)) luaL_error(L, "MIDI input events require the task library");
        state->holding = true;
        state->watcherStarted = true;

        lua_State* thread = lua_newthread(L);
        lua_pushvalue(L, 1);
        lua_pushvalue(L, eventsIndex);
        lua_pushcclosurek(L, &MidiInput::watchStart, "midiReceiver", 2, &MidiInput::watchContinue);
        lua_xmove(L, thread, 1);

        // The thread's upvalue is this input, and this ref keeps the thread itself alive while it waits.
        lua_pushthread(thread);
        state->anchor = lua_ref(thread, -1);
        lua_pop(thread, 1);

        // The raw pointer is safe: shutdown joins the worker before the last InputState reference goes.
        state->worker = std::thread([state = state.get()] {
            try {
                state->deliver();
            } catch (...) {
            }
        });

        int status = lua_resume(thread, L, 0);
        if (status != LUA_YIELD && status != LUA_OK) {
            const char* message = lua_tostring(thread, -1);
            std::string error = message ? message : "could not watch the MIDI input";
            lua_pop(L, 1);
            shutdown(L);
            if (state->holding) {
                Message hold;
                hold.topic = Topics::SchedulerHold;
                hold.result = -1;
                host->request(hold);
                state->holding = false;
            }
            if (state->anchor != LUA_NOREF) {
                lua_unref(L, state->anchor);
                state->anchor = LUA_NOREF;
            }
            luaL_error(L, "%s", error.c_str());
        }
        lua_pop(L, 1);
    }

    int MidiInput::getReceived(lua_State* L) {
        if (state->closed.load()) {
            Signals::pushSignal(L);
            return 1;
        }

        lua_getfield(L, LUA_REGISTRYINDEX, EventsKey);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setfield(L, LUA_REGISTRYINDEX, EventsKey);
        }

        lua_pushvalue(L, 1);
        lua_rawget(L, -2);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_newtable(L);
            Signals::pushSignal(L);
            lua_setfield(L, -2, "received");

            lua_pushvalue(L, 1);
            lua_pushvalue(L, -2);
            lua_rawset(L, -4);

            startWatcher(L, lua_gettop(L));
        }

        lua_getfield(L, -1, "received");
        return 1;
    }

    int MidiInput::watchStart(lua_State* L) {
        MidiInput* input = Check(L, lua_upvalueindex(1));
        InputState* state = input->state.get();
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->parked = true;
            state->watcher = L;
            // Queued messages wait until this yields, so Connect on the returned signal runs first.
            if (!state->messages.empty()) {
                state->wakePosted = true;
                state->parked = false;
                state->wake.notify_one();
            }
        }
        return lua_yield(L, 0);
    }

    int MidiInput::watchContinue(lua_State* L, int status) {
        (void)status;
        lua_settop(L, 0);
        return drain(L);
    }

    int MidiInput::drain(lua_State* L) {
        MidiInput* input = Check(L, lua_upvalueindex(1));
        InputState* state = input->state.get();

        while (true) {
            std::vector<std::vector<uint8_t>> batch;
            bool stop = false;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->watcher = nullptr;
                if (state->closed.load()) stop = true;
                else if (!state->messages.empty()) batch.swap(state->messages);
                else {
                    state->parked = true;
                    state->watcher = L;
                    return lua_yield(L, 0);
                }
            }
            if (stop) {
                input->stopWatching(L);
                return 0;
            }

            for (const std::vector<uint8_t>& message : batch) {
                if (state->closed.load()) {
                    input->stopWatching(L);
                    return 0;
                }
                lua_checkstack(L, 4);
                lua_getfield(L, lua_upvalueindex(2), "received");
                void* buffer = lua_newbuffer(L, message.size());
                if (!message.empty()) std::memcpy(buffer, message.data(), message.size());
                Signals::fireSignal(L, -2, 1);
                lua_pop(L, 1);
            }
        }
    }

} // namespace Luwow::Midi
