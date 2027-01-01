// The game window and what the person does to it. Windows calls windowProc, so its state is a single global: ui.
#pragma once
#include <windows.h>

class Renderer;

struct UiState {
    Renderer* renderer = nullptr;
    bool quit = false, menuOpen = false, shopOpen = false, chatOpen = false,  // shopOpen: the buy menu; chatOpen: typing in chat
        focused = true, ready = false;
    long mouseX = 0, mouseY = 0;  // counts since the last frame
    long wheel[2]{};  // turns up and down since the last frame
    int captureAction = -1, captureSlot = 0;  // key being chosen in the menu
    bool captureReleased = false;
    bool holdsEscape = false;  // a list, a question or a text being written takes the Esc
    bool unattended = false;  // a test: nothing may open another window, or touch the mouse and the clipboard
};

extern UiState ui;

// Borderless full screen on the main monitor, or a small window.
HWND createWindow(HINSTANCE instance, bool full);
