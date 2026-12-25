#include "setup_state.h"

setup_screen_t setup_state_transition(setup_screen_t screen, setup_event_t event)
{
    switch (screen) {
    case SETUP_SCREEN_WELCOME:
        return event == SETUP_EVENT_NEXT ? SETUP_SCREEN_METHOD : screen;
    case SETUP_SCREEN_METHOD:
        if (event == SETUP_EVENT_BACK) return SETUP_SCREEN_WELCOME;
        if (event == SETUP_EVENT_USB) return SETUP_SCREEN_USB;
        if (event == SETUP_EVENT_WIFI) return SETUP_SCREEN_WIFI;
        return screen;
    case SETUP_SCREEN_USB:
        if (event == SETUP_EVENT_INSTALL) return SETUP_SCREEN_INSTALL;
        return event == SETUP_EVENT_BACK ? SETUP_SCREEN_METHOD : screen;
    case SETUP_SCREEN_WIFI:
        return event == SETUP_EVENT_BACK ? SETUP_SCREEN_METHOD : screen;
    case SETUP_SCREEN_INSTALL:
        return event == SETUP_EVENT_BACK ? SETUP_SCREEN_USB : screen;
    }
    return SETUP_SCREEN_WELCOME;
}
