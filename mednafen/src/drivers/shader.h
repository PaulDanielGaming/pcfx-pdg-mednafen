#ifndef __MDFN_DRIVERS_SHADER_H
#define __MDFN_DRIVERS_SHADER_H

#include <map>
#include <string>

enum ShaderType
{
	SHADER_NONE = 0,
	SHADER_SCALE2X,
	SHADER_SABR,
        SHADER_AUTOIP,
	SHADER_AUTOIPSHARPER,
	SHADER_IPSHARPER,
        SHADER_IPXNOTY,
        SHADER_IPXNOTYSHARPER,
        SHADER_IPYNOTX,
        SHADER_IPYNOTXSHARPER,

	SHADER_GOAT,


	// CRT presets (shader_crt.inc), in the order of CRT_Preset().
	SHADER_CRT_GUEST_NTSC,
	SHADER_CRT_GUEST,
	SHADER_CRT_GUEST_HD,
	SHADER_CRT_EASYMODE,
	SHADER_CRT_BEANS,
	// Made for a 4K display (shader_crt4k.inc).
	SHADER_CRT_4K_TV,
	SHADER_CRT_4K_GRILLE,
	SHADER_CRT_4K_MONITOR,
};

static INLINE bool ShaderIsCRT(ShaderType t) { return t >= SHADER_CRT_GUEST_NTSC && t <= SHADER_CRT_4K_MONITOR; }

struct ShaderParams
{
	float goat_hdiv;
	float goat_vdiv;
	float goat_tp;
	enum
	{
	 GOAT_MASKPAT_BORG = 0,
	 GOAT_MASKPAT_GOATRON,
	 GOAT_MASKPAT_GOATRONPRIME,
	 GOAT_MASKPAT_SLENDERMAN,
	};
	unsigned goat_pat;
	bool goat_slen;
	bool goat_fprog;

	// Parameter overrides for the selected CRT preset, "name=value" pairs separated by spaces or
	// commas (the *.shader.crt_*.params settings).  Empty keeps the preset's own values.
	std::string crt_params;
};

// Setting-name stems of the CRT presets, in ShaderType order from SHADER_CRT_GUEST_NTSC.
static const char* const CRT_PresetNames[] = { "crt_guest_ntsc", "crt_guest", "crt_guest_hd", "crt_easymode", "crt_beans", "crt_4k_tv", "crt_4k_grille", "crt_4k_monitor" };

// Each preset's parameters with the build's calibrated defaults (built-in menu).
unsigned CRT_PresetParamCount(unsigned which);
const char* CRT_PresetParamName(unsigned which, unsigned index);
float CRT_PresetParamDefault(unsigned which, unsigned index);

// Some calibrated values differ for a picture of 4K size (shader_crt4k.inc, CRT_SizeValues).
// CRT_PresetParamDefault gives the value for the size of the picture last drawn.
// CRT_SizeCalibrated gives a parameter's value for that size with scanlines on or off, and
// returns false when the parameter has one value for every size.  CRT_ForThisSize turns a saved
// value that is the other size's calibrated one into this size's; any other value is kept.
bool CRT_SizeCalibrated(unsigned which, const char* name, bool scan_off, double* v);
double CRT_ForThisSize(unsigned which, const char* name, double v);

class OpenGL_Blitter;
class CRT_Chain;
class OpenGL_Blitter_Shader
{
 public:

 OpenGL_Blitter_Shader(OpenGL_Blitter *in_oblt, ShaderType pixshader, const ShaderParams& in_params);
 ~OpenGL_Blitter_Shader();

 void ShaderBegin(const int gl_screen_w, const int gl_screen_h, const MDFN_Rect *rect, const MDFN_Rect *dest_rect, int tw, int th, int orig_tw, int orig_th, unsigned rotated);
 void ShaderEnd(void);
 bool ShaderNeedsBTIP(void);
 bool ShaderNeedsProperIlace(void);

 // CRT presets run their whole pass chain, including the draw into dest_rect, from RunCRT().
 bool IsCRT(void) const { return ShaderIsCRT(OurType); }
 void RunCRT(GLuint src_tex, unsigned w, unsigned h, unsigned tw, unsigned th, const MDFN_Rect* dest_rect);

 private:

 struct CompiledShader
 {
  GLhandleARB v, f, p;
  bool v_valid, f_valid, p_valid;
 };

 enum { CSP_COUNT = 8 };

 void Cleanup(void);
 void SLP(GLhandleARB moe);
 void CompileShader(CompiledShader &s, const char *vertex_prog, const char *frag_prog);

 ShaderType OurType;
 CompiledShader CSP[CSP_COUNT];
 OpenGL_Blitter* const oblt;

 const ShaderParams params;

 void UpdateGoatMask(const unsigned rotated);
 unsigned GoatMaskLastRot;

 CRT_Chain* CRT;
};

#endif
