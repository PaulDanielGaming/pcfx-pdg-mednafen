#ifndef __MDFN_DRIVERS_INPUT_H
#define __MDFN_DRIVERS_INPUT_H

enum : uint8
{
 BUTTC_NONE 	= 0,	// Must be zero.
 BUTTC_KEYBOARD,
 BUTTC_JOYSTICK,
 BUTTC_MOUSE
};

enum : uint8
{
 BUTTC_FLAG_09XDEVID = 0x01,
};

struct ButtConfig
{
 INLINE constexpr ButtConfig() : DeviceType(BUTTC_NONE), DeviceNum(0), ANDGroupCont(false), Flags(0), ButtonNum(0), Scale(0), DeviceID({0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0}) { }
 uint8 DeviceType;
 uint8 DeviceNum;
 int8 ANDGroupCont;
 uint8 Flags;
 uint16 ButtonNum;
 uint16 Scale;
 std::array<uint8, 16> DeviceID;
};

void Input_Event(const SDL_Event* event);

void Input_GameLoaded(MDFNGI* gi) MDFN_COLD;
void Input_GameClosed(void) MDFN_COLD;

void Input_Update(bool VirtualDevicesOnly = false, bool UpdateRapidFire = true);

// Built-in menu: set a mapping by pressing a key, joystick control or mouse
// button.  Start, Cancel and Take are called from the main thread; keys and
// joysticks are read where input is polled (the game thread's Input_Update with
// a game running, and Input_MenuCaptureLauncherStep from the main thread in the
// game list), and mouse buttons arrive from the menu's events
// (Input_MenuCaptureMouse).
void Input_MenuCaptureStart(bool command_key, bool pad_only = false);
void Input_MenuCaptureCancel(void);
bool Input_MenuCaptureActive(void);
bool Input_MenuCaptureTake(std::string* mapping);
void Input_MenuCaptureLauncherStep(void);
void Input_ReloadMappings(void);	// game thread: mappings changed in the menu
void Input_MenuSettingChanged(const char* name);	// game thread: a port device or switch start position changed in the menu
void Input_MenuCaptureMouse(const SDL_Event* event);	// main thread: a mouse button pressed while the menu waits for a press

// The game list's pad navigation (menu.nav.*), main thread, no game running.
enum { MENU_NAV_UP = 0, MENU_NAV_DOWN, MENU_NAV_PAGE_UP, MENU_NAV_PAGE_DOWN, MENU_NAV_FOLDER_PREV, MENU_NAV_FOLDER_NEXT, MENU_NAV_START, MENU_NAV_COUNT };
uint32 Input_MenuNavPoll(void);

void Input_MakeSettings(void);

void Input_NetplayLPMChanged(void);

MDFN_HIDE extern bool DNeedRewind; // Only read/write in game thread(or before creating game thread).
MDFN_HIDE extern bool RewindState; // " " " "

#endif
