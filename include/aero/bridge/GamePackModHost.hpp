#pragma once

// Optional ModHost UI sandbox helper.
// Targets using this header MUST link RealScript::Extensibility (not linked by aerogui_gamepack_bridge).

#include <optional>
#include <string>
#include <unordered_set>

#include "aero/bridge/GamePackBridge.hpp"
#include "realscript/plugin/ModHost.h"

namespace aero {

inline void ConfigureUiModSandbox(
    realscript::plugin::ModHost& modHost,
    GamePackBridge* bridge = nullptr) {
    modHost.addCompilerExtensionPass(realscript::plugin::makeForbiddenImportPass(
        std::unordered_set<std::string>{
            "RealScript.Game",
            "RealScript.Gameplay",
            "SimState",
        },
        "AeroUiModSimIsolationGuard"));

    realscript::compiler::SourceFile uiAmbient{};
    uiAmbient.path = "Aero.UiModAmbient.d.rs";
    uiAmbient.content =
        "module Aero.UiModAmbient;\n"
        "public bool UiMod_EmitLog(string msg) { return true; }\n"
        "public void UiMod_Log(string msg) {\n"
        "    if (UiMod_EmitLog(msg)) { }\n"
        "}\n";

    auto bindings = std::make_shared<realscript::runtime::BindingRegistry>();
    UiDataBus* bus = bridge ? bridge->AttachedUiDataBus() : nullptr;
    bindings->bind(
        "Aero.UiModAmbient::UiMod_EmitLog",
        [bus](
            const realscript::bytecode::FunctionReference&,
            realscript::runtime::ValueSpan,
            realscript::runtime::RuntimeError&) -> std::optional<realscript::runtime::Value> {
            if (bus) {
                (void)bus->EmitEvent(1001u, "ui.mod.log");
            }
            return realscript::runtime::Value{true};
        });
    modHost.registerHostModule("Aero.UiModAmbient", std::move(uiAmbient), std::move(bindings));
}

} // namespace aero
