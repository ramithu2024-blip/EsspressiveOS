#include <assert.h>
#include "setup_state.h"

int main(void)
{
    setup_screen_t screen = SETUP_SCREEN_WELCOME;
    screen = setup_state_transition(screen, SETUP_EVENT_NEXT);
    assert(screen == SETUP_SCREEN_METHOD);
    screen = setup_state_transition(screen, SETUP_EVENT_USB);
    assert(screen == SETUP_SCREEN_USB);
    screen = setup_state_transition(screen, SETUP_EVENT_INSTALL);
    assert(screen == SETUP_SCREEN_INSTALL);
    screen = setup_state_transition(screen, SETUP_EVENT_BACK);
    assert(screen == SETUP_SCREEN_USB);
    screen = setup_state_transition(screen, SETUP_EVENT_BACK);
    assert(screen == SETUP_SCREEN_METHOD);
    screen = setup_state_transition(screen, SETUP_EVENT_WIFI);
    assert(screen == SETUP_SCREEN_WIFI);
    screen = setup_state_transition(screen, SETUP_EVENT_BACK);
    assert(screen == SETUP_SCREEN_METHOD);
    screen = setup_state_transition(screen, SETUP_EVENT_BACK);
    assert(screen == SETUP_SCREEN_WELCOME);
    assert(setup_state_transition(SETUP_SCREEN_USB, SETUP_EVENT_WIFI) ==
           SETUP_SCREEN_USB);
    return 0;
}
