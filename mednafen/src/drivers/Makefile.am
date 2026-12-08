AUTOMAKE_OPTIONS = subdir-objects
DEFS = -DLOCALEDIR=\"$(localedir)\" @DEFS@  @SDL_CFLAGS@
DEFAULT_INCLUDES = -I$(top_builddir)/include -I$(top_srcdir)/include -I$(top_builddir)/intl
AM_CPPFLAGS = -I$(srcdir)/imgui

noinst_LIBRARIES	=	libmdfnsdl.a

libmdfnsdl_a_SOURCES = main.cpp args.cpp help.cpp ers.cpp sound.cpp netplay.cpp

libmdfnsdl_a_SOURCES += input.cpp mouse.cpp keyboard.cpp
libmdfnsdl_a_SOURCES += Joystick.cpp Joystick_SDL.cpp

if HAVE_LINUX_JOYSTICK
libmdfnsdl_a_SOURCES += Joystick_Linux.cpp
endif

if WIN32
libmdfnsdl_a_SOURCES += Joystick_XInput.cpp
libmdfnsdl_a_SOURCES += Joystick_DX5.cpp
endif

libmdfnsdl_a_SOURCES += TextEntry.cpp console.cpp cheat.cpp fps.cpp video-state.cpp remote.cpp rmdui.cpp

libmdfnsdl_a_SOURCES += opengl.cpp shader.cpp nongl.cpp nnx.cpp video.cpp

# Built-in menu, drawn with Dear ImGui (imgui/LICENSE.txt).  imgui_gl.cpp
# includes the OpenGL 2 renderer from imgui/backends itself.
libmdfnsdl_a_SOURCES += menu.cpp imgui_gl.cpp
libmdfnsdl_a_SOURCES += imgui/imgui.cpp imgui/imgui_draw.cpp imgui/imgui_tables.cpp imgui/imgui_widgets.cpp
libmdfnsdl_a_SOURCES += imgui/backends/imgui_impl_sdl2.cpp

if WANT_FANCY_SCALERS
libmdfnsdl_a_SOURCES += hqxx-common.cpp hq2x.cpp hq3x.cpp hq4x.cpp scale2x.c scale3x.c scalebit.c 2xSaI.cpp
endif

if WANT_DEBUGGER
libmdfnsdl_a_SOURCES += debugger.cpp gfxdebugger.cpp memdebugger.cpp logdebugger.cpp prompt.cpp
endif

EXTRA_DIST = imgui/LICENSE.txt imgui/imconfig.h imgui/imgui.h imgui/imgui_internal.h imgui/imstb_rectpack.h imgui/imstb_textedit.h imgui/imstb_truetype.h
EXTRA_DIST += imgui/backends/imgui_impl_opengl2.cpp imgui/backends/imgui_impl_opengl2.h imgui/backends/imgui_impl_sdl2.h
