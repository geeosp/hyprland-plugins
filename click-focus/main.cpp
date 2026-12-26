// Keeps the keyboard focus where you clicked when an X11 window asks to resize.
//
// A tiled window can't choose its own size, so when an X11 (XWayland) client
// asks for one, Hyprland 0.57 re-sends the layout's size and then calls
// CInputManager::refocus(). That is a forced refocus: it hands the keyboard
// focus to whatever window is under the cursor, whatever input:follow_mouse
// says. Steam, Spotify and other X11 apps ask often, so with follow_mouse = 2
// (click to focus) merely hovering a window still focuses it a moment later.
//
// This runs that refocus for the pointer only, unless follow_mouse = 1, where
// focus follows the mouse anyway. Every other refocus is left alone.

#define WLR_USE_UNSTABLE

#include <any>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/plugins/HookSystem.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>

inline HANDLE         PHANDLE           = nullptr;
inline CFunctionHook* g_configureHook   = nullptr;
inline CFunctionHook* g_refocusHook     = nullptr;
inline int            g_inConfigureCall = 0;

typedef void (*FOnConfigureRequest)(void*, const CBox&);
typedef void (*FRefocus)(CInputManager*, std::optional<Vector2D>);

static void hkOnConfigureRequest(void* window, const CBox& box) {
    ++g_inConfigureCall;
    rc<FOnConfigureRequest>(g_configureHook->m_original)(window, box);
    --g_inConfigureCall;
}

static void hkRefocus(CInputManager* self, std::optional<Vector2D> overridePos) {
    static const auto PFOLLOWMOUSE = CConfigValue<Config::INTEGER>("input:follow_mouse");

    if (g_inConfigureCall > 0 && *PFOLLOWMOUSE != 1 && !overridePos) {
        self->refocusPointer();
        return;
    }

    rc<FRefocus>(g_refocusHook->m_original)(self, overridePos);
}

// Do NOT change this function.
APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

static void fail(const std::string& why) {
    HyprlandAPI::addNotification(PHANDLE, "[click-focus] " + why, CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
    throw std::runtime_error("[click-focus] " + why);
}

// The one function of that name whose demangled form contains `owner`.
static void* findMember(const std::string& name, const std::string& owner) {
    void* found = nullptr;
    for (const auto& match : HyprlandAPI::findFunctionsByName(PHANDLE, name)) {
        if (match.demangled.find(owner + "::" + name + "(") == std::string::npos)
            continue;
        if (found)
            return nullptr; // ambiguous: better not to hook at all
        found = match.address;
    }
    return found;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    if (std::string{__hyprland_api_get_hash()} != __hyprland_api_get_client_hash())
        fail("Built for another Hyprland version; run build.sh again");

    void* const CONFIGURE = findMember("onConfigureRequest", "CWindow");
    if (!CONFIGURE)
        fail("Could not find CWindow::onConfigureRequest");

    g_configureHook = HyprlandAPI::createFunctionHook(PHANDLE, CONFIGURE, (void*)&hkOnConfigureRequest);
    g_refocusHook   = HyprlandAPI::createFunctionHook(PHANDLE, (void*)&CInputManager::refocus, (void*)&hkRefocus);
    if (!g_configureHook || !g_refocusHook || !g_configureHook->hook() || !g_refocusHook->hook())
        fail("Could not hook Hyprland's refocus");

    return {"click-focus", "Hovering never takes the keyboard focus when X11 windows resize.", "Geovane Pereira", "1.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    // Hyprland takes the hooks off with the plugin.
    g_configureHook = nullptr;
    g_refocusHook   = nullptr;
}
