// gate_ui.cpp (Step 8.2 split of ironman_gate.cpp): the Step 6.5 modal
// message box implementation.
//
// 0.7.2 design (traces step6_msgbox_click_crash / step6_fix_verify): own
// MyGUI window built after the KillButton example pattern - Kenshi_WindowCX
// + Kenshi_TextboxPaintedText + Kenshi_Button1 on layer "Window", centered,
// modal via InputManager::addWidgetModal. Widgets are created/destroyed
// ONLY on the idle execute tick, never inside a MyGUI event callback - the
// OK click just sets s_boxDestroyPending. All MyGUI work runs under SEH
// wrappers (a fault becomes a GATE log line instead of a crash).

#include "gate_ui.h"
#include "klog.h"
#include "newgame_mode.h"
#include "hook_install.h"

#include <intrin.h> // _ReturnAddress

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <mygui/MyGUI_Gui.h>
#include <mygui/MyGUI_Window.h>
#include <mygui/MyGUI_TextBox.h>
#include <mygui/MyGUI_Button.h>
#include <mygui/MyGUI_Delegate.h>
#include <mygui/MyGUI_InputManager.h>
#include <mygui/MyGUI_Widget.h>
#include <core/Functions.h> // KenshiLib::GetRealAddress / AddHook
#include <kenshi/Globals.h> // au (KingOfRenderThread*)
#include <kenshi/KingOfRenderThread.h> // au->titleScreen
#include <kenshi/gui/TitleScreen.h>     // titleScreen->newGameWindow
#include <kenshi/gui/NewGameWindow.h>
#pragma warning(pop)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <string>

namespace ironman_gate
{

namespace
{

bool          s_pendingBox = false;
std::string   s_pendingBoxText;
MyGUI::Window* s_boxWindow = 0;   // live box (0 = none)
bool          s_boxDestroyPending = false; // set by the OK click

void onBoxOkClick(MyGUI::Widget* sender)
{
    (void)sender; // never destroy widgets inside the click dispatch
    s_boxDestroyPending = true;
}

// Plain workers doing the actual MyGUI work (no SEH here, so C++ objects
// may live inside); the guarded* wrappers below call them under SEH.

bool createBoxWindow(const std::string& message)
{
    MyGUI::Gui* g = MyGUI::Gui::getInstancePtr();
    if (g == 0)
        return false;
    s_boxWindow = g->createWidgetReal<MyGUI::Window>("Kenshi_WindowCX",
        0.32f, 0.34f, 0.36f, 0.26f, MyGUI::Align::Center, "Window",
        "IronmanBox");
    if (s_boxWindow == 0)
        return false;
    s_boxWindow->setCaption("Ironman");
    MyGUI::TextBox* body = s_boxWindow->getClientWidget()
        ->createWidgetReal<MyGUI::TextBox>("Kenshi_TextboxPaintedText",
            0.05f, 0.05f, 0.9f, 0.62f, MyGUI::Align::Center, "IronmanBody");
    if (body != 0)
        body->setCaptionWithReplacing(message);
    MyGUI::Button* ok = s_boxWindow->getClientWidget()
        ->createWidgetReal<MyGUI::Button>("Kenshi_Button1",
            0.35f, 0.72f, 0.3f, 0.22f, MyGUI::Align::Center, "IronmanOk");
    if (ok != 0)
    {
        ok->setCaption("OK");
        ok->eventMouseButtonClick += MyGUI::newDelegate(onBoxOkClick);
    }
    MyGUI::InputManager* im = MyGUI::InputManager::getInstancePtr();
    if (im != 0)
        im->addWidgetModal(s_boxWindow);
    return true;
}

void destroyBoxWindow()
{
    if (s_boxWindow == 0)
        return;
    MyGUI::InputManager* im = MyGUI::InputManager::getInstancePtr();
    if (im != 0)
        im->removeWidgetModal(s_boxWindow);
    MyGUI::Gui* g = MyGUI::Gui::getInstancePtr();
    if (g != 0)
        g->destroyWidget(s_boxWindow);
    s_boxWindow = 0;
}

// SEH wrappers (no locals with destructors inside, C2712-safe).

int guardedCreateBox(const std::string& message)
{
    int code = 0;
    __try
    {
        if (!createBoxWindow(message))
            code = 1; // MyGUI::Gui singleton missing
    }
    __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

int guardedDestroyBox()
{
    int code = 0;
    __try
    {
        destroyBoxWindow();
    }
    __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

} // namespace

// ------------------------------------------------------------------ v1.1.0
// "Ironman Mode" tick box on the New Game scenario screen (default checked;
// unchecked BEGIN = vanilla session, owner decision 2026-12-13: no modal,
// fully vanilla like a legacy load, D17/4.2).

namespace
{

MyGUI::Button*  s_ngTick   = 0;      // the tick box (0 = none)
MyGUI::TextBox* s_ngLabel  = 0;      // "Ironman Mode" caption
NewGameWindow*  s_ngParent = 0;      // window the widgets are parented to
NewGameWindow*  s_ngWindowCache = 0; // _NV_show/newGameStart capture (pause-menu
                                     // route: au->titleScreen is deleted while
                                     // a session runs, traces step9_110_2)
NewGameWindow*  s_ngLayoutShiftFor = 0; // window whose bottom row was shifted
int             s_ngBandTop  = 0;    // freed strip, pixels in parent space
int             s_ngBandBottom = 0;
int             s_ngRowCenterX = -1; // horizontal center of BEGIN (widest
                                    // shifted child), -1 = panel center
bool            s_ngSkipLogged = false; // one skip line per window open (not per frame)

// v1.1.0 layout rounds 3+6: round 3 split the bottom row (BEGIN/CANCEL move
// by c_ngShiftPx and the checkbox row takes the strip between ADVANCED and
// BEGIN; round 2 had placed it above ADVANCED where the description text
// runs right into it). Round 6 (owner screenshot): ADVANCED sits ~4-5px over
// the description panel's lower edge and the last description line runs
// into the button, so the WHOLE bottom block (ADVANCED + the checkbox row +
// BEGIN + CANCEL) moves down by c_ngBlockShift and the panel grows by
// c_ngShiftPx + c_ngBlockShift (the description panel stays at the top).
const int c_ngShiftPx    = 36; // BEGIN/CANCEL extra: checkbox strip room
const int c_ngBlockShift = 40; // whole bottom block, incl. ADVANCED

// Round 7 (owner screenshot): the caption box is 130 px wide but the text
// renders ~96 px, so a box-math center lands the VISIBLE composition
// ("[v] Ironman Mode") ~17 px left of the BEGIN axis. Nudge the row right
// by 16 px (owner spec) to put it on the button's axis.
const int c_ngRowNudgePx = 16;

// v1.1.0 layout round 7 (owner screenshot + Kenshi_NewGamePanel.layout): the
// scenario description box is an UNNAMED direct child of mMainWidget (skin
// Kenshi_GenericTextBox, layout align="Stretch", bottom at 0.7855*H), so it
// grows with every pixel the panel grows. After the +76 px grow its bottom
// ran ~27 px past the moved Advanced button (the vanilla gap is only ~9 px).
// The box is capped to end c_ngDescGapPx above the moved Advanced top and
// loses its Bottom align flag (horizontal stretch kept). The owner's estimate
// for this fix was "height -= 44 px"; the explicit target geometry computes
// to ~41 px on the 1920x1200 main-menu window and stays exact on the
// smaller pause-menu window.
const int c_ngDescGapPx = 14; // dark gap: description box bottom -> Advanced top

// MyGUI::Button does NOT self-toggle (engine DataPanelLine_CheckBox
// notifyToggleCheck does the same invert + re-apply): do it here and mirror
// the state into newgame_mode. NEVER destroy widgets in here (0.7.x rule).
void onNgTickClick(MyGUI::Widget* sender)
{
    (void)sender;
    if (s_ngTick == 0)
        return;
    const bool on = !s_ngTick->getStateSelected();
    s_ngTick->setStateSelected(on);
    newgame_mode::setFromCheckbox(on);
}

// The description box (see c_ngDescGapPx) = the largest direct child that
// is vertically stretched (Align Top|Bottom - exactly one in the layout).
// Fallback if no child reports a stretch (unexpected align semantics): the
// largest box-shaped child above the Advanced anchor.
MyGUI::Widget* findNgDescriptionBox(MyGUI::Widget* parent, int advTop)
{
    MyGUI::Widget* stretched = 0;
    MyGUI::Widget* largest   = 0;
    int stretchedArea = 0;
    int largestArea   = 0;
    const MyGUI::IntCoord pc = parent->getCoord();
    MyGUI::EnumeratorWidgetPtr e = parent->getEnumerator();
    while (e.next())
    {
        MyGUI::Widget* child = e.current();
        const MyGUI::IntCoord cc = child->getCoord();
        const int area = cc.width * cc.height;
        if (child->getAlign().isVStretch() && area > stretchedArea)
        {
            stretched = child;
            stretchedArea = area;
        }
        if (cc.width > pc.width / 2 && cc.height > pc.height / 4 &&
            cc.top < advTop && area > largestArea)
        {
            largest = child;
            largestArea = area;
        }
    }
    return stretched != 0 ? stretched : largest;
}

// One-time geometry rework of the scenario panel (see the constants above).
// Reads the REAL child coordinates (Widget::getCoord = ICroppedRectangle,
// relative to the parent): ADVANCED (every child from the Advanced anchor
// down to the BEGIN threshold) moves by c_ngBlockShift, BEGIN/CANCEL by
// c_ngShiftPx + c_ngBlockShift, the panel grows by the sum, and the
// checkbox strip (between the moved ADVANCED bottom and the moved BEGIN
// top) moves down with the block. Round 7: the stretched description box is
// capped to leave c_ngDescGapPx above the moved Advanced button. Runs once
// per NewGameWindow instance (window identity, not widget lifetime:
// hide/show must not re-shift and stack up offsets).
//
// Round 2 lesson (traces step9_110_v2): never measure the strip as a
// "free gap" - the description backing overlaps the row area by Z-order.
// Round 3 (step9_110_v3): the strip ABOVE Advanced collides with the last
// description text line, so the checkbox row lives between ADVANCED and
// BEGIN. Round 6: the whole block moves down, Advanced included.
void shiftNgBottomRow(MyGUI::Widget* parent)
{
    const MyGUI::IntCoord pc = parent->getCoord();
    if (pc.width <= 0 || pc.height <= 0)
        return;

    parent->setSize(pc.width, pc.height + c_ngShiftPx + c_ngBlockShift);

    const int beginThreshold = (pc.height * 43) / 50; // 0.86 * H: BEGIN/CANCEL
    const int advThreshold   = (pc.height * 3) / 4;   // 0.75 * H: bottom cluster

    // Advanced anchor = the highest Button directly on the panel inside the
    // bottom cluster (round 3 layout fact: Advanced top = 0.8*H; the scenario
    // DatapanelGUI rows live one level deeper, not on mMainWidget). Layout
    // value 0.8*H is the fallback if no such button exists.
    int advTop = -1;
    MyGUI::EnumeratorWidgetPtr ea = parent->getEnumerator();
    while (ea.next())
    {
        MyGUI::Widget* child = ea.current();
        const MyGUI::IntCoord cc = child->getCoord();
        if (cc.top >= advThreshold && cc.top < beginThreshold &&
            child->getTypeName() == "Button" &&
            (advTop < 0 || cc.top < advTop))
        {
            advTop = cc.top;
        }
    }
    if (advTop < 0)
        advTop = (pc.height * 4) / 5; // 0.8 * H (Kenshi_NewGamePanel.layout)

    int minShiftedTop      = pc.height; // highest BEGIN-threshold child (pre-shift)
    int maxBlockBottom     = 0;         // lowest moved ADVANCED-block bottom
    int maxUnshiftedBottom = 0;         // description backing bottom (stays put)
    int widestShiftedHalf  = -1;                  // BEGIN center (cosmetic polish:
                                                  // center the checkbox row on it)
    MyGUI::EnumeratorWidgetPtr e = parent->getEnumerator();
    while (e.next())
    {
        MyGUI::Widget* child = e.current();
        const MyGUI::IntCoord cc = child->getCoord();
        if (cc.top >= beginThreshold)
        {
            child->setPosition(cc.left, cc.top + c_ngShiftPx + c_ngBlockShift);
            if (cc.top < minShiftedTop)
                minShiftedTop = cc.top;
            if (cc.width / 2 > widestShiftedHalf)
            {
                widestShiftedHalf = cc.width / 2;
                s_ngRowCenterX = cc.left + cc.width / 2;
            }
        }
        else if (cc.top >= advTop)
        {
            child->setPosition(cc.left, cc.top + c_ngBlockShift);
            if (cc.top + cc.height + c_ngBlockShift > maxBlockBottom)
                maxBlockBottom = cc.top + cc.height + c_ngBlockShift;
        }
        else if (cc.top + cc.height > maxUnshiftedBottom)
            maxUnshiftedBottom = cc.top + cc.height;
    }

    // Cap the description box (see c_ngDescGapPx): explicit target geometry,
    // so the result holds whether the engine stretched the box already or
    // would do it later; the Bottom align flag is dropped so no later parent
    // resize can stretch it again (horizontal stretch kept).
    MyGUI::Widget* descBox = findNgDescriptionBox(parent, advTop);
    int descShrink       = 0;
    int descHeightBefore = 0;
    int descHeightAfter  = 0;
    if (descBox != 0)
    {
        const MyGUI::IntCoord bc = descBox->getCoord();
        const int targetHeight = advTop + c_ngBlockShift - c_ngDescGapPx - bc.top;
        descHeightBefore = bc.height;
        descHeightAfter  = targetHeight > 0 ? targetHeight : bc.height;
        if (targetHeight > 0 && targetHeight != bc.height)
        {
            descShrink = bc.height - targetHeight;
            const MyGUI::Align a = descBox->getAlign();
            if (a.isVStretch())
            {
                descBox->setAlign(a.isHStretch() ? MyGUI::Align::HStretch
                                                 : MyGUI::Align::Default);
            }
            descBox->setCoord(bc.left, bc.top, bc.width, targetHeight);
        }
    }

    // Checkbox strip: between the moved ADVANCED bottom (or the unmoved
    // description backing, whichever is lower) and the moved BEGIN top.
    s_ngBandTop    = maxBlockBottom > maxUnshiftedBottom
                     ? maxBlockBottom : maxUnshiftedBottom;
    s_ngBandBottom = minShiftedTop + c_ngShiftPx + c_ngBlockShift;
    s_ngLayoutShiftFor = s_ngParent;
    klog::line(0, "GATE",
        "newgame panel reworked: panel %dx%d -> %dx%d, advanced +%d, "
        "begin/cancel +%d, checkbox row y %d..%d",
        pc.width, pc.height, pc.width, pc.height + c_ngShiftPx + c_ngBlockShift,
        c_ngBlockShift, c_ngShiftPx + c_ngBlockShift,
        s_ngBandTop, s_ngBandBottom);
    if (descBox != 0)
    {
        klog::line(0, "GATE",
            "newgame description box '%s' (%s): height %d -> %d "
            "(shrink %d px), gap above advanced %d px",
            descBox->getName().c_str(), descBox->getTypeName().c_str(),
            descHeightBefore, descHeightAfter, descShrink, c_ngDescGapPx);
    }
}

// Workers (no SEH here so C++ objects may live inside).

// Create-code for diagnostics: 1 = no parent widget, 2 = bad strip geometry,
// 0 = success (set by createNgWidgets, read by newgameUiTick's log lines).
int s_ngCreateCode = 0;

bool createNgWidgets(NewGameWindow* w)
{
    // Parent = the layout root (Kenshi_FloatingPanelSkin, BaseLayout at
    // NewGameWindow+0x30 -> mMainWidget at +0x38). NOT the DatapanelGUI:
    // startInfo rows are rebuilt on every scenario switch (left/right).
    MyGUI::Widget* parent = w ? w->mMainWidget : 0;
    if (parent == 0)
    {
        s_ngCreateCode = 1;
        return false;
    }
    s_ngParent = w;
    if (s_ngLayoutShiftFor != w)
        shiftNgBottomRow(parent); // once per window instance

    // Checkbox row, centered in the freed strip (all pixel sizes fixed -
    // owner round 5 spec), then converted to the parent-relative floats
    // createWidgetReal expects (relative to the CURRENT, grown panel size).
    const MyGUI::IntCoord pc = parent->getCoord();
    const float fw = (float)pc.width;
    const float fh = (float)pc.height;

    const int bandH = s_ngBandBottom - s_ngBandTop;
    if (pc.width <= 0 || pc.height <= 0 || bandH < 12)
    {
        s_ngCreateCode = 2;
        return false;
    }

    // Round 5 (owner, 2026-12-13): Kenshi's MyGUI resources have no plain
    // text skin that renders standalone ("Kenshi_TextBoxEmptySkin" produced
    // an invisible widget - the caption vanished), and MyGUI::Widget exposes
    // no getSkinName() to borrow one from an existing label. Use the
    // known-good painted-text skin, 24x24 tick + 130x28 caption.
    static const char c_caption[] = "Ironman Mode";
    const int tickW  = 24;               // square, per owner spec
    const int tickH  = 24;
    const int labelW = 130;
    const int labelH = 28;
    const int gap = 8;
    const int totalW = tickW + gap + labelW;
    if (totalW > pc.width)
    {
        s_ngCreateCode = 2;
        return false;
    }

    // Horizontally centered on BEGIN (captured in shiftNgBottomRow; the
    // widest shifted child), panel center as the fallback.
    const int centerX = (s_ngRowCenterX >= 0) ? s_ngRowCenterX : pc.width / 2;
    const int left0 = centerX - totalW / 2 + c_ngRowNudgePx; // visible center
    const int tickY  = s_ngBandTop + (bandH - tickH) / 2;
    const int labelY = s_ngBandTop + (bandH - labelH) / 2;

    s_ngTick = parent->createWidgetReal<MyGUI::Button>("Kenshi_TickBoxSkin",
        left0 / fw, tickY / fh, tickW / fw, tickH / fh,
        MyGUI::Align::Default, "IronmanNgTick");
    if (s_ngTick == 0)
    {
        s_ngCreateCode = 2;
        return false;
    }
    s_ngTick->setStateSelected(true); // default ON
    s_ngTick->eventMouseButtonClick += MyGUI::newDelegate(onNgTickClick);
    s_ngLabel = parent->createWidgetReal<MyGUI::TextBox>(
        "Kenshi_TextboxPaintedText",
        (left0 + tickW + gap) / fw, labelY / fh, labelW / fw, labelH / fh,
        MyGUI::Align::Left | MyGUI::Align::VCenter, "IronmanNgLabel");
    if (s_ngLabel != 0)
    {
        s_ngLabel->setCaption(c_caption);
        // PaintedText text colour may follow the skin; force light parchment
        // like the vanilla UI text so it stays readable on the dark panel.
        s_ngLabel->setTextColour(MyGUI::Colour(0.87f, 0.84f, 0.78f, 1.0f));
    }
    newgame_mode::reset(); // every (re)creation starts checked
    s_ngCreateCode = 0;
    return true;
}

void destroyNgWidgets()
{
    MyGUI::Button*  tick  = s_ngTick;
    MyGUI::TextBox* label = s_ngLabel;
    // Zero FIRST (traces step9_110_*: ~6700 "destroy FAULT 0xe06d7363"
    // lines): destroyWidget throws a MyGUI C++ exception when the parent
    // window was already torn down by the engine (dangling child). A fault
    // must not leave the pointers set, or the tick would retry every frame.
    s_ngTick   = 0;
    s_ngLabel  = 0;
    s_ngParent = 0;
    s_ngSkipLogged = false;
    if (tick == 0 && label == 0)
        return;
    MyGUI::Gui* g = MyGUI::Gui::getInstancePtr();
    if (g != 0)
    {
        if (tick != 0)
            g->destroyWidget(tick);
        if (label != 0)
            g->destroyWidget(label);
    }
}

// SEH wrappers (no locals with destructors inside, C2712-safe).

int guardedCreateNg(NewGameWindow* w)
{
    int code = 0;
    __try
    {
        if (!createNgWidgets(w))
            code = 1; // no window / no mMainWidget / skin rejected
    }
    __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

int guardedDestroyNg()
{
    int code = 0;
    __try
    {
        destroyNgWidgets();
    }
    __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

} // namespace

// NewGameWindow::_NV_show(bool) - cache the window instance whenever the
// scenario screen opens. Round 3 (traces step9_110_v3): the pause-menu New
// Game does NOT come through _NV_show (title=0x0, no reworked/created lines
// for that window), so setVisible and showWindow are hooked as well - one
// of them sits on every open path. Virtual -> _NV_ twin (project
// convention, same pattern as TitleScreen::_NV_show).
void (*orig_ngw_show)(NewGameWindow*, bool);
void hook_ngw_show(NewGameWindow* self, bool on)
{
    if (on)
        s_ngWindowCache = self;
    orig_ngw_show(self, on);
}

void (*orig_ngw_setVisible)(NewGameWindow*, bool);
void hook_ngw_setVisible(NewGameWindow* self, bool visible)
{
    if (visible)
        s_ngWindowCache = self;
    orig_ngw_setVisible(self, visible);
}

void (*orig_ngw_showWindow)(NewGameWindow*, MyGUI::Widget*);
void hook_ngw_showWindow(NewGameWindow* self, MyGUI::Widget* sender)
{
    s_ngWindowCache = self;
    orig_ngw_showWindow(self, sender);
}

// NewGameWindow::newGameStart(MyGUI::Widget*) - the BEGIN button. Runs BEFORE
// the original hides the window and calls SaveManager::newGame: capture the
// live tick state here (the idle tick may destroy the widgets before execute
// dispatches signal 4). Direct detour: free function, this first, orig once.
void (*orig_ngw_newGameStart)(NewGameWindow*, MyGUI::Widget*);
void hook_ngw_newGameStart(NewGameWindow* self, MyGUI::Widget* sender)
{
    if (s_ngTick != 0)
        newgame_mode::setFromCheckbox(s_ngTick->getStateSelected() != false);
    newgame_mode::armBegin();
    klog::line(_ReturnAddress(), "GATE",
        "NewGameWindow BEGIN: ironman requested=%d",
        newgame_mode::peekRequested() ? 1 : 0);
    orig_ngw_newGameStart(self, sender);
}

bool installNewGameUiHook()
{
    // RVAs (GOG header comments / Steam translation): newGameStart
    // 0x915C50 / 0x916530 (idx 5145), _NV_show 0x911730, setVisible
    // 0x9156E0, showWindow 0x9157A0. GetRealAddress resolves the running
    // platform's table.
    int failures = 0;
    failures += hook_install::add("gate", "NewGameWindow::newGameStart",
        (void*)KenshiLib::GetRealAddress(&NewGameWindow::newGameStart),
        (void*)hook_ngw_newGameStart, (void**)&orig_ngw_newGameStart);
    failures += hook_install::add("gate", "NewGameWindow::_NV_show",
        (void*)KenshiLib::GetRealAddress(&NewGameWindow::_NV_show),
        (void*)hook_ngw_show, (void**)&orig_ngw_show);
    failures += hook_install::add("gate", "NewGameWindow::setVisible",
        (void*)KenshiLib::GetRealAddress(&NewGameWindow::setVisible),
        (void*)hook_ngw_setVisible, (void**)&orig_ngw_setVisible);
    failures += hook_install::add("gate", "NewGameWindow::showWindow",
        (void*)KenshiLib::GetRealAddress(&NewGameWindow::showWindow),
        (void*)hook_ngw_showWindow, (void**)&orig_ngw_showWindow);
    return failures == 0;
}

// Window validity probe (SEH: a stale cache after the engine destroyed the
// window must become a log line, not a crash). 0 = hidden/absent,
// 1 = visible, -1 = fault (invalid pointer).
int ngwVisible(NewGameWindow* w)
{
    if (w == 0)
        return 0;
    int res = 0;
    __try
    {
        if (w->mMainWidget == 0)
            res = 0;
        else
            res = w->getVisible() ? 1 : 0;
    }
    __except (res = -1, EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return res;
}

void newgameUiTick(void* caller)
{
    // Create/destroy ONLY here (idle execute tick), same contract as the
    // Step 6.5 modal box. Window lookup: title screen first, then the
    // _NV_show cache (pause-menu New Game while a session runs).
    NewGameWindow* w = (au && au->titleScreen)
        ? au->titleScreen->newGameWindow : s_ngWindowCache;
    const int vis = ngwVisible(w);
    if (vis < 0 && w == s_ngWindowCache)
        s_ngWindowCache = 0; // dangling cache: the engine destroyed the window
    const bool visible = (vis == 1);

    if (s_ngTick != 0 && (!visible || w != s_ngParent))
    {
        // Window closed (BEGIN/Cancel) or rebuilt: drop the widgets. BEGIN
        // already captured the state; Cancel falls back to the default.
        const int fault = guardedDestroyNg();
        if (fault != 0)
            klog::line(caller, "GATE",
                "newgame checkbox destroy FAULT 0x%x (widgets detached, pointers cleared)",
                fault);
        if (!visible)
            newgame_mode::reset();
    }

    if (visible && s_ngTick == 0 && w != 0)
    {
        const int code = guardedCreateNg(w);
        if (code == 0)
        {
            s_ngSkipLogged = false;
            klog::line(caller, "GATE",
                "newgame checkbox created (Ironman Mode, default checked)");
        }
        else if (!s_ngSkipLogged)
        {
            s_ngSkipLogged = true; // one line per window open, not per frame
            if (s_ngCreateCode == 1)
                klog::line(caller, "GATE",
                    "newgame checkbox skipped: no parent widget");
            else if (s_ngCreateCode == 2)
                klog::line(caller, "GATE",
                    "newgame checkbox skipped: bad strip geometry (band %d..%d)",
                    s_ngBandTop, s_ngBandBottom);
            else
                klog::line(caller, "GATE",
                    "newgame checkbox create FAULT 0x%x", code);
        }
    }
}

void showPendingMenuBox(void* caller)
{
    if (s_boxDestroyPending)
    {
        s_boxDestroyPending = false;
        const int fault = guardedDestroyBox();
        if (fault != 0)
            klog::line(caller, "GATE", "menu box destroy FAULT 0x%x", fault);
        else
            klog::line(caller, "GATE", "menu box closed by the player");
    }
    if (s_boxWindow != 0)
        return; // a box is already open; the pending text waits
    if (!s_pendingBox || s_pendingBoxText.empty())
        return;
    s_pendingBox = false;
    const std::string message(s_pendingBoxText);
    s_pendingBoxText.clear();
    const int code = guardedCreateBox(message);
    if (code == 0)
        klog::line(caller, "GATE", "menu box shown: \"%s\"", message.c_str());
    else if (code == 1)
        klog::line(caller, "GATE", "menu box skipped: MyGUI::Gui singleton missing");
    else
        klog::line(caller, "GATE",
            "menu box create FAULT 0x%x (skin name rejected?); text was: \"%s\"",
            code, message.c_str());
}

void menuMessageBox(const char* message)
{
    if (message == 0 || message[0] == '\0')
        return;
    s_pendingBoxText = message;
    s_pendingBox = true;
}

} // namespace ironman_gate
