// CRT shader presets: a multi-pass runner for libretro slang presets cross-compiled to GLSL 1.30.
//
// The passes, their parameters and lookup textures come from shader_crt_data.inc, which
// tools/gencrt.py generates.  The runner follows librashader's rules for a preset:
//
//  - Each pass draws a full quad.  An off-screen pass renders into its own texture with an
//    identity MVP and positions -1..1; the last pass renders into the window's destination
//    rectangle with positions 0..1.
//  - Texture coordinate (0, 0) is the top-left of the picture in every texture.  Off-screen
//    textures therefore hold the picture with its top row in row 0, as Vulkan does, and the
//    last pass flips its MVP so the top of the picture lands at the top of the window.
//  - Output sizes follow each pass's scale type and factor, rounded to the nearest texel and at
//    least 1.  Viewport scaling uses the destination rectangle.
//  - Source is sampled with the current pass's filter and wrap mode, Original and
//    OriginalHistory with pass 0's, and a pass output, alias or feedback with the filter and
//    wrap mode of the pass that produced it.  Lookup textures use their own settings.
//  - A pass output gets a full mipmap chain when the next pass sets mipmap_input.
//  - Feedback textures hold the previous frame's output of their pass and start out
//    transparent black.

enum { CRT_SCALE_SOURCE = 0, CRT_SCALE_VIEWPORT, CRT_SCALE_ABSOLUTE, CRT_SCALE_ORIGINAL };
enum { CRT_WRAP_BORDER = 0, CRT_WRAP_EDGE, CRT_WRAP_REPEAT, CRT_WRAP_MIRROR };
enum { CRT_FMT_RGBA8 = 0, CRT_FMT_RGBA16F, CRT_FMT_RGBA32F, CRT_FMT_SRGB8 };

struct CRT_BlobDesc
{
 const uint8* data;
 uint32 csize;		// zlib-compressed size
 uint32 size;		// uncompressed size
};

struct CRT_PassDesc
{
 uint16 vs, fs;		// blob indices of the vertex and fragment shaders
 const char* alias;
 uint8 filter;		// 1 = linear
 uint8 wrap;
 uint32 frame_count_mod;
 uint8 format;
 uint8 mipmap_input;
 uint8 scale_type_x;
 float scale_x;
 uint8 scale_type_y;
 float scale_y;
};

struct CRT_ParamDesc
{
 const char* name;
 float value;
};

struct CRT_LutDesc
{
 const char* name;
 uint16 data;		// blob index, RGBA8
 uint16 w, h;
 uint8 filter;
 uint8 wrap;
 uint8 mipmap;
};

struct CRT_PresetDesc
{
 const char* name;
 const CRT_PassDesc* passes;
 unsigned pass_count;
 const CRT_ParamDesc* params;
 unsigned param_count;
 const CRT_LutDesc* luts;
 unsigned lut_count;
};

#include "shader_crt_data.inc"
#include "shader_crt4k.inc"

enum { CRT_DATA_PRESETS = sizeof(CRT_Presets) / sizeof(CRT_Presets[0]), CRT_PRESET_COUNT = CRT_DATA_PRESETS + sizeof(CRT4K_Presets) / sizeof(CRT4K_Presets[0]) };

// The presets of shader_crt_data.inc, then those of shader_crt4k.inc: the order of CRT_PresetNames.
static const CRT_PresetDesc& CRT_Preset(unsigned which)
{
 return (which < CRT_DATA_PRESETS) ? CRT_Presets[which] : CRT4K_Presets[which - CRT_DATA_PRESETS];
}

static std::string CRT_Inflate(unsigned index)
{
 if(index >= CRT4K_BLOB)
  return CRT4K_Text[index - CRT4K_BLOB];

 const CRT_BlobDesc& b = CRT_Blobs[index];
 std::string ret;
 uLongf dlen = b.size;

 ret.resize(b.size);

 if(uncompress((Bytef*)&ret[0], &dlen, b.data, b.csize) != Z_OK || dlen != b.size)
  throw MDFN_Error(0, _("CRT shader data block %u is corrupt."), index);

 return ret;
}

static const char* const CRT_CopyVS = "#version 130\n\
in vec4 Position;\n\
in vec2 TexCoord;\n\
out vec2 tc;\n\
uniform vec2 Scale;\n\
void main()\n\
{\n\
 gl_Position = Position;\n\
 tc = TexCoord * Scale;\n\
}\n";

static const char* const CRT_CopyFS = "#version 130\n\
in vec2 tc;\n\
out vec4 FragColor;\n\
uniform sampler2D Src;\n\
void main()\n\
{\n\
 FragColor = vec4(texture(Src, tc).rgb, 1.0);\n\
}\n";

class CRT_Chain
{
 public:

 CRT_Chain(OpenGL_Blitter* in_oblt, const CRT_PresetDesc* in_preset, const std::string& overrides);
 ~CRT_Chain();

 void Run(GLuint src_tex, unsigned w, unsigned h, unsigned tw, unsigned th, const MDFN_Rect* dest_rect);

 private:

 struct Tex
 {
  GLuint id;
  unsigned w, h;
  unsigned format;
  bool mip;
  // Sampling settings of the pass (or lookup texture) that owns it.
  unsigned filter, wrap;
 };

 enum
 {
  U_MVP = 0,
  U_OUTPUT_SIZE,
  U_FINAL_VIEWPORT_SIZE,
  U_SOURCE_SIZE,
  U_ORIGINAL_SIZE,
  U_FRAME_COUNT,
  U_FRAME_DIRECTION,
  U_ROTATION,
  U_TOTAL_SUBFRAMES,
  U_CURRENT_SUBFRAME,
  U_HISTORY_SIZE,	// index = history depth
  U_PASS_OUTPUT_SIZE,	// index = pass
  U_PASS_FEEDBACK_SIZE,	// index = pass
  U_LUT_SIZE,		// index = lookup texture
  U_PARAM		// index = parameter
 };

 enum
 {
  S_SOURCE = 0,
  S_HISTORY,		// index = history depth, 0 is Original
  S_PASS_OUTPUT,	// index = pass
  S_PASS_FEEDBACK,	// index = pass
  S_LUT			// index = lookup texture
 };

 struct Binding
 {
  GLint loc;
  unsigned kind;
  unsigned index;
 };

 struct Pass
 {
  const CRT_PassDesc* d;
  GLhandleARB v, f, p;
  std::vector<Binding> uniforms;
  std::vector<Binding> samplers;	// texture unit = position in this list
  Tex out;
  Tex feedback;
  bool has_feedback;
 };

 OpenGL_Blitter* const oblt;
 const CRT_PresetDesc* const preset;

 std::vector<Pass> passes;
 std::vector<Tex> luts;
 std::vector<Tex> history;	// ring of Original frames
 unsigned history_pos;
 unsigned history_depth;	// highest OriginalHistory index any pass reads
 std::vector<float> param_values;
 std::vector<bool> param_set;	// set by the player (the overrides)
 std::vector<float> param_base;	// the values before the picture's size is taken into account
 // The preset's mask size parameter (Guest masksize, Easymode MASK_SIZE), or -1.  Unless the
 // player sets it, it follows the picture's width on screen (see SizeParams).
 int mask_size_param;
 unsigned size_params_w;	// picture width the parameters are set for, 0 before the first frame

 GLhandleARB copy_v, copy_f, copy_p;
 GLint copy_scale_loc;
 GLuint fbo;
 uint32 frame_count;

 void Cleanup(void);
 void ApplyOverrides(const std::string& overrides);
 void SizeParams(unsigned vp_w);
 GLhandleARB CompileStage(GLenum type, const char* src, const char* what);
 void Link(GLhandleARB* v, GLhandleARB* f, GLhandleARB* p, const char* vs, const char* fs, const char* what);
 void FindBindings(Pass& ps, unsigned pass_index);
 void AllocTex(Tex& t, unsigned w, unsigned h, unsigned format, bool mip);
 void FreeTex(Tex& t);
 void BindSampler(unsigned unit, const Tex& t, unsigned filter, unsigned wrap);
 void SetSize(GLint loc, unsigned w, unsigned h);
 static void Quad(OpenGL_Blitter* oblt, bool final_pass);
};

GLhandleARB CRT_Chain::CompileStage(GLenum type, const char* src, const char* what)
{
 GLhandleARB s = oblt->p_glCreateShaderObjectARB(type);
 GLint ok = GL_FALSE;

 oblt->p_glShaderSourceARB(s, 1, &src, NULL);
 oblt->p_glCompileShaderARB(s);
 oblt->p_glGetObjectParameterivARB(s, GL_OBJECT_COMPILE_STATUS_ARB, &ok);

 if(ok != GL_TRUE)
 {
  char buf[2048];
  GLsizei buflen = 0;

  oblt->p_glGetInfoLogARB(s, sizeof(buf) - 1, &buflen, buf);
  buf[buflen] = 0;
  oblt->p_glDeleteObjectARB(s);
  throw MDFN_Error(0, _("The \"%s\" shader failed to compile (%s):\n%s"), preset->name, what, buf);
 }

 return s;
}

void CRT_Chain::Link(GLhandleARB* v, GLhandleARB* f, GLhandleARB* p, const char* vs, const char* fs, const char* what)
{
 GLint ok = GL_FALSE;

 *v = CompileStage(GL_VERTEX_SHADER_ARB, vs, what);
 *f = CompileStage(GL_FRAGMENT_SHADER_ARB, fs, what);
 *p = oblt->p_glCreateProgramObjectARB();
 oblt->p_glAttachObjectARB(*p, *v);
 oblt->p_glAttachObjectARB(*p, *f);
 oblt->p_glBindAttribLocationARB(*p, 0, "Position");
 oblt->p_glBindAttribLocationARB(*p, 1, "TexCoord");
 oblt->p_glBindFragDataLocation(*p, 0, "FragColor");
 oblt->p_glLinkProgramARB(*p);
 oblt->p_glGetObjectParameterivARB(*p, GL_OBJECT_LINK_STATUS_ARB, &ok);

 if(ok != GL_TRUE)
 {
  char buf[2048];
  GLsizei buflen = 0;

  oblt->p_glGetInfoLogARB(*p, sizeof(buf) - 1, &buflen, buf);
  buf[buflen] = 0;
  throw MDFN_Error(0, _("The \"%s\" shader failed to link (%s):\n%s"), preset->name, what, buf);
 }
}

// Looks up every uniform and sampler the pass's program uses.  Uniform members live in four
// structs (vertex and fragment, UBO and push constants); a member present in more than one gets
// a binding for each.
void CRT_Chain::FindBindings(Pass& ps, unsigned pass_index)
{
 static const char* const prefixes[4] = { "LIBRA_UBO_VERTEX_INSTANCE.", "LIBRA_UBO_FRAGMENT_INSTANCE.", "LIBRA_PUSH_VERTEX_INSTANCE.", "LIBRA_PUSH_FRAGMENT_INSTANCE." };
 std::vector<std::pair<std::string, std::pair<unsigned, unsigned>>> unames;
 std::vector<std::pair<std::string, std::pair<unsigned, unsigned>>> snames;
 const unsigned n = preset->pass_count;

 unames.push_back({ "MVP", { U_MVP, 0 } });
 unames.push_back({ "OutputSize", { U_OUTPUT_SIZE, 0 } });
 unames.push_back({ "FinalViewportSize", { U_FINAL_VIEWPORT_SIZE, 0 } });
 unames.push_back({ "SourceSize", { U_SOURCE_SIZE, 0 } });
 unames.push_back({ "OriginalSize", { U_ORIGINAL_SIZE, 0 } });
 unames.push_back({ "FrameCount", { U_FRAME_COUNT, 0 } });
 unames.push_back({ "FrameDirection", { U_FRAME_DIRECTION, 0 } });
 unames.push_back({ "Rotation", { U_ROTATION, 0 } });
 unames.push_back({ "TotalSubFrames", { U_TOTAL_SUBFRAMES, 0 } });
 unames.push_back({ "CurrentSubFrame", { U_CURRENT_SUBFRAME, 0 } });

 snames.push_back({ "Source", { S_SOURCE, 0 } });
 snames.push_back({ "Original", { S_HISTORY, 0 } });

 for(unsigned i = 0; i < 16; i++)
 {
  unames.push_back({ "OriginalHistorySize" + std::to_string(i), { U_HISTORY_SIZE, i } });
  snames.push_back({ "OriginalHistory" + std::to_string(i), { S_HISTORY, i } });
 }

 for(unsigned i = 0; i < n; i++)
 {
  const char* alias = preset->passes[i].alias;

  unames.push_back({ "PassOutputSize" + std::to_string(i), { U_PASS_OUTPUT_SIZE, i } });
  unames.push_back({ "PassFeedbackSize" + std::to_string(i), { U_PASS_FEEDBACK_SIZE, i } });
  snames.push_back({ "PassOutput" + std::to_string(i), { S_PASS_OUTPUT, i } });
  snames.push_back({ "PassFeedback" + std::to_string(i), { S_PASS_FEEDBACK, i } });

  if(alias[0])
  {
   unames.push_back({ std::string(alias) + "Size", { U_PASS_OUTPUT_SIZE, i } });
   unames.push_back({ std::string(alias) + "FeedbackSize", { U_PASS_FEEDBACK_SIZE, i } });
   snames.push_back({ std::string(alias), { S_PASS_OUTPUT, i } });
   snames.push_back({ std::string(alias) + "Feedback", { S_PASS_FEEDBACK, i } });
  }
 }

 for(unsigned i = 0; i < preset->lut_count; i++)
 {
  unames.push_back({ std::string(preset->luts[i].name) + "Size", { U_LUT_SIZE, i } });
  snames.push_back({ std::string(preset->luts[i].name), { S_LUT, i } });
 }

 for(unsigned i = 0; i < preset->param_count; i++)
  unames.push_back({ preset->params[i].name, { U_PARAM, i } });

 for(auto const& un : unames)
 {
  for(const char* pfx : prefixes)
  {
   const GLint loc = oblt->p_glGetUniformLocationARB(ps.p, (std::string(pfx) + un.first).c_str());

   if(loc >= 0)
    ps.uniforms.push_back({ loc, un.second.first, un.second.second });
  }
 }

 oblt->p_glUseProgramObjectARB(ps.p);

 for(auto const& sn : snames)
 {
  const GLint loc = oblt->p_glGetUniformLocationARB(ps.p, ("LIBRA_TEXTURE_" + sn.first).c_str());

  if(loc < 0)
   continue;

  if(sn.second.first == S_PASS_OUTPUT && sn.second.second >= pass_index)
   throw MDFN_Error(0, _("The \"%s\" shader's pass %u reads the output of pass %u, which has not run yet."), preset->name, pass_index, sn.second.second);

  oblt->p_glUniform1iARB(loc, ps.samplers.size());
  ps.samplers.push_back({ loc, sn.second.first, sn.second.second });

  if(sn.second.first == S_PASS_FEEDBACK)
   passes[sn.second.second].has_feedback = true;
  else if(sn.second.first == S_HISTORY && sn.second.second > history_depth)
   history_depth = sn.second.second;
 }

 oblt->p_glUseProgramObjectARB(0);
}

// Applies "name=value" pairs, separated by spaces or commas, over the preset's parameter values.
// A name the preset does not have, or a value that is not a number, is reported and skipped.
void CRT_Chain::ApplyOverrides(const std::string& overrides)
{
 size_t pos = 0;

 while(pos < overrides.size())
 {
  const size_t end = overrides.find_first_of(" ,\t", pos);
  const std::string tok = overrides.substr(pos, (end == std::string::npos) ? std::string::npos : end - pos);

  pos = (end == std::string::npos) ? overrides.size() : end + 1;

  if(tok.empty())
   continue;

  const size_t eq = tok.find('=');
  bool applied = false;

  if(eq != std::string::npos && eq > 0)
  {
   const std::string name = tok.substr(0, eq);
   const std::string value = tok.substr(eq + 1);
   char* ep = NULL;
   const double v = strtod(value.c_str(), &ep);

   if(!value.empty() && ep && *ep == 0)
   {
    for(unsigned i = 0; i < preset->param_count; i++)
    {
     if(name == preset->params[i].name)
     {
      param_values[i] = (float)v;
      applied = true;
      param_set[i] = true;
      break;
     }
    }
   }
  }

  if(applied)
   MDFN_printf(_("CRT shader parameter: %s\n"), tok.c_str());
  else
   MDFN_printf(_("CRT shader parameter \"%s\" ignored: not a \"name=value\" pair for a parameter of \"%s\".\n"), tok.c_str(), preset->name);
 }
}

CRT_Chain::CRT_Chain(OpenGL_Blitter* in_oblt, const CRT_PresetDesc* in_preset, const std::string& overrides) : oblt(in_oblt), preset(in_preset)
{
 history_pos = 0;
 history_depth = 0;
 copy_v = copy_f = copy_p = 0;
 copy_scale_loc = -1;
 fbo = 0;
 frame_count = 0;

 try
 {
  passes.resize(preset->pass_count);
  for(unsigned i = 0; i < preset->pass_count; i++)
  {
   Pass& ps = passes[i];

   ps.d = &preset->passes[i];
   ps.v = ps.f = ps.p = 0;
   memset(&ps.out, 0, sizeof(ps.out));
   memset(&ps.feedback, 0, sizeof(ps.feedback));
   ps.has_feedback = false;
  }

  for(unsigned i = 0; i < preset->pass_count; i++)
  {
   Pass& ps = passes[i];
   const std::string vs = CRT_Inflate(ps.d->vs);
   const std::string fs = CRT_Inflate(ps.d->fs);
   const std::string what = "pass " + std::to_string(i);

   Link(&ps.v, &ps.f, &ps.p, vs.c_str(), fs.c_str(), what.c_str());
   FindBindings(ps, i);
  }

  Link(&copy_v, &copy_f, &copy_p, CRT_CopyVS, CRT_CopyFS, "input copy");
  oblt->p_glUseProgramObjectARB(copy_p);
  oblt->p_glUniform1iARB(oblt->p_glGetUniformLocationARB(copy_p, "Src"), 0);
  copy_scale_loc = oblt->p_glGetUniformLocationARB(copy_p, "Scale");
  oblt->p_glUseProgramObjectARB(0);

  param_values.resize(preset->param_count);
  mask_size_param = -1;
  size_params_w = 0;
  param_set.assign(preset->param_count, false);
  for(unsigned i = 0; i < preset->param_count; i++)
  {
   param_values[i] = preset->params[i].value;
   if(!strcmp(preset->params[i].name, "masksize") || !strcmp(preset->params[i].name, "MASK_SIZE"))
    mask_size_param = i;
  }
  ApplyOverrides(overrides);
  param_base = param_values;

  MDFN_GL_TRY(oblt->p_glGenFramebuffers(1, &fbo));

  luts.resize(preset->lut_count);
  for(unsigned i = 0; i < preset->lut_count; i++)
  {
   const CRT_LutDesc& ld = preset->luts[i];
   const std::string data = CRT_Inflate(ld.data);
   Tex& t = luts[i];

   memset(&t, 0, sizeof(t));
   AllocTex(t, ld.w, ld.h, CRT_FMT_RGBA8, ld.mipmap);
   t.filter = ld.filter;
   t.wrap = ld.wrap;
   oblt->p_glBindTexture(GL_TEXTURE_2D, t.id);
   oblt->p_glPixelStorei(GL_UNPACK_ROW_LENGTH, ld.w);
   oblt->p_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
   MDFN_GL_TRY(oblt->p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, ld.w, ld.h, GL_RGBA, GL_UNSIGNED_BYTE, data.data()));
   oblt->p_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   if(ld.mipmap)
    oblt->p_glGenerateMipmap(GL_TEXTURE_2D);
  }

  history.resize(history_depth + 1);
  for(auto& t : history)
   memset(&t, 0, sizeof(t));

  // Confirm both framebuffer formats the presets use can be rendered to.
  for(unsigned format : { CRT_FMT_RGBA8, CRT_FMT_RGBA16F })
  {
   Tex t;

   memset(&t, 0, sizeof(t));
   AllocTex(t, 64, 64, format, false);
   oblt->p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   oblt->p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.id, 0);
   const GLenum status = oblt->p_glCheckFramebufferStatus(GL_FRAMEBUFFER);
   oblt->p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
   FreeTex(t);

   if(status != GL_FRAMEBUFFER_COMPLETE)
    throw MDFN_Error(0, _("The \"%s\" shader could not set up an off-screen render target (format %u, framebuffer status 0x%04x)."), preset->name, format, (unsigned)status);
  }

  oblt->p_glBindTexture(GL_TEXTURE_2D, oblt->textures[0]);
 }
 catch(...)
 {
  Cleanup();
  throw;
 }
}

void CRT_Chain::Cleanup(void)
{
 oblt->p_glUseProgramObjectARB(0);

 for(auto& ps : passes)
 {
  if(ps.p)
   oblt->p_glDeleteObjectARB(ps.p);
  if(ps.v)
   oblt->p_glDeleteObjectARB(ps.v);
  if(ps.f)
   oblt->p_glDeleteObjectARB(ps.f);
  ps.p = ps.v = ps.f = 0;
  FreeTex(ps.out);
  FreeTex(ps.feedback);
 }

 if(copy_p)
  oblt->p_glDeleteObjectARB(copy_p);
 if(copy_v)
  oblt->p_glDeleteObjectARB(copy_v);
 if(copy_f)
  oblt->p_glDeleteObjectARB(copy_f);
 copy_p = copy_v = copy_f = 0;

 for(auto& t : luts)
  FreeTex(t);

 for(auto& t : history)
  FreeTex(t);

 if(fbo)
 {
  oblt->p_glDeleteFramebuffers(1, &fbo);
  fbo = 0;
 }
}

CRT_Chain::~CRT_Chain()
{
 Cleanup();
}

void CRT_Chain::FreeTex(Tex& t)
{
 if(t.id)
 {
  oblt->p_glDeleteTextures(1, &t.id);
  t.id = 0;
 }
 t.w = t.h = 0;
}

// (Re)allocates t when its size, format or mipmap need differs, and clears new storage to
// transparent black.
void CRT_Chain::AllocTex(Tex& t, unsigned w, unsigned h, unsigned format, bool mip)
{
 static const GLenum ifmt[4] = { GL_RGBA8, GL_RGBA16F, GL_RGBA32F, GL_SRGB8_ALPHA8 };

 if(t.id && t.w == w && t.h == h && t.format == format && t.mip == mip)
  return;

 if(!t.id)
  oblt->p_glGenTextures(1, &t.id);

 t.w = w;
 t.h = h;
 t.format = format;
 t.mip = mip;

 oblt->p_glBindTexture(GL_TEXTURE_2D, t.id);
 oblt->p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
 oblt->p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
 MDFN_GL_TRY(oblt->p_glTexImage2D(GL_TEXTURE_2D, 0, ifmt[format], w, h, 0, GL_RGBA, (format == CRT_FMT_RGBA8 || format == CRT_FMT_SRGB8) ? GL_UNSIGNED_BYTE : GL_FLOAT, NULL));
 if(mip)
  oblt->p_glGenerateMipmap(GL_TEXTURE_2D);

 oblt->p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
 oblt->p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.id, 0);
 if(fbo && oblt->p_glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
 {
  oblt->p_glViewport(0, 0, w, h);
  oblt->p_glClear(GL_COLOR_BUFFER_BIT);
 }
 oblt->p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void CRT_Chain::BindSampler(unsigned unit, const Tex& t, unsigned filter, unsigned wrap)
{
 static const GLenum wraps[4] = { GL_CLAMP_TO_BORDER, GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT };
 GLenum minf;

 if(t.mip)
  minf = filter ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST;
 else
  minf = filter ? GL_LINEAR : GL_NEAREST;

 oblt->p_glActiveTextureARB(GL_TEXTURE0_ARB + unit);
 oblt->p_glBindTexture(GL_TEXTURE_2D, t.id);
 oblt->p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minf);
 oblt->p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter ? GL_LINEAR : GL_NEAREST);
 oblt->p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wraps[wrap]);
 oblt->p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wraps[wrap]);
}

void CRT_Chain::SetSize(GLint loc, unsigned w, unsigned h)
{
 const GLfloat v[4] = { (GLfloat)w, (GLfloat)h, 1.0f / w, 1.0f / h };

 oblt->p_glUniform4fvARB(loc, 1, v);
}

// Draws the full-target quad.  Off-screen passes use positions -1..1 (identity MVP); the last
// pass uses positions 0..1, which its MVP maps to clip space.
void CRT_Chain::Quad(OpenGL_Blitter* oblt, bool final_pass)
{
 const float lo = final_pass ? 0.0f : -1.0f;

 oblt->p_glBegin(GL_QUADS);
 oblt->p_glVertexAttrib2fARB(1, 0.0f, 0.0f);
 oblt->p_glVertexAttrib4fARB(0, lo, lo, 0.0f, 1.0f);
 oblt->p_glVertexAttrib2fARB(1, 1.0f, 0.0f);
 oblt->p_glVertexAttrib4fARB(0, 1.0f, lo, 0.0f, 1.0f);
 oblt->p_glVertexAttrib2fARB(1, 1.0f, 1.0f);
 oblt->p_glVertexAttrib4fARB(0, 1.0f, 1.0f, 0.0f, 1.0f);
 oblt->p_glVertexAttrib2fARB(1, 0.0f, 1.0f);
 oblt->p_glVertexAttrib4fARB(0, lo, 1.0f, 0.0f, 1.0f);
 oblt->p_glEnd();
}

static unsigned CRT_ScaleAxis(unsigned type, float factor, unsigned source, unsigned viewport, unsigned original)
{
 float v;

 switch(type)
 {
  default:
  case CRT_SCALE_SOURCE: v = source * factor; break;
  case CRT_SCALE_VIEWPORT: v = viewport * factor; break;
  case CRT_SCALE_ABSOLUTE: v = factor; break;
  case CRT_SCALE_ORIGINAL: v = original * factor; break;
 }

 v = floorf(v + 0.5f);

 if(v < 1)
  v = 1;

 if(v > 16384)
  v = 16384;

 return (unsigned)v;
}

// Sets the parameters that depend on the picture's width on screen: the calibrated values that
// differ at 4K (CRT_SizeValues), and the mask size, 1 up to 4K (whose masks are drawn at one
// screen pixel to a step) and 2 at 8K.
void CRT_Chain::SizeParams(unsigned vp_w)
{
 if(vp_w == size_params_w)
  return;

 bool is4k = (vp_w >= CRT_4K_WIDTH);

 // The Guest presets' 4K values make up for the light their 4K mask takes, so with the mask
 // turned off the other set applies.
 for(unsigned i = 0; i < preset->param_count; i++)
  if(param_set[i] && param_base[i] < 0 && !strcmp(preset->params[i].name, "shadowMask"))
   is4k = false;

 size_params_w = vp_w;
 CRT_Picture4K.store(is4k, std::memory_order_relaxed);

 for(unsigned i = 0; i < preset->param_count; i++)
 {
  const CRT_SizeValue* sv = CRT_FindSizeValue(preset->name, preset->params[i].name);

  if(param_set[i])
   param_values[i] = (float)CRT_ConvertForSize(preset->name, preset->params[i].name, param_base[i], is4k);
  else if(sv)
   param_values[i] = (float)sv->Get(is4k, false);
 }

 if(mask_size_param >= 0 && !param_set[mask_size_param])
  param_values[mask_size_param] = (float)std::max<int>(1, std::min<int>(4, (int)floor(vp_w / 2880.0 + 0.5)));
}

void CRT_Chain::Run(GLuint src_tex, unsigned w, unsigned h, unsigned tw, unsigned th, const MDFN_Rect* dest_rect)
{
 static const GLfloat identity_mvp[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
 // librashader's default MVP (0..1 to clip space) with y flipped, so texture coordinate
 // (0, 0) lands at the top-left of the window's destination rectangle.
 static const GLfloat final_mvp[16] = { 2, 0, 0, 0,  0, -2, 0, 0,  0, 0, 0, 0,  -1, 1, 0, 1 };
 const unsigned vp_w = dest_rect->w;
 const unsigned vp_h = dest_rect->h;
 const unsigned n = passes.size();

 SizeParams(vp_w);

 oblt->p_glDisable(GL_BLEND);

 //
 // Original: copy the used w x h part of the frame texture into an exact-size texture.
 //
 history_pos = (history_pos + 1) % history.size();
 {
  Tex& orig = history[history_pos];
  const bool any_size_change = (orig.w != w || orig.h != h);

  AllocTex(orig, w, h, CRT_FMT_RGBA8, passes[0].d->mipmap_input);
  orig.filter = passes[0].d->filter;
  orig.wrap = passes[0].d->wrap;

  // History older than a size change is meaningless; resize and clear it all.
  if(any_size_change)
  {
   for(auto& t : history)
   {
    AllocTex(t, w, h, CRT_FMT_RGBA8, passes[0].d->mipmap_input);
    t.filter = orig.filter;
    t.wrap = orig.wrap;
   }
  }

  oblt->p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  oblt->p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, orig.id, 0);
  oblt->p_glViewport(0, 0, w, h);
  oblt->p_glUseProgramObjectARB(copy_p);
  oblt->p_glUniform2fARB(copy_scale_loc, (float)w / tw, (float)h / th);
  oblt->p_glActiveTextureARB(GL_TEXTURE0_ARB);
  oblt->p_glBindTexture(GL_TEXTURE_2D, src_tex);
  oblt->p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  oblt->p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  Quad(oblt, false);

  if(orig.mip)
  {
   oblt->p_glBindTexture(GL_TEXTURE_2D, orig.id);
   oblt->p_glGenerateMipmap(GL_TEXTURE_2D);
  }
 }

 const Tex& original = history[history_pos];

 //
 // Size every pass, swap feedback textures and allocate storage.
 //
 {
  unsigned sw = w, sh = h;

  for(unsigned i = 0; i < n; i++)
  {
   Pass& ps = passes[i];
   const unsigned ow = CRT_ScaleAxis(ps.d->scale_type_x, ps.d->scale_x, sw, vp_w, w);
   const unsigned oh = CRT_ScaleAxis(ps.d->scale_type_y, ps.d->scale_y, sh, vp_h, h);
   const bool mip = (i + 1 < n) && passes[i + 1].d->mipmap_input;

   if(ps.has_feedback)
   {
    std::swap(ps.out, ps.feedback);
    AllocTex(ps.feedback, ow, oh, ps.d->format, mip);
    ps.feedback.filter = ps.d->filter;
    ps.feedback.wrap = ps.d->wrap;
   }

   if(i + 1 < n || ps.has_feedback)
    AllocTex(ps.out, ow, oh, ps.d->format, mip);
   else
   {
    ps.out.w = ow;
    ps.out.h = oh;
   }
   ps.out.filter = ps.d->filter;
   ps.out.wrap = ps.d->wrap;

   sw = ow;
   sh = oh;
  }
 }

 //
 // Run the passes.
 //
 for(unsigned i = 0; i < n; i++)
 {
  Pass& ps = passes[i];
  const bool final_pass = (i + 1 == n);
  const Tex& source = i ? passes[i - 1].out : original;
  const uint32 fc = ps.d->frame_count_mod ? (frame_count % ps.d->frame_count_mod) : frame_count;

  if(final_pass)
  {
   oblt->p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
   oblt->p_glViewport(dest_rect->x, oblt->gl_screen_h - dest_rect->y - dest_rect->h, dest_rect->w, dest_rect->h);
  }
  else
  {
   oblt->p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   oblt->p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ps.out.id, 0);
   oblt->p_glViewport(0, 0, ps.out.w, ps.out.h);
  }

  oblt->p_glUseProgramObjectARB(ps.p);

  for(auto const& u : ps.uniforms)
  {
   switch(u.kind)
   {
    case U_MVP: oblt->p_glUniformMatrix4fvARB(u.loc, 1, GL_FALSE, final_pass ? final_mvp : identity_mvp); break;
    case U_OUTPUT_SIZE: SetSize(u.loc, ps.out.w, ps.out.h); break;
    case U_FINAL_VIEWPORT_SIZE: SetSize(u.loc, vp_w, vp_h); break;
    case U_SOURCE_SIZE: SetSize(u.loc, source.w, source.h); break;
    case U_ORIGINAL_SIZE: SetSize(u.loc, w, h); break;
    case U_FRAME_COUNT: oblt->p_glUniform1ui(u.loc, fc); break;
    case U_FRAME_DIRECTION: oblt->p_glUniform1iARB(u.loc, 1); break;
    case U_ROTATION: oblt->p_glUniform1ui(u.loc, 0); break;
    case U_TOTAL_SUBFRAMES: oblt->p_glUniform1ui(u.loc, 1); break;
    case U_CURRENT_SUBFRAME: oblt->p_glUniform1ui(u.loc, 1); break;
    case U_HISTORY_SIZE: SetSize(u.loc, w, h); break;
    case U_PASS_OUTPUT_SIZE: SetSize(u.loc, passes[u.index].out.w, passes[u.index].out.h); break;
    case U_PASS_FEEDBACK_SIZE: SetSize(u.loc, passes[u.index].out.w, passes[u.index].out.h); break;
    case U_LUT_SIZE: SetSize(u.loc, luts[u.index].w, luts[u.index].h); break;
    case U_PARAM: oblt->p_glUniform1fARB(u.loc, param_values[u.index]); break;
   }
  }

  for(unsigned unit = 0; unit < ps.samplers.size(); unit++)
  {
   const Binding& s = ps.samplers[unit];

   switch(s.kind)
   {
    case S_SOURCE: BindSampler(unit, source, ps.d->filter, ps.d->wrap); break;
    case S_HISTORY:
	{
	 const Tex& t = history[(history_pos + history.size() - (s.index % history.size())) % history.size()];
	 BindSampler(unit, t, t.filter, t.wrap);
	}
	break;
    case S_PASS_OUTPUT: BindSampler(unit, passes[s.index].out, passes[s.index].out.filter, passes[s.index].out.wrap); break;
    case S_PASS_FEEDBACK: BindSampler(unit, passes[s.index].feedback, passes[s.index].feedback.filter, passes[s.index].feedback.wrap); break;
    case S_LUT: BindSampler(unit, luts[s.index], luts[s.index].filter, luts[s.index].wrap); break;
   }
  }

  Quad(oblt, final_pass);

  for(unsigned unit = ps.samplers.size(); unit > 0; unit--)
  {
   oblt->p_glActiveTextureARB(GL_TEXTURE0_ARB + unit - 1);
   oblt->p_glBindTexture(GL_TEXTURE_2D, 0);
  }

  if(!final_pass && ps.out.mip)
  {
   oblt->p_glActiveTextureARB(GL_TEXTURE0_ARB);
   oblt->p_glBindTexture(GL_TEXTURE_2D, ps.out.id);
   oblt->p_glGenerateMipmap(GL_TEXTURE_2D);
  }
 }

 frame_count++;

 //
 // Hand the GL state back the way the blitter expects it.
 //
 oblt->p_glUseProgramObjectARB(0);
 oblt->p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
 oblt->p_glViewport(0, 0, oblt->gl_screen_w, oblt->gl_screen_h);
 oblt->p_glActiveTextureARB(GL_TEXTURE0_ARB);
 oblt->p_glBindTexture(GL_TEXTURE_2D, src_tex);
}
