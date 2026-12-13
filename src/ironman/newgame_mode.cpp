// newgame_mode.cpp - see newgame_mode.h. Plain namespace-scope state, main
// thread only (checkbox clicks and execute both run there), no mutex needed.

#include "newgame_mode.h"

namespace newgame_mode
{

namespace
{
// Default ON: the checkbox ships checked; an unchecked BEGIN is the
// explicit "vanilla session" the player asks for.
bool s_requested = true;
// BEGIN was clicked; the request is waiting for execute(signal 4).
bool s_pending   = false;
}

void reset()
{
    s_requested = true;
    s_pending   = false;
}

void setFromCheckbox(bool on)
{
    s_requested = on;
}

void armBegin()
{
    s_pending = true;
}

bool peekRequested()
{
    return s_pending ? s_requested : true;
}

bool consumeForMenuNewGame()
{
    const bool result = s_pending ? s_requested : true;
    // One-shot: consumed. Back to the default so a later scenario-screen
    // BEGIN without a fresh armBegin (e.g. a rebuilt window) is Ironman ON.
    s_pending   = false;
    s_requested = true;
    return result;
}

} // namespace newgame_mode
