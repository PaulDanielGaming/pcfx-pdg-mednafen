#ifndef __MDFN_DRIVERS_IMGUI_GL_H
#define __MDFN_DRIVERS_IMGUI_GL_H

// Fetches the GL functions Dear ImGui's OpenGL 2 renderer uses.  Call with the
// GL context current; returns false if a required function is missing.
bool MenuGL_Load(void);

// Put Mednafen's shader program, texture unit and buffer bindings aside
// before the menu draws, and put them back afterwards.
void MenuGL_SaveState(void);
void MenuGL_RestoreState(void);

// Launcher: clear the whole window (call after MenuGL_Load()).
void MenuGL_Clear(int w, int h);

#endif
