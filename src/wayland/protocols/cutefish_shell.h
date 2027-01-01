// Copyright 2026 Reion Wong <reionwong@gmail.com>
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CUTEFISH_WAYLAND_PROTOCOLS_CUTEFISH_SHELL_H_
#define CUTEFISH_WAYLAND_PROTOCOLS_CUTEFISH_SHELL_H_

#include <wayland-server-core.h>

#include <cstdint>
#include <set>
#include <string>

#include "base/signal.h"

namespace cutefish::wm {
class WindowManager;
}

namespace cutefish::wayland {

class PrivilegedClients;

constexpr uint32_t kCutefishShellVersion = 1;

class WaylandCutefishShell
{
public:
    WaylandCutefishShell(wm::WindowManager* windowManager, PrivilegedClients* privileged);
    WaylandCutefishShell(const WaylandCutefishShell&) = delete;
    WaylandCutefishShell& operator=(const WaylandCutefishShell&) = delete;

    wm::WindowManager* windowManager() const { return m_windowManager; }
    PrivilegedClients* privileged() const { return m_privileged; }

    // Whether a client may name this output. While the displays are being
    // reconfigured none is applied, though the wl_output globals stay, and a
    // client may name an output before it hears that it is gone.
    bool mayNameOutput(const std::string& name);

private:
    void rememberOutputs();

    wm::WindowManager* m_windowManager = nullptr;
    PrivilegedClients* m_privileged = nullptr;
    std::set<std::string> m_announcedOutputs;
    base::Subscription m_outputsChanged;
};

// `shell` must outlive the global; registering it with the privileged registry hides it from ordinary clients.
wl_global* createCutefishShellGlobal(wl_display* display, WaylandCutefishShell* shell);

} // namespace cutefish::wayland

#endif // CUTEFISH_WAYLAND_PROTOCOLS_CUTEFISH_SHELL_H_
