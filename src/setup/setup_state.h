#pragma once

typedef enum {
    SETUP_SCREEN_WELCOME,
    SETUP_SCREEN_METHOD,
    SETUP_SCREEN_USB,
    SETUP_SCREEN_WIFI,
    SETUP_SCREEN_INSTALL,
} setup_screen_t;

typedef enum {
    SETUP_EVENT_NEXT,
    SETUP_EVENT_BACK,
    SETUP_EVENT_USB,
    SETUP_EVENT_WIFI,
    SETUP_EVENT_INSTALL,
} setup_event_t;

setup_screen_t setup_state_transition(setup_screen_t screen, setup_event_t event);
