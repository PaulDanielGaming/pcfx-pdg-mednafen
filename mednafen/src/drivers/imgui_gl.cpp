/******************************************************************************/
/* Mednafen - Multi-system Emulator                                           */
/******************************************************************************/
/* imgui_gl.cpp:
**  Builds Dear ImGui's OpenGL 2 renderer against GL functions fetched at
**  run time with SDL_GL_GetProcAddress(), the same way opengl.cpp does, so
**  Mednafen still doesn't need to link against an OpenGL library.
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

#include <SDL.h>
#include <SDL_opengl.h>

#include "imgui_gl.h"

// Every GL entry point the renderer calls.  X(return type, name, parameters)
#define MENU_GL_FUNCS \
 X(GLenum, glGetError, (void)) \
 X(void, glGetIntegerv, (GLenum, GLint*)) \
 X(void, glGetTexEnviv, (GLenum, GLenum, GLint*)) \
 X(void, glGetTexParameteriv, (GLenum, GLenum, GLint*)) \
 X(void, glTexParameteri, (GLenum, GLenum, GLint)) \
 X(void, glTexEnvi, (GLenum, GLenum, GLint)) \
 X(void, glPixelStorei, (GLenum, GLint)) \
 X(void, glEnable, (GLenum)) \
 X(void, glDisable, (GLenum)) \
 X(GLboolean, glIsEnabled, (GLenum)) \
 X(void, glBindTexture, (GLenum, GLuint)) \
 X(void, glGenTextures, (GLsizei, GLuint*)) \
 X(void, glDeleteTextures, (GLsizei, const GLuint*)) \
 X(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
 X(void, glTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*)) \
 X(void, glMatrixMode, (GLenum)) \
 X(void, glPushMatrix, (void)) \
 X(void, glPopMatrix, (void)) \
 X(void, glLoadIdentity, (void)) \
 X(void, glOrtho, (GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble)) \
 X(void, glPushAttrib, (GLbitfield)) \
 X(void, glPopAttrib, (void)) \
 X(void, glEnableClientState, (GLenum)) \
 X(void, glDisableClientState, (GLenum)) \
 X(void, glVertexPointer, (GLint, GLenum, GLsizei, const void*)) \
 X(void, glTexCoordPointer, (GLint, GLenum, GLsizei, const void*)) \
 X(void, glColorPointer, (GLint, GLenum, GLsizei, const void*)) \
 X(void, glDrawElements, (GLenum, GLsizei, GLenum, const void*)) \
 X(void, glPolygonMode, (GLenum, GLenum)) \
 X(void, glShadeModel, (GLenum)) \
 X(void, glBlendFunc, (GLenum, GLenum)) \
 X(void, glViewport, (GLint, GLint, GLsizei, GLsizei)) \
 X(void, glScissor, (GLint, GLint, GLsizei, GLsizei)) \
 X(void, glColor4f, (GLfloat, GLfloat, GLfloat, GLfloat)) \
 X(void, glClearColor, (GLclampf, GLclampf, GLclampf, GLclampf)) \
 X(void, glClear, (GLbitfield))

// Optional entry points: present on any GL 2.0 context, used only to put
// Mednafen's shader, buffer and texture-unit state aside while the menu draws.
#define MENU_GL_FUNCS_OPT \
 X(void, glUseProgram, (GLuint)) \
 X(void, glActiveTexture, (GLenum)) \
 X(void, glBindBuffer, (GLenum, GLuint))

#define X(r, n, p) typedef r (APIENTRY *menugl_##n##_t) p; static menugl_##n##_t pm_##n = nullptr;
MENU_GL_FUNCS
MENU_GL_FUNCS_OPT
#undef X

bool MenuGL_Load(void)
{
 bool ok = true;

 #define X(r, n, p) if(!(pm_##n = (menugl_##n##_t)SDL_GL_GetProcAddress(#n))) ok = false;
 MENU_GL_FUNCS
 #undef X

 #define X(r, n, p) pm_##n = (menugl_##n##_t)SDL_GL_GetProcAddress(#n);
 MENU_GL_FUNCS_OPT
 #undef X

 return ok;
}

void MenuGL_Clear(int w, int h)
{
 pm_glViewport(0, 0, w, h);
 pm_glDisable(GL_SCISSOR_TEST);
 pm_glClearColor(0.06f, 0.06f, 0.07f, 1.0f);
 pm_glClear(GL_COLOR_BUFFER_BIT);
}

unsigned MenuGL_CreateTexture(int w, int h, const void* rgba)
{
 GLuint tex = 0;
 GLint prev = 0;

 pm_glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
 pm_glGenTextures(1, &tex);
 pm_glBindTexture(GL_TEXTURE_2D, tex);
 pm_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
 pm_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
 pm_glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
 pm_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
 pm_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
 pm_glBindTexture(GL_TEXTURE_2D, prev);

 return tex;
}

void MenuGL_DeleteTexture(unsigned tex)
{
 GLuint t = tex;

 if(t)
  pm_glDeleteTextures(1, &t);
}

static GLint saved_program, saved_active_tex, saved_array_buf, saved_elem_buf;

void MenuGL_SaveState(void)
{
 saved_program = saved_active_tex = saved_array_buf = saved_elem_buf = 0;

 if(pm_glUseProgram)
 {
  pm_glGetIntegerv(GL_CURRENT_PROGRAM, &saved_program);
  pm_glUseProgram(0);
 }

 if(pm_glActiveTexture)
 {
  pm_glGetIntegerv(GL_ACTIVE_TEXTURE, &saved_active_tex);
  pm_glActiveTexture(GL_TEXTURE0);
 }

 if(pm_glBindBuffer)
 {
  pm_glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &saved_array_buf);
  pm_glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &saved_elem_buf);
  pm_glBindBuffer(GL_ARRAY_BUFFER, 0);
  pm_glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
 }
}

void MenuGL_RestoreState(void)
{
 // Drawing with a colour array leaves the current colour undefined, and
 // Mednafen's blitter draws with whatever it is.
 pm_glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

 if(pm_glBindBuffer)
 {
  pm_glBindBuffer(GL_ARRAY_BUFFER, saved_array_buf);
  pm_glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, saved_elem_buf);
 }

 if(pm_glActiveTexture)
  pm_glActiveTexture(saved_active_tex);

 if(pm_glUseProgram)
  pm_glUseProgram(saved_program);
}

// Point the renderer's GL calls at the loaded functions, then build it unchanged.
#define glGetError		pm_glGetError
#define glGetIntegerv		pm_glGetIntegerv
#define glGetTexEnviv		pm_glGetTexEnviv
#define glGetTexParameteriv	pm_glGetTexParameteriv
#define glTexParameteri		pm_glTexParameteri
#define glTexEnvi		pm_glTexEnvi
#define glPixelStorei		pm_glPixelStorei
#define glEnable		pm_glEnable
#define glDisable		pm_glDisable
#define glIsEnabled		pm_glIsEnabled
#define glBindTexture		pm_glBindTexture
#define glGenTextures		pm_glGenTextures
#define glDeleteTextures	pm_glDeleteTextures
#define glTexImage2D		pm_glTexImage2D
#define glTexSubImage2D		pm_glTexSubImage2D
#define glMatrixMode		pm_glMatrixMode
#define glPushMatrix		pm_glPushMatrix
#define glPopMatrix		pm_glPopMatrix
#define glLoadIdentity		pm_glLoadIdentity
#define glOrtho			pm_glOrtho
#define glPushAttrib		pm_glPushAttrib
#define glPopAttrib		pm_glPopAttrib
#define glEnableClientState	pm_glEnableClientState
#define glDisableClientState	pm_glDisableClientState
#define glVertexPointer		pm_glVertexPointer
#define glTexCoordPointer	pm_glTexCoordPointer
#define glColorPointer		pm_glColorPointer
#define glDrawElements		pm_glDrawElements
#define glPolygonMode		pm_glPolygonMode
#define glShadeModel		pm_glShadeModel
#define glBlendFunc		pm_glBlendFunc
#define glViewport		pm_glViewport
#define glScissor		pm_glScissor

#include "imgui/backends/imgui_impl_opengl2.cpp"
