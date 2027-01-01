// Copyright 2026 Reion Wong <reionwong@gmail.com>
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "wayland/protocols/cutefish_shell.h"

#include <cutefish-shell-v1-server-protocol.h>

#include <algorithm>
#include <memory>
#include <optional>

#include "base/strings.h"
#include "compositor/surface.h"
#include "compositor/surface_observer.h"
#include "core/logging.h"
#include "display/display_manager.h"
#include "wayland/privileged_client.h"
#include "wayland/server_util.h"
#include "wm/activation.h"
#include "wm/window.h"
#include "wm/window_manager.h"

namespace cutefish::wayland {

namespace {

using cutefish::wm::FocusPolicy;
using cutefish::wm::ShellWindowMetadata;
using cutefish::wm::WindowRole;

std::optional<WindowRole> roleFromWayland(uint32_t role)
{
    switch (role) {
    case CUTEFISH_SHELL_SURFACE_V1_ROLE_DESKTOP:
        return WindowRole::Desktop;
    default:
        return std::nullopt;
    }
}

// Owns no window and no surface: the window manager outlives a client restart.
class CutefishShellSurface : public compositor::SurfaceObserver
{
public:
    CutefishShellSurface(WaylandCutefishShell* shell, compositor::Surface* surface,
                         wl_resource* resource)
        : m_shell(shell)
        , m_manager(shell->windowManager())
        , m_surface(surface)
        , m_resource(resource)
    {
        m_surface->addSurfaceObserver(this);
        m_outputsChanged = m_manager->outputsChanged.connect([this] {
            placeOnOutput();
            sendWorkArea();
        });
        m_zonesChanged = m_manager->exclusiveZonesChanged.connect([this] { sendWorkArea(); });
        // outputsChanged stays silent when the displays come back as they
        // were, but a surface may have named another one in between.
        if (auto* displays = m_manager->displayManager())
            m_displaysChanged = displays->displaysChanged.connect([this](uint64_t, uint64_t) {
                placeOnOutput();
                sendWorkArea();
            });
    }

    ~CutefishShellSurface() override
    {
        // The resource is going: nothing is sent on it any more.
        m_outputsChanged.reset();
        m_zonesChanged.reset();
        m_displaysChanged.reset();
        m_resource = nullptr;
        if (m_surface) {
            m_surface->removeSurfaceObserver(this);
            // Only the stored metadata is dropped: a client may recreate this object with its
            // wl_surface, and the mapped window keeps its role.
            m_manager->clearShellMetadata(m_surface);
        }
    }

    compositor::Surface* surface() const { return m_surface; }

    void setRole(WindowRole role)
    {
        m_metadata.role = role;
        placeOnOutput();
        apply();
        sendWorkArea();
    }

    void setFocusPolicy(FocusPolicy policy)
    {
        m_metadata.focusPolicy = policy;
        apply();
    }

    bool setOutput(const std::string& name)
    {
        if (!m_shell->mayNameOutput(name))
            return false;
        // Without the output for now, the surface is placed once it is there.
        m_metadata.outputName = name;
        placeOnOutput();
        apply();
        sendWorkArea();
        return true;
    }

    void activate()
    {
        if (!m_surface)
            return;
        wm::Window* window = m_manager->windowForSurface(m_surface);
        if (!window || window->rootSurface() != m_surface)
            return;
        m_manager->activation()->activateForClient(window);
    }

    void onSurfaceDestroying(compositor::Surface* surface) override
    {
        if (surface != m_surface)
            return;
        m_manager->clearShellMetadata(m_surface);
        m_surface = nullptr;
    }

private:
    void apply()
    {
        if (m_surface)
            m_manager->setShellMetadata(m_surface, m_metadata);
    }

    // The bounds of the desktop's output: the one named, else the primary.
    base::Rect outputBounds() const
    {
        base::Rect output;
        const auto* displays = m_manager->displayManager();
        if (displays && displays->applied()) {
            for (const auto& logical : displays->applied()->logicalDisplays) {
                if (m_metadata.outputName.empty() ? logical.primary
                                                  : logical.waylandName == m_metadata.outputName)
                    output = logical.bounds;
            }
        } else if (const auto areas = m_manager->outputAreas(); !areas.empty()) {
            output = areas.front().bounds;
        }
        return output;
    }

    void placeOnOutput()
    {
        if (m_metadata.role != WindowRole::Desktop)
            return;
        const base::Rect output = outputBounds();
        if (output.isEmpty() || (m_metadata.hasPosition && m_metadata.position == output.topLeft()))
            return;
        m_metadata.position = output.topLeft();
        m_metadata.hasPosition = true;
        apply();
    }

    // Relative to the output's origin, where the desktop is placed.
    void sendWorkArea()
    {
        if (!m_resource || m_metadata.role != WindowRole::Desktop)
            return;
        const base::Rect output = outputBounds();
        base::Rect area = output.isEmpty() ? base::Rect() : m_manager->restingWorkAreaForOutput(output);
        if (area.isEmpty())
            return;
        area.translate(-output.x(), -output.y());
        if (m_sentWorkArea && *m_sentWorkArea == area)
            return;
        m_sentWorkArea = area;
        cutefish_shell_surface_v1_send_work_area(m_resource, area.x(), area.y(), area.width(),
                                                 area.height());
    }

    WaylandCutefishShell* m_shell = nullptr;
    wm::WindowManager* m_manager = nullptr;
    compositor::Surface* m_surface = nullptr;
    wl_resource* m_resource = nullptr;
    ShellWindowMetadata m_metadata;
    std::optional<base::Rect> m_sentWorkArea;
    base::Subscription m_outputsChanged;
    base::Subscription m_zonesChanged;
    base::Subscription m_displaysChanged;
};

void shellSurfaceDestroy(wl_client*, wl_resource* resource)
{
    wl_resource_destroy(resource);
}

void shellSurfaceSetRole(wl_client*, wl_resource* resource, uint32_t role)
{
    const std::optional<WindowRole> parsed = roleFromWayland(role);
    if (!parsed) {
        wl_resource_post_error(resource, CUTEFISH_SHELL_SURFACE_V1_ERROR_INVALID_ROLE,
                               "unknown role %u", role);
        return;
    }
    getUserDataAs<CutefishShellSurface>(resource)->setRole(*parsed);
}

void shellSurfaceSetFocusPolicy(wl_client*, wl_resource* resource, uint32_t policy)
{
    FocusPolicy parsed = FocusPolicy::Normal;
    switch (policy) {
    case CUTEFISH_SHELL_SURFACE_V1_FOCUS_POLICY_NORMAL:
        parsed = FocusPolicy::Normal;
        break;
    case CUTEFISH_SHELL_SURFACE_V1_FOCUS_POLICY_NO_FOCUS:
        parsed = FocusPolicy::NoFocus;
        break;
    default:
        wl_resource_post_error(resource, CUTEFISH_SHELL_SURFACE_V1_ERROR_INVALID_FOCUS_POLICY,
                               "unknown focus policy %u", policy);
        return;
    }
    getUserDataAs<CutefishShellSurface>(resource)->setFocusPolicy(parsed);
}

void shellSurfaceActivate(wl_client*, wl_resource* resource)
{
    getUserDataAs<CutefishShellSurface>(resource)->activate();
}

void shellSurfaceSetOutput(wl_client*, wl_resource* resource, const char* name)
{
    auto* surface = getUserDataAs<CutefishShellSurface>(resource);
    if (!surface->setOutput(base::strings::sanitizedUtf8(name))) {
        wl_resource_post_error(resource, CUTEFISH_SHELL_SURFACE_V1_ERROR_INVALID_OUTPUT,
                               "unknown logical output %s", name);
    }
}

const struct cutefish_shell_surface_v1_interface kShellSurfaceImplementation = {
    shellSurfaceDestroy,
    shellSurfaceSetRole,
    shellSurfaceSetFocusPolicy,
    shellSurfaceActivate,
    shellSurfaceSetOutput,
};

void shellDestroy(wl_client*, wl_resource* resource)
{
    wl_resource_destroy(resource);
}

void shellGetShellSurface(wl_client* client, wl_resource* resource, uint32_t id,
                          wl_resource* surfaceResource)
{
    auto* shell = getUserDataAs<WaylandCutefishShell>(resource);
    compositor::Surface* surface = surfaceFromResource(surfaceResource);
    if (!surface) {
        wl_resource_post_error(resource, CUTEFISH_SHELL_V1_ERROR_ROLE,
                               "the surface is already gone");
        return;
    }
    if (shell->windowManager()->shellMetadata(surface)) {
        wl_resource_post_error(resource, CUTEFISH_SHELL_V1_ERROR_ROLE,
                               "the surface already has a cutefish_shell_surface_v1");
        return;
    }

    wl_resource* shellSurfaceResource =
        wl_resource_create(client, &cutefish_shell_surface_v1_interface,
                           wl_resource_get_version(resource), id);
    if (!shellSurfaceResource) {
        wl_client_post_no_memory(client);
        return;
    }

    auto shellSurface =
        std::make_unique<CutefishShellSurface>(shell, surface, shellSurfaceResource);
    // An unconfigured shell surface is already claimed, so a second
    // get_shell_surface on the same wl_surface is caught above.
    shell->windowManager()->setShellMetadata(surface, ShellWindowMetadata {});
    setImplementation(shellSurfaceResource, &kShellSurfaceImplementation, std::move(shellSurface));
}

const struct cutefish_shell_v1_interface kShellImplementation = {
    shellDestroy,
    shellGetShellSurface,
};

void bindShell(wl_client* client, void* data, uint32_t version, uint32_t id)
{
    auto* shell = static_cast<WaylandCutefishShell*>(data);

    // The global filter already hides this interface; a bind must still be refused to anything but the trusted shell.
    if (!shell->privileged()->isTrusted(client)) {
        wl_client_post_implementation_error(client, "cutefish_shell_v1 is not available");
        return;
    }

    wl_resource* resource =
        wl_resource_create(client, &cutefish_shell_v1_interface,
                           std::min(version, kCutefishShellVersion), id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &kShellImplementation, shell, nullptr);
}

} // namespace

WaylandCutefishShell::WaylandCutefishShell(wm::WindowManager* windowManager,
                                           PrivilegedClients* privileged)
    : m_windowManager(windowManager)
    , m_privileged(privileged)
{
    m_outputsChanged = m_windowManager->outputsChanged.connect([this] { rememberOutputs(); });
}

void WaylandCutefishShell::rememberOutputs()
{
    const auto* displays = m_windowManager->displayManager();
    if (!displays || !displays->applied())
        return;
    for (const auto& logical : displays->applied()->logicalDisplays)
        m_announcedOutputs.insert(logical.waylandName);
}

bool WaylandCutefishShell::mayNameOutput(const std::string& name)
{
    const auto* displays = m_windowManager->displayManager();
    if (!displays)
        return false;
    if (!displays->applied() || displays->applied()->logicalDisplays.empty())
        return true;
    rememberOutputs();
    return m_announcedOutputs.contains(name);
}

wl_global* createCutefishShellGlobal(wl_display* display, WaylandCutefishShell* shell)
{
    wl_global* global = wl_global_create(display, &cutefish_shell_v1_interface,
                                         kCutefishShellVersion, shell, bindShell);
    if (!global)
        return nullptr;
    shell->privileged()->addPrivateGlobal(global);
    return global;
}

} // namespace cutefish::wayland
