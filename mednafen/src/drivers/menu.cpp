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
#include "imgui_gl.h"
#include "opengl.h"
#include "shader.h"

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_opengl2.h"

#include <mednafen/FileStream.h>
#include <mednafen/NativeVFS.h>
#include <mednafen/general.h>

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
  }
  else
   result = "Not changed: \"" + c.second + "\" is not a valid value for " + c.first + ".";
 }

 if(need_video && game_running)
  GT_ReinitVideo();

 if(need_sound && game_running)
  GT_ReinitSound();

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
 {
  ImGuiStyle& style = ImGui::GetStyle();

  style.WindowRounding = 6;
  style.ChildRounding = 4;
  style.FrameRounding = 3;
  style.GrabRounding = 3;
  style.Colors[ImGuiCol_WindowBg].w = 0.96f;
 }
 MT_BaseStyle = ImGui::GetStyle();

 io.Fonts->AddFontDefaultVector();

 ImGui_ImplSDL2_InitForOpenGL(window, SDL_GL_GetCurrentContext());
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
};

static std::vector<Page> AllPages;	// "All settings", built once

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
  AllPages.push_back({ gi->fullname, {} });
 }

 for(const MDFNCS& cs : settings)
 {
  const uint32 flags = cs.desc.flags;

  if(cs.desc.type == MDFNST_ALIAS)
   continue;

  if((flags & MDFNSF_SUPPRESS_DOC) && !(flags & MDFNSF_CAT_INPUT_MAPPING))
   continue;

  const char* dot = strchr(cs.desc.name, '.');
  const std::string prefix = dot ? std::string(cs.desc.name, dot - cs.desc.name) : std::string();
  auto spi = sys_page.find(prefix);
  Page& page = AllPages[(spi != sys_page.end()) ? spi->second : 0];
  std::string section;
  bool closed = false;

  if(flags & MDFNSF_CAT_INPUT_MAPPING)
  {
   section = (spi != sys_page.end()) ? "Button mappings (F2 sets these in game)" : "Hotkeys";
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
  else if((flags & MDFNSF_CAT_INPUT) || StartsWith(dot + 1, "input."))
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

 switch(cs.desc.type)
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

	 // Choice descriptions are sentences; as list entries they read better without the full stop.
 auto NoStop = [](const char* t) { std::string r(t); if(r.size() > 1 && r.back() == '.' && r[r.size() - 2] != '.') r.pop_back(); return r; };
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
// (shader_crt_desc.inc, from the "#pragma parameter" lines), is shown in the order and
// groups the shaders declare, and each preset has a short set of main controls on top.
//
#include "shader_crt_desc.inc"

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
};
static_assert(sizeof(CRT_Desc) / sizeof(CRT_Desc[0]) == sizeof(CRT_PresetNames) / sizeof(CRT_PresetNames[0]), "CRT_Desc and CRT_PresetNames differ");

// A main control: a slider, or an on/off box that writes off_value when unticked and the
// calibrated value (or on_value, when the calibrated value is itself "off") when ticked.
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

static const CRT_MainControl CRT_MainBeans[] =
{
 { "Mask", "MaskType", true, 0.0, 1.0, "The phosphor pattern of a CRT screen.  Untick to turn it off." },
 { "Beam size", "MaxSpotSize", false, 0, 0, "This preset always draws scanlines.  A larger beam closes the gaps between them." },
 { "Sharpness", "Cutoff", false, 0, 0, "The picture's bandwidth in MHz.  Higher is sharper." },
 { "Glow", "GlowAmount", false, 0, 0, "Light spreading around bright areas.  0 is off." },
 { "Composite video", "YIQ", true, 0.0, 1.0, "Tick for the colour blur of a composite connection, untick for RGB." },
};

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

static void CRT_Label(const char* text, bool changed)
{
 ImGui::AlignTextToFramePadding();

 if(changed)
  ImGui::TextColored(ImVec4(0.55f, 0.8f, 1.0f, 1.0f), "%s", text);
 else
  ImGui::TextUnformatted(text);
}

// The calibrated value, as a button that puts it back.
static void CRT_CalibratedCell(const MDFNCS& pcs, std::map<std::string, std::string>& over, const char* name, double defv, bool changed)
{
 const std::string t = FormatDouble(defv);

 ImGui::BeginDisabled(!changed);
 if(ImGui::SmallButton(t.c_str()))
 {
  over.erase(name);
  CRT_Commit(pcs, over);
 }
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
  auto it = over.find(name);
  const bool changed = (it != over.end());
  double v = changed ? strtod(it->second.c_str(), nullptr) : defv;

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
  if(c.toggle)
  {
   bool on = fabs(v - c.off_value) > 1e-6;

   if(ImGui::Checkbox(on ? "On###t" : "Off###t", &on))
   {
    const double on_v = (fabs(defv - c.off_value) > 1e-6) ? defv : c.on_value;

    CRT_Set(pcs, over, name, on ? on_v : c.off_value, defv);
   }
  }
  else
  {
   if(CRT_ValueEdit(&v, CRT_Desc[which].info[pi], defv))
    CRT_Set(pcs, over, name, v, defv);
  }

  ImGui::TableSetColumnIndex(2);
  if(!c.toggle)
   CRT_CalibratedCell(pcs, over, name, defv, changed);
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
  auto it = over.find(name);
  const bool changed = (it != over.end());
  double v = changed ? strtod(it->second.c_str(), nullptr) : defv;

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
  if(CRT_ValueEdit(&v, pi, defv))
   CRT_Set(pcs, over, name, v, defv);

  ImGui::TableSetColumnIndex(2);
  CRT_CalibratedCell(pcs, over, name, defv, changed);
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

 Note("Everything starts at the build's calibrated values.  A changed value shows in blue; click its calibrated value on the right to put it back.  The picture behind the menu updates after each change.");

 ImGui::BeginDisabled(over.empty());
 if(ImGui::Button("All calibrated"))
 {
  over.clear();
  CRT_Commit(*pcs, over);
 }
 ImGui::EndDisabled();
 ImGui::SameLine();
 ImGui::TextDisabled("%zu of %u parameters changed", over.size(), CRT_PresetParamCount(which));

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

  const int pi = CRT_FindParam(i, st.ctl->param);

  if(pi >= 0)
  {
   const MDFNCS* pcs = FindSetting((sys + ".shader." + CRT_PresetNames[i] + ".params").c_str());
   std::map<std::string, std::string> over = pcs ? ParseParams(CurValue(*pcs)) : std::map<std::string, std::string>();
   auto it = over.find(CRT_PresetParamName(i, pi));
   const double v = (it != over.end()) ? strtod(it->second.c_str(), nullptr) : CRT_PresetParamDefault(i, pi);

   st.shader_on = fabs(v - st.ctl->off_value) > 1e-6;
  }
 }

 return st;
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
  const int pi = CRT_FindParam(st.crt, st.ctl->param);
  const MDFNCS* pcs = FindSetting((sys + ".shader." + CRT_PresetNames[st.crt] + ".params").c_str());

  if(pi >= 0 && pcs)
  {
   std::map<std::string, std::string> over = ParseParams(CurValue(*pcs));
   const double defv = CRT_PresetParamDefault(st.crt, pi);
   const double on_v = (fabs(defv - st.ctl->off_value) > 1e-6) ? defv : st.ctl->on_value;

   CRT_Set(*pcs, over, CRT_PresetParamName(st.crt, pi), on ? on_v : st.ctl->off_value, defv);
  }
 }
 else if(st.kind == SL_NONE && on && sl)
  SetValue(*sl, level ? CurValue(*level) : "30");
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
 Note("How the PC-FX's YUV colours become RGB.  Both defaults are fitted to a capture of real hardware.  Tick \"Game keeps running\" at the top to watch the picture change.");

 if(BeginSettingsTable("colour"))
 {
  SettingByName("pcfx.chroma_gain", "Chroma gain");
  SettingByName("pcfx.gamma", "Midtone gamma");
  ImGui::EndTable();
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
  { "NO END GAP", "A movie frame has no zero byte after its last strip.", "The bottom strip shows black for that frame (GhostWing FX r33 to r35, R40 Mission 2).", "Leave 16 or more zero bytes after every frame's last strip.", "Strip not shown" },
  { "STRIP CORRUPT", "A movie strip's data loses its place or runs short.", "A thin seam, and the strip skips (Queen of Queens).", "Re-encode the frame; check its data reaches memory whole.", "Report only" },
  { "STRIP MISSING", "A movie strip is missing partway through a frame.", "The rest of the frame is not shown (Queen of Queens).", "Re-encode the frame; check its data reaches memory whole.", "Report only" },
  { "FRAME NOT LOADED", "A movie frame is shown before the disc has finished loading it into video memory.", "Not confirmed yet.  The strip would show part new and part old data.  GhostWing FX R40: the first frame of Mission 2's film.", "Read further ahead; show a frame only once its read has finished.", "Report only" },
  { "ROTATION UNDER 8 SLOTS", "A rotated BG0 has fewer than all 8 fetch slots of its video memory bank.", "The rotated layer is not drawn at all (GhostWing FX giant test).", "Give the rotated layer all 8 slots of its bank.", "Layer not drawn" },
  { "LARGE STRIP", "Information: a movie strip over 2,844 bytes, the largest on Far East of Eden.", "Battle Heat and Zenki have strips up to 3,256 bytes that play cleanly.", "None needed.", "Log only" },
  { "MOVIE NOT READY", "Information: no movie data at the start of a frame.", "Hudson's discs do this as a movie starts.", "None needed if only at a movie's start.", "Log only" },
  { "EARLY VRAM READ", "Information: a video memory read a few clocks before the word is ready.", "Zenki FX patch r7 read wrong data.  Hudson's Zenki reads up to 8 clocks early and plays cleanly.", "Wait longer between setting the address and reading.", "Log only" },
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
enum { PAGE_PICTURE = 0, PAGE_COLOUR, PAGE_ACCURACY, PAGE_DIAGNOSTICS, PAGE_ALL_FIRST };

static int CurPage = PAGE_PICTURE;

// Menu size: menu.scale, or with menu.scale 0 the display's scaling (Windows:
// Settings > Display > Scale, which SDL reports as the monitor's DPI over 96;
// Mednafen is DPI-aware there).  Capped so the menu still fits the window.
static void MT_UpdateScale(SDL_Window* window, int screen_w, int screen_h)
{
 float scale = 0;

 if(MenuLock)
 {
  MThreading::Mutex_Lock(MenuLock);
  scale = MDFN_GetSettingF("menu.scale");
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
   sys_name = gi->fullname;

 // Page list
 const float list_w = ImGui::GetFontSize() * 13;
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
 ImGui::TextDisabled("All settings");
 for(size_t i = 0; i < AllPages.size(); i++)
 {
  if(AllPages[i].sections.empty())
   continue;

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
// ("folder <path>") and the recent games ("recent <path>", newest first).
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
static bool LauncherLoaded = false;
static bool LauncherFocusFirst = false;	// keyboard focus on the newest recent game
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

   if(line.compare(0, 7, "folder ") == 0)
    BrowseDir = line.substr(7);
   else if(line.compare(0, 7, "recent ") == 0 && Recent.size() < RecentMax)
    Recent.push_back(line.substr(7));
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

static void Launch(const std::string& path)
{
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

static void LauncherGames(void)
{
 const float foot_h = ImGui::GetFrameHeightWithSpacing() * (MT_LaunchError.empty() ? 1 : 3);
 const float recent_w = ImGui::GetContentRegionAvail().x * 0.4f;

 if(BrowseDirty)
  RefreshBrowse();

 // Recent games
 ImGui::BeginChild("recent", ImVec2(recent_w, -foot_h), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
 ImGui::SeparatorText("Recent games");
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
   if(ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) || ImGui::IsKeyPressed(ImGuiKey_Space))
    Launch(r);
  }
  ImGui::SetItemTooltip("%s\nDouble-click or Enter to start.", r.c_str());
  ImGui::PopID();
 }
 ImGui::EndChild();

 ImGui::SameLine();

 // Folder browser
 ImGui::BeginChild("browse", ImVec2(0, -foot_h), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
 ImGui::SeparatorText("Browse");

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

  for(size_t i = 0; i < BrowseList.size(); i++)
  {
   const BrowseEntry& e = BrowseList[i];
   const std::string label = e.is_dir ? ("[" + e.name + "]") : e.name;

   ImGui::PushID((int)i);
   if(e.is_dir)
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 0.8f, 1.0f, 1.0f));
   if(ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick))
   {
    const bool activate = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) || ImGui::IsKeyPressed(ImGuiKey_Space);

    // A folder opens with one click; a game starts with a double-click or Enter.
    if(e.is_dir)
     go_dir = BrowseDir.empty() ? e.name : JoinPath(BrowseDir, e.name);
    else if(activate)
     Launch(JoinPath(BrowseDir, e.name));
   }
   if(e.is_dir)
    ImGui::PopStyleColor();
   ImGui::PopID();
  }

  if(BrowseList.empty() && BrowseError.empty())
   Note(BrowseAllFiles ? "This folder is empty." : "No folders or games here.  Tick \"Show every file\" to see everything.");

  if(!go_dir.empty())
   GoToDir(go_dir);
 }
 ImGui::EndChild();
 ImGui::EndChild();

 // Footer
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

void Menu_MT_Draw(SDL_Window* window, int screen_w, int screen_h)
{
 if(MT_Launcher)
  ApplyQueue(false);	// no game thread to do it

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
