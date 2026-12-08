#ifndef __MDFN_DRIVERS_MENU_H
#define __MDFN_DRIVERS_MENU_H

#include <SDL.h>

//
// The built-in menu, drawn with Dear ImGui over the game picture.
//
// MT_ functions run on the main (video and event) thread, GT_ functions on the
// game thread.
//

// True while the menu is on screen.  Safe from either thread.
bool Menu_IsOpen(void);

// Command key pressed (game thread): opens the menu and pauses the game.
void Menu_GT_Open(void);

// Called by the game thread every frame, paused or not.  Applies settings the
// menu changed and keeps the game paused for as long as the menu is open.
void Menu_GT_Update(void);

// Feed one SDL event to the menu.  Returns true when the menu used it and the
// game must not see it.
bool Menu_MT_Event(const SDL_Event* event);

// True once after the menu opened or closed, so the caller can reapply the
// cursor and mouse-grab state.
bool Menu_MT_InputModeChanged(void);

// Draw the menu (OpenGL video driver only), just before the buffer swap.
void Menu_MT_Draw(SDL_Window* window, int screen_w, int screen_h);

// The GL context is about to be destroyed (video mode change or shutdown).
void Menu_MT_GLLost(void);

// The window is about to be destroyed.
void Menu_MT_Kill(void);

#endif
