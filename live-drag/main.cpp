// Rearranges the scrolling layout live while a tiled window is dragged, so the
// gap it leaves is always where it would land.
//
// Hyprland takes a tiled window out of the layout when a drag picks it up and
// finds it a place again on drop. In between, this keeps a placeholder in the
// layout: a target with no window, which the other windows make room for. The
// drop puts the window in the placeholder's slot.
//
// The edges of a window snap and its center floats: the left and right edges
// make a new column on that side, the top and bottom ones stack above or below
// it, and anywhere else the gap closes and the drop leaves the window floating.
// One floated by a drag snaps back the same way; other floating windows are
// left alone.
//
// Those areas are the ones of the layout without the dragged window, fixed for
// the whole drag. The windows moving aside don't move them, so the pointer's
// place alone decides, however it got there.
//
// Only horizontal, left-to-right scrolling workspaces; everything else is left
// to Hyprland.

#define WLR_USE_UNSTABLE

// Everything from outside Hyprland first: one member needed is private, and
// only Hyprland's own header may be opened up.
#include <algorithm>
#include <any>
#include <chrono>
#include <cmath>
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
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowFullscreenPolicy.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#define private public // whether the drop tiles the window
#include <hyprland/src/layout/supplementary/DragController.hpp>
#undef private
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/algorithm/Algorithm.hpp>
#include <hyprland/src/layout/algorithm/TiledAlgorithm.hpp>
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollTapeController.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/plugins/HookSystem.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#define private public
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollingAlgorithm.hpp>
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollingFullscreenHandler.hpp>
#undef private

using namespace Layout;
using namespace Layout::Tiled;

// Part of a window, on each side, that snaps.
constexpr double EDGE = 0.2;
// How long the pointer stays on a new spot before the windows make room there,
// so that passing over a window doesn't shuffle everything.
#ifndef DWELL_MS
#define DWELL_MS 40
#endif
constexpr auto DWELL = std::chrono::milliseconds(DWELL_MS);
// This close to where the drag began, nothing changes on a drop.
constexpr double HOME = 40;

// Holds the slot. It has no window, and drawing or sizing it does nothing.
class CPlaceholder : public ITarget {
  public:
    static SP<CPlaceholder> create() {
        auto p    = makeShared<CPlaceholder>();
        p->m_self = p;
        return p;
    }

    void inSpace(const SP<CSpace>& space) {
        m_space = space;
    }

    using ITarget::setPositionGlobal;

    eTargetType type() override {
        return TARGET_TYPE_WINDOW;
    }
    PHLWINDOW window() const override {
        return nullptr;
    }
    bool floating() override {
        return false;
    }
    void                                                setFloating(bool) override {}
    std::expected<SGeometryRequested, eGeometryFailure> desiredGeometry() override {
        return std::unexpected(GEOMETRY_NO_DESIRED);
    }
    std::optional<Vector2D> minSize() override {
        return std::nullopt;
    }
    std::optional<Vector2D> maxSize() override {
        return std::nullopt;
    }
    void damageEntire() override {}
    void warpPositionSize() override {}
    void onUpdateSpace() override {}
};

// Where a window was when the button went down: once Hyprland says that it was
// picked up, it is already out of the layout.
struct SOrigin {
    WP<ITarget>        target;
    WP<SColumnData>    column;
    WP<SColumnData>    previous;
    size_t             row   = 0;
    float              width = 1.F;
    bool               alone = true;
    std::vector<float> sizes;
};

enum eSlot : uint8_t {
    SLOT_COLUMN, // a column of its own, next to a window's
    SLOT_STACK,  // in a window's column
    SLOT_ONLY,   // the only column
    SLOT_FLOAT,  // none
    SLOT_HOME,   // where it was
};

struct SSlot {
    eSlot       kind = SLOT_FLOAT;
    WP<ITarget> beside;         // the window it goes next to, or floats over
    bool        before = false; // left of it, or above it in its column

    bool        operator==(const SSlot& o) const {
        return kind == o.kind && (kind == SLOT_FLOAT || kind == SLOT_HOME || (beside == o.beside && before == o.before));
    }
};

// Floated by a drag, with the column width to go back to.
struct SDetached {
    WP<ITarget> target;
    float       width = 0.5F;
};

// Where on a window the button went down.
struct SGrab {
    PHLWINDOWREF window;
    Vector2D     offset;
    Vector2D     size;
    bool         fullscreen = false;
};

// A window in the layout without the dragged one, as far as it is on screen.
struct SZone {
    WP<ITarget> target;
    CBox        box;
};

struct SDrag {
    WP<ITarget>          target;
    SP<CPlaceholder>     placeholder;
    SP<CSpace>           space;
    WP<SScrollingData>   data; // the layout the placeholder is in, if any
    float                width    = 0.5F;
    bool                 wasTiled = true;
    Vector2D             begin;
    SOrigin              origin;
    WP<SScrollingData>   originData;
    double               originOffset = 0;

    // The layout without the window
    std::vector<std::vector<SZone>> zones; // by column
    std::vector<WP<ITarget>>        windows;
    std::vector<float>              widths;
    double                          baseOffset = 0;

    double               offset = 0; // of the view as shown
    std::optional<SSlot> shown, pending;
    bool                 overGroup = false;
};

inline HANDLE                             PHANDLE  = nullptr;
inline CFunctionHook*                     g_camera = nullptr;
inline std::optional<SDrag>               g_drag;
inline std::vector<SOrigin>               g_origins;
inline std::vector<SDetached>             g_detached;
inline std::vector<SGrab>                 g_grabs;
inline WP<SScrollingData>                 g_originData;
inline double                             g_originOffset = 0;
inline SP<CEventLoopTimer>                g_timer;
inline UP<SEventLoopDoLaterLock>          g_later; // dropped with the plugin
inline std::vector<CHyprSignalListener>   g_listeners;

typedef double (*FCameraOffset)(CScrollTapeController*, const CBox&, bool);

// Hyprland centers columns that don't fill the screen, and closes a hole at the
// start of the strip. During a drag that would pull the windows from under the
// pointer, so the view stays put until the drop.
static double hkCameraOffset(CScrollTapeController* self, const CBox& usable, bool fullscreenOnOne) {
    if (g_drag && g_drag->data && g_drag->data->controller.get() == self)
        return self->getOffset();
    return rc<FCameraOffset>(g_camera->m_original)(self, usable, fullscreenOnOne);
}

static CScrollingAlgorithm* algorithmOf(const SP<CSpace>& space) {
    if (!space || !space->algorithm() || !space->algorithm()->tiledAlgo())
        return nullptr;
    auto* const ALGO = dynamic_cast<CScrollingAlgorithm*>(space->algorithm()->tiledAlgo().get());
    if (!ALGO || !ALGO->m_scrollingData || ALGO->m_scrollingData->controller->getDirection() != SCROLL_DIR_RIGHT)
        return nullptr;
    return ALGO;
}

static bool fullscreenOnOne() {
    static const auto PFSONONE = CConfigValue<Config::INTEGER>("scrolling:fullscreen_on_one_column");
    return *PFSONONE;
}

static SP<SScrollingTargetData> placeholderData() {
    if (!g_drag || !g_drag->data)
        return nullptr;
    return g_drag->data->algorithm->dataFor(g_drag->placeholder);
}

static void disarm() {
    g_drag->pending.reset();
    g_timer->updateTimeout(std::nullopt);
}

static void takeOutPlaceholder() {
    const auto OWN = placeholderData();
    if (!OWN)
        return;
    if (const auto COLUMN = OWN->column.lock())
        COLUMN->remove(g_drag->placeholder);
}

// The view Hyprland settles on from the current one.
static void settle(const SP<SScrollingData>& data) {
    const auto USABLE = data->algorithm->usableArea();
    auto&      TAPE   = data->controller;
    if (data->columns.size() <= 1)
        TAPE->setOffset(0);
    else if (const auto OWN = placeholderData())
        data->fitCol(OWN->column.lock());
    else // no empty space past the ends of a strip wider than the screen
        TAPE->setOffset(std::clamp(TAPE->getOffset(), 0.0, std::max(data->maxWidth() - USABLE.w, 0.0)));
    rc<FCameraOffset>(g_camera->m_original)(TAPE.get(), USABLE, fullscreenOnOne());
}

// Lays the windows out. When that brings a maximized one into full view,
// Hyprland hides the floating windows on its workspace: not the dragged one.
static void layOut(const SP<SScrollingData>& data, const SP<ITarget>& dragged) {
    data->recalculate();

    const auto  WINDOW  = dragged && dragged->floating() ? dragged->window() : nullptr;
    const auto& HANDLER = data->algorithm->m_scrollingFullscreenHandler;
    if (!WINDOW || !HANDLER->hasFullscreen(true))
        return;
    HANDLER->m_fullscreenWindowHidingState.hiddenFloatingWindowsUnderFSWindow.erase(WINDOW);
    if (WINDOW->isAllowedOverFullscreen())
        return;
    WINDOW->fullscreenPolicy().setAllowedOverFullscreen(true);
    WINDOW->updateFullscreenInputState();
    HANDLER->updateFullscreenFade(true);
}

// Ends our part of the drag. The layout goes back to being Hyprland's.
static void finish() {
    if (!g_drag)
        return;
    const auto DATA    = g_drag->data.lock();
    const bool CHANGED = g_drag->shown.has_value();
    const auto TARGET  = g_drag->target.lock();
    takeOutPlaceholder();
    if (DATA && CHANGED) {
        DATA->controller->setOffset(g_drag->baseOffset);
        settle(DATA);
    }
    g_timer->updateTimeout(std::nullopt);
    g_drag.reset();
    if (DATA && CHANGED)
        layOut(DATA, TARGET);
}

// Works out the layout without the window, from a view. Takes the placeholder
// out.
static void findZones(double offset) {
    const auto DATA = g_drag->data.lock();
    takeOutPlaceholder();
    g_drag->shown.reset();
    g_drag->zones.clear();
    g_drag->windows.clear();
    g_drag->widths.clear();

    auto& TAPE = DATA->controller;
    TAPE->setOffset(offset);
    settle(DATA);
    g_drag->baseOffset = g_drag->offset = TAPE->getOffset();

    const auto USABLE   = DATA->algorithm->usableArea();
    const auto WORKAREA = g_drag->space->workArea();
    for (size_t i = 0; i < DATA->columns.size(); ++i) {
        const auto&        COLUMN = DATA->columns[i];
        std::vector<SZone> zones;
        g_drag->widths.push_back(COLUMN->getColumnWidth());
        for (size_t j = 0; j < COLUMN->targetDatas.size(); ++j) {
            const auto& T = COLUMN->targetDatas[j]->target;
            g_drag->windows.push_back(T);
            zones.push_back({.target = T, .box = TAPE->calculateTargetBox(i, j, USABLE, WORKAREA.pos(), fullscreenOnOne()).intersection(WORKAREA)});
        }
        g_drag->zones.push_back(zones);
    }
}

// Windows that open, close or change during the drag change the areas, and so
// does scrolling the strip.
static void refreshZones() {
    const auto               DATA = g_drag->data.lock();
    const auto               OWN  = placeholderData();
    std::vector<WP<ITarget>> windows;
    std::vector<float>       widths;
    for (const auto& COLUMN : DATA->columns) {
        if (OWN && COLUMN->targetDatas.size() == 1 && COLUMN->targetDatas.front() == OWN)
            continue;
        widths.push_back(COLUMN->getColumnWidth());
        for (const auto& T : COLUMN->targetDatas) {
            if (T != OWN)
                windows.push_back(T->target);
        }
    }
    const double SCROLLED = DATA->controller->getOffset() - g_drag->offset;
    if (std::abs(SCROLLED) > 0.5 || windows != g_drag->windows || widths != g_drag->widths)
        findZones(g_drag->baseOffset + SCROLLED);
}

static bool canGoHome() {
    return g_drag->wasTiled && g_drag->data && g_drag->data == g_drag->originData;
}

// What a drop does at a point.
static SSlot slotAt(Vector2D pos) {
    g_drag->overGroup = false;

    // A click that slips a little isn't a drag.
    if (pos.distanceSq(g_drag->begin) < HOME * HOME) {
        if (canGoHome())
            return {.kind = SLOT_HOME};
        if (!g_drag->wasTiled)
            return {.kind = SLOT_FLOAT};
    }

    // Over the bar or past the edge of the screen is the nearest spot inside.
    const auto WORKAREA = g_drag->space->workArea();
    pos.x               = std::clamp(pos.x, WORKAREA.x, WORKAREA.x + WORKAREA.w - 1);
    pos.y               = std::clamp(pos.y, WORKAREA.y, WORKAREA.y + WORKAREA.h - 1);

    if (g_drag->zones.empty()) {
        const double X = (pos.x - WORKAREA.x) / WORKAREA.w, Y = (pos.y - WORKAREA.y) / WORKAREA.h;
        return {.kind = X > EDGE && X < 1.0 - EDGE && Y > EDGE && Y < 1.0 - EDGE ? SLOT_FLOAT : SLOT_ONLY};
    }

    const std::vector<SZone>*first = nullptr, *last = nullptr;
    for (const auto& COLUMN : g_drag->zones) {
        if (COLUMN.empty() || COLUMN.front().box.w < 1)
            continue;
        if (!first)
            first = &COLUMN;
        last = &COLUMN;

        const auto& SPAN = COLUMN.front().box;
        if (pos.x < SPAN.x || pos.x >= SPAN.x + SPAN.w)
            continue;

        // Its row: the last one that begins above the pointer.
        const SZone* zone = &COLUMN.front();
        for (const auto& Z : COLUMN) {
            if (Z.box.y <= pos.y)
                zone = &Z;
        }

        const auto TARGET = zone->target.lock();
        if (!TARGET)
            return {.kind = SLOT_FLOAT};

        const double X = (pos.x - zone->box.x) / zone->box.w, Y = (pos.y - zone->box.y) / zone->box.h;
        if (X <= EDGE || X >= 1.0 - EDGE)
            return {.kind = SLOT_COLUMN, .beside = TARGET, .before = X <= EDGE};

        // A maximized window has its column to itself.
        const auto DATA = g_drag->data.lock();
        if ((Y <= EDGE || Y >= 1.0 - EDGE) && !DATA->algorithm->m_scrollingFullscreenHandler->isFullscreen(TARGET, std::nullopt, std::nullopt))
            return {.kind = SLOT_STACK, .beside = TARGET, .before = Y <= EDGE};

        // The middle of a group is for dropping into the group.
        g_drag->overGroup = TARGET->type() == TARGET_TYPE_GROUP;
        return {.kind = SLOT_FLOAT};
    }

    // Beside the strip: right next to it is its end, further out is free.
    if (first && pos.x < first->front().box.x && first->front().box.x - pos.x <= EDGE * first->front().box.w)
        return {.kind = SLOT_COLUMN, .beside = first->front().target, .before = true};
    if (last && pos.x >= last->front().box.x && pos.x - last->front().box.x - last->front().box.w <= EDGE * last->front().box.w)
        return {.kind = SLOT_COLUMN, .beside = last->front().target, .before = false};
    return {.kind = SLOT_FLOAT};
}

// Shows a slot. Always from the layout without the window, so that what was
// shown before makes no difference.
static void show(const SSlot& slot) {
    const auto DATA = g_drag->data.lock();
    if (!DATA)
        return;

    auto& TAPE = DATA->controller;
    takeOutPlaceholder();
    TAPE->setOffset(g_drag->baseOffset);

    const auto HIT    = DATA->algorithm->dataFor(slot.beside.lock());
    const auto COLUMN = HIT ? HIT->column.lock() : nullptr;
    // Spelled out: a bare float picks add(int after).
    const auto WIDTH = std::optional<float>{g_drag->width};

    switch (slot.kind) {
        case SLOT_STACK:
            if (COLUMN) {
                const int ROW = COLUMN->idx(HIT->target.lock());
                COLUMN->add(g_drag->placeholder, slot.before ? ROW - 1 : ROW);
            }
            break;
        case SLOT_COLUMN:
            if (COLUMN) {
                const int INDEX = DATA->idx(COLUMN);
                DATA->add(slot.before ? INDEX - 1 : INDEX, WIDTH)->add(g_drag->placeholder);
            }
            break;
        case SLOT_ONLY: DATA->add(WIDTH)->add(g_drag->placeholder); break;
        case SLOT_HOME: {
            const auto& ORIGIN = g_drag->origin;
            if (const auto OLD = ORIGIN.column.lock(); OLD && !ORIGIN.alone && DATA->idx(OLD) >= 0) {
                OLD->add(g_drag->placeholder, (int)std::min(ORIGIN.row, OLD->targetDatas.size()) - 1);
                if (ORIGIN.sizes.size() == OLD->targetDatas.size()) {
                    for (size_t i = 0; i < ORIGIN.sizes.size(); ++i)
                        OLD->setTargetSize(i, ORIGIN.sizes[i]);
                }
            } else {
                const auto PREVIOUS = ORIGIN.previous.lock();
                DATA->add(PREVIOUS ? (int)DATA->idx(PREVIOUS) : -1, WIDTH)->add(g_drag->placeholder);
            }
            TAPE->setOffset(g_drag->originOffset);
            break;
        }
        case SLOT_FLOAT: break;
    }

    if (slot.kind != SLOT_HOME)
        settle(DATA);
    g_drag->offset = TAPE->getOffset();
    g_drag->shown  = slot;
}

// Keeps the window under the pointer the way it was grabbed, at the size it had.
// Hyprland counts the title bar in a tiled window's box but not in a floating
// one's, so a window picked up by the bar would end up held below it.
static void keepGrab() {
    static const auto PCENTER = CConfigValue<Config::BOOL>("binds:drag_center_window");

    const auto& DRAG   = g_layoutManager->dragController();
    const auto  TARGET = DRAG->target();
    if (g_grabs.empty() || !TARGET || DRAG->mode() != MBIND_MOVE || !TARGET->floating())
        return;

    const auto WINDOW = TARGET->window();
    const auto GRAB   = std::ranges::find_if(g_grabs, [&](const auto& g) { return WINDOW && g.window == WINDOW; });
    if (!*PCENTER && GRAB != g_grabs.end() && GRAB->size.x > 0 && GRAB->size.y > 0) {
        const auto SIZE   = GRAB->fullscreen ? TARGET->position().size() : GRAB->size;
        Vector2D   offset = GRAB->offset;
        // Across a change of size, the same part of the window. The bar on top
        // of it keeps its height.
        offset.x *= SIZE.x / GRAB->size.x;
        if (offset.y > 0)
            offset.y *= SIZE.y / GRAB->size.y;

        TARGET->damageEntire();
        DRAG->m_dragHotspot = offset;
        TARGET->setPositionGlobal(CBox{(g_pInputManager->getMouseCoordsInternal() - offset).round(), SIZE});
        TARGET->warpPositionSize();
        TARGET->damageEntire();
    }
    g_grabs.clear();
}

// Hyprland goes by the middle of the window for the screen it is on. Held by
// the bar, a tall one's can be below every screen: then the pointer's counts.
static void followPointerToScreen(const SP<ITarget>& target) {
    const auto MIDDLE = target->position().middle();
    for (const auto& M : State::monitorState()->monitors()) {
        if (M->logicalBox().containsPoint(MIDDLE))
            return;
    }
    const auto MONITOR = State::monitorState()->query().vec(g_pInputManager->getMouseCoordsInternal()).run();
    if (!MONITOR || !MONITOR->m_activeWorkspace)
        return;
    const auto WORKSPACE = MONITOR->m_activeSpecialWorkspace ? MONITOR->m_activeSpecialWorkspace : MONITOR->m_activeWorkspace;
    if (target->space() != WORKSPACE->space())
        target->assignToSpace(WORKSPACE->space());
}

static void enter(const SP<ITarget>& target) {
    g_drag.emplace();
    g_drag->target      = target;
    g_drag->placeholder = CPlaceholder::create();
    g_drag->space       = target->space();
    g_drag->placeholder->inSpace(g_drag->space);
    g_drag->begin = g_pInputManager->getMouseCoordsInternal();
}

// The window is out of the layout: hold its place.
static void pickUp(const SP<ITarget>& target) {
    auto* const ALGO   = algorithmOf(target->space());
    const auto  ORIGIN = std::ranges::find_if(g_origins, [&](const auto& o) { return o.target == target; });
    if (!ALGO || ORIGIN == g_origins.end() || g_originData != ALGO->m_scrollingData)
        return;

    enter(target);
    g_drag->data = g_drag->originData = ALGO->m_scrollingData;
    g_drag->origin                    = *ORIGIN;
    g_drag->originOffset              = g_originOffset;
    g_drag->width                     = ORIGIN->alone ? ORIGIN->width : ALGO->defaultColumnWidth();

    findZones(g_originOffset);
    show({.kind = SLOT_HOME});
    layOut(ALGO->m_scrollingData, target);
}

// Hyprland has put the window back in the layout, by its own rule: move it to
// the gap instead.
static void drop(const SP<ITarget>& target) {
    const auto  DATA = g_drag->data.lock();
    auto* const ALGO = algorithmOf(target->space());
    // Let go before the windows made room: it still goes where it was let go.
    const auto SLOT = g_drag->pending ? g_drag->pending : g_drag->shown;

    if (!DATA || !ALGO || ALGO->m_scrollingData != DATA || !SLOT || SLOT->kind == SLOT_FLOAT) {
        finish();
        return;
    }

    if (const auto PLACED = ALGO->dataFor(target); PLACED && PLACED->column)
        PLACED->column->remove(target);

    show(*SLOT);
    // The window it was to go next to is gone.
    if (!placeholderData())
        show({.kind = SLOT_ONLY});

    placeholderData()->target = target;
    g_timer->updateTimeout(std::nullopt);
    g_drag.reset();
    DATA->recalculate();
}

static void followToSpace(const SP<ITarget>& target) {
    if (target->space() == g_drag->space)
        return;

    if (const auto OLD = g_drag->data.lock()) {
        takeOutPlaceholder();
        OLD->controller->setOffset(g_drag->baseOffset);
        settle(OLD);
        g_drag->data.reset();
        OLD->recalculate();
    }
    disarm();
    g_drag->shown.reset();

    g_drag->space = target->space();
    g_drag->placeholder->inSpace(g_drag->space);
    if (auto* const ALGO = algorithmOf(g_drag->space)) {
        g_drag->data = ALGO->m_scrollingData;
        findZones(ALGO->m_scrollingData->controller->getOffset());
    }
}

// A window that a drag floated is dragged again.
static void pickUpDetached(const SP<ITarget>& target) {
    std::erase_if(g_detached, [](const auto& d) { return d.target.expired(); });
    const auto DETACHED = std::ranges::find_if(g_detached, [&](const auto& d) { return d.target == target; });
    if (DETACHED == g_detached.end())
        return;

    enter(target);
    g_drag->width    = DETACHED->width;
    g_drag->wasTiled = false;
    if (auto* const ALGO = algorithmOf(g_drag->space)) {
        g_drag->data = ALGO->m_scrollingData;
        findZones(ALGO->m_scrollingData->controller->getOffset());
    }
}

static void onMotion() {
    const auto& DRAG = g_layoutManager->dragController();

    keepGrab();
    if (const auto TARGET = DRAG->target(); TARGET && TARGET->floating() && DRAG->mode() == MBIND_MOVE)
        followPointerToScreen(TARGET);

    if (!g_drag) {
        if (const auto TARGET = DRAG->target(); TARGET && TARGET->floating() && DRAG->mode() == MBIND_MOVE && !DRAG->draggingTiled())
            pickUpDetached(TARGET);
        if (!g_drag)
            return;
    }

    const auto TARGET = g_drag->target.lock();
    if (!TARGET || DRAG->target() != TARGET) {
        finish();
        return;
    }

    followToSpace(TARGET);
    if (!g_drag->data) {
        DRAG->m_draggingTiled = g_drag->wasTiled;
        return;
    }

    refreshZones();
    const auto SLOT = slotAt(g_pInputManager->getMouseCoordsInternal());
    if (g_drag->shown == SLOT)
        disarm();
    else if (g_drag->pending != SLOT) {
        g_drag->pending = SLOT;
        g_timer->updateTimeout(DWELL);
    }

    // Whether letting go now tiles the window or leaves it floating.
    DRAG->m_draggingTiled = SLOT.kind != SLOT_FLOAT || g_drag->overGroup;
}

static void onDwell() {
    if (!g_drag || !g_drag->pending)
        return;
    const auto SLOT = *g_drag->pending;
    g_drag->pending.reset();
    if (!g_drag->data)
        return;
    refreshZones();
    show(SLOT);
    layOut(g_drag->data.lock(), g_drag->target.lock());
}

static void onEnded() {
    if (!g_drag)
        return;
    // Let go over a spot that floats.
    if (const auto TARGET = g_drag->target.lock(); TARGET && TARGET->floating() && g_drag->wasTiled)
        g_detached.push_back({.target = TARGET, .width = g_drag->width});
    finish();
}

static void onButton(const IPointer::SButtonEvent& e) {
    if (e.state != WL_POINTER_BUTTON_STATE_PRESSED || g_drag)
        return;

    g_origins.clear();
    g_originData.reset();
    g_grabs.clear();

    const auto POS     = g_pInputManager->getMouseCoordsInternal();
    const auto MONITOR = State::monitorState()->query().vec(POS).run();
    if (!MONITOR)
        return;
    const auto WORKSPACE = MONITOR->m_activeSpecialWorkspace ? MONITOR->m_activeSpecialWorkspace : MONITOR->m_activeWorkspace;
    if (!WORKSPACE)
        return;

    for (const auto& W : Desktop::windowState()->windows()) {
        if (!Desktop::View::validMapped(W) || W->m_workspace != WORKSPACE)
            continue;
        const CBox BOX = W->geometricBox(Desktop::View::IGeometric::GEOMETRIC_GOAL);
        g_grabs.push_back({.window     = W,
                               .offset     = POS - BOX.pos(),
                               .size       = BOX.size(),
                               .fullscreen = Fullscreen::controller()->isFullscreen(W)});
    }

    auto* const ALGO = algorithmOf(WORKSPACE->space());
    if (!ALGO)
        return;

    const auto DATA = ALGO->m_scrollingData;
    g_originData    = DATA;
    g_originOffset  = DATA->controller->getOffset();

    for (const auto& COLUMN : DATA->columns) {
        std::vector<float> sizes;
        for (size_t i = 0; i < COLUMN->targetDatas.size(); ++i)
            sizes.push_back(COLUMN->getTargetSize(i));
        for (size_t i = 0; i < COLUMN->targetDatas.size(); ++i) {
            g_origins.push_back({.target   = COLUMN->targetDatas[i]->target,
                                 .column   = COLUMN,
                                 .previous = DATA->prev(COLUMN),
                                 .row      = i,
                                 .width    = COLUMN->getColumnWidth(),
                                 .alone    = COLUMN->targetDatas.size() == 1,
                                 .sizes    = sizes});
        }
    }
}

static void onFloating(const PHLWINDOW& window) {
    if (!window)
        return;
    const auto TARGET = window->layoutTarget();
    if (!TARGET)
        return;

    if (!TARGET->floating())
        std::erase_if(g_detached, [&](const auto& d) { return d.target == TARGET; });

    if (g_drag) {
        if (g_drag->target == TARGET && !TARGET->floating())
            drop(TARGET);
        return;
    }

    const auto& DRAG = g_layoutManager->dragController();
    if (TARGET->floating() && DRAG->target() == TARGET && DRAG->mode() == MBIND_MOVE) {
        pickUp(TARGET);
        // Hyprland is still placing it: before the next frame, not on the next
        // movement.
        g_later = g_pEventLoopManager->doLaterLock([] { keepGrab(); });
    }
}

// Do NOT change this function.
APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

static void fail(const std::string& why) {
    HyprlandAPI::addNotification(PHANDLE, "[live-drag] " + why, CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
    throw std::runtime_error("[live-drag] " + why);
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    if (std::string{__hyprland_api_get_hash()} != __hyprland_api_get_client_hash())
        fail("Built for another Hyprland version; run rebuild.sh again");

    g_camera = HyprlandAPI::createFunctionHook(PHANDLE, (void*)&CScrollTapeController::calculateCameraOffset, (void*)&hkCameraOffset);
    if (!g_camera || !g_camera->hook())
        fail("Could not hook the scrolling layout's camera");

    g_timer = makeShared<CEventLoopTimer>(std::nullopt, [](SP<CEventLoopTimer>, void*) { onDwell(); }, nullptr);
    g_pEventLoopManager->addTimer(g_timer);

    auto& BUS = Event::bus()->m_events;
    g_listeners.push_back(BUS.input.mouse.button.listen([](IPointer::SButtonEvent e, Event::SCallbackInfo&) { onButton(e); }));
    g_listeners.push_back(BUS.window.floating.listen([](PHLWINDOW w) { onFloating(w); }));
    g_listeners.push_back(g_layoutManager->dragController()->m_events.motion.listen([] { onMotion(); }));
    g_listeners.push_back(g_layoutManager->dragController()->m_events.ended.listen([] { onEnded(); }));

    return {"live-drag", "Makes room in the scrolling layout while a window is dragged.", "Geovane Pereira", "1.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_listeners.clear();
    g_later.reset();
    finish();
    g_pEventLoopManager->removeTimer(g_timer);
    g_timer.reset();
    // Hyprland takes the hook off with the plugin.
}
