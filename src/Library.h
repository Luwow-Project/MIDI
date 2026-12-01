#pragma once

#include "ILuauModule.h"
#include "ILuauHost.h"

namespace Luwow::Midi {

class Library : public Luwow::Engine::ILuauModule {
public:
    Library() = default;
    ~Library() override = default;

    Luwow::Engine::ILuauModule* initialize(Luwow::Engine::ILuauHost* host) override;
    Luwow::Engine::RunMode getRunMode() const override;

    const char* getModuleName() const override;
    const char* getModuleAlias() const override;
    const LuauExport* getExports() const override;

    Luwow::Engine::ILuauHost* getHost() const { return host; }

private:
    Luwow::Engine::ILuauHost* host = nullptr;
};

} // namespace Luwow::Midi
