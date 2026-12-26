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

//
// Threads: the menu is drawn and fed events on the main thread.  Settings are
// changed on the game thread, which is where Mednafen expects that to happen:
// the main thread queues "name value" pairs, and Menu_GT_Update() applies them,
// re-initialises video or sound when needed and saves mednafen.cfg.  MenuLock
// guards the queue and every read or write of setting values the two threads
// could otherwise do at the same time.
//

#include "main.h"
#include "menu.h"
#include "input.h"
#include "Joystick.h"
#include "imgui_gl.h"
#include "opengl.h"
#include "shader.h"

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_opengl2.h"

#include <mednafen/FileStream.h>
#include <mednafen/NativeVFS.h>
#include <mednafen/general.h>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
// stb_image is built static for the snapshot loader alone, so most of its functions go unused.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb/stb_image.h"
#pragma GCC diagnostic pop

#ifdef WIN32
 #include <windows.h>
#endif

#include <atomic>
#include <algorithm>
#include <map>
#include <cmath>

static std::atomic<bool> MenuOpen(false);
static std::atomic<bool> RunBehind(false);	// keep emulating while the menu is open

static MThreading::Mutex* MenuLock = nullptr;	// created by the game thread before the menu first opens
static std::vector<std::pair<std::string, std::string>> Queue;	// changes waiting for the game thread
static std::map<std::string, std::string> Pending;		// the same, as shown until applied
static std::string LastResult;					// line under the page, from the game thread
static std::string LastNotice;					// last error or warning text

static std::atomic<bool> CloseGameRequest(false);
static std::atomic<bool> QuitRequest(false);
static bool MT_CanCloseGame = false;
static bool MT_Launcher = false;
static bool MT_LaunchPending = false;
static std::string MT_LaunchPath;
static std::string MT_LaunchError;

// Game thread only.
static bool GT_PausedByMenu = false;

// Main thread only.
static bool MT_LastOpen = false;
static bool MT_InputModeChanged = false;
static bool MT_Ready = false;		// ImGui context and SDL backend up
static bool MT_GLReady = false;		// OpenGL renderer up on the current context
static bool MT_GLFailed = false;
static float MT_Scale = 0;
static ImGuiStyle MT_BaseStyle;

bool Menu_IsOpen(void)
{
 return MenuOpen.load(std::memory_order_acquire);
}

void Menu_Init(void)
{
 if(!MenuLock)
  MenuLock = MThreading::Mutex_Create();
}

//
// Log: Mednafen's messages, as written to stdout, for the menu's Log page.
// Called from any thread, and before Menu_Init for the first start-up lines.
//
static MThreading::Mutex* LogLock = nullptr;
static std::string LogText;
static const size_t LogMax = 256 * 1024;

void Menu_Log(const char* text)
{
 if(!LogLock)
  LogLock = MThreading::Mutex_Create();	// start-up runs on one thread

 MThreading::Mutex_Lock(LogLock);
 LogText += text;
 if(LogText.size() > LogMax)
 {
  const size_t nl = LogText.find('\n', LogText.size() - LogMax);

  LogText.erase(0, (nl == std::string::npos) ? LogText.size() - LogMax : nl + 1);
 }
 MThreading::Mutex_Unlock(LogLock);
}

void Menu_NoteNotice(bool error, const char* text)
{
 if(!MenuLock)
  return;

 MThreading::Mutex_Lock(MenuLock);
 LastNotice = std::string(error ? "Error: " : "Warning: ") + text;
 MThreading::Mutex_Unlock(MenuLock);
}

bool Menu_MT_TakeCloseGameRequest(void)
{
 return CloseGameRequest.exchange(false);
}

bool Menu_MT_TakeQuitRequest(void)
{
 return QuitRequest.exchange(false);
}

void Menu_MT_SetCanCloseGame(bool can)
{
 MT_CanCloseGame = can;
}

//
// Settings helpers
//
// Case-insensitive (ASCII) search and comparison, the same on every platform.
static bool ContainsNoCase(const char* hay, const char* needle)
{
 const size_t nl = strlen(needle);

 for(; *hay; hay++)
 {
  size_t i = 0;

  while(i < nl && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
   i++;

  if(i == nl)
   return true;
 }

 return nl == 0;
}

static bool EqualNoCase(const char* a, const char* b)
{
 while(*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b))
 {
  a++;
  b++;
 }

 return *a == *b;
}

static int strcasecmp_ascii(const std::string& a, const std::string& b)
{
 const size_t n = std::min(a.size(), b.size());

 for(size_t i = 0; i < n; i++)
 {
  const int ca = tolower((unsigned char)a[i]), cb = tolower((unsigned char)b[i]);

  if(ca != cb)
   return ca - cb;
 }

 return (int)a.size() - (int)b.size();
}

static bool StartsWith(const char* s, const char* prefix)
{
 return !strncmp(s, prefix, strlen(prefix));
}

// Part of a per-system driver setting after "<system>.", or nullptr.
static const char* TemplateSuffix(const MDFNCS& cs)
{
 if(!(cs.desc.flags & MDFNSF_COMMON_TEMPLATE))
  return nullptr;

 const char* dot = strchr(cs.desc.name, '.');

 return dot ? dot + 1 : nullptr;
}

// Needs Video_Sync() to take effect.
static bool IsVideoSetting(const MDFNCS& cs)
{
 static const char* const tsfx[] = { "xres", "yres", "xscale", "yscale", "xscalefs", "yscalefs", "scanlines", "stretch", "videoip", "special", "shader", "tblur" };
 const char* sfx = TemplateSuffix(cs);

 if(StartsWith(cs.desc.name, "video.") || (cs.desc.flags & MDFNSF_CAT_VIDEO))
  return true;

 // The first and last lines of the picture shown ("pcfx.slstart", "pcfx.slend").
 if(const char* dot = strchr(cs.desc.name, '.'))
  if(!strcmp(dot + 1, "slstart") || !strcmp(dot + 1, "slend"))
   return true;

 if(sfx)
 {
  for(const char* t : tsfx)
  {
   const size_t len = strlen(t);

   if(!strncmp(sfx, t, len) && (sfx[len] == 0 || sfx[len] == '.'))
    return true;
  }
 }

 return false;
}

// Needs the sound device reopened.
static bool IsSoundDeviceSetting(const MDFNCS& cs)
{
 return StartsWith(cs.desc.name, "sound.") && strcmp(cs.desc.name, "sound.volume");
}

static const MDFNCS* FindSetting(const char* name)
{
 for(const MDFNCS& cs : *MDFNI_GetSettings())
  if(!strcmp(cs.desc.name, name))
   return &cs;

 return nullptr;
}

// Value the emulator uses now (a per-game override wins over mednafen.cfg),
// or the value waiting to be applied.  Call with MenuLock held.
static std::string CurValue(const MDFNCS& cs)
{
 auto it = Pending.find(cs.desc.name);

 if(it != Pending.end())
  return it->second;

 if(cs.game_override)
  return cs.game_override;

 return cs.value ? cs.value : "";
}

static std::string FormatDouble(double v)
{
 char buf[64];

 snprintf(buf, sizeof(buf), "%.6g", v);
 return buf;
}

// Main thread: queue a change for the game thread.  Call with MenuLock held.
static void QueueValue(const MDFNCS& cs, const std::string& value)
{
 if(value == CurValue(cs) && !cs.game_override)
  return;

 Pending[cs.desc.name] = value;
 Queue.push_back({ cs.desc.name, value });
}

static void QueueByName(const std::string& name, const std::string& value)
{
 if(const MDFNCS* cs = FindSetting(name.c_str()))
  QueueValue(*cs, value);
}

static void QueueDefault(const std::string& name)
{
 if(const MDFNCS* cs = FindSetting(name.c_str()))
  QueueValue(*cs, cs->desc.default_value ? cs->desc.default_value : "");
}

// A shader picked for a system brings the calibrated set with it: the CRT
// preset's own calibrated parameters (no overrides), no Mednafen scanlines,
// special scaler or temporal blur on top, and for the PC-FX the colour
// defaults the presets were fitted on (change log sections 15 and 17).
static void ShaderChosen(const std::string& sys, const std::string& shader)
{
 if(shader == "none")
  return;

 for(const char* p : CRT_PresetNames)
  if(shader == p)
   QueueByName(sys + ".shader." + p + ".params", "");

 QueueByName(sys + ".scanlines", "0");
 QueueByName(sys + ".special", "none");
 QueueByName(sys + ".tblur", "0");

 if(sys == "pcfx")
 {
  QueueDefault("pcfx.chroma_gain");
  QueueDefault("pcfx.gamma");
 }
}

static void SetValue(const MDFNCS& cs, const std::string& value)
{
 const bool was = (CurValue(cs) == value) && !cs.game_override;

 QueueValue(cs, value);

 // "<system>.shader", picked in the menu
 const char* sfx = TemplateSuffix(cs);

 if(!was && sfx && !strcmp(sfx, "shader"))
  ShaderChosen(std::string(cs.desc.name, sfx - 1 - cs.desc.name), value);
}

//
// Game thread
//
void Menu_GT_Open(void)
{
 if(MenuLock)
  MenuOpen.store(true, std::memory_order_release);
}

// "<system>.input.<port>.<device>.<switch>.defpos": where a switch on an
// emulated pad starts.
static bool IsSwitchStartSetting(const char* name)
{
 const size_t n = strlen(name);

 return n > 7 && !strcmp(name + n - 7, ".defpos") && strstr(name, ".input.");
}

// "<system>.input.<port>": the device on one of a system's ports.
static bool IsPortDeviceSetting(const char* name)
{
 for(const MDFNGI* gi : MDFNSystems)
  for(auto const& pi : gi->PortInfo)
   if(pi.DeviceInfo.size() > 1 && std::string(gi->shortname) + ".input." + pi.ShortName == name)
    return true;

 return false;
}

// Applies the queued changes.  With a game running this is the game thread,
// which also re-initialises video and sound; in the launcher there is no game
// thread, and the main thread applies them (video settings are then used when
// the next game starts).
static void ApplyQueue(bool game_running)
{
 if(!MenuLock)
  return;

 std::vector<std::pair<std::string, std::string>> todo;

 MThreading::Mutex_Lock(MenuLock);
 todo.swap(Queue);
 MThreading::Mutex_Unlock(MenuLock);

 if(todo.empty())
  return;

 bool need_video = false;
 bool need_sound = false;
 bool need_mappings = false;
 std::vector<std::string> port_changes;
 unsigned saved_count = 0;
 std::string result;

 for(auto const& c : todo)
 {
  const MDFNCS* cs = FindSetting(c.first.c_str());
  bool ok;

  MThreading::Mutex_Lock(MenuLock);
  ok = MDFNI_SetSetting(c.first.c_str(), c.second.c_str());

  auto it = Pending.find(c.first);
  if(it != Pending.end() && it->second == c.second)
   Pending.erase(it);
  MThreading::Mutex_Unlock(MenuLock);

  if(ok)
  {
   saved_count++;
   result = "Saved " + c.first + " = \"" + c.second + "\".";

   if(cs && IsVideoSetting(*cs))
    need_video = true;

   if(cs && IsSoundDeviceSetting(*cs))
    need_sound = true;

   if(cs && (cs->desc.flags & MDFNSF_CAT_INPUT_MAPPING))
    need_mappings = true;

   if(game_running && (IsPortDeviceSetting(c.first.c_str()) || IsSwitchStartSetting(c.first.c_str())))
    port_changes.push_back(c.first);
  }
  else
   result = "Not changed: \"" + c.second + "\" is not a valid value for " + c.first + ".";
 }

 if(need_video && game_running)
  GT_ReinitVideo();

 if(need_sound && game_running)
  GT_ReinitSound();

 if(need_mappings && game_running)
  Input_ReloadMappings();

 for(auto const& name : port_changes)
  Input_MenuSettingChanged(name.c_str());

 if(saved_count)
  MainSaveSettings();

 if(saved_count > 1 && result.compare(0, 6, "Saved ") == 0)
  result = "Saved " + std::to_string(saved_count) + " settings (last: " + result.substr(6, result.size() - 7) + ").";

 MThreading::Mutex_Lock(MenuLock);
 LastResult = result;
 MThreading::Mutex_Unlock(MenuLock);
}

void Menu_GT_Update(void)
{
 const bool want_pause = Menu_IsOpen() && !RunBehind.load(std::memory_order_acquire);

 if(want_pause != GT_PausedByMenu)
 {
  PauseGameLoop(want_pause);
  GT_PausedByMenu = want_pause;
 }

 ApplyQueue(true);
}

//
// Main thread: setup and events
//
static void ShotsForget(bool gl_alive);	// game list snapshots

// Button mapping waiting for a press (MappingValue)
static std::string CapName;	// the setting
static bool CapAdd;		// add the press to the mapping, instead of replacing it

static void MT_Close(void)
{
 Input_MenuCaptureCancel();
 CapName.clear();
 MenuOpen.store(false, std::memory_order_release);
}

// The menu's look before scaling: menu.theme 0 dark, 1 light, 2 classic.
static ImGuiStyle MT_MakeStyle(int theme)
{
 ImGuiStyle style;

 if(theme == 1)
  ImGui::StyleColorsLight(&style);
 else if(theme == 2)
  ImGui::StyleColorsClassic(&style);
 else
  ImGui::StyleColorsDark(&style);

 style.WindowRounding = 6;
 style.ChildRounding = 4;
 style.FrameRounding = 3;
 style.GrabRounding = 3;
 style.Colors[ImGuiCol_WindowBg].w = 0.96f;

 return style;
}

static void MT_Init(SDL_Window* window)
{
 IMGUI_CHECKVERSION();
 ImGui::CreateContext();

 ImGuiIO& io = ImGui::GetIO();
 io.IniFilename = nullptr;
 io.LogFilename = nullptr;
 io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

 // Gamepad: moves through the menu and game list (D-pad), A chooses, B goes
 // back (menu.gamepad, read at start-up).
 if(MenuLock)
 {
  MThreading::Mutex_Lock(MenuLock);
  const bool pad = MDFN_GetSettingB("menu.gamepad");
  MThreading::Mutex_Unlock(MenuLock);

  if(pad && !SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER))
   io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
 }

 MT_BaseStyle = MT_MakeStyle(0);
 ImGui::GetStyle() = MT_BaseStyle;

 io.Fonts->AddFontDefaultVector();

 ImGui_ImplSDL2_InitForOpenGL(window, SDL_GL_GetCurrentContext());
 MT_Ready = true;
}

void Menu_MT_GLLost(void)
{
 ShotsForget(false);	// the textures went with the context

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

 // Waiting for a press to set a mapping: Escape cancels; other keys go to the
 // input code (input.cpp), not to the menu.
 if(Input_MenuCaptureActive() && (event->type == SDL_KEYDOWN || event->type == SDL_KEYUP))
 {
  if(event->type == SDL_KEYDOWN && !event->key.repeat && event->key.keysym.scancode == SDL_SCANCODE_ESCAPE)
  {
   Input_MenuCaptureCancel();
   return true;
  }

  return false;
 }

 // A mouse button pressed while waiting is the press to map; the menu itself
 // sees no mouse buttons until the capture ends.
 if(Input_MenuCaptureActive() && (event->type == SDL_MOUSEBUTTONDOWN || event->type == SDL_MOUSEBUTTONUP))
 {
  Input_MenuCaptureMouse(event);
  return true;
 }

 if(MT_Ready)
  ImGui_ImplSDL2_ProcessEvent(event);

 switch(event->type)
 {
  case SDL_KEYDOWN:
	if(!event->key.repeat && (event->key.keysym.sym == SDLK_ESCAPE || event->key.keysym.sym == SDLK_F4))
	{
	 // Escape leaves a text box or closes a pop-up first, then the menu.
	 const bool busy = MT_Ready && (ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));

	 if(!MT_Launcher && (event->key.keysym.sym == SDLK_F4 || !busy))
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

//
// Main thread: pages
//
struct Section
{
 std::string title;
 std::vector<const MDFNCS*> items;
 bool closed;	// collapsed at first
 std::vector<std::string> labels;	// set where two settings share a description
};

struct Page
{
 std::string title;
 std::vector<Section> sections;
 std::string sys;	// system short name; empty for "General"
};

static std::vector<Page> AllPages;	// "All settings", built once

// A system's name in the menu.  Two systems share a full name (Mednafen's
// accurate "pce" and its faster "pce_fast"), so those are named by the start of
// the full name and the short name: "PC Engine (pce)", "PC Engine (pce_fast)".
static std::string SystemName(const MDFNGI* gi)
{
 for(const MDFNGI* o : MDFNSystems)
  if(o != gi && !strcmp(o->fullname, gi->fullname))
  {
   std::string base = gi->fullname;
   const size_t cut = std::min(base.find(" ("), base.find('/'));

   if(cut != std::string::npos)
    base.resize(cut);

   return base + " (" + gi->shortname + ")";
  }

 return gi->fullname;
}

static const char* const GeneralTitles[][2] =
{
 { "menu", "Menu" },
 { "video", "Video" },
 { "sound", "Sound" },
 { "input", "Input" },
 { "command", "Hotkeys" },
 { "osd", "On-screen display" },
 { "fps", "Frame rate display" },
 { "filesys", "Files and folders" },
 { "netplay", "Network play" },
 { "qtrecord", "QuickTime recording" },
 { "cd", "CD images" },
 { "affinity", "CPU affinity" },
 { "debugger", "Debugger" },
};

static void BuildAllPages(void)
{
 const std::vector<MDFNCS>& settings = *MDFNI_GetSettings();
 std::map<std::string, size_t> sys_page;

 AllPages.clear();
 AllPages.push_back({ "General", {} });

 for(const MDFNGI* gi : MDFNSystems)
 {
  sys_page[gi->shortname] = AllPages.size();
  AllPages.push_back({ SystemName(gi), {}, gi->shortname });
 }

 for(const MDFNCS& cs : settings)
 {
  const uint32 flags = cs.desc.flags;

  if(cs.desc.type == MDFNST_ALIAS)
   continue;

  // Mednafen leaves its pad switches' starting positions ("*.defpos": the PC-FX
  // pad's MODE 1 and MODE 2, the PC Engine pad's 2 or 6 buttons) out of its
  // documentation; the menu shows them.
  if((flags & MDFNSF_SUPPRESS_DOC) && !(flags & MDFNSF_CAT_INPUT_MAPPING) && !IsSwitchStartSetting(cs.desc.name))
   continue;

  const char* dot = strchr(cs.desc.name, '.');
  const std::string prefix = dot ? std::string(cs.desc.name, dot - cs.desc.name) : std::string();
  auto spi = sys_page.find(prefix);
  Page& page = AllPages[(spi != sys_page.end()) ? spi->second : 0];
  std::string section;
  bool closed = false;

  if(flags & MDFNSF_CAT_INPUT_MAPPING)
  {
   section = (spi != sys_page.end()) ? "Button mappings" : "Hotkeys";
   closed = true;
  }
  else if(spi == sys_page.end())
  {
   section = "Other";
   for(auto const& gt : GeneralTitles)
    if(prefix == gt[0])
     section = gt[1];
  }
  else if(IsVideoSetting(cs))
   section = "Video";
  else if((flags & MDFNSF_CAT_SOUND) || StartsWith(dot + 1, "resamp") || !strcmp(dot + 1, "forcemono"))
   section = "Sound";
  else if((flags & MDFNSF_CAT_INPUT) || StartsWith(dot + 1, "input.") || !strcmp(dot + 1, "mouse_sensitivity"))
   section = "Input";
  else if(flags & MDFNSF_CAT_PATH)
   section = "Files and folders";
  else
   section = "Emulation";

  Section* sec = nullptr;
  for(Section& s : page.sections)
   if(s.title == section)
    sec = &s;

  if(!sec)
  {
   page.sections.push_back({ section, {}, closed });
   sec = &page.sections.back();
  }

  sec->items.push_back(&cs);
 }

 for(Page& page : AllPages)
  for(Section& sec : page.sections)
  {
   std::sort(sec.items.begin(), sec.items.end(), [](const MDFNCS* a, const MDFNCS* b) { return strcmp(a->desc.name, b->desc.name) < 0; });

   // Several settings can share one description (the five CRT presets'
   // "params", say); add the end of the setting name to tell them apart.
   std::map<std::string, unsigned> count;

   for(const MDFNCS* cs : sec.items)
    if(cs->desc.description)
     count[cs->desc.description]++;

   sec.labels.resize(sec.items.size());
   for(size_t i = 0; i < sec.items.size(); i++)
   {
    const MDFNCS* cs = sec.items[i];

    if(cs->desc.description && count[cs->desc.description] > 1)
    {
     const char* dot = strchr(cs->desc.name, '.');
     std::string d = cs->desc.description;

     if(!d.empty() && d.back() == '.')
      d.pop_back();

     sec.labels[i] = d + " (" + (dot ? dot + 1 : cs->desc.name) + ")";
    }
   }
  }

 // A fixed order of sections, with button mappings last.
 static const char* const order[] = { "Menu", "Video", "Sound", "Input", "Emulation", "Hotkeys", "On-screen display", "Frame rate display", "Files and folders", "CD images", "Network play", "QuickTime recording", "CPU affinity", "Debugger", "Other" };
 auto rank = [](const Section& sec)
 {
  if(sec.closed)
   return 1000;

  for(unsigned i = 0; i < sizeof(order) / sizeof(order[0]); i++)
   if(sec.title == order[i])
    return (int)i;

  return 999;
 };

 for(Page& page : AllPages)
  std::stable_sort(page.sections.begin(), page.sections.end(), [&](const Section& a, const Section& b) { return rank(a) < rank(b); });
}

// When the change is used.
static const char* WhenApplied(const MDFNCS& cs)
{
 if(cs.desc.flags & MDFNSF_REQUIRES_RESTART)
  return "Used after Mednafen is restarted.";

 if(cs.desc.flags & MDFNSF_REQUIRES_RELOAD)
  return "Used the next time a game starts.";

 // A port's device and a pad switch's starting position change at once during
 // play (Input_MenuSettingChanged).
 if(IsPortDeviceSetting(cs.desc.name) || IsSwitchStartSetting(cs.desc.name))
  return nullptr;

 if(IsVideoSetting(cs) || StartsWith(cs.desc.name, "sound.") || cs.desc.ChangeNotification || (cs.desc.flags & MDFNSF_CAT_INPUT_MAPPING))
  return nullptr;

 const char* dot = strchr(cs.desc.name, '.');

 if(dot && !(cs.desc.flags & MDFNSF_COMMON_TEMPLATE))
 {
  for(const MDFNGI* gi : MDFNSystems)
   if(!strncmp(cs.desc.name, gi->shortname, dot - cs.desc.name) && gi->shortname[dot - cs.desc.name] == 0)
    return "Used the next time a game starts.";
 }

 return nullptr;
}

static void SettingTooltip(const MDFNCS& cs)
{
 if(!ImGui::BeginItemTooltip())
  return;

 ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);

 if(cs.desc.description)
  ImGui::TextUnformatted(cs.desc.description);

 if(cs.desc.description_extra)
 {
  ImGui::Spacing();
  ImGui::TextUnformatted(cs.desc.description_extra);
 }

 ImGui::Spacing();
 ImGui::TextDisabled("Setting: %s", cs.desc.name);
 ImGui::TextDisabled("Default: %s", (cs.desc.default_value && cs.desc.default_value[0]) ? cs.desc.default_value : "(empty)");

 if(cs.game_override)
  ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "An override file sets this for the game that is running (%s).  A change made here is used now and saved to mednafen.cfg; the override file applies again the next time this game starts.", cs.game_override);

 if(const char* w = WhenApplied(cs))
  ImGui::TextUnformatted(w);

 ImGui::PopTextWrapPos();
 ImGui::EndTooltip();
}

// Number box with - and + buttons.  The value is held while the box is in use
// (typing, or a step button held down, which repeats) and handed back once,
// when the user is done with it, so a change reaches the game thread once.
static std::map<ImGuiID, double> HeldEdits;

static bool NumberEdit(const char* label, double* v, bool integer, double scale_hint = 0)
{
 const ImGuiID id = ImGui::GetID(label);
 auto it = HeldEdits.find(id);
 bool changed;

 if(it != HeldEdits.end())
  *v = it->second;

 if(integer)
 {
  long long iv = llround(*v);
  const long long step = 1, step_fast = 10;

  changed = ImGui::InputScalar(label, ImGuiDataType_S64, &iv, &step, &step_fast);
  *v = (double)iv;
 }
 else
 {
  // Steps of 0.01 suit most values; a value in the hundreds moves in whole units.
  const bool big = fabs(scale_hint) >= 100;
  const double step = big ? 1 : 0.01, step_fast = big ? 10 : 0.1;

  changed = ImGui::InputScalar(label, ImGuiDataType_Double, v, &step, &step_fast, "%.6g");
 }

 if(changed)
  HeldEdits[id] = *v;

 if(!ImGui::IsItemActive())
 {
  it = HeldEdits.find(id);

  if(it != HeldEdits.end())
  {
   *v = it->second;
   HeldEdits.erase(it);
   return true;
  }
 }

 return false;
}

// One setting's editor.  Call with MenuLock held, inside a two-column table row.
//
// Button mappings and hotkeys: shown in words, set by pressing the key, pad
// control or mouse button (Input_MenuCapture*, input.cpp).
//

// One part of a mapping ("keyboard 0x0 40", "joystick 0x... button_3") in words.
static std::string MappingPartText(const std::string& part)
{
 char dev[16] = { 0 }, id[40] = { 0 }, bn[64] = { 0 };

 if(sscanf(part.c_str(), "%15s %39s %63s", dev, id, bn) < 3)
  return part;

 if(!strcmp(dev, "keyboard"))
 {
  const unsigned sc = strtoul(bn, nullptr, 10);
  std::string ret;

  if(strstr(bn, "+ctrl"))
   ret += "Ctrl+";
  if(strstr(bn, "+alt"))
   ret += "Alt+";
  if(strstr(bn, "+shift"))
   ret += "Shift+";

  const char* name = SDL_GetScancodeName((SDL_Scancode)sc);
  ret += (name && name[0]) ? name : ("key " + std::to_string(sc));

  return ret;
 }

 if(!strcmp(dev, "joystick"))
 {
  std::string pad = "Pad (not connected)";
  std::array<uint8, 16> uid = { };
  const char* h = id + 2;

  if(!strncmp(id, "0x", 2) && strlen(h) == 32)
  {
   for(unsigned i = 0; i < 16; i++)
   {
    char b[3] = { h[i * 2], h[i * 2 + 1], 0 };
    uid[i] = strtoul(b, nullptr, 16);
   }

   for(unsigned i = 0; i < JoystickManager::GetCount(); i++)
   {
    std::array<uint8, 16> u;

    if(JoystickManager::GetUniqueIDByIndex(i, &u) && u == uid)
     pad = "Pad " + std::to_string(i + 1);
   }
  }

  unsigned n = 0;
  char sign[4] = { 0 };

  if(sscanf(bn, "button_%u", &n) == 1)
   return pad + " button " + std::to_string(n);

  if(sscanf(bn, "abs_%u%3[-+]", &n, sign) >= 1)
   return pad + " axis " + std::to_string(n) + (strcmp(sign, "-") ? (strcmp(sign, "+") ? "" : " +") : " -");

  if(sscanf(bn, "rel_%u%3[-+]", &n, sign) >= 1)
   return pad + " wheel " + std::to_string(n) + (strcmp(sign, "-") ? (strcmp(sign, "+") ? "" : " +") : " -");

  return pad + " " + bn;
 }

 if(!strcmp(dev, "mouse"))
 {
  // Mouse buttons and movement, as mouse.cpp names them ("button_left", "rel_y-").
  static const char* const named[][2] =
  {
   { "button_left", "Mouse left button" }, { "button_middle", "Mouse middle button" }, { "button_right", "Mouse right button" },
   { "button_x1", "Mouse button 4" }, { "button_x2", "Mouse button 5" },
   { "rel_x-", "Mouse moved left" }, { "rel_x+", "Mouse moved right" }, { "rel_y-", "Mouse moved up" }, { "rel_y+", "Mouse moved down" },
   { "rel_x-+", "Mouse left and right movement" }, { "rel_x+-", "Mouse left and right movement, reversed" },
   { "rel_y-+", "Mouse up and down movement" }, { "rel_y+-", "Mouse up and down movement, reversed" },
   { "cursor_x-+", "Mouse pointer, left and right" }, { "cursor_x+-", "Mouse pointer, left and right, reversed" },
   { "cursor_y-+", "Mouse pointer, up and down" }, { "cursor_y+-", "Mouse pointer, up and down, reversed" },
  };
  unsigned n = 0;

  for(auto const& e : named)
   if(!strcmp(bn, e[0]))
    return e[1];

  if(sscanf(bn, "button_%u", &n) == 1)
   return "Mouse button " + std::to_string(n + 1);

  return std::string("Mouse ") + bn;
 }

 return part;
}

// A whole mapping in words: "or" between alternatives, "+" within a combination.
static std::string MappingText(const std::string& value)
{
 std::string ret;
 size_t i = 0;

 while(i < value.size())
 {
  size_t j = value.size(), oplen = 0;
  const char* sep = nullptr;

  for(const char* op : { " || ", " && ", " &! " })
  {
   const size_t k = value.find(op, i);

   if(k != std::string::npos && k < j)
   {
    j = k;
    oplen = strlen(op);
    sep = op;
   }
  }

  ret += MappingPartText(value.substr(i, j - i));

  if(sep)
   ret += !strcmp(sep, " || ") ? "  or  " : (!strcmp(sep, " && ") ? " + " : " + not ");

  i = (j == value.size()) ? j : j + oplen;
 }

 return ret.empty() ? std::string("(none)") : ret;
}

// Call with MenuLock held.
static void MappingValue(const MDFNCS& cs, const std::string& cur, float right_w)
{
 const bool command_key = !strncmp(cs.desc.name, "command.", 8);
 const bool pad_only = !strncmp(cs.desc.name, "menu.nav.", 9);	// the game list's pad navigation
 const bool waiting = (CapName == cs.desc.name) && Input_MenuCaptureActive();
 std::string mapping;

 if(CapName == cs.desc.name && Input_MenuCaptureTake(&mapping))
 {
  CapName.clear();

  if(CapAdd && !cur.empty() && cur.find(mapping) == std::string::npos)
   SetValue(cs, cur + " || " + mapping);
  else if(!CapAdd || cur.empty())
   SetValue(cs, mapping);
 }

 const ImGuiStyle& st = ImGui::GetStyle();
 const float sbw = ImGui::GetFrameHeight();	// the small "+" and "x" buttons
 const float main_w = std::max<float>(ImGui::GetContentRegionAvail().x - right_w - sbw * 2 - st.ItemSpacing.x * 3, ImGui::GetFontSize() * 4);

 // The mapping, in words, is the button that sets it.
 ImGui::BeginDisabled(waiting);
 {
  const std::string text = waiting ? std::string(pad_only ? "Press a pad control...  (Esc cancels)" : "Press a key, pad control or mouse button...  (Esc cancels)") : MappingText(cur);

  if(waiting)
  {
   // Full strength while waiting, in the colours of a pressed button, readable in every scheme.
   ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);
   ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
   ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_Text));
  }
  ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
  if(ImGui::Button((text + "##set").c_str(), ImVec2(main_w, 0)))
  {
   CapName = cs.desc.name;
   CapAdd = false;
   Input_MenuCaptureStart(command_key, pad_only);
  }
  ImGui::PopStyleVar();
  if(waiting)
  {
   ImGui::PopStyleColor(2);
   ImGui::PopStyleVar();
  }
  if(!waiting && ImGui::BeginItemTooltip())
  {
   ImGui::Text("%s", text.c_str());
   ImGui::TextDisabled("%s", cur.c_str());
   ImGui::Text("Click, then press the key, pad control or mouse button to use in its place.");
   ImGui::EndTooltip();
  }
 }

 ImGui::SameLine();
 if(ImGui::Button("+", ImVec2(sbw, 0)))
 {
  CapName = cs.desc.name;
  CapAdd = true;
  Input_MenuCaptureStart(command_key, pad_only);
 }
 ImGui::SetItemTooltip("Add another key, pad control or mouse button that also works for this.");
 ImGui::SameLine();
 if(ImGui::Button("x", ImVec2(sbw, 0)))
  SetValue(cs, "");
 ImGui::SetItemTooltip("Leave this with nothing mapped.");
 ImGui::EndDisabled();
}

//
// Colour settings (fps.textcolor, vb.default_color, *.gun_chairs and the like):
// a colour picker in place of the number.
//
static bool IsColourSetting(const MDFNCS& cs)
{
 if(cs.desc.type != MDFNST_UINT)
  return false;

 const std::string n = cs.desc.name;

 auto Ends = [&](const char* e) { const size_t l = strlen(e); return n.size() >= l && !n.compare(n.size() - l, l, e); };

 return Ends("color") || Ends("gun_chairs");
}

static void ColourValue(const MDFNCS& cs, const std::string& cur, float right_w)
{
 const bool argb = cs.desc.maximum && strtoull(cs.desc.maximum, nullptr, 0) > 0x1000000;
 const bool can_hide = !strcmp(cs.desc.name + std::max<int>(0, (int)strlen(cs.desc.name) - 10), "gun_chairs");
 const uint32 v = (uint32)strtoull(cur.c_str(), nullptr, 0);
 const bool off = can_hide && v == 0x1000000;
 float col[4] = { ((v >> 16) & 0xFF) / 255.0f, ((v >> 8) & 0xFF) / 255.0f, (v & 0xFF) / 255.0f, argb ? ((v >> 24) & 0xFF) / 255.0f : 1.0f };
 char buf[16];

 ImGui::SetNextItemWidth(std::max<float>(ImGui::GetContentRegionAvail().x - right_w - ImGui::GetStyle().ItemSpacing.x - (can_hide ? ImGui::CalcTextSize("Off").x + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x * 2 : 0), ImGui::GetFontSize() * 6));
 ImGui::BeginDisabled(off);
 const bool changed = argb ? ImGui::ColorEdit4("##c", col, ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_AlphaBar) : ImGui::ColorEdit3("##c", col, ImGuiColorEditFlags_DisplayHex);
 ImGui::EndDisabled();

 if(changed)
 {
  const uint32 nv = ((uint32)lrintf(col[0] * 255) << 16) | ((uint32)lrintf(col[1] * 255) << 8) | (uint32)lrintf(col[2] * 255) | (argb ? ((uint32)lrintf(col[3] * 255) << 24) : 0);

  snprintf(buf, sizeof(buf), argb ? "0x%08X" : "0x%06X", nv);
  SetValue(cs, buf);
 }

 if(can_hide)
 {
  bool o = off;

  ImGui::SameLine();
  if(ImGui::Checkbox("Off", &o))
   SetValue(cs, o ? "0x1000000" : "0xFF0000");
  ImGui::SetItemTooltip("No crosshair drawn.");
 }
}

//
// Path settings: a Browse button with a folder and file picker.  filesys.path_*
// take a folder; other path settings (BIOS files and the like) take a file, kept
// as a bare file name when it is in the firmware folder.
//
static int MT_Theme = -1;	// menu.theme in use (MT_UpdateScale)

// Folder names in the file lists: light blue on the dark themes, dark blue on the light one.
static ImVec4 FolderColour(void)
{
 return (MT_Theme == 1) ? ImVec4(0.1f, 0.3f, 0.75f, 1.0f) : ImVec4(0.6f, 0.8f, 1.0f, 1.0f);
}

static std::string JoinPath(const std::string& dir, const std::string& name);
static std::string ParentDir(const std::string& dir);
std::string GetBaseDirectory(void);	// main.cpp

static int PathKind(const MDFNCS& cs)	// 0 none, 1 folder, 2 file
{
 if(cs.desc.type != MDFNST_STRING || !(cs.desc.flags & MDFNSF_CAT_PATH))
  return 0;

 if(!strncmp(cs.desc.name, "filesys.fname_", 14))
  return 0;

 return !strncmp(cs.desc.name, "filesys.path_", 13) ? 1 : 2;
}

static std::string PickSetting;	// the setting the picker is for
static int PickKind;
static std::string PickDir;
static std::vector<std::pair<std::string, bool>> PickList;	// name, is folder
static bool PickDirty;
static char PickPathBuf[1024];

static void PickGo(const std::string& dir)
{
 PickDir = dir;
 snprintf(PickPathBuf, sizeof(PickPathBuf), "%s", dir.c_str());
 PickDirty = true;
}

static void PickRefresh(void)
{
 PickDirty = false;
 PickList.clear();

 try
 {
  NVFS.readdirentries(PickDir, [&](const std::string& name)
  {
   if(name == "." || name == "..")
    return true;

   VirtualFS::FileInfo fi;

   try
   {
    if(!NVFS.finfo(JoinPath(PickDir, name), &fi, false))
     return true;
   }
   catch(std::exception& e)
   {
    return true;
   }

   if(fi.is_directory || (PickKind == 2 && fi.is_regular))
    PickList.push_back({ name, (bool)fi.is_directory });

   return true;
  });
 }
 catch(std::exception& e)
 {
 }

 std::sort(PickList.begin(), PickList.end(), [](const std::pair<std::string, bool>& a, const std::pair<std::string, bool>& b)
 {
  if(a.second != b.second)
   return a.second;

  return strcasecmp_ascii(a.first, b.first) < 0;
 });
}

// Call with MenuLock held.
static void PathValue(const MDFNCS& cs, const std::string& cur, float right_w)
{
 const int kind = PathKind(cs);
 const float bw = ImGui::CalcTextSize("Browse").x + ImGui::GetStyle().FramePadding.x * 2;
 char buf[2048];

 snprintf(buf, sizeof(buf), "%s", cur.c_str());
 ImGui::SetNextItemWidth(std::max<float>(ImGui::GetContentRegionAvail().x - right_w - bw - ImGui::GetStyle().ItemSpacing.x * 2, ImGui::GetFontSize() * 4));
 ImGui::InputText("##v", buf, sizeof(buf));
 if(ImGui::IsItemDeactivatedAfterEdit())
  SetValue(cs, buf);
 ImGui::SameLine();

 if(ImGui::Button("Browse", ImVec2(bw, 0)))
 {
  std::string start;

  try
  {
   const std::string base = GetBaseDirectory();
   const std::string resolved = (kind == 1) ? (NVFS.is_absolute_path(cur) ? cur : JoinPath(base, cur)) : MDFN_MakeFName(MDFNMKF_FIRMWARE, 0, cur.c_str());
   VirtualFS::FileInfo fi;

   if(kind == 1 && NVFS.finfo(resolved, &fi, false) && fi.is_directory)
    start = resolved;
   else
    start = ParentDir(resolved);
  }
  catch(std::exception& e)
  {
   start = GetBaseDirectory();
  }

  PickSetting = cs.desc.name;
  PickKind = kind;
  PickGo(start.empty() ? GetBaseDirectory() : start);
  ImGui::OpenPopup("Choose##pick");
 }
 ImGui::SetItemTooltip(kind == 1 ? "Choose the folder." : "Choose the file.");

 ImGui::SetNextWindowSize(ImVec2(ImGui::GetMainViewport()->WorkSize.x * 0.6f, ImGui::GetMainViewport()->WorkSize.y * 0.6f), ImGuiCond_Appearing);
 if(ImGui::BeginPopupModal("Choose##pick", nullptr, ImGuiWindowFlags_NoSavedSettings))
 {
  if(PickDirty)
   PickRefresh();

  ImGui::TextWrapped("%s: %s", PickKind == 1 ? "Choose a folder for" : "Choose a file for", PickSetting.c_str());
  if(ImGui::Button("Up"))
   PickGo(ParentDir(PickDir));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-FLT_MIN);
  if(ImGui::InputText("##pickpath", PickPathBuf, sizeof(PickPathBuf), ImGuiInputTextFlags_EnterReturnsTrue))
   PickGo(PickPathBuf);

  std::string go, chosen;

  if(ImGui::BeginChild("picklist", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 1.5f), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened))
  {
   for(size_t i = 0; i < PickList.size(); i++)
   {
    const auto& e = PickList[i];

    ImGui::PushID((int)i);
    if(e.second)
     ImGui::PushStyleColor(ImGuiCol_Text, FolderColour());
    if(ImGui::Selectable(e.second ? ("[" + e.first + "]").c_str() : e.first.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick))
    {
     if(e.second)
      go = JoinPath(PickDir, e.first);
     else if(ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown))
      chosen = JoinPath(PickDir, e.first);
    }
    if(e.second)
     ImGui::PopStyleColor();
    ImGui::PopID();
   }
  }
  ImGui::EndChild();

  if(PickKind == 1)
  {
   if(ImGui::Button("Use this folder"))
    chosen = PickDir;
   ImGui::SameLine();
  }
  else
  {
   ImGui::TextDisabled("Double-click a file to use it.");
   ImGui::SameLine();
  }
  if(ImGui::Button("Cancel"))
   ImGui::CloseCurrentPopup();

  if(!go.empty())
   PickGo(go);

  if(!chosen.empty())
  {
   if(const MDFNCS* pcs = FindSetting(PickSetting.c_str()))
   {
    std::string v = chosen;

    // A file in the firmware folder is kept as its bare name, as Mednafen's defaults are.
    if(PickKind == 2)
    {
     try
     {
      if(MDFN_MakeFName(MDFNMKF_FIRMWARE, 0, "x") == JoinPath(ParentDir(chosen), "x"))
       v = chosen.substr(chosen.find_last_of("/\\") + 1);
     }
     catch(std::exception& e)
     {
     }
    }

    SetValue(*pcs, v);
   }
   ImGui::CloseCurrentPopup();
  }

  ImGui::EndPopup();
 }
}

static void SettingRow(const MDFNCS& cs, const char* label = nullptr)
{
 const std::string cur = CurValue(cs);
 const char* def = cs.desc.default_value ? cs.desc.default_value : "";
 const bool is_default = (cur == def);

 ImGui::PushID(cs.desc.name);
 ImGui::TableNextRow();
 ImGui::TableSetColumnIndex(0);
 ImGui::AlignTextToFramePadding();
 {
  // Mednafen's descriptions are sentences; as labels they read better without the full stop.
  std::string text = label ? label : (cs.desc.description ? cs.desc.description : cs.desc.name);

  if(text.size() > 1 && text.back() == '.' && text[text.size() - 2] != '.')
   text.pop_back();

  // Button mappings: "pcfx, Port 1, Gamepad: UP ↑" reads "Port 1, Gamepad: UP"
  // on the system's own page; the menu font has no arrow characters.
  if(!label && (cs.desc.flags & MDFNSF_CAT_INPUT_MAPPING))
  {
   const size_t comma = text.find(", ");

   if(comma != std::string::npos && text.find(':') > comma && strncmp(cs.desc.name, "command.", 8))
    text.erase(0, comma + 2);

   for(const char* arrow : { " \u2191", " \u2193", " \u2190", " \u2192", "\u2191", "\u2193", "\u2190", "\u2192" })
    for(size_t k; (k = text.find(arrow)) != std::string::npos; )
     text.erase(k, strlen(arrow));
  }

  ImGui::TextWrapped("%s", text.c_str());
 }
 SettingTooltip(cs);

 // When the change is used, or that an override file sets it.
 ImGui::TableSetColumnIndex(1);
 ImGui::AlignTextToFramePadding();
 if(cs.game_override)
 {
  ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "override");
  SettingTooltip(cs);
 }
 else if(WhenApplied(cs))
 {
  ImGui::TextDisabled("%s", (cs.desc.flags & MDFNSF_REQUIRES_RESTART) ? "restart" : "next game");
  SettingTooltip(cs);
 }

 ImGui::TableSetColumnIndex(2);

 const float reset_w = ImGui::CalcTextSize("Default").x + ImGui::GetStyle().FramePadding.x * 2;

 ImGui::SetNextItemWidth(-reset_w - ImGui::GetStyle().ItemSpacing.x);

 if(cs.desc.flags & MDFNSF_CAT_INPUT_MAPPING)
  MappingValue(cs, cur, reset_w);
 else if(IsColourSetting(cs))
  ColourValue(cs, cur, reset_w);
 else if(PathKind(cs))
  PathValue(cs, cur, reset_w);
 else switch(cs.desc.type)
 {
  case MDFNST_INT:
  case MDFNST_UINT:
	if(!(cs.desc.minimum && cs.desc.maximum && !strcmp(cs.desc.minimum, "0") && !strcmp(cs.desc.maximum, "1")))
	 goto Number;
	// Fall through: a 0 or 1 number is an on/off switch.
  case MDFNST_BOOL:
	{
	 bool v = atoi(cur.c_str()) != 0;

	 if(ImGui::Checkbox("##v", &v))
	  SetValue(cs, v ? "1" : "0");
	}
	break;

  case MDFNST_ENUM:
	{
	 const MDFNSetting_EnumList* sel = nullptr;

	 for(const MDFNSetting_EnumList* e = cs.desc.enum_list; e && e->string; e++)
	  if(EqualNoCase(e->string, cur.c_str()))
	   sel = e;

	 // A hidden alias (no description, such as a removed shader that now means "none") shows
	 // as the listed choice with the same value.
	 if(sel && !sel->description)
	 {
	  for(const MDFNSetting_EnumList* e = cs.desc.enum_list; e && e->string; e++)
	   if(e->description && e->number == sel->number)
	   {
	    sel = e;
	    break;
	   }
	 }

	 // Choice descriptions are sentences; as list entries they read better without the full stop,
	 // and with a capital letter ("none", a port with nothing on it, reads "None").
 auto NoStop = [](const char* t) { std::string r(t); if(r.size() > 1 && r.back() == '.' && r[r.size() - 2] != '.') r.pop_back(); if(!r.empty() && r[0] >= 'a' && r[0] <= 'z') r[0] -= 'a' - 'A'; return r; };
 std::string preview = sel ? (sel->description ? NoStop(sel->description) : std::string(sel->string)) : cur;

	 if(ImGui::BeginCombo("##v", preview.c_str(), ImGuiComboFlags_HeightLarge))
	 {
	  for(const MDFNSetting_EnumList* e = cs.desc.enum_list; e && e->string; e++)
	  {
	   if(!e->description)	// hidden alias
	    continue;

	   ImGui::PushID(e->string);
	   if(ImGui::Selectable(NoStop(e->description).c_str(), e == sel))
	    SetValue(cs, e->string);

	   if(e == sel)
	    ImGui::SetItemDefaultFocus();

	   if(e->description_extra && ImGui::BeginItemTooltip())
	   {
	    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
	    ImGui::TextUnformatted(e->description_extra);
	    ImGui::PopTextWrapPos();
	    ImGui::EndTooltip();
	   }
	   ImGui::PopID();
	  }
	  ImGui::EndCombo();
	 }
	}
	break;

	Number:
	{
	 double v = (double)strtoll(cur.c_str(), nullptr, 0);

	 if(NumberEdit("##v", &v, true))
	 {
	  long long iv = llround(v);

	  if(cs.desc.minimum)
	   iv = std::max<long long>(iv, strtoll(cs.desc.minimum, nullptr, 0));

	  if(cs.desc.maximum)
	   iv = std::min<long long>(iv, strtoll(cs.desc.maximum, nullptr, 0));

	  SetValue(cs, std::to_string(iv));
	 }
	}
	break;

  case MDFNST_FLOAT:
	{
	 double v = strtod(cur.c_str(), nullptr);

	 if(NumberEdit("##v", &v, false, v))
	 {
	  if(cs.desc.minimum)
	   v = std::max<double>(v, strtod(cs.desc.minimum, nullptr));

	  if(cs.desc.maximum)
	   v = std::min<double>(v, strtod(cs.desc.maximum, nullptr));

	  SetValue(cs, FormatDouble(v));
	 }
	}
	break;

  default:	// strings, paths, multiple choices, button mappings
	{
	 char buf[2048];

	 snprintf(buf, sizeof(buf), "%s", cur.c_str());
	 ImGui::InputText("##v", buf, sizeof(buf));

	 if(ImGui::IsItemDeactivatedAfterEdit())
	  SetValue(cs, buf);
	}
	break;
 }
 SettingTooltip(cs);

 ImGui::SameLine();
 ImGui::BeginDisabled(is_default && !cs.game_override);
 if(ImGui::Button("Default", ImVec2(reset_w, 0)))
  SetValue(cs, def);
 ImGui::EndDisabled();
 if(ImGui::BeginItemTooltip())
 {
  ImGui::Text("Back to the default: %s", def[0] ? def : "(empty)");
  ImGui::EndTooltip();
 }

 ImGui::PopID();
}

static bool BeginSettingsTable(const char* id)
{
 if(!ImGui::BeginTable(id, 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX))
  return false;

 ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthStretch, 0.55f);
 ImGui::TableSetupColumn("When", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("next game").x);
 ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.45f);
 return true;
}

static void SettingByName(const std::string& name, const char* label = nullptr)
{
 if(const MDFNCS* cs = FindSetting(name.c_str()))
  SettingRow(*cs, label);
}

static void Heading(const char* text)
{
 ImGui::Spacing();
 ImGui::SeparatorText(text);
}

static void Note(const char* text)
{
 ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
 ImGui::TextWrapped("%s", text);
 ImGui::PopStyleColor();
}

//
// Picture page: shader, CRT options and scaling for the running system.
//
static std::map<std::string, std::string> ParseParams(const std::string& s)
{
 std::map<std::string, std::string> ret;
 size_t pos = 0;

 while(pos < s.size())
 {
  const size_t end = s.find_first_of(" ,\t", pos);
  const std::string tok = s.substr(pos, (end == std::string::npos) ? std::string::npos : end - pos);
  const size_t eq = tok.find('=');

  pos = (end == std::string::npos) ? s.size() : end + 1;

  if(eq != std::string::npos && eq > 0)
   ret[tok.substr(0, eq)] = tok.substr(eq + 1);
 }

 return ret;
}

//
// CRT options.  Every parameter carries the shader author's own description and range
// (shader_crt_desc.inc, from the "#pragma parameter" lines; the 4K shaders' own are
// below), is shown in the order and
// groups the shaders declare, and each preset has a short set of main controls on top.
//
#include "shader_crt_desc.inc"

// The 4K shaders (shader_crt4k.inc), in the order of their parameter tables.
static const CRT_ParamInfo crt_4k_info[12] =
{
 { "Scanlines (0: off, 1: on)", 0.0f, 1.0f, 1.0f, 0 },	// SCANLINES
 { "Brightness", 0.5f, 1.2f, 0.01f, 0 },	// BRIGHTNESS
 { "Edge width (console pixels, 10 to 90%; lower is sharper)", 0.2f, 2.0f, 0.05f, 0 },	// EDGE
 { "Beam size, dark areas (part of a line)", 0.1f, 0.6f, 0.01f, 0 },	// BEAM_DARK
 { "Beam size, bright areas (part of a line)", 0.2f, 0.7f, 0.01f, 0 },	// BEAM_BRIGHT
 { "Mask (0: none, 1: aperture grille, 2: slot mask)", 0.0f, 2.0f, 1.0f, 0 },	// MASK_TYPE
 { "Mask strength", 0.0f, 1.0f, 0.05f, 0 },	// MASK_STRENGTH
 { "Phosphor triads across the picture", 200.0f, 1200.0f, 10.0f, 0 },	// TRIADS
 { "Slot mask, darkness between slots", 0.0f, 1.0f, 0.05f, 0 },	// SLOT_STRENGTH
 { "Screen's subpixel order (0: RGB, 1: BGR)", 0.0f, 1.0f, 1.0f, 0 },	// LAYOUT
 { "Glow in the glass", 0.0f, 0.3f, 0.01f, 0 },	// GLOW
 { "Glow size (lines)", 1.0f, 12.0f, 0.5f, 0 },	// GLOW_SIZE
};
static const unsigned short crt_4k_order[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };

struct CRT_DescSet
{
 const CRT_ParamInfo* info;
 const unsigned short* order;
 unsigned count;
};

// In the order of CRT_PresetNames.
static const CRT_DescSet CRT_Desc[] =
{
 { crt_guest_ntsc_info, crt_guest_ntsc_order, sizeof(crt_guest_ntsc_info) / sizeof(crt_guest_ntsc_info[0]) },
 { crt_guest_info, crt_guest_order, sizeof(crt_guest_info) / sizeof(crt_guest_info[0]) },
 { crt_guest_hd_info, crt_guest_hd_order, sizeof(crt_guest_hd_info) / sizeof(crt_guest_hd_info[0]) },
 { crt_easymode_info, crt_easymode_order, sizeof(crt_easymode_info) / sizeof(crt_easymode_info[0]) },
 { crt_beans_info, crt_beans_order, sizeof(crt_beans_info) / sizeof(crt_beans_info[0]) },
 { crt_4k_info, crt_4k_order, 12 },
 { crt_4k_info, crt_4k_order, 12 },
 { crt_4k_info, crt_4k_order, 12 },
};
static_assert(sizeof(CRT_Desc) / sizeof(CRT_Desc[0]) == sizeof(CRT_PresetNames) / sizeof(CRT_PresetNames[0]), "CRT_Desc and CRT_PresetNames differ");

// A main control: a slider, or an on/off box that writes off_value when unticked and the
// calibrated value (or on_value, when the calibrated value is itself "off") when ticked.
// The box labelled "Scanlines" instead switches between the calibrated sets for scanlines on
// and off (CRT_SetScanlines); its off_value and on_value are not used.
// "param" may list several names separated by '|'; the first one the preset has is used.
struct CRT_MainControl
{
 const char* label;
 const char* param;
 bool toggle;
 double off_value;
 double on_value;
 const char* help;
};

static const CRT_MainControl CRT_MainGuest[] =
{
 { "Scanlines", "no_scanlines", true, 1.0, 0.0, "Untick for a picture without scanlines." },
 { "Mask", "shadowMask", true, -1.0, 0.0, "The phosphor pattern of a CRT screen.  Untick to turn it off." },
 { "Mask strength", "maskstr", false, 0, 0, "How strong the phosphor pattern is." },
 { "Sharpness", "h_sharp|HSHARP", false, 0, 0, "Higher is sharper, lower is softer." },
 { "Brightness", "pre_bb", false, 0, 0, "1 leaves the brightness as it is." },
 { "Saturation", "wp_saturation", false, 0, 0, "1 leaves the colours as they are." },
 { "Glow", "glow", false, 0, 0, "Light spreading around bright areas.  0 is off." },
 { "Curve, side to side", "warpX", false, 0, 0, "Bends the picture like a curved CRT.  0 is flat; the shader suggests 0.03." },
 { "Curve, top to bottom", "warpY", false, 0, 0, "Bends the picture like a curved CRT.  0 is flat; the shader suggests 0.04." },
};

static const CRT_MainControl CRT_MainEasymode[] =
{
 { "Scanlines", "SCANLINE_STRENGTH", true, 0.0, 1.0, "Untick for a picture without scanlines." },
 { "Scanline strength", "SCANLINE_STRENGTH", false, 0, 0, "How dark the gaps between lines are.  0 is off." },
 { "Mask", "MASK_STRENGTH", true, 0.0, 0.3, "The phosphor pattern of a CRT screen.  Untick to turn it off." },
 { "Mask strength", "MASK_STRENGTH", false, 0, 0, "How strong the phosphor pattern is.  0 is off." },
 { "Sharpness", "SHARPNESS_H", false, 0, 0, "Higher is sharper, lower is softer." },
 { "Brightness", "BRIGHT_BOOST", false, 0, 0, "1 leaves the brightness as it is." },
};

static const CRT_MainControl CRT_Main4K[] =
{
 { "Scanlines", "SCANLINES", true, 0.0, 1.0, "Untick for a picture without scanlines." },
 { "Mask", "MASK_TYPE", true, 0.0, 1.0, "The red, green and blue phosphors.  Untick to turn them off." },
 { "Mask strength", "MASK_STRENGTH", false, 0, 0, "How strong the phosphor pattern is.  The picture's brightness doesn't change." },
 { "Beam size", "BEAM_BRIGHT", false, 0, 0, "The width of the beam in bright areas.  Smaller gives darker gaps between lines." },
 { "Softness", "EDGE", false, 0, 0, "Lower is sharper, higher is softer.  0.85 is the console's own over S-Video." },
 { "Brightness", "BRIGHTNESS", false, 0, 0, "1 is as bright as the picture without a shader; less leaves room for the beam and mask to show in white." },
 { "Glow", "GLOW", false, 0, 0, "Light spreading in the glass around bright areas.  0 is off." },
 { "Subpixel order", "LAYOUT", false, 0, 0, "0 for a screen with RGB subpixels, 1 for BGR.  If white areas look tinted up close, try the other one." },
};

static const CRT_MainControl CRT_MainBeans[] =
{
 { "Mask", "MaskType", true, 0.0, 1.0, "The phosphor pattern of a CRT screen.  Untick to turn it off." },
 { "Beam size", "MaxSpotSize", false, 0, 0, "This preset always draws scanlines.  A larger beam closes the gaps between them." },
 { "Sharpness", "Cutoff", false, 0, 0, "The picture's bandwidth in MHz.  Higher is sharper." },
 { "Glow", "GlowAmount", false, 0, 0, "Light spreading around bright areas.  0 is off." },
 { "Composite video", "YIQ", true, 0.0, 1.0, "Tick for the colour blur of a composite connection, untick for RGB." },
};

// Calibrated values with the preset's scanlines off (change log section 25).  The preset's
// scanline-free mode blends the lines with the softness of the console's own edges, measured
// on the hardware capture (0.85 pixel, 10 to 90%), and brightness and gamma are fitted again
// to the flat colours, as for scanlines on (section 17).  The first entry is the preset's
// scanline switch.  A parameter not listed has one calibrated value for both.
struct CRT_OffParam
{
 const char* name;
 double value;
};

// brightboost and brightboost1 trimmed on Dec 10 2026 (from 0.812/1.328,
// 0.803/1.409 and 0.85/1.303) so the picture with scanlines off carries the
// same light as with them on, measured against the hardware capture.
// video.cpp moves a saved set with the earlier values to these.
static const CRT_OffParam CRT_OffGuestNTSC[] = { { "no_scanlines", 1.27 }, { "brightboost", 0.775 }, { "brightboost1", 1.268 }, { "gamma_out", 2.106 } };
static const CRT_OffParam CRT_OffGuest[] = { { "no_scanlines", 1.15 }, { "brightboost", 0.732 }, { "brightboost1", 1.285 }, { "gamma_out", 2.528 } };
static const CRT_OffParam CRT_OffGuestHD[] = { { "no_scanlines", 1.32 }, { "brightboost", 0.785 }, { "brightboost1", 1.203 }, { "gamma_out", 1.894 } };
static const CRT_OffParam CRT_Off4K[] = { { "SCANLINES", 0.0 } };
static const CRT_OffParam CRT_OffEasymode[] = { { "SCANLINE_STRENGTH", 0.0 }, { "SHARPNESS_V", 0.0 }, { "BRIGHT_BOOST", 1.197 }, { "GAMMA_OUTPUT", 1.935 } };

static void CRT_OffSetFor(unsigned which, const CRT_OffParam** p, size_t* n)
{
 const char* name = CRT_PresetNames[which];

 *p = nullptr;
 *n = 0;

 if(!strcmp(name, "crt_guest_ntsc"))
  *p = CRT_OffGuestNTSC, *n = sizeof(CRT_OffGuestNTSC) / sizeof(CRT_OffGuestNTSC[0]);
 else if(!strcmp(name, "crt_guest"))
  *p = CRT_OffGuest, *n = sizeof(CRT_OffGuest) / sizeof(CRT_OffGuest[0]);
 else if(!strcmp(name, "crt_guest_hd"))
  *p = CRT_OffGuestHD, *n = sizeof(CRT_OffGuestHD) / sizeof(CRT_OffGuestHD[0]);
 else if(!strcmp(name, "crt_easymode"))
  *p = CRT_OffEasymode, *n = sizeof(CRT_OffEasymode) / sizeof(CRT_OffEasymode[0]);
 else if(!strncmp(name, "crt_4k_", 7))
  *p = CRT_Off4K, *n = sizeof(CRT_Off4K) / sizeof(CRT_Off4K[0]);
}

// The scanlines-off value for the size of the picture on screen; the table above holds the
// values for a picture smaller than 4K.
static double CRT_OffValue(unsigned which, const CRT_OffParam& op)
{
 double v;

 return CRT_SizeCalibrated(which, op.name, true, &v) ? v : op.value;
}

static char CRTFilter[64];

static int CRT_FindParam(unsigned which, const char* names)
{
 const unsigned count = CRT_PresetParamCount(which);
 const char* p = names;

 while(*p)
 {
  const char* end = strchr(p, '|');
  const size_t len = end ? (size_t)(end - p) : strlen(p);

  for(unsigned i = 0; i < count; i++)
  {
   const char* n = CRT_PresetParamName(which, i);

   if(strlen(n) == len && !memcmp(n, p, len))
    return i;
  }

  p += len + (end ? 1 : 0);
 }

 return -1;
}

static double CRT_CurrentValue(unsigned which, unsigned pi, const std::map<std::string, std::string>& over)
{
 auto it = over.find(CRT_PresetParamName(which, pi));

 return (it != over.end()) ? CRT_ForThisSize(which, it->first.c_str(), strtod(it->second.c_str(), nullptr)) : CRT_PresetParamDefault(which, pi);
}

// The preset's scanlines are off: Guest's scanline-free mode is on (the shader switches to it
// above 0.025), Easymode's scanline strength is 0, or the 4K shaders' SCANLINES is 0.
static bool CRT_ScanlinesOff(unsigned which, const std::map<std::string, std::string>& over)
{
 int pi;

 if((pi = CRT_FindParam(which, "no_scanlines")) >= 0)
  return CRT_CurrentValue(which, pi, over) > 0.025;

 if((pi = CRT_FindParam(which, "SCANLINE_STRENGTH")) >= 0)
  return CRT_CurrentValue(which, pi, over) <= 0.0;

 if((pi = CRT_FindParam(which, "SCANLINES")) >= 0)
  return CRT_CurrentValue(which, pi, over) < 0.5;

 return false;
}

// A parameter's calibrated value with the preset's scanlines on or off.
static double CRT_Calibrated(unsigned which, unsigned pi, bool scan_off)
{
 if(scan_off)
 {
  const CRT_OffParam* op;
  size_t n;
  const char* name = CRT_PresetParamName(which, pi);

  CRT_OffSetFor(which, &op, &n);

  for(size_t i = 0; i < n; i++)
   if(!strcmp(op[i].name, name))
    return CRT_OffValue(which, op[i]);
 }

 return CRT_PresetParamDefault(which, pi);
}

static int CRT_Decimals(double v)
{
 for(int d = 0; d < 4; d++)
 {
  const double m = pow(10.0, d);

  if(fabs(v * m - llround(v * m)) < 1e-4)
   return d;
 }

 return 4;
}

// A slider within the shader's own range, with - and + buttons that move one step.
// Returns true once a change is finished (the slider is let go, or a button is pressed).
static bool CRT_ValueEdit(double* v, const CRT_ParamInfo& pi, double defv)
{
 const ImGuiID id = ImGui::GetID("##val");
 const double lo = std::min<double>({ (double)pi.min, defv, *v });
 const double hi = std::max<double>({ (double)pi.max, defv, *v });
 const double step = (pi.step > 0) ? pi.step : (hi - lo) / 100;
 const int digits = std::max(CRT_Decimals(step), std::min(CRT_Decimals(*v), 3));
 char fmt[16];
 bool done = false;
 auto it = HeldEdits.find(id);

 if(it != HeldEdits.end())
  *v = it->second;

 snprintf(fmt, sizeof(fmt), "%%.%df", digits);

 const float bw = ImGui::GetFrameHeight();
 const float sp = ImGui::GetStyle().ItemInnerSpacing.x;

 if(ImGui::Button("-", ImVec2(bw, 0)))
 {
  *v = std::max(lo, *v - step);
  done = true;
 }
 ImGui::SameLine(0, sp);
 ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - bw - sp, bw * 3));
 if(ImGui::SliderScalar("##val", ImGuiDataType_Double, v, &lo, &hi, fmt, ImGuiSliderFlags_AlwaysClamp))
  HeldEdits[id] = *v;
 const bool active = ImGui::IsItemActive();
 ImGui::SameLine(0, sp);
 if(ImGui::Button("+", ImVec2(bw, 0)))
 {
  *v = std::min(hi, *v + step);
  done = true;
 }

 if(!done && !active)
 {
  it = HeldEdits.find(id);

  if(it != HeldEdits.end())
  {
   *v = it->second;
   HeldEdits.erase(it);
   done = true;
  }
 }

 if(done)
 {
  // Keep to the precision shown, so a slider can land exactly on a value.
  const double m = pow(10.0, digits);

  *v = std::round(*v * m) / m;
  HeldEdits.erase(id);
 }

 return done;
}

static void CRT_Commit(const MDFNCS& pcs, const std::map<std::string, std::string>& over)
{
 std::string s;

 for(auto const& o : over)
 {
  if(!s.empty())
   s += ' ';
  s += o.first + "=" + o.second;
 }

 SetValue(pcs, s);
}

static void CRT_Set(const MDFNCS& pcs, std::map<std::string, std::string>& over, const char* name, double v, double defv)
{
 if(fabs(v - defv) < 1e-6)
  over.erase(name);
 else
  over[name] = FormatDouble(v);

 CRT_Commit(pcs, over);
}

// Turns the preset's scanlines on or off and moves each parameter of the scanline-free
// calibration to its calibrated value for the new state.  A parameter changed by hand keeps
// its value; the scanline switch itself always changes.
static void CRT_SetScanlines(const MDFNCS& pcs, std::map<std::string, std::string>& over, unsigned which, bool on)
{
 const CRT_OffParam* op;
 size_t n;

 CRT_OffSetFor(which, &op, &n);

 for(size_t i = 0; i < n; i++)
 {
  const int pi = CRT_FindParam(which, op[i].name);

  if(pi < 0)
   continue;

  const char* name = CRT_PresetParamName(which, pi);
  const double defv = CRT_PresetParamDefault(which, pi);
  const double v = CRT_CurrentValue(which, pi, over);
  const double from = on ? CRT_OffValue(which, op[i]) : defv;
  const double to = on ? defv : CRT_OffValue(which, op[i]);

  if(i != 0 && fabs(v - from) > 1e-6)
   continue;

  if(fabs(to - defv) < 1e-6)
   over.erase(name);
  else
   over[name] = FormatDouble(to);
 }

 CRT_Commit(pcs, over);
}

static void CRT_Label(const char* text, bool changed)
{
 ImGui::AlignTextToFramePadding();

 if(changed)
  ImGui::TextColored(ImVec4(0.55f, 0.8f, 1.0f, 1.0f), "%s", text);
 else
  ImGui::TextUnformatted(text);
}

// The calibrated value (cal), as a button that puts it back.  defv is the preset's built-in value.
static void CRT_CalibratedCell(const MDFNCS& pcs, std::map<std::string, std::string>& over, const char* name, double cal, double defv, bool changed)
{
 const std::string t = FormatDouble(cal);

 ImGui::BeginDisabled(!changed);
 if(ImGui::SmallButton(t.c_str()))
  CRT_Set(pcs, over, name, cal, defv);
 ImGui::EndDisabled();
 if(changed && ImGui::BeginItemTooltip())
 {
  ImGui::Text("Back to the calibrated value, %s", t.c_str());
  ImGui::EndTooltip();
 }
}

static bool CRT_BeginTable(const char* id, const char* first, float height = 0)
{
 ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX;

 if(height > 0)
  flags |= ImGuiTableFlags_ScrollY;

 if(!ImGui::BeginTable(id, 3, flags, ImVec2(0, height)))
  return false;

 if(height > 0)
  ImGui::TableSetupScrollFreeze(0, 1);
 ImGui::TableSetupColumn(first, ImGuiTableColumnFlags_WidthStretch, 0.42f);
 ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.46f);
 ImGui::TableSetupColumn("Calibrated", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Calibrated").x);
 ImGui::TableHeadersRow();
 return true;
}

static void CRT_MainControlsFor(unsigned which, const CRT_MainControl** mc, size_t* count)
{
 if(!strcmp(CRT_PresetNames[which], "crt_easymode"))
  *mc = CRT_MainEasymode, *count = sizeof(CRT_MainEasymode) / sizeof(CRT_MainEasymode[0]);
 else if(!strncmp(CRT_PresetNames[which], "crt_4k_", 7))
  *mc = CRT_Main4K, *count = sizeof(CRT_Main4K) / sizeof(CRT_Main4K[0]);
 else if(!strcmp(CRT_PresetNames[which], "crt_beans"))
  *mc = CRT_MainBeans, *count = sizeof(CRT_MainBeans) / sizeof(CRT_MainBeans[0]);
 else
  *mc = CRT_MainGuest, *count = sizeof(CRT_MainGuest) / sizeof(CRT_MainGuest[0]);
}

static void CRT_MainControls(const MDFNCS& pcs, std::map<std::string, std::string>& over, unsigned which)
{
 const CRT_MainControl* mc;
 size_t mc_count;

 CRT_MainControlsFor(which, &mc, &mc_count);

 const bool scan_off = CRT_ScanlinesOff(which, over);

 if(!CRT_BeginTable("crtmain", "Main controls"))
  return;

 for(size_t i = 0; i < mc_count; i++)
 {
  const CRT_MainControl& c = mc[i];
  const int pi = CRT_FindParam(which, c.param);

  if(pi < 0)
   continue;

  const char* name = CRT_PresetParamName(which, pi);
  const double defv = CRT_PresetParamDefault(which, pi);
  const double cal = CRT_Calibrated(which, pi, scan_off);
  double v = CRT_CurrentValue(which, pi, over);
  const bool changed = fabs(v - cal) > 1e-6;
  const bool is_scanlines = c.toggle && !strcmp(c.label, "Scanlines");

  ImGui::PushID((int)i);
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);
  CRT_Label(c.label, changed);
  if(ImGui::BeginItemTooltip())
  {
   ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
   ImGui::TextUnformatted(c.help);
   ImGui::TextDisabled("Shader parameter %s: %s", name, CRT_Desc[which].info[pi].desc);
   ImGui::PopTextWrapPos();
   ImGui::EndTooltip();
  }

  ImGui::TableSetColumnIndex(1);
  if(is_scanlines)
  {
   bool on = !scan_off;

   if(ImGui::Checkbox(on ? "On###t" : "Off###t", &on))
    CRT_SetScanlines(pcs, over, which, on);
  }
  else if(c.toggle)
  {
   bool on = fabs(v - c.off_value) > 1e-6;

   if(ImGui::Checkbox(on ? "On###t" : "Off###t", &on))
   {
    const double on_v = (fabs(cal - c.off_value) > 1e-6) ? cal : c.on_value;

    CRT_Set(pcs, over, name, on ? on_v : c.off_value, defv);
   }
  }
  else
  {
   if(CRT_ValueEdit(&v, CRT_Desc[which].info[pi], cal))
    CRT_Set(pcs, over, name, v, defv);
  }

  ImGui::TableSetColumnIndex(2);
  if(!c.toggle)
   CRT_CalibratedCell(pcs, over, name, cal, defv, changed);
  ImGui::PopID();
 }

 ImGui::EndTable();
}

static void CRT_AllParameters(const MDFNCS& pcs, std::map<std::string, std::string>& over, unsigned which)
{
 const CRT_DescSet& ds = CRT_Desc[which];

 ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
 ImGui::InputTextWithHint("##crtfilter", "Find a parameter", CRTFilter, sizeof(CRTFilter));
 ImGui::SameLine();
 ImGui::TextDisabled("Point at a name for more about it.");

 const bool scan_off = CRT_ScanlinesOff(which, over);

 if(!CRT_BeginTable("crtparams", "Parameter", ImGui::GetFontSize() * 20))
  return;

 bool heading_pending = false;
 const char* heading = nullptr;

 for(unsigned oi = 0; oi < ds.count; oi++)
 {
  const unsigned i = ds.order[oi];
  const CRT_ParamInfo& pi = ds.info[i];
  const char* name = CRT_PresetParamName(which, i);

  if(pi.kind == 3)
   continue;

  if(pi.kind == 1)
  {
   heading = pi.desc;
   heading_pending = true;
   continue;
  }

  if(CRTFilter[0] && !ContainsNoCase(pi.desc, CRTFilter) && !ContainsNoCase(name, CRTFilter))
   continue;

  if(heading_pending)
  {
   ImGui::TableNextRow();
   ImGui::TableSetColumnIndex(0);
   ImGui::Spacing();
   ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s", heading);
   heading_pending = false;
  }

  ImGui::PushID(i);
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);

  if(pi.kind == 2)
  {
   ImGui::TextDisabled("%s", pi.desc);
   ImGui::PopID();
   continue;
  }

  const double defv = CRT_PresetParamDefault(which, i);
  const double cal = CRT_Calibrated(which, i, scan_off);
  double v = CRT_CurrentValue(which, i, over);
  const bool changed = fabs(v - cal) > 1e-6;

  CRT_Label(pi.desc[0] ? pi.desc : name, changed);
  if(ImGui::BeginItemTooltip())
  {
   ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
   ImGui::TextUnformatted(pi.desc);
   ImGui::PopTextWrapPos();
   ImGui::TextDisabled("Shader parameter %s", name);
   ImGui::TextDisabled("Range %s to %s, in steps of %s", FormatDouble(pi.min).c_str(), FormatDouble(pi.max).c_str(), FormatDouble(pi.step).c_str());
   ImGui::EndTooltip();
  }

  ImGui::TableSetColumnIndex(1);
  if(CRT_ValueEdit(&v, pi, cal))
   CRT_Set(pcs, over, name, v, defv);

  ImGui::TableSetColumnIndex(2);
  CRT_CalibratedCell(pcs, over, name, cal, defv, changed);
  ImGui::PopID();
 }

 ImGui::EndTable();
}

static void CRTOptions(const std::string& sys, unsigned which)
{
 const std::string pname = sys + ".shader." + CRT_PresetNames[which] + ".params";
 const MDFNCS* pcs = FindSetting(pname.c_str());

 if(!pcs || which >= sizeof(CRT_Desc) / sizeof(CRT_Desc[0]) || CRT_Desc[which].count != CRT_PresetParamCount(which))
  return;

 std::map<std::string, std::string> over = ParseParams(CurValue(*pcs));

 // Mednafen's own scanlines draw on top of the shader's, so point them out when on.
 if(const MDFNCS* sl = FindSetting((sys + ".scanlines").c_str()))
 {
  if(strtod(CurValue(*sl).c_str(), nullptr) != 0)
  {
   ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.8f, 0.4f, 1.0f));
   ImGui::TextWrapped("Mednafen's own scanlines are on as well, drawn on top of the shader's.");
   ImGui::PopStyleColor();
   ImGui::SameLine();
   if(ImGui::SmallButton("Turn them off"))
    SetValue(*sl, "0");
  }
 }

 Note("Everything starts at the build's calibrated values, with one set for scanlines on and one for scanlines off.  A changed value shows in blue; click its calibrated value on the right to put it back.  The picture behind the menu updates after each change.");

 const bool scan_off = CRT_ScanlinesOff(which, over);
 unsigned changed = 0;

 for(unsigned i = 0; i < CRT_PresetParamCount(which); i++)
  if(CRT_Desc[which].info[i].kind == 0 && fabs(CRT_CurrentValue(which, i, over) - CRT_Calibrated(which, i, scan_off)) > 1e-6)
   changed++;

 ImGui::BeginDisabled(!changed);
 if(ImGui::Button("All calibrated"))
 {
  over.clear();

  if(scan_off)
   CRT_SetScanlines(*pcs, over, which, false);
  else
   CRT_Commit(*pcs, over);
 }
 ImGui::EndDisabled();
 ImGui::SameLine();
 ImGui::TextDisabled("%u of %u parameters changed from the calibrated values for scanlines %s", changed, CRT_PresetParamCount(which), scan_off ? "off" : "on");

 CRT_MainControls(*pcs, over, which);

 ImGui::Spacing();
 if(ImGui::CollapsingHeader("Every parameter"))
  CRT_AllParameters(*pcs, over, which);

 if(BeginSettingsTable("crtraw"))
 {
  SettingRow(*pcs, "All changes as text");
  ImGui::EndTable();
 }
}

//
// One Scanlines switch for every shader.  Off turns off every source of scanlines:
// Mednafen's own (<system>.scanlines), Goat's, and the CRT preset's own.  On turns
// on the selected shader's: a CRT preset's at its calibrated value, Goat's, or with
// any other shader Mednafen's at menu.scanline_level %.
//
enum { SL_NONE, SL_CRT, SL_GOAT, SL_ALWAYS };

struct ScanlineState
{
 int kind;		// what draws the shader's own scanlines
 int crt;		// CRT_PresetNames index, for SL_CRT and SL_ALWAYS
 const CRT_MainControl* ctl;	// the preset's Scanlines control
 bool shader_on;	// the shader's own scanlines are on
 double mednafen;	// <system>.scanlines
};

static const CRT_MainControl* CRT_ScanlineControl(unsigned which)
{
 const CRT_MainControl* mc;
 size_t n;

 CRT_MainControlsFor(which, &mc, &n);

 for(size_t i = 0; i < n; i++)
  if(mc[i].toggle && !strcmp(mc[i].label, "Scanlines"))
   return &mc[i];

 return nullptr;
}

static ScanlineState GetScanlineState(const std::string& sys)
{
 ScanlineState st = { SL_NONE, -1, nullptr, false, 0 };

 if(const MDFNCS* sl = FindSetting((sys + ".scanlines").c_str()))
  st.mednafen = strtod(CurValue(*sl).c_str(), nullptr);

 const MDFNCS* shader = FindSetting((sys + ".shader").c_str());

 if(!shader)
  return st;

 const std::string cur = CurValue(*shader);

 if(cur == "goat")
 {
  st.kind = SL_GOAT;

  if(const MDFNCS* g = FindSetting((sys + ".shader.goat.slen").c_str()))
   st.shader_on = (CurValue(*g) != "0");

  return st;
 }

 for(unsigned i = 0; i < sizeof(CRT_PresetNames) / sizeof(CRT_PresetNames[0]); i++)
 {
  if(cur != CRT_PresetNames[i])
   continue;

  st.crt = i;
  st.ctl = CRT_ScanlineControl(i);

  if(!st.ctl)
  {
   st.kind = SL_ALWAYS;	// crt_beans: its beams always leave gaps between lines
   st.shader_on = true;
   return st;
  }

  st.kind = SL_CRT;

  const MDFNCS* pcs = FindSetting((sys + ".shader." + CRT_PresetNames[i] + ".params").c_str());
  const std::map<std::string, std::string> over = pcs ? ParseParams(CurValue(*pcs)) : std::map<std::string, std::string>();

  st.shader_on = !CRT_ScanlinesOff(i, over);
 }

 return st;
}

// pcfx.gamma calibrated for Mednafen's own scanlines at 0, 5, 10 ... 100% (change log section
// 25).  The scanlines darken the lower half of each line; this gamma brings the mean of each flat
// colour closest to the calibrated colours, as far as a midtone gamma can (white stays darker).
static const double PCFX_ScanGamma[21] =
{
 0.96, 0.977, 0.994, 1.011, 1.029, 1.046, 1.064, 1.081, 1.098, 1.115, 1.131,
 1.147, 1.161, 1.175, 1.187, 1.199, 1.208, 1.215, 1.222, 1.229, 1.237
};

// The calibrated pcfx.gamma with Mednafen's scanlines at the strength given (0 for none).
static double PCFX_CalibratedGamma(double level)
{
 const double l = std::min<double>(100, fabs(level)) / 5;
 const int i = std::min<int>(19, (int)l);
 const double g = PCFX_ScanGamma[i] + (PCFX_ScanGamma[i + 1] - PCFX_ScanGamma[i]) * (l - i);

 return std::round(g * 1000) / 1000;
}

// Mednafen's scanlines on the PC-FX with no CRT preset: moves pcfx.gamma from its calibrated
// value for the old strength to the one for the new strength, unless it was changed by hand.
static void PCFX_ScanGammaFollow(double old_level, double new_level)
{
 const MDFNCS* g = FindSetting("pcfx.gamma");

 if(!g)
  return;

 if(fabs(strtod(CurValue(*g).c_str(), nullptr) - PCFX_CalibratedGamma(old_level)) > 0.0006)
  return;

 if(new_level == 0)
  QueueDefault("pcfx.gamma");
 else
  SetValue(*g, FormatDouble(PCFX_CalibratedGamma(new_level)));
}

static void SetScanlines(const std::string& sys, bool on)
{
 const ScanlineState st = GetScanlineState(sys);
 const MDFNCS* sl = FindSetting((sys + ".scanlines").c_str());
 const MDFNCS* level = FindSetting("menu.scanline_level");

 if(!on)
 {
  // Remember Mednafen's strength for the next time the switch turns it on.
  if(sl && level && st.mednafen != 0 && st.kind == SL_NONE)
   SetValue(*level, FormatDouble(fabs(st.mednafen)));

  if(sys == "pcfx" && st.kind == SL_NONE && st.mednafen != 0)
   PCFX_ScanGammaFollow(st.mednafen, 0);

  if(sl && st.mednafen != 0)
   SetValue(*sl, "0");
 }

 if(st.kind == SL_GOAT)
 {
  if(const MDFNCS* g = FindSetting((sys + ".shader.goat.slen").c_str()))
   SetValue(*g, on ? "1" : "0");
 }
 else if(st.kind == SL_CRT)
 {
  if(const MDFNCS* pcs = FindSetting((sys + ".shader." + CRT_PresetNames[st.crt] + ".params").c_str()))
  {
   std::map<std::string, std::string> over = ParseParams(CurValue(*pcs));

   CRT_SetScanlines(*pcs, over, st.crt, on);
  }
 }
 else if(st.kind == SL_NONE && on && sl)
 {
  const std::string lv = level ? CurValue(*level) : "30";

  SetValue(*sl, lv);

  if(sys == "pcfx")
   PCFX_ScanGammaFollow(st.mednafen, strtod(lv.c_str(), nullptr));
 }
}

// The switch, for the top bar and the Picture page.  Call with MenuLock held.
static void ScanlineSwitch(const std::string& sys, bool with_note)
{
 if(sys.empty() || !FindSetting((sys + ".scanlines").c_str()))
  return;

 const ScanlineState st = GetScanlineState(sys);
 bool on = st.shader_on || st.mednafen != 0;

 ImGui::PushID("scanswitch");
 ImGui::BeginDisabled(st.kind == SL_ALWAYS && st.mednafen == 0);
 if(ImGui::Checkbox("Scanlines", &on))
  SetScanlines(sys, on);
 ImGui::EndDisabled();

 const char* what;
 char buf[160];

 switch(st.kind)
 {
  case SL_ALWAYS:
	what = "CRT Beans always draws scanlines.  Pick another shader for a picture without them.";
	break;

  case SL_CRT:
  case SL_GOAT:
	if(st.mednafen != 0 && st.shader_on)
	 what = "From the shader, with Mednafen's own drawn on top.";
	else if(st.mednafen != 0)
	 what = "Mednafen's own, drawn on top of the shader.";
	else if(st.shader_on)
	 what = "Drawn by the shader.";
	else
	 what = "Off for every shader.";
	break;

  default:
	if(st.mednafen != 0)
	{
	 snprintf(buf, sizeof(buf), "Mednafen's own, at %s%%.", FormatDouble(fabs(st.mednafen)).c_str());
	 what = buf;
	}
	else
	 what = "Off.  Ticking it turns on the scanlines of the shader in use, or Mednafen's own.";
	break;
 }

 if(with_note)
 {
  ImGui::SameLine();
  ImGui::TextDisabled("%s", what);
 }
 else if(ImGui::BeginItemTooltip())
 {
  ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
  ImGui::TextUnformatted("Turns scanlines on or off, whichever shader is in use.  Shift+F4 does the same during play.");
  ImGui::TextDisabled("%s", what);
  ImGui::PopTextWrapPos();
  ImGui::EndTooltip();
 }
 ImGui::PopID();
}

void Menu_GT_ToggleScanlines(void)
{
 if(!MenuLock || !CurGame || Menu_IsOpen())
  return;

 const std::string sys = CurGame->shortname;
 const char* msg = nullptr;

 MThreading::Mutex_Lock(MenuLock);
 if(FindSetting((sys + ".scanlines").c_str()))
 {
  const ScanlineState st = GetScanlineState(sys);
  const bool on = st.shader_on || st.mednafen != 0;

  if(st.kind == SL_ALWAYS && st.mednafen == 0)
   msg = _("CRT Beans always draws scanlines.");
  else
  {
   SetScanlines(sys, !on);
   msg = on ? _("Scanlines off.") : _("Scanlines on.");
  }
 }
 MThreading::Mutex_Unlock(MenuLock);

 if(msg)
  MDFN_Notify(MDFN_NOTICE_STATUS, "%s", msg);
}

static void PagePicture(const std::string& sys)
{
 const MDFNCS* shader = FindSetting((sys + ".shader").c_str());

 Heading("Scanlines");
 ScanlineSwitch(sys, true);
 Note("One switch for every shader.  Shift+F4 does the same during play, without the menu.");

 Heading("Shader");
 Note("Picking a shader sets it up with its calibrated values: the preset's own parameters, no Mednafen scanlines, special scaler or temporal blur on top, and the colour defaults.  Nothing needs tuning.");
 if(BeginSettingsTable("shader"))
 {
  if(shader)
   SettingRow(*shader, "Shader");
  ImGui::EndTable();
 }

 if(shader)
 {
  const std::string cur = CurValue(*shader);

  for(unsigned i = 0; i < sizeof(CRT_PresetNames) / sizeof(CRT_PresetNames[0]); i++)
  {
   if(cur == CRT_PresetNames[i])
   {
    Heading("CRT options");
    CRTOptions(sys, i);
   }
  }

  if(cur == "goat")
  {
   Heading("Goat options");
   if(BeginSettingsTable("goat"))
   {
    for(const char* g : { "hdiv", "vdiv", "pat", "tp", "slen", "fprog" })
     SettingByName(sys + ".shader.goat." + g);
    ImGui::EndTable();
   }
  }
 }

 Heading("Scaling and filtering");
 if(BeginSettingsTable("scale"))
 {
  static const char* const rows[][2] =
  {
   { "stretch", "Stretch to fill the screen" },
   { "videoip", "Smoothing (bilinear interpolation)" },
   { "scanlines", "Mednafen scanlines in %, separate from any shader's (0 is off)" },
   { "special", "Special scaler" },
   { "xscale", "Window size, width (times the game's)" },
   { "yscale", "Window size, height (times the game's)" },
   { "xscalefs", "Full screen size, width, when not stretched" },
   { "yscalefs", "Full screen size, height, when not stretched" },
   { "xres", "Full screen resolution, width (0 is the desktop's)" },
   { "yres", "Full screen resolution, height (0 is the desktop's)" },
  };

  for(auto const& r : rows)
   SettingByName(sys + "." + r[0], r[1]);
  ImGui::EndTable();
 }

 // The lines of the console's picture that are shown; not every system has the settings.
 {
  const MDFNCS* first = FindSetting((sys + ".slstart").c_str());
  const MDFNCS* last = FindSetting((sys + ".slend").c_str());

  if(first && last)
  {
   Heading("Lines shown");
   if(BeginSettingsTable("lines"))
   {
    SettingRow(*first, "First line shown");
    SettingRow(*last, "Last line shown");
    ImGui::EndTable();
   }

   const int f = atoi(CurValue(*first).c_str()), l = atoi(CurValue(*last).c_str());
   const std::string range = "(" + std::string(first->desc.minimum ? first->desc.minimum : "0") + " to " + (last->desc.maximum ? last->desc.maximum : "239") + ")";

   if(l >= f)
    Note((std::to_string(l - f + 1) + " lines are shown.  The full picture is every line " + range + ".  Used the next time a game starts.").c_str());
   else
    Note("The last line shown has to be at or after the first.");
  }
 }

 Heading("Display");
 if(BeginSettingsTable("display"))
 {
  SettingByName("video.fs", "Full screen");
  SettingByName("video.glvsync", "Vsync (smooth motion, no tearing)");
  SettingByName("video.deinterlacer", "Deinterlacer, for interlaced video");
  SettingByName("video.driver", "Video driver");
  ImGui::EndTable();
 }
}

//
// PC-FX pages
//
static void PageColour(void)
{
 Note("How the PC-FX's YUV colours become RGB.  Both defaults are fitted to a capture of real hardware, for the picture without Mednafen's own scanlines.  Tick \"Game keeps running\" at the top to watch the picture change.");

 if(BeginSettingsTable("colour"))
 {
  SettingByName("pcfx.chroma_gain", "Chroma gain");
  SettingByName("pcfx.gamma", "Midtone gamma");
  ImGui::EndTable();
 }

 const MDFNCS* cg = FindSetting("pcfx.chroma_gain");
 const MDFNCS* g = FindSetting("pcfx.gamma");

 if(!cg || !g)
  return;

 // Mednafen's own scanlines with no CRT preset change the calibrated gamma (change log section 25).
 const ScanlineState st = GetScanlineState("pcfx");
 const double sl = (st.kind == SL_NONE) ? st.mednafen : 0;
 const std::string cg_cal = cg->desc.default_value ? cg->desc.default_value : "";
 const std::string g_cal = (sl != 0) ? FormatDouble(PCFX_CalibratedGamma(sl)) : (g->desc.default_value ? g->desc.default_value : "");
 const bool at_cal = fabs(strtod(CurValue(*cg).c_str(), nullptr) - strtod(cg_cal.c_str(), nullptr)) < 0.0006 && fabs(strtod(CurValue(*g).c_str(), nullptr) - strtod(g_cal.c_str(), nullptr)) < 0.0006;

 ImGui::Spacing();
 if(sl != 0)
  ImGui::TextWrapped("Calibrated to the hardware capture: chroma gain %s, midtone gamma %s with Mednafen's scanlines at %s%% (%s without them).", cg_cal.c_str(), g_cal.c_str(), FormatDouble(fabs(sl)).c_str(), g->desc.default_value);
 else
  ImGui::TextWrapped("Calibrated to the hardware capture: chroma gain %s, midtone gamma %s.", cg_cal.c_str(), g_cal.c_str());

 ImGui::BeginDisabled(at_cal);
 if(ImGui::Button("Calibrated colour"))
 {
  SetValue(*cg, cg_cal);
  SetValue(*g, g_cal);
 }
 ImGui::EndDisabled();
 if(!at_cal)
 {
  ImGui::SameLine();
  ImGui::TextDisabled("Puts both back to the calibrated values.");
 }
}

static const struct
{
 const char* title;
 std::vector<std::pair<const char*, const char*>> items;
} AccuracyGroups[] =
{
 { "CD Drive", {
	{ "cd_seek_model", "Use seek times measured on a real PC-FX" },
	{ "cd_seek_scale", "Seek scale, forward (model 0)" },
	{ "cd_seek_floor_scale", "Seek floor scale, forward (model 0)" },
	{ "cd_seek_scale_back", "Seek scale, backward (model 0)" },
	{ "cd_buffer_kb", "Read-ahead buffer (KB)" },
	{ "cd_resume_level_kb", "Restart level after a full buffer (KB)" },
	{ "cd_resume_ms", "Restart delay (ms)" },
	{ "cd_ahead_sectors", "Read-ahead (sectors)" },
	{ "cd_sector_scale", "Sector delivery time scale" },
	{ "cd_reset_ms", "Delay after a drive reset (ms)" },
	{ "cd_reset_unit_attention", "Unit attention after a bus reset" },
	{ "cd_spindown_s", "Idle time before spin-down (s)" },
	{ "cd_spinup_ms_per_s", "Spin-up delay per idle second (ms)" },
	{ "cd_spinup_max_ms", "Spin-up delay limit (ms)" } } },
 { "V810 CPU", {
	{ "v810_flag_stall", "Flag-use pipeline stall" },
	{ "fpu_operand_timing", "Floating-point times by operand" },
	{ "movbsu_timing", "MOVBSU time by length and bit offsets" },
	{ "muldiv_extra_clocks", "Extra MUL and DIV clocks" },
	{ "irq_entry_clocks", "Extra interrupt entry clocks" } } },
 { "Memory and K-BUS", {
	{ "ram_wait_clocks", "Extra work RAM clocks" },
	{ "ram_row_clocks", "Work RAM clocks on a new DRAM row" },
	{ "rom_wait_clocks", "Extra BIOS ROM clocks" },
	{ "kram_cost_model", "Charge KRAM access by K-BUS cycles in use" },
	{ "kram_write_clocks", "Extra KRAM write clocks (fixed model)" },
	{ "kbus_wait_clocks", "KRAM blanking wait clocks (fixed model)" },
	{ "kbus_arbitration", "K-BUS arbitration between DMA and RAINBOW" } } },
 { "Video Chips", {
	{ "king_io_clocks", "Extra clocks per KING port access" },
	{ "king_plane_table", "KING BG planes only in listed combinations" },
	{ "king_rst_irq", "KING SCSI interrupt on a bus reset" },
	{ "vce_read_clocks", "Extra HuC6261 read clocks" },
	{ "vdc_write_pace", "HuC6270 VRAM write pace (clocks)" },
	{ "vdc_read_pace", "HuC6270 VRAM read pace (clocks)" },
	{ "vdc_data_write_clocks", "Extra VDC data write clocks" },
	{ "vdc_sm_sprite_limit", "HuC6270 sprite limit from line timing" },
	{ "satb_dma_clocks", "SATB DMA length (HuC6270 clocks)" },
	{ "field_flag_blanking", "HuC6261 field flag reads even in blanking" },
	{ "interlace_odd_262", "Odd interlaced field 262 lines" } } },
 { "Sound", {
	{ "psg_lfo_write_block", "Ignore PSG channel 2 wave writes while LFO held" },
	{ "psg_volume_steps", "PSG main volume and balance in even steps" },
	{ "psg_gain_db", "PSG level against CD-DA and ADPCM (dB)" } } },
};

// CD drive settings with stock Mednafen's behaviour: no seek delay (model 0
// with zero scales), the stock 64 KB buffer, no read-ahead, no restart, reset
// or spin-up delays.  The defaults are the calibrated values.
static const char* const CDStock[][2] =
{
 { "cd_seek_model", "0" },
 { "cd_seek_scale", "0" },
 { "cd_seek_floor_scale", "-1" },
 { "cd_seek_scale_back", "0" },
 { "cd_buffer_kb", "64" },
 { "cd_resume_level_kb", "0" },
 { "cd_resume_ms", "0" },
 { "cd_ahead_sectors", "0" },
 { "cd_sector_scale", "1" },
 { "cd_reset_ms", "0" },
 { "cd_reset_unit_attention", "0" },
 { "cd_spinup_ms_per_s", "0" },
};

// 1 every CD drive setting at its calibrated default, 0 every one at stock, -1 mixed.
static int CDTimingState(void)
{
 bool all_cal = true, all_stock = true;

 for(auto const& g : AccuracyGroups)
 {
  if(strcmp(g.title, "CD Drive"))
   continue;

  for(auto const& it : g.items)
  {
   const MDFNCS* cs = FindSetting((std::string("pcfx.") + it.first).c_str());

   if(!cs)
    continue;

   const std::string cur = CurValue(*cs);
   const double v = strtod(cur.c_str(), nullptr);

   if(fabs(v - strtod(cs->desc.default_value, nullptr)) > 1e-6)
    all_cal = false;

   for(auto const& st : CDStock)
    if(!strcmp(st[0], it.first) && fabs(v - strtod(st[1], nullptr)) > 1e-6)
     all_stock = false;
  }
 }

 return all_cal ? 1 : (all_stock ? 0 : -1);
}

static void PageAccuracy(void)
{
 Note("Timing and behaviour measured on a real PC-FX.  The defaults are the calibrated values.  Most of these are read when a game starts, so a change is used the next time a game starts.  Hover over a setting for details and its default.");

 for(auto const& g : AccuracyGroups)
 {
  Heading(g.title);

  ImGui::PushID(g.title);
  if(!strcmp(g.title, "CD Drive"))
  {
   const int state = CDTimingState();
   bool on = (state == 1);

   if(state < 0)
    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, true);
   if(ImGui::Checkbox("CD seek latency and drive timing, calibrated to a real PC-FX", &on))
   {
    if(on || state < 0)
    {
     for(auto const& it : g.items)
      QueueDefault(std::string("pcfx.") + it.first);
    }
    else
    {
     for(auto const& st : CDStock)
      QueueByName(std::string("pcfx.") + st[0], st[1]);
    }
   }
   if(state < 0)
    ImGui::PopItemFlag();
   ImGui::SetItemTooltip("On: every CD drive setting at its calibrated value.\nOff: stock Mednafen (no seek delay, 64 KB buffer, no read-ahead, no reset or spin-up delays).\nA dash: some settings changed by hand; ticking restores the calibrated values.");
  }
  else
  {
   if(ImGui::SmallButton("Calibrated values"))
    for(auto const& it : g.items)
     QueueDefault(std::string("pcfx.") + it.first);
   ImGui::SetItemTooltip("Set every setting in this group to its calibrated default.");
  }
  ImGui::PopID();

  if(BeginSettingsTable(g.title))
  {
   for(auto const& it : g.items)
    SettingByName(std::string("pcfx.") + it.first, it.second);
   ImGui::EndTable();
  }
 }
}

//
// Diagnostics: the hardware checks (pcfx.hwcheck).
//
static void PageDiagnostics(void)
{
 Note("Checks for conditions that a real PC-FX shows as a fault while Mednafen plays them cleanly.  Each one was found on the console with a patch or homebrew disc.  Use them when testing your own discs.  Report changes nothing in emulation.  Strict also does what the console did, where the console has confirmed it.  Changes take effect at once.");

 Heading("Hardware checks");
 if(BeginSettingsTable("hwcheck"))
 {
  SettingByName("pcfx.hwcheck", "Hardware checks");
  SettingByName("pcfx.hwcheck_osd", "Show red tags on the picture");
  SettingByName("pcfx.hwcheck_osd_corner", "Corner for the tags");
  SettingByName("pcfx.hwcheck_log", "Write the log");
  ImGui::EndTable();
 }
 ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
 ImGui::TextWrapped("Log: %s", (MDFN_GetBaseDirectory() + PSS + "pcfx_hwcheck.log").c_str());
 ImGui::TextWrapped("The log starts afresh each time a game is loaded.  Each line says what happened, with the technical details in brackets; the first time a check fires, the log adds what the console does and how to fix it.  It ends with a count for each check.  Checks marked log only write to the log and show no tag on the picture.");
 ImGui::PopStyleColor();

 Heading("What each check looks for");

 static const char* const rows[][5] =
 {
  { "STRIP MISALIGNED", "A movie strip starts on an odd byte of video memory.", "That strip shows black (Far East of Eden patch r5).", "Pad every strip to an even size.", "Strip not shown" },
  { "NO END GAP", "A movie frame has no zero byte after its last strip.", "The bottom strip shows black for that frame.", "Leave 16 or more zero bytes after every frame's last strip.", "Strip not shown" },
  { "STRIP CORRUPT", "A movie strip's data loses its place or runs short.", "A thin seam, and the strip skips (Queen of Queens).", "Re-encode the frame; check its data reaches memory whole.", "Report only" },
  { "STRIP MISSING", "A movie strip is missing partway through a frame.", "The rest of the frame is not shown (Queen of Queens).", "Re-encode the frame; check its data reaches memory whole.", "Report only" },
  { "FRAME NOT LOADED", "A movie frame is shown before the disc has finished loading it into video memory.", "Not confirmed yet.  The strip would show part new and part old data.", "Read further ahead; show a frame only once its read has finished.", "Report only" },
  { "STRIP SPACING", "No zero byte between two strips of a movie frame.", "On a real PC-FX, frames with none did not show at all.  On Hudson's discs, all but 8 of about 700,000 gaps between film strips are 8 zero bytes.", "Leave 8 zero bytes after every strip, as Hudson's discs do.", "Report only" },
  { "ROTATION UNDER 8 SLOTS", "A rotated BG0 has fewer than all 8 fetch slots of its video memory bank.", "The rotated layer is not drawn at all.", "Give the rotated layer all 8 slots of its bank.", "Layer not drawn" },
  { "LARGE STRIP", "Information: a movie strip over 2,844 bytes, the largest on Far East of Eden.", "Battle Heat and Zenki have strips up to 3,256 bytes that play cleanly.", "None needed.", "Log only" },
  { "MOVIE NOT READY", "Information: no movie data at the start of a frame.", "Hudson's discs do this as a movie starts.", "None needed if only at a movie's start.", "Log only" },
  { "EARLY VRAM READ", "Information: a video memory read more than 14 clocks before the word is ready.", "A real PC-FX read the right word with no wait after setting the address, up to 14 clocks early.", "Select VRR after writing MARR, then read.", "Log only" },
  { "LONG DISC WAIT", "Information: a disc read that waits 2 seconds or more.", "Hudson's discs wait this long after an idle too.", "None needed unless the game stalls there.", "Log only" },
 };

 if(ImGui::BeginTable("hwrules", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX))
 {
  ImGui::TableSetupColumn("Tag", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("ROTATION UNDER").x);
  ImGui::TableSetupColumn("What happened", ImGuiTableColumnFlags_WidthStretch, 0.30f);
  ImGui::TableSetupColumn("On the console", ImGuiTableColumnFlags_WidthStretch, 0.30f);
  ImGui::TableSetupColumn("How to fix it", ImGuiTableColumnFlags_WidthStretch, 0.25f);
  ImGui::TableSetupColumn("Strict", ImGuiTableColumnFlags_WidthStretch, 0.15f);
  ImGui::TableHeadersRow();
  for(auto const& r : rows)
  {
   ImGui::TableNextRow();
   for(int c = 0; c < 5; c++)
   {
    ImGui::TableSetColumnIndex(c);
    if(c == 0)
     ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
    ImGui::TextWrapped("%s", r[c]);
    if(c == 0)
     ImGui::PopStyleColor();
   }
  }
  ImGui::EndTable();
 }
}

//
// All settings
//
static char AllFilter[64];

static bool Matches(const MDFNCS& cs)
{
 if(!AllFilter[0])
  return true;

 return ContainsNoCase(cs.desc.name, AllFilter) || (cs.desc.description && ContainsNoCase(cs.desc.description, AllFilter));
}

static void PageAll(const Page& page)
{
 for(const Section& sec : page.sections)
 {
  size_t shown = 0;

  for(const MDFNCS* cs : sec.items)
   shown += Matches(*cs);

  if(!shown)
   continue;

  ImGui::SetNextItemOpen(!sec.closed || AllFilter[0], AllFilter[0] ? ImGuiCond_Always : ImGuiCond_Once);
  if(ImGui::CollapsingHeader((sec.title + "  (" + std::to_string(shown) + ")###" + sec.title).c_str()))
  {
   if(BeginSettingsTable(sec.title.c_str()))
   {
    for(size_t i = 0; i < sec.items.size(); i++)
     if(Matches(*sec.items[i]))
      SettingRow(*sec.items[i], sec.labels[i].empty() ? nullptr : sec.labels[i].c_str());

    ImGui::EndTable();
   }
  }
 }
}

//
// Window
//
enum { PAGE_PICTURE = 0, PAGE_COLOUR, PAGE_ACCURACY, PAGE_DIAGNOSTICS, PAGE_CONTROLLERS, PAGE_LOG, PAGE_PREFS, PAGE_SYSTEMS, PAGE_ALL_FIRST };

// Call with MenuLock held.
static void PagePrefs(void)
{
 Note("How the menu itself looks and works.  Which systems the settings list shows is set on Choose systems; game folders and snapshot folders are set on the game list's Game folders tab.");
 ImGui::Spacing();

 if(BeginSettingsTable("prefs"))
 {
  SettingByName("menu.scale", "Menu size (0 follows the display's scaling)");
  SettingByName("menu.theme", "Colours");
  SettingByName("menu.tooltips", "Explanations when the pointer rests on something");
  SettingByName("menu.list_font_scale", "Text size in the game lists");
  SettingByName("menu.gamepad", "Gamepad moves through the menu and game list");
  ImGui::EndTable();
 }

 ImGui::SeparatorText("Game list pad controls");
 Note("Pad controls for the game list, as well as the D-pad and A: click one and press the pad button or stick direction to use.  Up, down and the page moves repeat while held.  Previous and next game folder change the folder on the Game folders tab; on the Browse tab, previous goes to the folder above.");
 if(BeginSettingsTable("nav"))
 {
  SettingByName("menu.nav.up", "Up");
  SettingByName("menu.nav.down", "Down");
  SettingByName("menu.nav.page_up", "Page up");
  SettingByName("menu.nav.page_down", "Page down");
  SettingByName("menu.nav.folder_previous", "Previous game folder");
  SettingByName("menu.nav.folder_next", "Next game folder");
  SettingByName("menu.nav.start", "Start the game selected");
  ImGui::EndTable();
 }
}

//
// Controllers: the console ports of the system being played (or, in the game
// list, of each system it shows), then the joysticks and pads Mednafen found,
// in the order the button mappings number them ("Pad 1", "Pad 2").
//

// Whether a port has anything on it: the PC-FX's ports 3 to 5 and 6 to 8 come
// with a multitap on port 1 or port 2, the PC Engine's ports 2 to 5 with the
// multitap (TurboTap).
static bool PortConnected(const std::string& sys, unsigned port)
{
 auto on = [](const std::string& name)
 {
  const MDFNCS* cs = FindSetting(name.c_str());

  return !cs || atoi(CurValue(*cs).c_str()) != 0;
 };

 if(sys == "pcfx")
  return port < 2 || on((port <= 4) ? "pcfx.input.port1.multitap" : "pcfx.input.port2.multitap");

 if(sys == "pce")
  return port == 0 || on("pce.input.multitap");

 return true;
}

// One system's ports: the device on each, the starting positions of the
// switches on that device, the multitap and the mouse sensitivity.
static void ConsolePorts(const MDFNGI* gi)
{
 const std::string sys = gi->shortname;
 const std::vector<MDFNCS>& settings = *MDFNI_GetSettings();
 bool table = false;
 auto begin = [&]()
 {
  if(!table)
  {
   Heading((SystemName(gi) + " ports").c_str());
   table = BeginSettingsTable(("ports_" + sys).c_str());
  }

  return table;
 };

 for(unsigned port = 0; port < gi->PortInfo.size(); port++)
 {
  if(!PortConnected(sys, port))
   continue;

  const std::string base = sys + ".input." + gi->PortInfo[port].ShortName;
  const MDFNCS* dev = FindSetting(base.c_str());
  const std::string dev_name = dev ? CurValue(*dev) : (gi->PortInfo[port].DeviceInfo.size() ? std::string(gi->PortInfo[port].DeviceInfo[0].ShortName) : std::string());
  const std::string sw_prefix = base + "." + dev_name + ".";
  std::vector<const MDFNCS*> switches;

  for(const MDFNCS& cs : settings)
   if(IsSwitchStartSetting(cs.desc.name) && !strncmp(cs.desc.name, sw_prefix.c_str(), sw_prefix.size()))
    switches.push_back(&cs);

  // The settings list is not kept in name order; MODE 1 goes before MODE 2.
  std::sort(switches.begin(), switches.end(), [](const MDFNCS* a, const MDFNCS* b) { return strcmp(a->desc.name, b->desc.name) < 0; });

  if(!dev && switches.empty())
   continue;

  if(!begin())
   return;

  const std::string port_name = gi->PortInfo[port].FullName;

  if(dev)
   SettingRow(*dev, port_name.c_str());

  for(const MDFNCS* sw : switches)
  {
   // 'Default position for switch "MODE 1".' gives "MODE 1".
   const std::string d = sw->desc.description ? sw->desc.description : "";
   const size_t q0 = d.find('"'), q1 = d.rfind('"');
   const std::string sw_name = (q0 != std::string::npos && q1 > q0) ? d.substr(q0 + 1, q1 - q0 - 1) : std::string(sw->desc.name);
   const std::string label = port_name + ": " + sw_name + " switch at start";

   SettingRow(*sw, label.c_str());
  }
 }

 for(const char* sfx : { ".input.port1.multitap", ".input.port2.multitap", ".input.multitap", ".mouse_sensitivity" })
 {
  const MDFNCS* cs = FindSetting((sys + sfx).c_str());

  if(!cs || !begin())
   continue;

  SettingRow(*cs, strcmp(sfx, ".mouse_sensitivity") ? nullptr : "Mouse sensitivity");
 }

 if(table)
 {
  ImGui::EndTable();
  Note("A port's device and the switch positions change at once during play.  A multitap is used the next time a game starts, and the ports it adds are listed once it is on.");
 }
}

static std::vector<std::string> ShownSystems(void);
static bool SystemShown(const std::vector<std::string>& shown, const std::string& sys);

static void PageControllers(void)
{
 const unsigned n = JoystickManager::GetCount();
 const std::vector<std::string> shown = ShownSystems();

 for(const MDFNGI* gi : MDFNSystems)
 {
  if(CurGame ? strcmp(gi->shortname, CurGame->shortname) != 0 : (!SystemShown(shown, gi->shortname) || !strcmp(gi->shortname, "demo") || !strcmp(gi->shortname, "cdplay")))
   continue;

  ConsolePorts(gi);
 }

 Heading("Pads found");
 Note("The joysticks and gamepads Mednafen found when it started, numbered as the button mappings show them.  Mappings name a pad by its ID, so a pad keeps its mappings on another port.  To set a mapping, click it on the system's page under All settings and press the button.");
 ImGui::Spacing();

 if(!n)
 {
  ImGui::TextDisabled("No joysticks or gamepads found.  Connect one and restart Mednafen.");
  return;
 }

 if(ImGui::BeginTable("pads", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX))
 {
  ImGui::TableSetupColumn("Pad", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Pad 00").x);
  ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.5f);
  ImGui::TableSetupColumn("ID in mappings", ImGuiTableColumnFlags_WidthStretch, 0.5f);
  ImGui::TableHeadersRow();

  for(unsigned i = 0; i < n; i++)
  {
   std::array<uint8, 16> uid = { };
   char hex[2 + 32 + 1] = "0x";

   JoystickManager::GetUniqueIDByIndex(i, &uid);
   for(unsigned b = 0; b < 16; b++)
    snprintf(hex + 2 + b * 2, 3, "%02x", uid[b]);

   ImGui::TableNextRow();
   ImGui::TableSetColumnIndex(0);
   ImGui::Text("Pad %u", i + 1);
   ImGui::TableSetColumnIndex(1);
   ImGui::TextWrapped("%s", JoystickManager::GetName(i).c_str());
   ImGui::TableSetColumnIndex(2);
   ImGui::TextWrapped("%s", hex);
  }
  ImGui::EndTable();
 }
}

//
// Log: Mednafen's messages since it started.
//
static bool LogFollow = true;

static void PageLog(void)
{
 std::string text;

 MThreading::Mutex_Lock(LogLock);
 text = LogText;
 MThreading::Mutex_Unlock(LogLock);

 if(ImGui::Button("Copy all"))
  ImGui::SetClipboardText(text.c_str());
 ImGui::SameLine();
 if(ImGui::Button("Clear"))
 {
  MThreading::Mutex_Lock(LogLock);
  LogText.clear();
  MThreading::Mutex_Unlock(LogLock);
  text.clear();
 }
 ImGui::SameLine();
 ImGui::Checkbox("Follow new lines", &LogFollow);

 ImGui::BeginChild("log", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
 ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
 if(LogFollow)
  ImGui::SetScrollHereY(1.0f);
 ImGui::EndChild();
}

//
// Systems listed under "All settings" (menu.systems: short names separated by
// spaces; empty lists every system).  Hiding a system only shortens the list;
// its games still load, and the system of the game running is always listed.
//
static std::vector<std::string> ShownSystems(void)
{
 std::vector<std::string> ret;
 const MDFNCS* cs = FindSetting("menu.systems");
 const std::string v = cs ? CurValue(*cs) : std::string();
 size_t i = 0;

 while(i < v.size())
 {
  while(i < v.size() && (v[i] == ' ' || v[i] == ','))
   i++;
  size_t j = i;
  while(j < v.size() && v[j] != ' ' && v[j] != ',')
   j++;
  if(j > i)
   ret.push_back(v.substr(i, j - i));
  i = j;
 }

 return ret;
}

static bool SystemShown(const std::vector<std::string>& shown, const std::string& sys)
{
 return shown.empty() || std::find(shown.begin(), shown.end(), sys) != shown.end();
}

static void PageSystems(void)
{
 const std::vector<std::string> shown = ShownSystems();
 std::vector<std::string> next;
 bool changed = false;

 ImGui::TextWrapped("Tick the systems to list under All settings.  A system left unticked is only hidden from the list: its games still load, and the system of the game running is always listed.  With every system ticked, or none, the list shows them all.");
 ImGui::Spacing();

 for(const MDFNGI* gi : MDFNSystems)
 {
  bool on = !shown.empty() && SystemShown(shown, gi->shortname);

  if(ImGui::Checkbox(SystemName(gi).c_str(), &on))
   changed = true;

  if(on)
   next.push_back(gi->shortname);
 }

 ImGui::Spacing();
 if(ImGui::Button("List every system"))
 {
  next.clear();
  changed = true;
 }

 if(changed)
 {
  std::string v;

  if(next.size() < MDFNSystems.size())
   for(const std::string& s : next)
    v += (v.empty() ? "" : " ") + s;

  QueueByName("menu.systems", v);
 }
}

static int CurPage = PAGE_PICTURE;

// Menu size: menu.scale, or with menu.scale 0 the display's scaling (Windows:
// Settings > Display > Scale, which SDL reports as the monitor's DPI over 96;
// Mednafen is DPI-aware there).  Capped so the menu still fits the window.
static bool MT_Tips = true;
static float MT_ListFont = 1.0f;	// menu.list_font_scale: game list text size

static void MT_UpdateScale(SDL_Window* window, int screen_w, int screen_h)
{
 float scale = 0;
 int theme = 0;
 bool tips = true;

 if(MenuLock)
 {
  MThreading::Mutex_Lock(MenuLock);
  scale = MDFN_GetSettingF("menu.scale");
  theme = MDFN_GetSettingI("menu.theme");
  tips = MDFN_GetSettingB("menu.tooltips");
  MT_ListFont = MDFN_GetSettingF("menu.list_font_scale");
  MThreading::Mutex_Unlock(MenuLock);
 }

 if(scale <= 0)
 {
  float ddpi = 0, hdpi = 0, vdpi = 0;

  scale = 1.0f;
  if(!SDL_GetDisplayDPI(std::max<int>(0, SDL_GetWindowDisplayIndex(window)), &ddpi, &hdpi, &vdpi) && hdpi > 0)
   scale = hdpi / 96.0f;
 }

 // The menu's layout needs about 960x600 at 100%.
 scale = std::min<float>(scale, std::min<float>(screen_w / 960.0f, screen_h / 600.0f));
 scale = std::max<float>(0.75f, std::min<float>(4.0f, scale));
 scale = floorf(scale * 8 + 0.5f) / 8;

 if(scale != MT_Scale || theme != MT_Theme || tips != MT_Tips)
 {
  ImGuiStyle& style = ImGui::GetStyle();

  if(theme != MT_Theme)
   MT_BaseStyle = MT_MakeStyle(theme);

  style = MT_BaseStyle;
  style.ScaleAllSizes(scale);
  style.FontSizeBase = 16.0f;
  style.FontScaleMain = scale;

  // menu.tooltips off: the pop-up explanations never appear.
  if(!tips)
   style.HoverDelayShort = style.HoverDelayNormal = 1.0e9f;

  MT_Scale = scale;
  MT_Theme = theme;
  MT_Tips = tips;
 }
}

// Page list on the left, the page on the right, the last result below.  "sys"
// is the system the Picture, Colour and Accuracy pages are for.
static void SettingsPanel(const std::string& sys)
{
 const bool is_pcfx = (sys == "pcfx");
 std::string sys_name;

 if(AllPages.empty())
  BuildAllPages();

 if(!is_pcfx && (CurPage == PAGE_COLOUR || CurPage == PAGE_ACCURACY || CurPage == PAGE_DIAGNOSTICS))
  CurPage = PAGE_PICTURE;

 for(const MDFNGI* gi : MDFNSystems)
  if(sys == gi->shortname)
   sys_name = SystemName(gi);

 // Page list, wide enough for the longest system name it shows (up to 40% of the window)
 const std::vector<std::string> shown = ShownSystems();
 float list_w = ImGui::GetFontSize() * 13;

 for(const Page& p : AllPages)
  if(p.sys.empty() || p.sys == sys || SystemShown(shown, p.sys))
   list_w = std::max<float>(list_w, ImGui::CalcTextSize(p.title.c_str()).x + ImGui::GetStyle().WindowPadding.x * 2 + ImGui::GetStyle().ScrollbarSize);

 list_w = std::min<float>(list_w, ImGui::GetContentRegionAvail().x * 0.4f);
 const float foot_h = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;

 ImGui::BeginChild("pages", ImVec2(list_w, -foot_h), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
 ImGui::TextDisabled("%s", sys_name.c_str());
 if(ImGui::Selectable("Picture", CurPage == PAGE_PICTURE))
  CurPage = PAGE_PICTURE;
 if(is_pcfx)
 {
  if(ImGui::Selectable("Colour", CurPage == PAGE_COLOUR))
   CurPage = PAGE_COLOUR;
  if(ImGui::Selectable("Accuracy", CurPage == PAGE_ACCURACY))
   CurPage = PAGE_ACCURACY;
  if(ImGui::Selectable("Diagnostics", CurPage == PAGE_DIAGNOSTICS))
   CurPage = PAGE_DIAGNOSTICS;
 }
 ImGui::Spacing();
 ImGui::TextDisabled("Tools");
 if(ImGui::Selectable("Controllers", CurPage == PAGE_CONTROLLERS))
  CurPage = PAGE_CONTROLLERS;
 if(ImGui::Selectable("Log", CurPage == PAGE_LOG))
  CurPage = PAGE_LOG;
 if(ImGui::Selectable("Menu preferences", CurPage == PAGE_PREFS))
  CurPage = PAGE_PREFS;
 ImGui::Spacing();
 ImGui::TextDisabled("All settings");
 if(ImGui::Selectable("Choose systems", CurPage == PAGE_SYSTEMS))
  CurPage = PAGE_SYSTEMS;

 for(size_t i = 0; i < AllPages.size(); i++)
 {
  if(AllPages[i].sections.empty())
   continue;

  if(!AllPages[i].sys.empty() && AllPages[i].sys != sys && !SystemShown(shown, AllPages[i].sys))
  {
   if(CurPage == (int)(PAGE_ALL_FIRST + i))
    CurPage = PAGE_SYSTEMS;
   continue;
  }

  ImGui::PushID((int)i);
  if(ImGui::Selectable(AllPages[i].title.c_str(), CurPage == (int)(PAGE_ALL_FIRST + i)))
   CurPage = PAGE_ALL_FIRST + i;
  ImGui::PopID();
 }
 ImGui::EndChild();

 ImGui::SameLine();

 // Page
 ImGui::BeginChild("page", ImVec2(0, -foot_h), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);

 MThreading::Mutex_Lock(MenuLock);

 if(CurPage == PAGE_PICTURE)
  PagePicture(sys);
 else if(CurPage == PAGE_COLOUR)
  PageColour();
 else if(CurPage == PAGE_ACCURACY)
  PageAccuracy();
 else if(CurPage == PAGE_DIAGNOSTICS)
  PageDiagnostics();
 else if(CurPage == PAGE_SYSTEMS)
  PageSystems();
 else if(CurPage == PAGE_CONTROLLERS)
  PageControllers();
 else if(CurPage == PAGE_LOG)
  PageLog();
 else if(CurPage == PAGE_PREFS)
  PagePrefs();
 else if(CurPage >= PAGE_ALL_FIRST && (size_t)(CurPage - PAGE_ALL_FIRST) < AllPages.size())
 {
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
  ImGui::InputTextWithHint("##allfilter", "Find a setting by name or description", AllFilter, sizeof(AllFilter));
  ImGui::Spacing();
  PageAll(AllPages[CurPage - PAGE_ALL_FIRST]);
 }

 const std::string result = Queue.empty() && Pending.empty() ? LastResult : std::string("Saving...");

 MThreading::Mutex_Unlock(MenuLock);
 ImGui::EndChild();

 // Status line
 ImGui::AlignTextToFramePadding();
 ImGui::TextDisabled("%s", result.c_str());
}

//
// Launcher: a folder browser and the recent games, shown when Mednafen starts
// without a game.  pdg_launcher.txt in the Mednafen folder keeps the last folder
// ("folder <path>"), the recent games ("recent <path>", newest first), and,
// tab-separated, the game folders ("gamefolder", path, recursive, hide
// extensions, filters, snapshot folders A and B), the game folder shown, the
// tab shown, the screenshots switch and the additional options.
//
std::string GetBaseDirectory(void);	// main.cpp

struct BrowseEntry
{
 std::string name;
 bool is_dir;
};

static std::vector<std::string> Recent;
static std::string BrowseDir;
static std::vector<BrowseEntry> BrowseList;
static std::string BrowseError;
static bool BrowseDirty = true;
static bool BrowseAllFiles = false;
static char BrowsePathBuf[1024];
static int LauncherTab = 0;	// 0 games, 1 settings

// Game folders (Mednaffe's Manage Folders): folders listed as games, each with
// its own scan options and up to two snapshot folders.
struct GameFolder
{
 std::string path;
 bool recursive;
 bool hide_ext;
 std::string filters;	// "*.cue *.zip"; empty: every file a system takes
 std::string snap_a, snap_b;
};

struct GameItem
{
 std::string path;
 std::string name;	// as listed
};

static std::vector<GameFolder> Folders;
static int FolderSel = 0;
static std::vector<GameItem> FolderGames;
static bool FolderDirty = true;
static bool FolderCapped = false;
static std::string FolderError;
static std::string GameSelPath;
static char GameSearch[256];
static bool ShowShots = true;
static int GamesTab = 0;	// 0 browse, 1 game folders
static char AddFolderBuf[1024];

// Additional options: settings for each game started while ticked, as on the
// command line ("-pcfx.slend 239"); per-game overrides, never saved.
static bool UseOptions = false;
static char OptionsBuf[1024];
static std::string OptionsError;
static bool LauncherLoaded = false;
static bool LauncherFocusFirst = false;	// keyboard focus on the newest recent game
// Game list pad controls (menu.nav.*), carried out by the list itself when it is drawn:
// a move of the selection (rows; a page is PadPage) and starting the game selected.
static const int PadPage = 1000000;
static int PadMove = 0;
static bool PadStart = false;
// After a game fails to start, the keyboard and pad go back to the game list's row for that game.
// ImGui drops the focus when a drawing passes without the list, which can come a few drawings
// after the failure, so for a while (counted in drawings) the row is focused again whenever no
// item has the focus.
static int LauncherRefocus = 0;

// The new row for a pad move, from the row selected (-1 for none) and the rows shown.
static int PadMoveRow(int cur, int count, int page_rows)
{
 int step = PadMove;

 if(step >= PadPage)
  step = page_rows;
 else if(step <= -PadPage)
  step = -page_rows;

 if(cur < 0)	// nothing selected yet: as if just above the first row, or just below the last
  cur = (step < 0) ? count : -1;

 return std::max<int>(0, std::min<int>(count - 1, cur + step));
}

// Rows that fit in the list being drawn, for a page move.
static int PadPageRows(void)
{
 return std::max<int>(1, (int)(ImGui::GetContentRegionAvail().y / ImGui::GetTextLineHeightWithSpacing()) - 1);
}
static const size_t RecentMax = 20;

static std::string LauncherFile(void)
{
 return GetBaseDirectory() + PSS + "pdg_launcher.txt";
}

static void LauncherLoad(void)
{
 LauncherLoaded = true;
 Recent.clear();

 try
 {
  FileStream fs(LauncherFile(), FileStream::MODE_READ);
  std::string line;

  while(fs.get_line(line) >= 0)
  {
   if(!line.empty() && line.back() == '\r')
    line.pop_back();

   std::vector<std::string> f;

   for(size_t i = 0, j; ; i = j + 1)
   {
    j = line.find('\t', i);
    f.push_back(line.substr(i, (j == std::string::npos) ? std::string::npos : j - i));
    if(j == std::string::npos)
     break;
   }

   if(line.compare(0, 7, "folder ") == 0)
    BrowseDir = line.substr(7);
   else if(line.compare(0, 7, "recent ") == 0 && Recent.size() < RecentMax)
    Recent.push_back(line.substr(7));
   else if(f[0] == "gamefolder" && f.size() >= 7)
   {
    GameFolder g;

    g.path = f[1];
    g.recursive = (f[2] == "1");
    g.hide_ext = (f[3] == "1");
    g.filters = f[4];
    g.snap_a = f[5];
    g.snap_b = f[6];
    Folders.push_back(g);
   }
   else if(f[0] == "gamefolder_selected" && f.size() >= 2)
    FolderSel = atoi(f[1].c_str());
   else if(f[0] == "games_tab" && f.size() >= 2)
    GamesTab = atoi(f[1].c_str()) ? 1 : 0;
   else if(f[0] == "screenshots" && f.size() >= 2)
    ShowShots = (f[1] == "1");
   else if(f[0] == "options" && f.size() >= 3)
   {
    UseOptions = (f[1] == "1");
    snprintf(OptionsBuf, sizeof(OptionsBuf), "%s", f[2].c_str());
   }
  }
 }
 catch(std::exception& e)
 {
  // No file yet: start in the Mednafen folder with no recent games.
 }

 if(BrowseDir.empty())
  BrowseDir = GetBaseDirectory();

 snprintf(BrowsePathBuf, sizeof(BrowsePathBuf), "%s", BrowseDir.c_str());
}

static void LauncherSave(void)
{
 try
 {
  FileStream fs(LauncherFile(), FileStream::MODE_WRITE);

  fs.put_line("folder " + BrowseDir);
  for(const std::string& r : Recent)
   fs.put_line("recent " + r);
  for(const GameFolder& g : Folders)
   fs.put_line("gamefolder\t" + g.path + "\t" + (g.recursive ? "1" : "0") + "\t" + (g.hide_ext ? "1" : "0") + "\t" + g.filters + "\t" + g.snap_a + "\t" + g.snap_b);
  fs.put_line("gamefolder_selected\t" + std::to_string(FolderSel));
  fs.put_line("games_tab\t" + std::to_string(GamesTab));
  fs.put_line(std::string("screenshots\t") + (ShowShots ? "1" : "0"));
  fs.put_line(std::string("options\t") + (UseOptions ? "1" : "0") + "\t" + OptionsBuf);

  fs.close();
 }
 catch(std::exception& e)
 {
  MDFN_Notify(MDFN_NOTICE_WARNING, _("Could not save the recent games list: %s"), e.what());
 }
}

void Menu_MT_LaunchSucceeded(const std::string& path)
{
 if(!LauncherLoaded)
  LauncherLoad();

 Recent.erase(std::remove(Recent.begin(), Recent.end(), path), Recent.end());
 Recent.insert(Recent.begin(), path);

 if(Recent.size() > RecentMax)
  Recent.resize(RecentMax);

 LauncherSave();
 MT_LaunchError.clear();
}

void Menu_MT_LaunchFailed(const std::string& path)
{
 MThreading::Mutex_Lock(MenuLock);
 MT_LaunchError = "Could not start \"" + path + "\".";
 if(!LastNotice.empty())
  MT_LaunchError += "\n" + LastNotice;
 LauncherRefocus = 120;
 MThreading::Mutex_Unlock(MenuLock);
}

bool Menu_MT_TakeLaunchRequest(std::string* path)
{
 if(!MT_LaunchPending)
  return false;

 MT_LaunchPending = false;
 *path = MT_LaunchPath;

 MThreading::Mutex_Lock(MenuLock);
 LastNotice.clear();
 MThreading::Mutex_Unlock(MenuLock);
 return true;
}

void Menu_MT_SetLauncher(bool active)
{
 MT_Launcher = active;
 LauncherFocusFirst = active;
 MenuOpen.store(active, std::memory_order_release);

 if(active && !LauncherLoaded)
  LauncherLoad();
}

bool Menu_MT_LauncherActive(void)
{
 return MT_Launcher;
}

// Additional options as name/value pairs: "-pcfx.slend 239 -video.fs 1".
// Quotes keep spaces in a value.  False, with OptionsError set, on a fault.
static bool ParseOptions(const char* text, std::vector<std::pair<std::string, std::string>>* out)
{
 std::vector<std::string> tok;
 std::string cur;
 bool in_q = false, have = false;

 for(const char* p = text; ; p++)
 {
  const char c = *p;

  if(c == '"')
  {
   in_q = !in_q;
   have = true;
  }
  else if(!c || (!in_q && (c == ' ' || c == '\t')))
  {
   if(have)
    tok.push_back(cur);
   cur.clear();
   have = false;
   if(!c)
    break;
  }
  else
  {
   cur += c;
   have = true;
  }
 }

 out->clear();
 for(size_t i = 0; i < tok.size(); i += 2)
 {
  if(tok[i].size() < 2 || tok[i][0] != '-')
  {
   OptionsError = "Additional options: \"" + tok[i] + "\" should be a setting name starting with -, as -pcfx.slend.";
   return false;
  }

  if(i + 1 >= tok.size())
  {
   OptionsError = "Additional options: " + tok[i] + " has no value.";
   return false;
  }

  const std::string name = tok[i].substr(1);

  if(!FindSetting(name.c_str()))
  {
   OptionsError = "Additional options: there is no setting named " + name + ".";
   return false;
  }

  out->push_back({ name, tok[i + 1] });
 }

 OptionsError.clear();
 return true;
}

static void Launch(const std::string& path)
{
 std::vector<std::pair<std::string, std::string>> opts;

 if(UseOptions && !ParseOptions(OptionsBuf, &opts))
  return;	// the fault shows under the list

 MDFNI_SetLaunchOverrides(opts);
 MT_LaunchPath = path;
 MT_LaunchPending = true;
}

static std::string JoinPath(const std::string& dir, const std::string& name)
{
 if(dir.empty())
  return name;

 if(NVFS.is_path_separator(dir.back()))
  return dir + name;

 return dir + PSS + name;
}

// Folder above "dir", or "" for the list of drives (Windows) or "/" itself.
static std::string ParentDir(const std::string& dir)
{
 std::string d = dir;

 while(d.size() > 1 && NVFS.is_path_separator(d.back()))
  d.pop_back();

#ifdef WIN32
 if(d.size() == 2 && d[1] == ':')
  return "";
#endif

 const size_t pos = d.find_last_of("/\\");

 if(pos == std::string::npos)
  return "";

 if(pos == 0)
  return d.substr(0, 1);

#ifdef WIN32
 if(pos == 2 && d[1] == ':')
  return d.substr(0, 3);
#endif

 return d.substr(0, pos);
}

// File name extensions any loaded system (or the CD code) accepts.
static bool KnownExtension(const std::string& name)
{
 static std::vector<std::string> exts;
 const size_t dot = name.find_last_of('.');

 if(dot == std::string::npos)
  return false;

 if(exts.empty())
 {
  for(const char* e : { ".cue", ".ccd", ".toc", ".m3u", ".zip", ".gz", ".zst" })
   exts.push_back(e);

  for(const MDFNGI* gi : MDFNSystems)
   for(const FileExtensionSpecStruct* fe = gi->FileExtensions; fe && fe->extension; fe++)
    exts.push_back(fe->extension);
 }

 const std::string ext = name.substr(dot);

 for(const std::string& e : exts)
  if(EqualNoCase(e.c_str(), ext.c_str()))
   return true;

 return false;
}

static void RefreshBrowse(void)
{
 BrowseDirty = false;
 BrowseList.clear();
 BrowseError.clear();

#ifdef WIN32
 if(BrowseDir.empty())
 {
  const DWORD drives = GetLogicalDrives();

  for(unsigned i = 0; i < 26; i++)
   if(drives & (1U << i))
    BrowseList.push_back({ std::string(1, 'A' + i) + ":\\", true });

  return;
 }
#else
 if(BrowseDir.empty())
  BrowseDir = "/";
#endif

 try
 {
  NVFS.readdirentries(BrowseDir, [&](const std::string& name)
  {
   if(name == "." || name == "..")
    return true;

   VirtualFS::FileInfo fi;

   try
   {
    if(!NVFS.finfo(JoinPath(BrowseDir, name), &fi, false))
     return true;
   }
   catch(std::exception& e)
   {
    return true;
   }

   if(fi.is_directory)
    BrowseList.push_back({ name, true });
   else if(fi.is_regular && (BrowseAllFiles || KnownExtension(name)))
    BrowseList.push_back({ name, false });

   return true;
  });
 }
 catch(std::exception& e)
 {
  BrowseError = e.what();
 }

 std::sort(BrowseList.begin(), BrowseList.end(), [](const BrowseEntry& a, const BrowseEntry& b)
 {
  if(a.is_dir != b.is_dir)
   return a.is_dir;

  return strcasecmp_ascii(a.name, b.name) < 0;
 });
}

static void GoToDir(const std::string& dir)
{
 BrowseDir = dir;
 snprintf(BrowsePathBuf, sizeof(BrowsePathBuf), "%s", BrowseDir.c_str());
 BrowseDirty = true;
 LauncherSave();
}

// "*" and "?" wildcards, letter case ignored.
static bool WildMatch(const char* pat, const char* s)
{
 if(!*pat)
  return !*s;

 if(*pat == '*')
 {
  for(const char* t = s; ; t++)
  {
   if(WildMatch(pat + 1, t))
    return true;
   if(!*t)
    return false;
  }
 }

 if(!*s)
  return false;

 if(*pat != '?' && tolower((unsigned char)*pat) != tolower((unsigned char)*s))
  return false;

 return WildMatch(pat + 1, s + 1);
}

static bool FolderFilterMatch(const GameFolder& g, const std::string& name)
{
 if(g.filters.find_first_not_of(" \t") == std::string::npos)
  return KnownExtension(name);

 size_t i = 0;

 while(i < g.filters.size())
 {
  while(i < g.filters.size() && (g.filters[i] == ' ' || g.filters[i] == '\t'))
   i++;
  size_t j = i;
  while(j < g.filters.size() && g.filters[j] != ' ' && g.filters[j] != '\t')
   j++;
  if(j > i && WildMatch(g.filters.substr(i, j - i).c_str(), name.c_str()))
   return true;
  i = j;
 }

 return false;
}

static const size_t FolderMaxGames = 20000;

static void ScanFolder(const GameFolder& g, const std::string& dir, const std::string& rel, unsigned depth)
{
 NVFS.readdirentries(dir, [&](const std::string& name)
 {
  if(name == "." || name == ".." || FolderGames.size() >= FolderMaxGames)
  {
   FolderCapped |= (FolderGames.size() >= FolderMaxGames);
   return FolderGames.size() < FolderMaxGames;
  }

  VirtualFS::FileInfo fi;
  const std::string full = JoinPath(dir, name);

  try
  {
   if(!NVFS.finfo(full, &fi, false))
    return true;
  }
  catch(std::exception& e)
  {
   return true;
  }

  if(fi.is_directory)
  {
   if(g.recursive && depth < 8)
   {
    try
    {
     ScanFolder(g, full, rel + name + PSS, depth + 1);
    }
    catch(std::exception& e)
    {
     // An unreadable subfolder is skipped.
    }
   }
  }
  else if(fi.is_regular && FolderFilterMatch(g, name))
  {
   std::string shown = name;

   if(g.hide_ext)
   {
    const size_t dot = shown.find_last_of('.');

    if(dot != std::string::npos && dot > 0)
     shown.resize(dot);
   }

   FolderGames.push_back({ full, shown });	// the file name alone, as Mednaffe lists it; the tooltip has the path
  }

  return true;
 });
}

static void RefreshFolder(void)
{
 FolderDirty = false;
 FolderGames.clear();
 FolderError.clear();
 FolderCapped = false;

 if(FolderSel < 0 || (size_t)FolderSel >= Folders.size())
  return;

 try
 {
  ScanFolder(Folders[FolderSel], Folders[FolderSel].path, "", 0);
 }
 catch(std::exception& e)
 {
  FolderError = e.what();
 }

 std::sort(FolderGames.begin(), FolderGames.end(), [](const GameItem& a, const GameItem& b) { return strcasecmp_ascii(a.name, b.name) < 0; });
}

//
// Snapshots of the selected game: <game file name without extension>.png
// (or .jpg) in the folder's snapshot folders A and B.
//
struct ShotTex
{
 unsigned tex;
 int w, h;
};

static std::map<std::string, ShotTex> ShotCache;	// by image path; a tex of 0 means no image there

static void ShotsForget(bool gl_alive)
{
 if(gl_alive)
  for(auto const& c : ShotCache)
   MenuGL_DeleteTexture(c.second.tex);

 ShotCache.clear();
}

static const ShotTex* ShotFor(const std::string& snap_dir, const std::string& game_path)
{
 if(snap_dir.empty())
  return nullptr;

 const size_t sl = game_path.find_last_of("/\\");
 std::string base = (sl == std::string::npos) ? game_path : game_path.substr(sl + 1);
 const size_t dot = base.find_last_of('.');

 if(dot != std::string::npos && dot > 0)
  base.resize(dot);

 for(const char* ext : { ".png", ".jpg", ".jpeg" })
 {
  const std::string p = JoinPath(snap_dir, base + ext);
  auto it = ShotCache.find(p);

  if(it == ShotCache.end())
  {
   ShotTex st = { 0, 0, 0 };

   try
   {
    FileStream fs(p, FileStream::MODE_READ);
    std::vector<uint8> data(std::min<uint64>(fs.size(), 64 << 20));
    int n = 0;

    fs.read(data.data(), data.size());
    if(uint8* rgba = stbi_load_from_memory(data.data(), (int)data.size(), &st.w, &st.h, &n, 4))
    {
     st.tex = MenuGL_CreateTexture(st.w, st.h, rgba);
     stbi_image_free(rgba);
    }
   }
   catch(std::exception& e)
   {
    // No image under that name.
   }

   it = ShotCache.insert({ p, st }).first;
  }

  if(it->second.tex)
   return &it->second;
 }

 return nullptr;
}

static void ShotImage(const ShotTex* st, float w, float h)
{
 if(!st || st->w <= 0 || st->h <= 0)
 {
  ImGui::Dummy(ImVec2(w, h));
  return;
 }

 const float scale = std::min(w / st->w, h / st->h);
 const ImVec2 sz(st->w * scale, st->h * scale);

 ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - sz.x) * 0.5f);
 ImGui::Image((ImTextureID)(uintptr_t)st->tex, sz);
}

static void ManageFoldersPopup(void)
{
 ImGui::SetNextWindowSize(ImVec2(ImGui::GetMainViewport()->WorkSize.x * 0.85f, ImGui::GetMainViewport()->WorkSize.y * 0.75f), ImGuiCond_Appearing);
 if(!ImGui::BeginPopupModal("Game folders", nullptr, ImGuiWindowFlags_NoSavedSettings))
  return;

 bool changed = false;
 int move = -1, move_dir = 0, remove = -1;

 Note("Each folder is listed as games on the Game folders tab.  Recursive: also the folders inside it.  Filters: file names to list, separated by spaces (as *.cue *.zip); empty lists every file a system takes.  Snapshot folders: where the game list looks for <game file name>.png or .jpg to show beside the list.");
 ImGui::Spacing();

 if(ImGui::BeginTable("folders", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_ScrollY, ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 2.5f)))
 {
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("Folder", ImGuiTableColumnFlags_WidthStretch, 0.32f);
  ImGui::TableSetupColumn("Recursive", ImGuiTableColumnFlags_WidthFixed);
  ImGui::TableSetupColumn("Hide ext.", ImGuiTableColumnFlags_WidthFixed);
  ImGui::TableSetupColumn("Filters", ImGuiTableColumnFlags_WidthStretch, 0.14f);
  ImGui::TableSetupColumn("Snapshots A", ImGuiTableColumnFlags_WidthStretch, 0.2f);
  ImGui::TableSetupColumn("Snapshots B", ImGuiTableColumnFlags_WidthStretch, 0.2f);
  ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight() * 3 + ImGui::GetStyle().ItemSpacing.x * 2);
  ImGui::TableHeadersRow();

  for(size_t i = 0; i < Folders.size(); i++)
  {
   GameFolder& g = Folders[i];
   auto Field = [&](const char* id, std::string& v)
   {
    char buf[1024];

    snprintf(buf, sizeof(buf), "%s", v.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText(id, buf, sizeof(buf));
    if(ImGui::IsItemDeactivatedAfterEdit())
    {
     v = buf;
     changed = true;
    }
   };

   ImGui::PushID((int)i);
   ImGui::TableNextRow();
   ImGui::TableSetColumnIndex(0);
   Field("##path", g.path);
   ImGui::TableSetColumnIndex(1);
   changed |= ImGui::Checkbox("##rec", &g.recursive);
   ImGui::TableSetColumnIndex(2);
   changed |= ImGui::Checkbox("##hide", &g.hide_ext);
   ImGui::TableSetColumnIndex(3);
   Field("##filters", g.filters);
   ImGui::TableSetColumnIndex(4);
   Field("##snapa", g.snap_a);
   ImGui::TableSetColumnIndex(5);
   Field("##snapb", g.snap_b);
   ImGui::TableSetColumnIndex(6);
   ImGui::BeginDisabled(i == 0);
   if(ImGui::ArrowButton("##up", ImGuiDir_Up))
    move = (int)i, move_dir = -1;
   ImGui::EndDisabled();
   ImGui::SameLine();
   ImGui::BeginDisabled(i + 1 == Folders.size());
   if(ImGui::ArrowButton("##down", ImGuiDir_Down))
    move = (int)i, move_dir = 1;
   ImGui::EndDisabled();
   ImGui::SameLine();
   if(ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0)))
    remove = (int)i;
   ImGui::SetItemTooltip("Remove this folder from the list (the folder itself is not touched).");
   ImGui::PopID();
  }
  ImGui::EndTable();
 }

 if(move >= 0)
 {
  std::swap(Folders[move], Folders[move + move_dir]);
  if(FolderSel == move)
   FolderSel += move_dir;
  else if(FolderSel == move + move_dir)
   FolderSel -= move_dir;
  changed = true;
 }

 if(remove >= 0)
 {
  Folders.erase(Folders.begin() + remove);
  if(remove < FolderSel)
   FolderSel--;
  if(FolderSel >= (int)Folders.size())
   FolderSel = std::max(0, (int)Folders.size() - 1);
  changed = true;
 }

 auto AddFolder = [&](const std::string& p)
 {
  if(p.empty())
   return;

  GameFolder g;

  g.path = p;
  g.recursive = false;
  g.hide_ext = false;
  Folders.push_back(g);
  FolderSel = (int)Folders.size() - 1;
  changed = true;
 };

 if(ImGui::Button("Add the folder open in Browse"))
  AddFolder(BrowseDir);
 ImGui::SetItemTooltip("%s", BrowseDir.c_str());
 ImGui::SameLine();
 ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("Add").x - ImGui::CalcTextSize("Close").x - ImGui::GetStyle().FramePadding.x * 4 - ImGui::GetStyle().ItemSpacing.x * 2);
 ImGui::InputTextWithHint("##addpath", "or type a folder", AddFolderBuf, sizeof(AddFolderBuf));
 ImGui::SameLine();
 if(ImGui::Button("Add"))
 {
  AddFolder(AddFolderBuf);
  AddFolderBuf[0] = 0;
 }
 ImGui::SameLine();
 if(ImGui::Button("Close"))
  ImGui::CloseCurrentPopup();

 if(changed)
 {
  FolderDirty = true;
  ShotsForget(true);
  LauncherSave();
 }

 ImGui::EndPopup();
}

static void LauncherFolderGames(void)
{
 if(FolderDirty)
  RefreshFolder();

 // Folder choice
 {
  const float manage_w = ImGui::CalcTextSize("Manage folders").x + ImGui::GetStyle().FramePadding.x * 2;
  const float rescan_w = ImGui::CalcTextSize("Rescan").x + ImGui::GetStyle().FramePadding.x * 2;
  const std::string cur = (FolderSel >= 0 && (size_t)FolderSel < Folders.size()) ? Folders[FolderSel].path : std::string("(no folders yet)");

  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - manage_w - rescan_w - ImGui::GetStyle().ItemSpacing.x * 2);
  if(ImGui::BeginCombo("##folder", cur.c_str()))
  {
   for(size_t i = 0; i < Folders.size(); i++)
   {
    ImGui::PushID((int)i);
    if(ImGui::Selectable(Folders[i].path.c_str(), (int)i == FolderSel))
    {
     FolderSel = (int)i;
     FolderDirty = true;
     LauncherSave();
    }
    ImGui::PopID();
   }
   ImGui::EndCombo();
  }
  ImGui::SameLine();
  if(ImGui::Button("Rescan"))
  {
   FolderDirty = true;
   ShotsForget(true);
  }
  ImGui::SetItemTooltip("Read the folder again, and the snapshots.");
  ImGui::SameLine();
  if(ImGui::Button("Manage folders"))
   ImGui::OpenPopup("Game folders");
  ManageFoldersPopup();
 }

 if(Folders.empty())
 {
  Note("No game folders yet.  Click Manage folders to add the folders that hold your games.");
  return;
 }

 // Search and screenshots switch
 {
  const float shots_w = ImGui::CalcTextSize("Show screenshots").x + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x;

  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - shots_w - ImGui::GetStyle().ItemSpacing.x);
  ImGui::InputTextWithHint("##search", "Search the list", GameSearch, sizeof(GameSearch));
  ImGui::SameLine();
  if(ImGui::Checkbox("Show screenshots", &ShowShots))
   LauncherSave();
 }

 if(!FolderError.empty())
  ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", FolderError.c_str());

 std::vector<const GameItem*> shown;
 std::string needle = GameSearch;

 std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return (char)tolower(c); });
 for(const GameItem& gi : FolderGames)
 {
  std::string n = gi.name;

  std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)tolower(c); });
  if(needle.empty() || n.find(needle) != std::string::npos)
   shown.push_back(&gi);
 }

 const float status_h = ImGui::GetFrameHeightWithSpacing();
 const GameFolder& g = Folders[FolderSel];
 const bool shots = ShowShots && (!g.snap_a.empty() || !g.snap_b.empty());
 const float list_w = shots ? ImGui::GetContentRegionAvail().x * 0.55f : 0.0f;

 if(ImGui::BeginChild("games", ImVec2(list_w, -status_h), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened))
 {
  ImGui::PushFont(nullptr, 16.0f * MT_ListFont);

  int pad_row = -1;	// the row a pad control moves to

  if(PadMove && !shown.empty())
  {
   int cur = -1;

   for(size_t i = 0; i < shown.size(); i++)
    if(shown[i]->path == GameSelPath)
     cur = (int)i;

   pad_row = PadMoveRow(cur, (int)shown.size(), PadPageRows());
   GameSelPath = shown[pad_row]->path;
  }
  PadMove = 0;

  if(PadStart && !GameSelPath.empty())
  {
   PadStart = false;
   Launch(GameSelPath);
  }
  PadStart = false;

  for(size_t i = 0; i < shown.size(); i++)
  {
   const GameItem& gi = *shown[i];

   ImGui::PushID((int)i);
   if((int)i == pad_row || (pad_row < 0 && LauncherRefocus > 0 && gi.path == GameSelPath && !ImGui::IsAnyItemFocused()))
   {
    ImGui::SetKeyboardFocusHere();
    ImGui::SetScrollHereY(0.5f);
   }
   if(ImGui::Selectable(gi.name.c_str(), gi.path == GameSelPath, ImGuiSelectableFlags_AllowDoubleClick))
   {
    GameSelPath = gi.path;

    if(ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) || ImGui::IsKeyPressed(ImGuiKey_Space) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown))
     Launch(gi.path);
   }
   if(ImGui::IsItemFocused())
    GameSelPath = gi.path;
   // The full path when the pointer rests on a game, not when the keyboard or a pad moves to it.
   if(ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_NoNavOverride))
    ImGui::SetTooltip("%s", gi.path.c_str());
   ImGui::PopID();
  }

  if(shown.empty())
   Note(FolderGames.empty() ? "No games in this folder.  Check the folder and its filters under Manage folders." : "No game in the list matches the search.");
  ImGui::PopFont();
 }
 ImGui::EndChild();

 if(shots)
 {
  ImGui::SameLine();
  if(ImGui::BeginChild("shots", ImVec2(0, -status_h), ImGuiChildFlags_Borders))
  {
   const float w = ImGui::GetContentRegionAvail().x;
   const float h = (ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ItemSpacing.y) * 0.5f;

   if(GameSelPath.empty())
    Note("Select a game to see its snapshots.");
   else
   {
    const ShotTex* a = ShotFor(g.snap_a, GameSelPath);
    const ShotTex* b = ShotFor(g.snap_b, GameSelPath);

    if(!a && !b)
     Note("No snapshot of this game in the snapshot folders.");
    else
    {
     ShotImage(a, w, h);
     ShotImage(b, w, h);
    }
   }
  }
  ImGui::EndChild();
 }

 // Count and selected game, clipped short of the Start game button
 const float start_w = ImGui::CalcTextSize("Start game").x + ImGui::GetStyle().FramePadding.x * 2;
 ImGui::AlignTextToFramePadding();
 {
  const size_t sl = GameSelPath.find_last_of("/\\");
  const std::string sel = GameSelPath.empty() ? std::string("none") : ((sl == std::string::npos) ? GameSelPath : GameSelPath.substr(sl + 1));
  const ImVec2 p = ImGui::GetCursorScreenPos();

  ImGui::PushClipRect(p, ImVec2(p.x + ImGui::GetContentRegionAvail().x - start_w - ImGui::GetStyle().ItemSpacing.x, p.y + ImGui::GetFrameHeight()), true);
  ImGui::TextDisabled("Games in list: %zu%s    Game selected: %s", shown.size(), FolderCapped ? " (the first 20,000)" : "", sel.c_str());
  ImGui::PopClipRect();
 }
 ImGui::SameLine(ImGui::GetContentRegionMax().x - start_w);
 ImGui::BeginDisabled(GameSelPath.empty());
 if(ImGui::Button("Start game"))
  Launch(GameSelPath);
 ImGui::EndDisabled();
}

static void LauncherGames(void)
{
 const float foot_h = ImGui::GetFrameHeightWithSpacing() * ((MT_LaunchError.empty() ? 2 : 4) + (OptionsError.empty() ? 0 : 1));
 const float recent_w = ImGui::GetContentRegionAvail().x * 0.4f;

 if(BrowseDirty)
  RefreshBrowse();

 // Recent games
 ImGui::BeginChild("recent", ImVec2(recent_w, -foot_h), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
 ImGui::SeparatorText("Recent games");
 ImGui::PushFont(nullptr, 16.0f * MT_ListFont);
 if(Recent.empty())
  Note("Games you start appear here.");

 for(size_t i = 0; i < Recent.size(); i++)
 {
  const std::string& r = Recent[i];
  const size_t sl = r.find_last_of("/\\");
  const std::string shown = (sl == std::string::npos) ? r : r.substr(sl + 1);

  ImGui::PushID((int)i);
  if(i == 0 && LauncherFocusFirst)
  {
   ImGui::SetKeyboardFocusHere();
   LauncherFocusFirst = false;
  }
  if(ImGui::Selectable(shown.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick))
  {
   if(ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) || ImGui::IsKeyPressed(ImGuiKey_Space) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown))
    Launch(r);
  }
  if(ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_NoNavOverride))
   ImGui::SetTooltip("%s\nDouble-click or Enter to start.", r.c_str());
  ImGui::PopID();
 }
 ImGui::PopFont();
 ImGui::EndChild();

 ImGui::SameLine();

 // Folder browser and game folders
 ImGui::BeginChild("browse", ImVec2(0, -foot_h), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
 // The tab last used is selected on the first two drawings (ImGui settles a
 // tab bar's selection a frame late); after that the tab clicked is kept.
 static unsigned tab_draws = 0;
 const bool settle = tab_draws < 2;

 if(ImGui::BeginTabBar("gamestabs"))
 {
  for(int t = 0; t < 2; t++)
  {
   if(ImGui::BeginTabItem(t ? "Game folders" : "Browse", nullptr, (settle && GamesTab == t) ? ImGuiTabItemFlags_SetSelected : 0))
   {
    if(!settle && GamesTab != t)
    {
     GamesTab = t;
     LauncherSave();
    }
    ImGui::EndTabItem();
   }
  }
  ImGui::EndTabBar();
 }
 tab_draws += (tab_draws < 2);

 if(GamesTab == 1)
  LauncherFolderGames();
 else
 {

 ImGui::BeginDisabled(BrowseDir.empty());
 if(ImGui::Button("Up"))
  GoToDir(ParentDir(BrowseDir));
 ImGui::EndDisabled();
 ImGui::SameLine();
 ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Show every file").x - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x * 2);
 if(ImGui::InputText("##path", BrowsePathBuf, sizeof(BrowsePathBuf), ImGuiInputTextFlags_EnterReturnsTrue))
  GoToDir(BrowsePathBuf);
 ImGui::SetItemTooltip("Type or paste a folder and press Enter.");
 ImGui::SameLine();
 if(ImGui::Checkbox("Show every file", &BrowseAllFiles))
  BrowseDirty = true;

 if(!BrowseError.empty())
  ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", BrowseError.c_str());

 if(ImGui::BeginChild("entries", ImVec2(0, 0), ImGuiChildFlags_NavFlattened))
 {
  std::string go_dir;
  static int browse_row = -1;	// the row last focused, for the pad controls
  static std::string browse_row_dir;
  int pad_row = -1;

  if(browse_row >= (int)BrowseList.size() || browse_row_dir != BrowseDir)
   browse_row = -1;
  browse_row_dir = BrowseDir;

  if(PadMove && !BrowseList.empty())
   pad_row = browse_row = PadMoveRow(browse_row, (int)BrowseList.size(), PadPageRows());
  PadMove = 0;

  if(PadStart && browse_row >= 0)
  {
   const BrowseEntry& e = BrowseList[browse_row];

   if(e.is_dir)
    go_dir = BrowseDir.empty() ? e.name : JoinPath(BrowseDir, e.name);
   else
    Launch(JoinPath(BrowseDir, e.name));
  }
  PadStart = false;

  ImGui::PushFont(nullptr, 16.0f * MT_ListFont);
  for(size_t i = 0; i < BrowseList.size(); i++)
  {
   const BrowseEntry& e = BrowseList[i];
   const std::string label = e.is_dir ? ("[" + e.name + "]") : e.name;

   ImGui::PushID((int)i);
   if((int)i == pad_row || (pad_row < 0 && LauncherRefocus > 0 && (int)i == browse_row && !ImGui::IsAnyItemFocused()))
   {
    ImGui::SetKeyboardFocusHere();
    ImGui::SetScrollHereY(0.5f);
   }
   if(e.is_dir)
    ImGui::PushStyleColor(ImGuiCol_Text, FolderColour());
   if(ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick))
   {
    const bool activate = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) || ImGui::IsKeyPressed(ImGuiKey_Space) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown);

    // A folder opens with one click; a game starts with a double-click or Enter.
    if(e.is_dir)
     go_dir = BrowseDir.empty() ? e.name : JoinPath(BrowseDir, e.name);
    else if(activate)
     Launch(JoinPath(BrowseDir, e.name));
   }
   if(ImGui::IsItemFocused())
    browse_row = (int)i;
   if(e.is_dir)
    ImGui::PopStyleColor();
   ImGui::PopID();
  }

  if(BrowseList.empty() && BrowseError.empty())
   Note(BrowseAllFiles ? "This folder is empty." : "No folders or games here.  Tick \"Show every file\" to see everything.");

  ImGui::PopFont();

  if(!go_dir.empty())
   GoToDir(go_dir);
 }
 ImGui::EndChild();
 }
 ImGui::EndChild();

 // Footer: additional options, faults, help
 if(ImGui::Checkbox("Additional options", &UseOptions))
 {
  OptionsError.clear();
  LauncherSave();
 }
 ImGui::SetItemTooltip("Settings for each game started while this is ticked, written as on Mednafen's command line:\n-pcfx.slend 239 -video.fs 1\nThey act like a per-game override file: only for those games, never saved.");
 ImGui::SameLine();
 ImGui::SetNextItemWidth(-FLT_MIN);
 ImGui::BeginDisabled(!UseOptions);
 ImGui::InputTextWithHint("##options", "-setting value -setting value", OptionsBuf, sizeof(OptionsBuf));
 if(ImGui::IsItemDeactivatedAfterEdit())
 {
  OptionsError.clear();
  LauncherSave();
 }
 ImGui::EndDisabled();
 if(!OptionsError.empty())
  ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", OptionsError.c_str());
 if(!MT_LaunchError.empty())
  ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", MT_LaunchError.c_str());
 ImGui::AlignTextToFramePadding();
 ImGui::TextDisabled("Double-click a game, or select it and press Enter.  In a game, F4 opens the menu.");
}

static void MT_BuildLauncher(void)
{
 const ImGuiViewport* vp = ImGui::GetMainViewport();

 ImGui::SetNextWindowPos(vp->WorkPos, ImGuiCond_Always);
 ImGui::SetNextWindowSize(vp->WorkSize, ImGuiCond_Always);

 if(ImGui::Begin("PC-FX PDG Mednafen###launcher", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBringToFrontOnFocus))
 {
  ImGui::TextUnformatted("PC-FX PDG Mednafen");
  ImGui::SameLine();
  if(ImGui::RadioButton("Games", LauncherTab == 0))
   LauncherTab = 0;
  ImGui::SameLine();
  if(ImGui::RadioButton("Settings", LauncherTab == 1))
   LauncherTab = 1;
  ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize("Quit").x - ImGui::GetStyle().FramePadding.x * 2);
  if(ImGui::Button("Quit"))
   QuitRequest.store(true);
  ImGui::Separator();

  if(LauncherTab == 0)
   LauncherGames();
  else
   SettingsPanel("pcfx");
 }
 ImGui::End();

 if(LauncherRefocus > 0)
  LauncherRefocus--;
}

static void MT_BuildUI(void)
{
 const ImGuiViewport* vp = ImGui::GetMainViewport();
 const std::string sys = CurGame ? CurGame->shortname : "";

 ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
 ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x * 0.9f, vp->WorkSize.y * 0.9f), ImGuiCond_Always);

 bool open = true;
 if(ImGui::Begin("Mednafen (PC-FX PDG)###menu", &open, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
 {
  // Top bar
  if(ImGui::Button("Resume game"))
   open = false;
  ImGui::SameLine();
  {
   bool rb = RunBehind.load(std::memory_order_relaxed);

   if(ImGui::Checkbox("Game keeps running", &rb))
    RunBehind.store(rb, std::memory_order_release);
   if(ImGui::BeginItemTooltip())
   {
    ImGui::TextUnformatted("Off: the game is paused while the menu is open.\nOn: the game runs behind the menu (it gets no input), so colour changes show as you make them.");
    ImGui::EndTooltip();
   }
  }
  ImGui::SameLine();
  MThreading::Mutex_Lock(MenuLock);
  ScanlineSwitch(sys, false);
  MThreading::Mutex_Unlock(MenuLock);
  ImGui::SameLine();
  if(MT_CanCloseGame)
  {
   if(ImGui::Button("Close game"))
   {
    CloseGameRequest.store(true);
    open = false;
   }
   ImGui::SetItemTooltip("Stop the game and go back to the game list.");
   ImGui::SameLine();
  }
  if(ImGui::Button("Quit Mednafen"))
   QuitRequest.store(true);
  ImGui::SameLine();
  ImGui::TextDisabled("Escape or F4 closes the menu.");

  ImGui::Separator();

  SettingsPanel(sys);
 }
 ImGui::End();

 if(!open)
  MT_Close();
}

//
// The game list's pad navigation (menu.nav.*, Input_MenuNavPoll): up, down and
// the page moves become arrow and page keys for the menu (repeating while held),
// start becomes Enter, and the folder moves change the game folder shown.
//
static void MT_LauncherNav(void)
{
 static const ImGuiKey keys[MENU_NAV_COUNT] = { ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_PageUp, ImGuiKey_PageDown, ImGuiKey_None, ImGuiKey_None, ImGuiKey_Enter };
 static bool down[MENU_NAV_COUNT];
 static uint32 next_repeat[MENU_NAV_COUNT];
 ImGuiIO& io = ImGui::GetIO();

 // A key put down last frame is let go now.
 for(unsigned i = 0; i < MENU_NAV_COUNT; i++)
 {
  if(down[i])
  {
   io.AddKeyEvent(keys[i], false);
   down[i] = false;
  }
 }

 const uint32 st = Input_MenuNavPoll();
 const uint32 now = SDL_GetTicks();

 PadMove = 0;
 PadStart = false;

 for(unsigned i = 0; i < MENU_NAV_COUNT; i++)
 {
  bool fire = (st >> i) & 1;

  if((st >> (8 + i)) & 1)
  {
   if(fire)
    next_repeat[i] = now + 400;
   else if(i <= MENU_NAV_PAGE_DOWN && (int32)(now - next_repeat[i]) >= 0)
   {
    fire = true;
    next_repeat[i] = now + 80;
   }
  }

  if(!fire)
   continue;

  // On the Games side the list actions move the game list itself, wherever the focus is.
  if(LauncherTab == 0 && (i <= MENU_NAV_PAGE_DOWN || i == MENU_NAV_START))
  {
   static const int moves[4] = { -1, 1, -PadPage, PadPage };

   if(i == MENU_NAV_START)
    PadStart = true;
   else
    PadMove = moves[i];
  }
  else if(keys[i] != ImGuiKey_None)
  {
   io.AddKeyEvent(keys[i], true);
   down[i] = true;
  }
  else if(GamesTab == 1 && !Folders.empty())
  {
   const int n = (int)Folders.size();

   FolderSel = (FolderSel + ((i == MENU_NAV_FOLDER_NEXT) ? 1 : -1) + n) % n;
   FolderDirty = true;
   LauncherSave();
  }
  else if(GamesTab == 0 && i == MENU_NAV_FOLDER_PREV && !BrowseDir.empty())
   GoToDir(ParentDir(BrowseDir));
 }
}

void Menu_MT_Draw(SDL_Window* window, int screen_w, int screen_h)
{
 if(MT_Launcher)
 {
  ApplyQueue(false);	// no game thread to do it
  Input_MenuCaptureLauncherStep();
 }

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

 MT_UpdateScale(window, screen_w, screen_h);

 if(MT_Launcher)
  MT_LauncherNav();

 ImGui_ImplOpenGL2_NewFrame();
 ImGui_ImplSDL2_NewFrame();
 ImGui::NewFrame();

 if(MT_Launcher)
  MT_BuildLauncher();
 else
  MT_BuildUI();

 ImGui::Render();

 MenuGL_SaveState();
 ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
 MenuGL_RestoreState();
}
