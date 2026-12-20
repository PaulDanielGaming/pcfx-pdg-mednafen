#!/usr/bin/env python3
# gencrt.py: converts libretro slang CRT shader presets into mednafen/src/drivers/shader_crt_data.inc
#
# Each pass is cross-compiled to GLSL 1.30 by librashader-cli (transpile, preprocess, parse).
# Pass metadata, parameter values and lookup textures are written as C++ tables; all GLSL text
# and texture data are zlib-compressed.
#
# usage: gencrt.py <slang-shaders dir> <librashader-cli> <output .inc> [--dump DIR]
import json, os, re, subprocess, sys, zlib, hashlib
from PIL import Image

SLANG_COMMIT = '04d615b86b236e391a12306cb5feefc68d408e3c'

# name, preset (relative to the slang-shaders root), parameter overrides, description
#
# The overrides are the build's defaults, calibrated in December 2026 against the hardware capture
# (README section 3, change log section 17):
#  - brightness and gamma: the linear-light average of a flat field matches the build's own
#    hardware-fitted picture (no shader) over 57 colours
#  - horizontal sharpness: changed only where the fitted value brought the edge profile at least
#    10% closer to the console's, measured on the BIOS menu in the capture
# crt_guest_ntsc also turns off composite artifacting and fringing (an S-Video connection).
PRESETS = [
 ('crt_guest_ntsc', 'crt/crt-guest-advanced-ntsc.slangp',
  {'cust_artifacting': 0.0, 'cust_fringing': 0.0, 'brightboost': 0.82, 'brightboost1': 1.74, 'gamma_out': 2.35,
   'HSHARPNESS': 1.11, 'S_SHARP': 1.46},
  'CRT Guest Advanced NTSC, S-Video settings (guest(r), GPL-2.0-or-later)'),
 ('crt_guest', 'crt/crt-guest-advanced.slangp', {'brightboost': 1.07, 'brightboost1': 1.88, 'gamma_out': 2.72},
  'CRT Guest Advanced (guest(r), GPL-2.0-or-later)'),
 ('crt_guest_hd', 'crt/crt-guest-advanced-hd.slangp', {'brightboost': 0.84, 'brightboost1': 1.57, 'gamma_out': 2.10},
  'CRT Guest Advanced HD (guest(r), GPL-2.0-or-later)'),
 ('crt_easymode', 'crt/crt-easymode.slangp', {'BRIGHT_BOOST': 1.29, 'GAMMA_OUTPUT': 2.01}, 'CRT Easymode (EasyMode, GPL)'),
 ('crt_beans', 'crt/crt-beans-rgb.slangp', {'MaxSpotSize': 1.0}, 'CRT Beans RGB (Andrew Duffey, MIT)'),
]

SCALE_TYPES = {'Input': 'CRT_SCALE_SOURCE', 'Viewport': 'CRT_SCALE_VIEWPORT', 'Absolute': 'CRT_SCALE_ABSOLUTE', 'Original': 'CRT_SCALE_ORIGINAL'}
WRAP = {'ClampToBorder': 'CRT_WRAP_BORDER', 'ClampToEdge': 'CRT_WRAP_EDGE', 'Repeat': 'CRT_WRAP_REPEAT', 'MirroredRepeat': 'CRT_WRAP_MIRROR'}
FORMATS = {'Unknown': 'CRT_FMT_RGBA8', 'R8G8B8A8Unorm': 'CRT_FMT_RGBA8', 'R16G16B16A16Sfloat': 'CRT_FMT_RGBA16F',
           'R32G32B32A32Sfloat': 'CRT_FMT_RGBA32F', 'R8G8B8A8Srgb': 'CRT_FMT_SRGB8'}

def run(cli, *args):
    r = subprocess.run([cli] + list(args), capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit('librashader-cli %s failed:\n%s' % (' '.join(args), r.stderr))
    return r.stdout

def cstr_bytes(data):
    out = []
    for i in range(0, len(data), 24):
        out.append(' ' + ''.join('0x%02x,' % b for b in data[i:i+24]))
    return '\n'.join(out)

def scale_axis(ax):
    f = ax['factor']
    v = f.get('Float', f.get('Absolute'))
    return SCALE_TYPES[ax['scale_type']], float(v)

def main():
    root, cli, outpath = sys.argv[1], sys.argv[2], sys.argv[3]
    dump = sys.argv[sys.argv.index('--dump') + 1] if '--dump' in sys.argv else None
    blobs = []          # compressed blobs, deduplicated by content
    blob_index = {}
    def blob(data):
        h = hashlib.sha1(data).hexdigest()
        if h not in blob_index:
            blob_index[h] = len(blobs)
            blobs.append(data)
        return blob_index[h]

    presets_out = []
    for name, rel, overrides, desc in PRESETS:
        path = os.path.join(root, rel)
        pj = json.loads(run(cli, 'parse', '-p', path))
        npass = len(pj['passes'])
        params = {}
        passes = []
        for i, p in enumerate(pj['passes']):
            sp = p['path']
            m = p['meta']
            vs = run(cli, 'transpile', '-s', sp, '-o', 'vertex', '-f', 'glsl', '-v', '130')
            fs = run(cli, 'transpile', '-s', sp, '-o', 'fragment', '-f', 'glsl', '-v', '130')
            pp = json.loads(run(cli, 'preprocess', '-s', sp, '-o', 'params'))
            fmt = run(cli, 'preprocess', '-s', sp, '-o', 'passformat').strip()
            for k, v in pp.items():
                params.setdefault(k, v['initial'])
            if m['float_framebuffer']:
                fmtc = 'CRT_FMT_RGBA16F'
            elif m['srgb_framebuffer']:
                fmtc = 'CRT_FMT_SRGB8'
            else:
                fmtc = FORMATS[fmt]
            sc = m['scaling']
            if sc['valid']:
                sx, fx = scale_axis(sc['x']); sy, fy = scale_axis(sc['y'])
            else:   # no scale given: last pass goes to the viewport, others match their source
                sx, fx, sy, fy = ('CRT_SCALE_VIEWPORT', 1.0) * 2 if i == npass - 1 else ('CRT_SCALE_SOURCE', 1.0) * 2
            if dump:
                os.makedirs(dump, exist_ok=True)
                open(os.path.join(dump, '%s_%02d.vert' % (name, i)), 'w').write(vs)
                open(os.path.join(dump, '%s_%02d.frag' % (name, i)), 'w').write(fs)
            passes.append(dict(vs=blob(vs.encode()), fs=blob(fs.encode()), alias=m['alias'] or '',
                filter=1 if m['filter'] == 'Linear' else 0, wrap=WRAP[m['wrap_mode']], fcm=m['frame_count_mod'],
                fmt=fmtc, mip=1 if m['mipmap_input'] else 0, sx=sx, fx=fx, sy=sy, fy=fy,
                src=os.path.relpath(sp, root)))
        # Every uniform member the code reads must be a parameter or a semantic that the runtime supplies.
        # Members the code never reads (a parameter replaced by a #define) stay at zero, as in librashader.
        known = re.compile(r'^(MVP|OutputSize|FinalViewportSize|SourceSize|OriginalSize|FrameCount|FrameDirection|'
                           r'Rotation|TotalSubFrames|CurrentSubFrame|OriginalHistorySize\d+|PassOutputSize\d+|PassFeedbackSize\d+|'
                           r'(%s)Size)$' % '|'.join([q['alias'] for q in passes if q['alias']] +
                                                     [q['alias'] + 'Feedback' for q in passes if q['alias']] +
                                                     [t['meta']['name'] for t in pj['textures']] + ['UNUSED']))
        for q in passes:
            for b in (q['vs'], q['fs']):
                for sm in re.finditer(r'struct LIBRA_\w+\s*\{(.*?)\};', blobs[b].decode(), re.S):
                    for m in re.finditer(r'(\w+)\s+(\w+);', sm.group(1)):
                        if m.group(2) not in params and not known.match(m.group(2)) and \
                           re.search(r'_INSTANCE\.%s\b' % m.group(2), blobs[b].decode()):
                            sys.exit('%s: unsupported uniform %s %s in %s' % (name, m.group(1), m.group(2), q['src']))
        for pv in pj['parameters']:
            params[pv['name']] = pv['value']
        for k, v in overrides.items():
            if k not in params:
                sys.exit('override %s not a parameter of %s' % (k, name))
            params[k] = v
        luts = []
        for t in pj['textures']:
            im = Image.open(t['path']).convert('RGBA')
            luts.append(dict(name=t['meta']['name'], w=im.size[0], h=im.size[1], data=blob(im.tobytes()),
                filter=1 if t['meta']['filter_mode'] == 'Linear' else 0, wrap=WRAP[t['meta']['wrap_mode']],
                mip=1 if t['meta']['mipmap'] else 0, src=os.path.relpath(t['path'], root)))
        presets_out.append(dict(name=name, desc=desc, rel=rel, passes=passes, params=params, luts=luts))

    o = []
    o.append('// Generated by tools/gencrt.py from libretro/slang-shaders commit %s.' % SLANG_COMMIT)
    o.append('// Do not edit by hand.  Each pass was cross-compiled from slang to GLSL 1.30 with librashader.')
    o.append('// Shader sources and their licences:')
    for p in presets_out:
        o.append('//   %s: %s, %s' % (p['name'], p['rel'], p['desc']))
    o.append('')
    for i, b in enumerate(blobs):
        c = zlib.compress(b, 9)
        o.append('static const uint8 CRT_Blob%d[%d] =\n{\n%s\n};' % (i, len(c), cstr_bytes(c)))
    o.append('static const CRT_BlobDesc CRT_Blobs[%d] =\n{' % len(blobs))
    for i, b in enumerate(blobs):
        o.append(' { CRT_Blob%d, sizeof(CRT_Blob%d), %d },' % (i, i, len(b)))
    o.append('};\n')
    for p in presets_out:
        n = p['name']
        o.append('static const CRT_PassDesc CRT_Passes_%s[%d] =\n{' % (n, len(p['passes'])))
        for q in p['passes']:
            o.append(' { %d, %d, "%s", %d, %s, %d, %s, %d, %s, %.6ff, %s, %.6ff },\t// %s' % (q['vs'], q['fs'], q['alias'], q['filter'],
                q['wrap'], q['fcm'], q['fmt'], q['mip'], q['sx'], q['fx'], q['sy'], q['fy'], q['src']))
        o.append('};')
        o.append('static const CRT_ParamDesc CRT_Params_%s[%d] =\n{' % (n, len(p['params'])))
        for k, v in sorted(p['params'].items()):
            o.append(' { "%s", %.6ff },' % (k, v))
        o.append('};')
        if p['luts']:
            o.append('static const CRT_LutDesc CRT_Luts_%s[%d] =\n{' % (n, len(p['luts'])))
            for l in p['luts']:
                o.append(' { "%s", %d, %d, %d, %d, %s, %d },\t// %s' % (l['name'], l['data'], l['w'], l['h'], l['filter'], l['wrap'], l['mip'], l['src']))
            o.append('};')
        o.append('')
    o.append('static const CRT_PresetDesc CRT_Presets[%d] =\n{' % len(presets_out))
    for p in presets_out:
        n = p['name']
        luts = ('CRT_Luts_%s, %d' % (n, len(p['luts']))) if p['luts'] else 'NULL, 0'
        o.append(' { "%s", CRT_Passes_%s, %d, CRT_Params_%s, %d, %s },' % (n, n, len(p['passes']), n, len(p['params']), luts))
    o.append('};')
    open(outpath, 'w').write('\n'.join(o) + '\n')
    total = sum(len(zlib.compress(b, 9)) for b in blobs)
    print('%d presets, %d blobs, %d bytes compressed (%d raw)' % (len(presets_out), len(blobs), total, sum(len(b) for b in blobs)))

main()
