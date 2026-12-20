#ifndef __MDFN_DRIVERS_MENU_H
#define __MDFN_DRIVERS_MENU_H

#include <SDL.h>

//
// The built-in menu, drawn with Dear ImGui over the game picture.
//
// MT_ functions run on the main (video and event) thread, GT_ functions on the
// game thread.
//

#include <string>

// Call once from main() before the game thread exists.
void Menu_Init(void);

// True while the menu (or the launcher) is on screen.  Safe from either thread.
bool Menu_IsOpen(void);

// Error and warning text, so the launcher can show why a game did not start.
// Safe from either thread.
void Menu_NoteNotice(bool error, const char* text);
void Menu_Log(const char* text);	// any thread: a line for the Log page

//
// Launcher, shown when Mednafen starts without a game (main thread).
//
void Menu_MT_SetLauncher(bool active);
bool Menu_MT_LauncherActive(void);

// The game the user picked, once.
bool Menu_MT_TakeLaunchRequest(std::string* path);

// The game started: remember it in the recent list.  The game did not
// start: show why in the launcher.
void Menu_MT_LaunchSucceeded(const std::string& path);
void Menu_MT_LaunchFailed(const std::string& path);

// Requests from the in-game menu, read by the main loop.
bool Menu_MT_TakeCloseGameRequest(void);
bool Menu_MT_TakeQuitRequest(void);

// Whether the in-game menu offers "Close game" (back to the launcher).
void Menu_MT_SetCanCloseGame(bool can);

// Command key pressed (game thread): opens the menu and pauses the game.
void Menu_GT_Open(void);

// Command key pressed (game thread): turns scanlines on or off, whichever shader is
// in use, as the menu's Scanlines switch does.
void Menu_GT_ToggleScanlines(void);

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
