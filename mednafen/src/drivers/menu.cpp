/******************************************************************************/
/* Mednafen - Multi-system Emulator                                           */
/******************************************************************************/
/* menu.cpp:
**  The built-in menu (PC-FX PDG build), drawn with Dear ImGui.
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software Foundation, Inc.,
** 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/

#include "main.h"
#include "menu.h"
#include "imgui_gl.h"

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_opengl2.h"

#include <atomic>

static std::atomic<bool> MenuOpen(false);

// Game thread only.
static bool GT_PausedByMenu = false;

// Main thread only.
static bool MT_LastOpen = false;
static bool MT_InputModeChanged = false;
static bool MT_Ready = false;		// ImGui context and SDL backend up
static bool MT_GLReady = false;		// OpenGL renderer up on the current context
static bool MT_GLFailed = false;
static SDL_Window* MT_Window = nullptr;
static float MT_Scale = 0;
static ImGuiStyle MT_BaseStyle;

bool Menu_IsOpen(void)
{
 return MenuOpen.load(std::memory_order_acquire);
}

//
// Game thread
//
void Menu_GT_Open(void)
{
 MenuOpen.store(true, std::memory_order_release);
 if(!GT_PausedByMenu)
 {
  PauseGameLoop(true);
  GT_PausedByMenu = true;
 }
}

void Menu_GT_Update(void)
{
 const bool open = Menu_IsOpen();

 if(open != GT_PausedByMenu)
 {
  PauseGameLoop(open);
  GT_PausedByMenu = open;
 }
}

//
// Main thread
//
static void MT_Close(void)
{
 MenuOpen.store(false, std::memory_order_release);
}

static void MT_Init(SDL_Window* window)
{
 IMGUI_CHECKVERSION();
 ImGui::CreateContext();

 ImGuiIO& io = ImGui::GetIO();
 io.IniFilename = nullptr;
 io.LogFilename = nullptr;
 io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

 ImGui::StyleColorsDark();
 MT_BaseStyle = ImGui::GetStyle();

 io.Fonts->AddFontDefaultVector();

 ImGui_ImplSDL2_InitForOpenGL(window, SDL_GL_GetCurrentContext());
 MT_Window = window;
 MT_Ready = true;
}

void Menu_MT_GLLost(void)
{
 if(MT_GLReady)
 {
  ImGui_ImplOpenGL2_Shutdown();
  MT_GLReady = false;
 }
 MT_GLFailed = false;
}

void Menu_MT_Kill(void)
{
 Menu_MT_GLLost();

 if(MT_Ready)
 {
  ImGui_ImplSDL2_Shutdown();
  ImGui::DestroyContext();
  MT_Ready = false;
  MT_Window = nullptr;
 }
}

bool Menu_MT_InputModeChanged(void)
{
 const bool open = Menu_IsOpen();

 if(open != MT_LastOpen)
 {
  MT_LastOpen = open;
  MT_InputModeChanged = true;

  if(!open)
   SDL_SetCursor(SDL_GetDefaultCursor());
 }

 if(MT_InputModeChanged)
 {
  MT_InputModeChanged = false;
  return true;
 }

 return false;
}

bool Menu_MT_Event(const SDL_Event* event)
{
 if(!Menu_IsOpen())
  return false;

 if(MT_Ready)
  ImGui_ImplSDL2_ProcessEvent(event);

 switch(event->type)
 {
  case SDL_KEYDOWN:
	if(!event->key.repeat && (event->key.keysym.sym == SDLK_ESCAPE || event->key.keysym.sym == SDLK_F4))
	{
	 // Escape closes a pop-up first, then the menu.
	 if(event->key.keysym.sym == SDLK_F4 || !(MT_Ready && ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)))
	  MT_Close();
	}
	return true;

  // Key releases still reach the game thread, so no key stays held down
  // there while the menu has the keyboard.
  case SDL_KEYUP:
	return false;

  case SDL_TEXTINPUT:
  case SDL_TEXTEDITING:
  case SDL_MOUSEMOTION:
  case SDL_MOUSEBUTTONDOWN:
  case SDL_MOUSEBUTTONUP:
  case SDL_MOUSEWHEEL:
	return true;
 }

 return false;
}

static void MT_UpdateScale(int screen_w, int screen_h)
{
 float scale = (float)std::min<int>(screen_w * 9 / 16, screen_h) / 720.0f;

 scale = std::max<float>(1.0f, std::min<float>(3.0f, scale));
 scale = floorf(scale * 4 + 0.5f) / 4;

 if(scale != MT_Scale)
 {
  ImGuiStyle& style = ImGui::GetStyle();

  style = MT_BaseStyle;
  style.ScaleAllSizes(scale);
  style.FontSizeBase = 16.0f;
  style.FontScaleMain = scale;
  MT_Scale = scale;
 }
}

static void MT_BuildUI(int screen_w, int screen_h)
{
 const ImGuiViewport* vp = ImGui::GetMainViewport();

 ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
 ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x * 0.8f, vp->WorkSize.y * 0.8f), ImGuiCond_Always);

 bool open = true;
 if(ImGui::Begin("Mednafen (PC-FX PDG)", &open, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
 {
  ImGui::TextUnformatted("The game is paused.");
  ImGui::Text("Screen %d x %d", screen_w, screen_h);

  if(ImGui::Button("Resume"))
   open = false;
 }
 ImGui::End();

 if(!open)
  MT_Close();
}

void Menu_MT_Draw(SDL_Window* window, int screen_w, int screen_h)
{
 if(!Menu_IsOpen())
  return;

 if(!MT_Ready)
  MT_Init(window);

 if(!MT_GLReady)
 {
  if(MT_GLFailed)
   return;

  if(!MenuGL_Load())
  {
   MT_GLFailed = true;
   MDFN_Notify(MDFN_NOTICE_ERROR, _("The menu could not start: an OpenGL function it needs is missing."));
   return;
  }

  ImGui_ImplOpenGL2_Init();
  MT_GLReady = true;
 }

 MT_UpdateScale(screen_w, screen_h);

 ImGui_ImplOpenGL2_NewFrame();
 ImGui_ImplSDL2_NewFrame();
 ImGui::NewFrame();

 MT_BuildUI(screen_w, screen_h);

 ImGui::Render();

 MenuGL_SaveState();
 ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
 MenuGL_RestoreState();
}
