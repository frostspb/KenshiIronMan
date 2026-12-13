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

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <mygui/MyGUI_Gui.h>
#include <mygui/MyGUI_Window.h>
#include <mygui/MyGUI_TextBox.h>
#include <mygui/MyGUI_Button.h>
#include <mygui/MyGUI_Delegate.h>
#include <mygui/MyGUI_InputManager.h>
#include <mygui/MyGUI_Widget.h>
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
