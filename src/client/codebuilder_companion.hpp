#pragma once
//
// Moonlit Client - Code Builder companion-origin command path
//
// Retail has the Education companion service, but no platform WebView
// exists to create it. The service factory (71 0x267f080) does not
// need a WebviewSystem or a platform WebView: it only needs the owner
// object locked from [root+0x20]+0x18 vtable+0x30, the same lock the
// exe's own setup uses. This file owns that lazily-created service and
// routes commandRequest payloads through the handler the exe uses.
//
#include <string>

namespace mc::companion {

    // Creates the service (once) from the UI root control and installs
    // our response callback. Returns true when the service is usable.
    bool ensure(void* rootObj);

    [[nodiscard]] bool ready();

    // Sends a commandRequest through the companion service. The command
    // line should be the same slash-prefixed line the Education host
    // would put in body.commandLine. Returns false when the service is
    // not ready; the caller then keeps using the old execution path.
    bool submitCommandLine(const std::string& requestId,
                           const std::string& commandLine,
                           std::string& error);

    // Sends an already-built protocol envelope (for example the
    // MakeCode 2.X "action:agent" request: header.messagePurpose =
    // "action:agent" + body.commandLine = "agent move forward") to the
    // companion payload handler unchanged. The service's purpose
    // dispatcher handles commandRequest and action:agent differently,
    // so callers must not flatten action requests to commandLine form.
    bool submitPayload(const std::string& payload, std::string& error);

    // Test/ownership reset (eject). The service is game-owned; we only
    // drop our own references. Kept best-effort because a WebviewSystem
    // never owned it in our path.
    void shutdown();

} // namespace mc::companion
