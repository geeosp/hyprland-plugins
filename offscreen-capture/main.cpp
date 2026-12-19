// Captures windows that are wholly off their screen, as the scrolling layout
// leaves them. Hyprland hands out window captures as a screen's frame goes out,
// and skips a window that doesn't touch that screen, though it draws a capture
// into a buffer of its own and could draw that one too. Live previews, such as
// the dock's and Exposé's, then show nothing for it.
//
// This runs after Hyprland's own pass and serves the captures it skipped. With
// no client asking for one there is nothing pending, and nothing is drawn.

#define WLR_USE_UNSTABLE

// Everything from outside Hyprland first: the two members needed are private,
// and only Hyprland's own header may be opened up.
#include <any>
#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/plugins/HookSystem.hpp>

#define private public
#include <hyprland/src/managers/screenshare/ScreenshareManager.hpp>
#undef private

using namespace Screenshare;

inline HANDLE         PHANDLE = nullptr;
inline CFunctionHook* g_hook  = nullptr;

typedef void (*FOnOutputCommit)(CScreenshareManager*, PHLMONITOR, bool);

static void hkOnOutputCommit(CScreenshareManager* self, PHLMONITOR monitor, bool copyFBPrepared) {
    rc<FOnOutputCommit>(g_hook->m_original)(self, monitor, copyFBPrepared);

    if (!copyFBPrepared || !monitor || self->m_pendingFrames.empty())
        return;

    // A copy of the list: serving a frame calls back into the client's
    // session, which may change it.
    const auto PENDING = self->m_pendingFrames;
    bool       served  = false;

    for (const auto& frame : PENDING) {
        if (frame.expired() || !frame->m_shared || frame->m_session.expired() || frame->done())
            continue;

        if (frame->m_session->m_type != SHARE_WINDOW || frame->m_session->monitor() != monitor)
            continue;

        const auto WINDOW = frame->m_session->m_window.lock();
        if (!WINDOW)
            continue;

        // Windows on the screen are Hyprland's, served above.
        const CBox GEOMETRY = WINDOW->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        if (!GEOMETRY.intersection({monitor->m_position, monitor->m_size}).empty())
            continue;

        frame->copy();
        served = true;
    }

    if (served)
        std::erase_if(self->m_pendingFrames, [](const WP<CScreenshareFrame>& frame) { return frame.expired() || frame->done(); });
}

// Do NOT change this function.
APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

static void fail(const std::string& why) {
    HyprlandAPI::addNotification(PHANDLE, "[offscreen-capture] " + why, CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
    throw std::runtime_error("[offscreen-capture] " + why);
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    if (std::string{__hyprland_api_get_hash()} != __hyprland_api_get_client_hash())
        fail("Built for another Hyprland version; run build.sh again");

    g_hook = HyprlandAPI::createFunctionHook(PHANDLE, (void*)&CScreenshareManager::onOutputCommit, (void*)&hkOnOutputCommit);
    if (!g_hook || !g_hook->hook())
        fail("Could not hook Hyprland's captures");

    return {"offscreen-capture", "Captures windows that are off the screen, for live previews.", "Geovane Pereira", "1.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    // Hyprland takes the hook off with the plugin.
    g_hook = nullptr;
}
