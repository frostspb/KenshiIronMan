// Step 1 tracer: logging detours (PLAN.md D10, rows A1-D3).
//
// Every detour is a free function with an explicit 'this' first argument
// (x64: this travels in RCX), calls the original exactly once and only logs.
// No save/load behaviour is changed here. Overloads are resolved with
// static_cast before GetRealAddress. Virtual functions are hooked through
// their non-virtual _NV_ twins (GetRealAddress does not work with vtables).

#if KENSHI_IRONMAN_TRACER

#include "tracer_internal.h"
#include "tracer.h"

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <Debug.h>          // DebugLog / ErrorLog (global functions, no KenshiLib namespace)
#include <core/Functions.h> // KenshiLib::AddHook / GetRealAddress
#include <kenshi/Globals.h>
#include <kenshi/SaveManager.h>
#include <kenshi/SaveFileSystem.h>
#include <kenshi/GameWorld.h>
#include <kenshi/PlayerInterface.h>
#include <kenshi/Character.h>
#include <kenshi/KingOfRenderThread.h>
#include <kenshi/gui/TitleScreen.h>
#include <kenshi/gui/ForgottenGUI.h>
#include <kenshi/InputHandler.h>
#pragma warning(pop)

// PerfTimer.h (via Character.h) has already included <Windows.h> and defined
// these; guard the redefinition to avoid C4005.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace {

// ---------------------------------------------------------------- A. SaveManager

// A1 SaveManager::save(const std::string&, bool autosave)
void (*orig_save)(SaveManager*, const std::string&, bool);
void hook_save(SaveManager* self, const std::string& name, bool autosave)
{
    TRACER_LOG("SaveManager::save", "name=\"%s\" autosave=%d", name.c_str(), autosave ? 1 : 0);
    orig_save(self, name, autosave);
}

// A2 SaveManager::load(const SaveInfo&, bool resetPos)
void (*orig_load_info)(SaveManager*, const SaveInfo&, bool);
void hook_load_info(SaveManager* self, const SaveInfo& s, bool resetPos)
{
    TRACER_LOG("SaveManager::load(SaveInfo)", "name=\"%s\" location=\"%s\" resetPos=%d",
        s.name.c_str(), s.location.c_str(), resetPos ? 1 : 0);
    orig_load_info(self, s, resetPos);
}

// A3 SaveManager::load(const std::string&)
void (*orig_load_name)(SaveManager*, const std::string&);
void hook_load_name(SaveManager* self, const std::string& name)
{
    TRACER_LOG("SaveManager::load(string)", "name=\"%s\"", name.c_str());
    orig_load_name(self, name);
}

// A4 SaveManager::saveGame(location, name) - the real on-disk target
int (*orig_saveGame)(SaveManager*, const std::string&, const std::string&);
int hook_saveGame(SaveManager* self, const std::string& location, const std::string& name)
{
    TRACER_LOG("SaveManager::saveGame", "location=\"%s\" name=\"%s\"",
        location.c_str(), name.c_str());
    return orig_saveGame(self, location, name);
}

// A5 SaveManager::loadGame(location, name)
int (*orig_loadGame)(SaveManager*, const std::string&, const std::string&);
int hook_loadGame(SaveManager* self, const std::string& location, const std::string& name)
{
    TRACER_LOG("SaveManager::loadGame", "location=\"%s\" name=\"%s\"",
        location.c_str(), name.c_str());
    return orig_loadGame(self, location, name);
}

// A6 SaveManager::newGame(startId) - passport creation point (R4)
void (*orig_newGame)(SaveManager*, const std::string&);
void hook_newGame(SaveManager* self, const std::string& startId)
{
    TRACER_LOG("SaveManager::newGame", "startId=\"%s\"", startId.c_str());
    orig_newGame(self, startId);
}

// A7 SaveManager::import(SaveInfo, flags) - alternative load path
void (*orig_import)(SaveManager*, const SaveInfo&, int);
void hook_import(SaveManager* self, const SaveInfo& s, int flags)
{
    TRACER_LOG("SaveManager::import", "name=\"%s\" location=\"%s\" flags=0x%x",
        s.name.c_str(), s.location.c_str(), flags);
    orig_import(self, s, flags);
}

// A8 SaveManager::execute() - logs the pending request before/after (only when signal != 0)
void (*orig_execute)(SaveManager*);
void hook_execute(SaveManager* self)
{
    const int signalBefore = self ? self->signal : 0;
    if (signalBefore != 0)
        TRACER_LOG("SaveManager::execute", "BEFORE signal=%d flags=0x%x delay=%d name=\"%s\" location=\"%s\"",
            self->signal, self->flags, self->delay, self->name.c_str(), self->location.c_str());
    orig_execute(self);
    const int signalAfter = self ? self->signal : 0;
    if (signalBefore != 0 || signalAfter != 0)
        TRACER_LOG("SaveManager::execute", "AFTER signal=%d name=\"%s\" location=\"%s\"",
            signalAfter, self ? self->name.c_str() : "(null)",
            self ? self->location.c_str() : "(null)");
}

// A9 SaveManager::updateAutoSave() - logs only when autoSaveTimer is reset
void (*orig_updateAutoSave)(SaveManager*);
void hook_updateAutoSave(SaveManager* self)
{
    const float timerBefore = self ? self->autoSaveTimer : 0.0f;
    orig_updateAutoSave(self);
    if (self && self->autoSaveTimer != timerBefore)
        TRACER_LOG("SaveManager::updateAutoSave", "autoSaveTimer %.3f -> %.3f (reset)",
            timerBefore, self->autoSaveTimer);
}

// A10 menu opens
void (*orig_showSave)(SaveManager*);
void hook_showSave(SaveManager* self)
{
    TRACER_LOG("SaveManager::showSave", "save menu opened");
    orig_showSave(self);
}

void (*orig_showLoad)(SaveManager*);
void hook_showLoad(SaveManager* self)
{
    TRACER_LOG("SaveManager::showLoad", "load menu opened");
    orig_showLoad(self);
}

// A11 SaveManager::scanGames overloads - dump the list after the original
int (*orig_scanGames)(SaveManager*, lektor<SaveInfo>&, bool);
int hook_scanGames(SaveManager* self, lektor<SaveInfo>& list, bool loadDetails)
{
    const int res = orig_scanGames(self, list, loadDetails);
    tracer::dumpSaveList("SaveManager::scanGames", list);
    return res;
}

int (*orig_scanGamesLoc)(SaveManager*, const std::string&, lektor<SaveInfo>&, bool);
int hook_scanGamesLoc(SaveManager* self, const std::string& location, lektor<SaveInfo>& list, bool loadDetails)
{
    const int res = orig_scanGamesLoc(self, location, list, loadDetails);
    tracer::dumpSaveList("SaveManager::scanGames(location)", list);
    return res;
}

// ---------------------------------------------------------------- B. Lifecycle

// B1-B3 Title screen buttons (exit / continue / load)
void (*orig_title_exitGame)(TitleScreen*, MyGUI::Widget*);
void hook_title_exitGame(TitleScreen* self, MyGUI::Widget* sender)
{
    TRACER_LOG("TitleScreen::exitGame", "sender=%p", (void*)sender);
    orig_title_exitGame(self, sender);
}

void (*orig_title_continueGame)(TitleScreen*, MyGUI::Widget*);
void hook_title_continueGame(TitleScreen* self, MyGUI::Widget* sender)
{
    TRACER_LOG("TitleScreen::continueGame", "sender=%p", (void*)sender);
    orig_title_continueGame(self, sender);
}

void (*orig_title_loadGame)(TitleScreen*, MyGUI::Widget*);
void hook_title_loadGame(TitleScreen* self, MyGUI::Widget* sender)
{
    TRACER_LOG("TitleScreen::loadGame", "sender=%p", (void*)sender);
    orig_title_loadGame(self, sender);
}

// B4 Title screen constructor (UI-thread init marker)
TitleScreen* (*orig_title_ctor)(TitleScreen*);
TitleScreen* hook_title_ctor(TitleScreen* self)
{
    TRACER_LOG("TitleScreen::_CONSTRUCTOR", "this=%p", (void*)self);
    return orig_title_ctor(self);
}

// B5 TitleScreen::_NV_show(bool) (virtual twin)
void (*orig_title_show)(TitleScreen*, bool);
void hook_title_show(TitleScreen* self, bool on)
{
    TRACER_LOG("TitleScreen::_NV_show", "on=%d", on ? 1 : 0);
    orig_title_show(self, on);
}

// B6 KingOfRenderThread::deleteTitleScreen
void (*orig_deleteTitleScreen)(KingOfRenderThread*);
void hook_deleteTitleScreen(KingOfRenderThread* self)
{
    TRACER_LOG("KingOfRenderThread::deleteTitleScreen", "titleScreen=%p",
        (void*)(self ? self->titleScreen : 0));
    orig_deleteTitleScreen(self);
}

// B7 GameWorld::resetGame
void (*orig_resetGame)(GameWorld*);
void hook_resetGame(GameWorld* self)
{
    TRACER_LOG("GameWorld::resetGame", "this=%p", (void*)self);
    orig_resetGame(self);
}

// B8 GameWorld::_clearAndDestroyGameWorldStuff
void (*orig_clearDestroy)(GameWorld*);
void hook_clearDestroy(GameWorld* self)
{
    TRACER_LOG("GameWorld::_clearAndDestroyGameWorldStuff", "this=%p", (void*)self);
    orig_clearDestroy(self);
}

// B9 ForgottenGUI::shutDown
void (*orig_guiShutDown)(ForgottenGUI*);
void hook_guiShutDown(ForgottenGUI* self)
{
    TRACER_LOG("ForgottenGUI::shutDown", "this=%p", (void*)self);
    orig_guiShutDown(self);
}

// B10 PlayerInterface::clearAndReset
void (*orig_playerClearReset)(PlayerInterface*);
void hook_playerClearReset(PlayerInterface* self)
{
    TRACER_LOG("PlayerInterface::clearAndReset", "this=%p", (void*)self);
    orig_playerClearReset(self);
}

// B11 GameWorld::loadAllPlatoons - "load finished" marker
void (*orig_loadAllPlatoons)(GameWorld*);
void hook_loadAllPlatoons(GameWorld* self)
{
    TRACER_LOG("GameWorld::loadAllPlatoons", "this=%p", (void*)self);
    orig_loadAllPlatoons(self);
}

// ---------------------------------------------------------------- C. Death

// C1 Character::declareDead
void (*orig_declareDead)(Character*);
void hook_declareDead(Character* self)
{
    if (self)
        TRACER_LOG("Character::declareDead", "name=\"%s\" isPlayerCharacter=%d",
            self->_NV_getName().c_str(), self->isPlayerCharacter() ? 1 : 0);
    else
        TRACER_LOG("Character::declareDead", "this=NULL");
    orig_declareDead(self);
}

// C2 GameWorld::addToDeathParade
void (*orig_addToDeathParade)(GameWorld*, Character*);
void hook_addToDeathParade(GameWorld* self, Character* who)
{
    if (who)
        TRACER_LOG("GameWorld::addToDeathParade", "name=\"%s\" isPlayerCharacter=%d",
            who->_NV_getName().c_str(), who->isPlayerCharacter() ? 1 : 0);
    else
        TRACER_LOG("GameWorld::addToDeathParade", "who=NULL");
    orig_addToDeathParade(self, who);
}

// C3 GameWorld::removeFromDeathParade
bool (*orig_removeFromDeathParade)(GameWorld*, Character*);
bool hook_removeFromDeathParade(GameWorld* self, Character* who)
{
    if (who)
        TRACER_LOG("GameWorld::removeFromDeathParade", "name=\"%s\" isPlayerCharacter=%d",
            who->_NV_getName().c_str(), who->isPlayerCharacter() ? 1 : 0);
    else
        TRACER_LOG("GameWorld::removeFromDeathParade", "who=NULL");
    return orig_removeFromDeathParade(self, who);
}

// C4 GameWorld::removeFromUpdateListMain - player faction logged,
// every other character only bumps a counter (reported in the snapshot).
void (*orig_removeFromUpdateListMain)(GameWorld*, Character*);
void hook_removeFromUpdateListMain(GameWorld* self, Character* character)
{
    if (character && character->isPlayerCharacter())
        TRACER_LOG("GameWorld::removeFromUpdateListMain",
            "player char name=\"%s\" (non-player removals so far: %u)",
            character->_NV_getName().c_str(), tracer::nonPlayerRemovals());
    else
        tracer::bumpNonPlayerRemoval();
    orig_removeFromUpdateListMain(self, character);
}

// ---------------------------------------------------------------- D. Pulse sources

// D1 InputHandler::sendEvent - command name fired by a key press
void (*orig_sendEvent)(InputHandler*, const std::string&);
void hook_sendEvent(InputHandler* self, const std::string& name)
{
    TRACER_LOG("InputHandler::sendEvent", "event=\"%s\"", name.c_str());
    orig_sendEvent(self, name);
}

// D2 KingOfRenderThread::mainloop - pulse source candidate (main menu + game).
// If this is the never-returning loop itself, the pulse simply never fires
// (risk #2 in the plan); D3 still ticks inside the game.
void (*orig_kortMainloop)(KingOfRenderThread*, float);
void hook_kortMainloop(KingOfRenderThread* self, float time)
{
    orig_kortMainloop(self, time);
    tracer::pulse("KingOfRenderThread::mainloop");
}

// D3 GameWorld::_NV_mainLoop_GPUSensitiveStuff - pulse source in game
void (*orig_gwMainLoopGPU)(GameWorld*, float);
void hook_gwMainLoopGPU(GameWorld* self, float time)
{
    orig_gwMainLoopGPU(self, time);
    tracer::pulse("GameWorld::mainLoop_GPUSensitiveStuff");
}

// ---------------------------------------------------------------- install table

int addOneHook(const char* name, void* target, void* detour, void** original)
{
    if (KenshiLib::AddHook(target, detour, original) == KenshiLib::SUCCESS)
        return 0;
    // ErrorLog / DebugLog are free functions declared in Debug.h (no KenshiLib namespace).
    ErrorLog(std::string("KenshiIronMan tracer: hook FAILED: ").append(name).c_str());
    return 1;
}

} // namespace

namespace tracer {

bool install()
{
    initTiming();

    int failures = 0;

    // A: save/load path
    failures += addOneHook("SaveManager::save",
        (void*)KenshiLib::GetRealAddress(&SaveManager::save), (void*)hook_save, (void**)&orig_save);
    failures += addOneHook("SaveManager::load(SaveInfo)",
        (void*)KenshiLib::GetRealAddress(static_cast<void (SaveManager::*)(const SaveInfo&, bool)>(&SaveManager::load)),
        (void*)hook_load_info, (void**)&orig_load_info);
    failures += addOneHook("SaveManager::load(string)",
        (void*)KenshiLib::GetRealAddress(static_cast<void (SaveManager::*)(const std::string&)>(&SaveManager::load)),
        (void*)hook_load_name, (void**)&orig_load_name);
    failures += addOneHook("SaveManager::saveGame",
        (void*)KenshiLib::GetRealAddress(&SaveManager::saveGame), (void*)hook_saveGame, (void**)&orig_saveGame);
    failures += addOneHook("SaveManager::loadGame",
        (void*)KenshiLib::GetRealAddress(&SaveManager::loadGame), (void*)hook_loadGame, (void**)&orig_loadGame);
    failures += addOneHook("SaveManager::newGame",
        (void*)KenshiLib::GetRealAddress(&SaveManager::newGame), (void*)hook_newGame, (void**)&orig_newGame);
    failures += addOneHook("SaveManager::import",
        (void*)KenshiLib::GetRealAddress(&SaveManager::import), (void*)hook_import, (void**)&orig_import);
    failures += addOneHook("SaveManager::execute",
        (void*)KenshiLib::GetRealAddress(&SaveManager::execute), (void*)hook_execute, (void**)&orig_execute);
    failures += addOneHook("SaveManager::updateAutoSave",
        (void*)KenshiLib::GetRealAddress(&SaveManager::updateAutoSave), (void*)hook_updateAutoSave, (void**)&orig_updateAutoSave);
    failures += addOneHook("SaveManager::showSave",
        (void*)KenshiLib::GetRealAddress(&SaveManager::showSave), (void*)hook_showSave, (void**)&orig_showSave);
    failures += addOneHook("SaveManager::showLoad",
        (void*)KenshiLib::GetRealAddress(&SaveManager::showLoad), (void*)hook_showLoad, (void**)&orig_showLoad);
    failures += addOneHook("SaveManager::scanGames",
        (void*)KenshiLib::GetRealAddress(static_cast<int (SaveManager::*)(lektor<SaveInfo>&, bool)>(&SaveManager::scanGames)),
        (void*)hook_scanGames, (void**)&orig_scanGames);
    failures += addOneHook("SaveManager::scanGames(location)",
        (void*)KenshiLib::GetRealAddress(static_cast<int (SaveManager::*)(const std::string&, lektor<SaveInfo>&, bool)>(&SaveManager::scanGames)),
        (void*)hook_scanGamesLoc, (void**)&orig_scanGamesLoc);

    // B: lifecycle
    failures += addOneHook("TitleScreen::exitGame",
        (void*)KenshiLib::GetRealAddress(&TitleScreen::exitGame), (void*)hook_title_exitGame, (void**)&orig_title_exitGame);
    failures += addOneHook("TitleScreen::continueGame",
        (void*)KenshiLib::GetRealAddress(&TitleScreen::continueGame), (void*)hook_title_continueGame, (void**)&orig_title_continueGame);
    failures += addOneHook("TitleScreen::loadGame",
        (void*)KenshiLib::GetRealAddress(&TitleScreen::loadGame), (void*)hook_title_loadGame, (void**)&orig_title_loadGame);
    failures += addOneHook("TitleScreen::_CONSTRUCTOR",
        (void*)KenshiLib::GetRealAddress(&TitleScreen::_CONSTRUCTOR), (void*)hook_title_ctor, (void**)&orig_title_ctor);
    failures += addOneHook("TitleScreen::_NV_show",
        (void*)KenshiLib::GetRealAddress(&TitleScreen::_NV_show), (void*)hook_title_show, (void**)&orig_title_show);
    failures += addOneHook("KingOfRenderThread::deleteTitleScreen",
        (void*)KenshiLib::GetRealAddress(&KingOfRenderThread::deleteTitleScreen), (void*)hook_deleteTitleScreen, (void**)&orig_deleteTitleScreen);
    failures += addOneHook("GameWorld::resetGame",
        (void*)KenshiLib::GetRealAddress(&GameWorld::resetGame), (void*)hook_resetGame, (void**)&orig_resetGame);
    failures += addOneHook("GameWorld::_clearAndDestroyGameWorldStuff",
        (void*)KenshiLib::GetRealAddress(&GameWorld::_clearAndDestroyGameWorldStuff), (void*)hook_clearDestroy, (void**)&orig_clearDestroy);
    failures += addOneHook("ForgottenGUI::shutDown",
        (void*)KenshiLib::GetRealAddress(&ForgottenGUI::shutDown), (void*)hook_guiShutDown, (void**)&orig_guiShutDown);
    failures += addOneHook("PlayerInterface::clearAndReset",
        (void*)KenshiLib::GetRealAddress(&PlayerInterface::clearAndReset), (void*)hook_playerClearReset, (void**)&orig_playerClearReset);
    failures += addOneHook("GameWorld::loadAllPlatoons",
        (void*)KenshiLib::GetRealAddress(&GameWorld::loadAllPlatoons), (void*)hook_loadAllPlatoons, (void**)&orig_loadAllPlatoons);

    // C: death
    failures += addOneHook("Character::declareDead",
        (void*)KenshiLib::GetRealAddress(&Character::declareDead), (void*)hook_declareDead, (void**)&orig_declareDead);
    failures += addOneHook("GameWorld::addToDeathParade",
        (void*)KenshiLib::GetRealAddress(&GameWorld::addToDeathParade), (void*)hook_addToDeathParade, (void**)&orig_addToDeathParade);
    failures += addOneHook("GameWorld::removeFromDeathParade",
        (void*)KenshiLib::GetRealAddress(&GameWorld::removeFromDeathParade), (void*)hook_removeFromDeathParade, (void**)&orig_removeFromDeathParade);
    failures += addOneHook("GameWorld::removeFromUpdateListMain",
        (void*)KenshiLib::GetRealAddress(&GameWorld::removeFromUpdateListMain), (void*)hook_removeFromUpdateListMain, (void**)&orig_removeFromUpdateListMain);

    // D: input + pulse sources
    failures += addOneHook("InputHandler::sendEvent",
        (void*)KenshiLib::GetRealAddress(&InputHandler::sendEvent), (void*)hook_sendEvent, (void**)&orig_sendEvent);
    failures += addOneHook("KingOfRenderThread::mainloop",
        (void*)KenshiLib::GetRealAddress(&KingOfRenderThread::mainloop), (void*)hook_kortMainloop, (void**)&orig_kortMainloop);
    failures += addOneHook("GameWorld::_NV_mainLoop_GPUSensitiveStuff",
        (void*)KenshiLib::GetRealAddress(&GameWorld::_NV_mainLoop_GPUSensitiveStuff), (void*)hook_gwMainLoopGPU, (void**)&orig_gwMainLoopGPU);

    return failures == 0;
}

} // namespace tracer

#endif // KENSHI_IRONMAN_TRACER
