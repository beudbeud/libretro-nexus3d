// Nexus 3D libretro core - hardware (GL 3.3 core / GLES 3.0) VRENDER backend.
// See GlRenderer.h. Entrypoint loading and program compilation follow the
// System 23 core's backend.
//
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.

#include "GlRenderer.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <vector>

namespace
{
  constexpr unsigned GL_COLOR_BUFFER_BIT_ = 0x00004000;
  constexpr unsigned GL_DEPTH_TEST_ = 0x0B71;
  constexpr unsigned GL_STENCIL_TEST_ = 0x0B90;
  constexpr unsigned GL_SCISSOR_TEST_ = 0x0C11;
  constexpr unsigned GL_BLEND_ = 0x0BE2;
  constexpr unsigned GL_CULL_FACE_ = 0x0B44;
  constexpr unsigned GL_DITHER_ = 0x0BD0;
  constexpr unsigned GL_FUNC_ADD_ = 0x8006;
  constexpr unsigned GL_ZERO_ = 0;
  constexpr unsigned GL_ONE_ = 1;
  constexpr unsigned GL_TEXTURE_2D_ = 0x0DE1;
  constexpr unsigned GL_TEXTURE_2D_ARRAY_ = 0x8C1A;
  constexpr unsigned GL_TEXTURE0_ = 0x84C0;
  constexpr unsigned GL_UNSIGNED_SHORT_ = 0x1403;
  constexpr unsigned GL_UNSIGNED_INT_ = 0x1405;
  constexpr unsigned GL_FLOAT_ = 0x1406;
  constexpr unsigned GL_RGB_ = 0x1907;
  constexpr unsigned GL_RGB565_ = 0x8D62;
  constexpr unsigned GL_UNSIGNED_SHORT_5_6_5_ = 0x8363;
  constexpr unsigned GL_R16UI_ = 0x8234;
  constexpr unsigned GL_RED_INTEGER_ = 0x8D94;
  constexpr unsigned GL_TEXTURE_MIN_FILTER_ = 0x2801;
  constexpr unsigned GL_TEXTURE_MAG_FILTER_ = 0x2800;
  constexpr unsigned GL_TEXTURE_WRAP_S_ = 0x2802;
  constexpr unsigned GL_TEXTURE_WRAP_T_ = 0x2803;
  constexpr int GL_NEAREST_ = 0x2600;
  constexpr int GL_CLAMP_TO_EDGE_ = 0x812F;
  constexpr unsigned GL_UNPACK_ALIGNMENT_ = 0x0CF5;
  constexpr unsigned GL_UNPACK_ROW_LENGTH_ = 0x0CF2;
  constexpr unsigned GL_FRAGMENT_SHADER_ = 0x8B30;
  constexpr unsigned GL_VERTEX_SHADER_ = 0x8B31;
  constexpr unsigned GL_COMPILE_STATUS_ = 0x8B81;
  constexpr unsigned GL_LINK_STATUS_ = 0x8B82;
  constexpr unsigned GL_ARRAY_BUFFER_ = 0x8892;
  constexpr unsigned GL_STREAM_DRAW_ = 0x88E0;
  constexpr unsigned GL_TRIANGLES_ = 0x0004;
  constexpr unsigned GL_FRAMEBUFFER_ = 0x8D40;
  constexpr unsigned GL_COLOR_ATTACHMENT0_ = 0x8CE0;
  constexpr unsigned GL_FRAMEBUFFER_COMPLETE_ = 0x8CD5;
  constexpr unsigned GL_FRAMEBUFFER_BINDING_ = 0x8CA6;
  constexpr unsigned GL_RGBA_ = 0x1908;
  constexpr unsigned GL_UNSIGNED_BYTE_ = 0x1401;
  constexpr unsigned GL_SYNC_GPU_COMMANDS_COMPLETE_ = 0x9117;
  constexpr unsigned GL_SYNC_FLUSH_COMMANDS_BIT_ = 0x1;

  constexpr int kWidth = 640, kHeight = 480;
  constexpr uint32_t kFbBase = 0x02000000, kFbPitch = 0x500, kFbSize = kFbPitch * kHeight;
  constexpr int kClutRows = 4096;

  // Row 0 of every texture and framebuffer is the top of the picture
  // (bottom_left_origin false): pixel (x, y) is window (x, y), no flip.
  constexpr char kTriVs[] =
    "layout(location=0) in vec2 aPos;\n"
    "layout(location=1) in vec4 aG0;\n"
    "layout(location=2) in vec4 aG1;\n"
    "layout(location=3) in vec4 aG2;\n"
    "layout(location=4) in vec4 aC0;\n"
    "layout(location=5) in vec4 aC1;\n"
    "layout(location=6) in vec4 aC2;\n"
    "layout(location=7) in uvec4 aSt;\n"
    "flat out vec4 vG0, vG1, vG2, vC0, vC1, vC2;\n"
    "flat out uvec4 vSt;\n"
    "void main() {\n"
    "  vG0 = aG0; vG1 = aG1; vG2 = aG2; vC0 = aC0; vC1 = aC1; vC2 = aC2; vSt = aSt;\n"
    "  gl_Position = vec4(aPos.x / 320.0 - 1.0, aPos.y / 240.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

  // draw_triangle per pixel: s and t from the pixel centre with its formula,
  // the attributes affine in them, then the integer texel, colour and blend
  // maths. When the destination factor is 0 or 1 the GPU's blending adds the
  // destination as is to the exact source term; otherwise (uDstRead) blending
  // is off and the destination is read from a copy of what is under the
  // primitive, uDst.
  constexpr char kTriFs[] =
    "flat in vec4 vG0, vG1, vG2, vC0, vC1, vC2;\n"
    "flat in uvec4 vSt;\n"
    "uniform highp usampler2DArray uTex;\n"
    "uniform highp usampler2D uClut;\n"
    "uniform highp sampler2D uDst;\n"
    "uniform int uBlend;\n"
    "uniform int uDstRead;\n"
    "out vec4 oColor;\n"
    "uint texword(uint page, uint x, uint y) {\n"
    "  x &= 1023u; y &= 1023u;\n"
    "  uint a = ((y << 11u) & 0x1f0000u) | ((x << 6u) & 0xf800u) | ((y << 6u) & 0x780u)\n"
    "         | ((x << 2u) & 0x78u) | ((y & 1u) << 2u) | ((x & 1u) << 1u);\n"
    "  a >>= 1u;\n"
    "  return texelFetch(uTex, ivec3(int(a & 1023u), int(a >> 10u), int(page)), 0).r;\n"
    "}\n"
    "uint wrapu(uint x, uint m) { return x < m ? x : x % m; }\n"
    "uint clut(uint i) { return texelFetch(uClut, ivec2(int(i), int(vSt.w)), 0).r; }\n"
    "int unit(float c) { return int(clamp(c, 0.0, 1.0) * 256.0); }\n"
    "int factor(int code, int ia, int c, int cmax) {\n"
    "  int f = 0, k = code & 15;\n"
    "  if (k == 2) f = c * 256 / cmax; else if (k == 4) f = ia; else if (k == 8) f = 256;\n"
    "  return (code & 16) != 0 ? 256 - f : f;\n"
    "}\n"
    "void main() {\n"
    "  PRECISE float px = floor(gl_FragCoord.x), py = gl_FragCoord.y - vG0.y, ox0 = 0.5 - vG0.x;\n"
    "  PRECISE float s = (ox0 * vG0.z + py * vG0.w) + px * vG0.z;\n"
    "  PRECISE float t = (ox0 * vG1.x + py * vG1.y) + px * vG1.x;\n"
    "  PRECISE vec4 c = vC0 + s * vC1 + t * vC2;\n"
    "  int ia = unit(c.x), mr = unit(c.y), mg = unit(c.z), mb = unit(c.w);\n"
    "  ivec3 rgb;\n"
    "  if ((vSt.x & 1u) != 0u) {\n"
    "    PRECISE float uf = vG1.z + s * vG2.x + t * vG2.z;\n"
    "    PRECISE float vf = vG1.w + s * vG2.y + t * vG2.w;\n"
    "    int u = int(uf + 1.0 / 256.0), v = int(vf + 1.0 / 256.0);\n"
    "    uint page = (vSt.x >> 8u) & 63u, fmt = (vSt.x >> 4u) & 15u;\n"
    "    uint ox = vSt.y & 0xffffu, oy = vSt.y >> 16u, w = vSt.z & 0xffffu, h = vSt.z >> 16u;\n"
    "    uint y = oy + wrapu(uint(v), h);\n"
    "    uint col;\n"
    "    if (fmt == 0u) { uint uu = wrapu(uint(u), w * 4u); col = clut((texword(page, ox + (uu >> 2u), y) >> (((uu & 3u) ^ 1u) * 4u)) & 15u); }\n"
    "    else if (fmt == 2u) { uint uu = wrapu(uint(u), w * 2u); uint pair = texword(page, ox + (uu >> 1u), y); col = clut((uu & 1u) != 0u ? pair >> 8u : pair & 255u); }\n"
    "    else if (fmt == 12u) {\n"
    "      uint uu = wrapu(uint(u), w * 8u), vv = wrapu(uint(v), h * 8u), tile = texword(page, ox + (uu >> 3u), oy + (vv >> 3u));\n"
    "      col = texword(page, ((tile & 63u) << 3u) | (uu & 7u), (((tile >> 6u) & 127u) << 3u) | (vv & 7u));\n"
    "    }\n"
    "    else col = texword(page, ox + wrapu(uint(u), w), y);\n"
    "    if ((vSt.x & 2u) != 0u && col == (vSt.x >> 16u)) discard;\n"
    "    rgb = ivec3(int((col >> 11u) & 31u) * mr >> 8, int((col >> 5u) & 63u) * mg >> 8, int(col & 31u) * mb >> 8);\n"
    "  } else\n"
    "    rgb = ivec3(mr * 31 >> 8, mg * 63 >> 8, mb * 31 >> 8);\n"
    "  vec3 scale = vec3(31.0, 63.0, 31.0);\n"
    "  if (uBlend != 0) {\n"
    "    int fs = uBlend & 31;\n"
    "    ivec3 f = ivec3(factor(fs, ia, rgb.r, 31), factor(fs, ia, rgb.g, 63), factor(fs, ia, rgb.b, 31));\n"
    "    ivec3 sum = rgb * f;\n"
    "    if (uDstRead != 0) {\n"
    "      int fd = (uBlend >> 5) & 31;\n"
    "      ivec3 d = ivec3(texelFetch(uDst, ivec2(gl_FragCoord.xy), 0).rgb * scale + 0.5);\n"
    "      sum += d * ivec3(factor(fd, ia, rgb.r, 31), factor(fd, ia, rgb.g, 63), factor(fd, ia, rgb.b, 31));\n"
    "    }\n"
    "    oColor = vec4(vec3(min(sum >> 8, ivec3(31, 63, 31))) / scale, 1.0);\n"
    "  } else\n"
    "    oColor = vec4(vec3(rgb) / scale, 1.0);\n"
    "}\n";

  // The frame buffer on show, RGB565 to 8 bits a channel the way MAME's
  // RGB_565 palette does it (pal5bit / pal6bit).
  constexpr char kComposeVs[] =
    "void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n";
  // The picture starts uShift words into buffer uFb0 (the boot screens show
  // 0x00000008: 4 pixels in) and may run into the next one, uFb1.
  constexpr char kComposeFs[] =
    "uniform highp sampler2D uFb0, uFb1;\n"
    "uniform int uShift;\n"
    "uniform int uKey;\n"
    "out vec4 oColor;\n"
    "void main() {\n"
    "  int w = uShift + int(gl_FragCoord.y) * 640 + int(gl_FragCoord.x);\n"
    "  vec3 c = w < 307200 ? texelFetch(uFb0, ivec2(w % 640, w / 640), 0).rgb : texelFetch(uFb1, ivec2((w - 307200) % 640, (w - 307200) / 640), 0).rgb;\n"
    "  ivec3 i = ivec3(c * vec3(31.0, 63.0, 31.0) + 0.5);\n"
    "  if (uKey >= 0 && ((i.r << 11) | (i.g << 5) | i.b) == uKey) i = ivec3(0);\n"
    "  ivec3 e = ivec3((i.r << 3) | (i.r >> 2), (i.g << 2) | (i.g >> 4), (i.b << 3) | (i.b >> 2));\n"
    "  oColor = vec4(vec3(e) / 255.0, 1.0);\n"
    "}\n";
}

bool GlRenderer::LoadEntrypoints(N3DGlGetProc getProc)
{
  if (getProc == nullptr)
    return false;
  struct Entry { void** slot; const char* name; };
  const Entry entries[] =
  {
    { (void**)&mGl.Clear, "glClear" },
    { (void**)&mGl.ClearColor, "glClearColor" },
    { (void**)&mGl.Viewport, "glViewport" },
    { (void**)&mGl.Scissor, "glScissor" },
    { (void**)&mGl.Enable, "glEnable" },
    { (void**)&mGl.Disable, "glDisable" },
    { (void**)&mGl.BlendFunc, "glBlendFunc" },
    { (void**)&mGl.BlendEquation, "glBlendEquation" },
    { (void**)&mGl.ColorMask, "glColorMask" },
    { (void**)&mGl.GetError, "glGetError" },
    { (void**)&mGl.FenceSync, "glFenceSync" },
    { (void**)&mGl.ClientWaitSync, "glClientWaitSync" },
    { (void**)&mGl.DeleteSync, "glDeleteSync" },
    { (void**)&mGl.GenTextures, "glGenTextures" },
    { (void**)&mGl.DeleteTextures, "glDeleteTextures" },
    { (void**)&mGl.BindTexture, "glBindTexture" },
    { (void**)&mGl.ActiveTexture, "glActiveTexture" },
    { (void**)&mGl.TexImage2D, "glTexImage2D" },
    { (void**)&mGl.TexSubImage2D, "glTexSubImage2D" },
    { (void**)&mGl.TexImage3D, "glTexImage3D" },
    { (void**)&mGl.TexSubImage3D, "glTexSubImage3D" },
    { (void**)&mGl.TexParameteri, "glTexParameteri" },
    { (void**)&mGl.CopyTexSubImage2D, "glCopyTexSubImage2D" },
    { (void**)&mGl.PixelStorei, "glPixelStorei" },
    { (void**)&mGl.CreateShader, "glCreateShader" },
    { (void**)&mGl.ShaderSource, "glShaderSource" },
    { (void**)&mGl.CompileShader, "glCompileShader" },
    { (void**)&mGl.GetShaderiv, "glGetShaderiv" },
    { (void**)&mGl.GetShaderInfoLog, "glGetShaderInfoLog" },
    { (void**)&mGl.DeleteShader, "glDeleteShader" },
    { (void**)&mGl.CreateProgram, "glCreateProgram" },
    { (void**)&mGl.AttachShader, "glAttachShader" },
    { (void**)&mGl.LinkProgram, "glLinkProgram" },
    { (void**)&mGl.GetProgramiv, "glGetProgramiv" },
    { (void**)&mGl.GetProgramInfoLog, "glGetProgramInfoLog" },
    { (void**)&mGl.UseProgram, "glUseProgram" },
    { (void**)&mGl.DeleteProgram, "glDeleteProgram" },
    { (void**)&mGl.GetUniformLocation, "glGetUniformLocation" },
    { (void**)&mGl.Uniform1i, "glUniform1i" },
    { (void**)&mGl.GenVertexArrays, "glGenVertexArrays" },
    { (void**)&mGl.BindVertexArray, "glBindVertexArray" },
    { (void**)&mGl.DeleteVertexArrays, "glDeleteVertexArrays" },
    { (void**)&mGl.GenBuffers, "glGenBuffers" },
    { (void**)&mGl.BindBuffer, "glBindBuffer" },
    { (void**)&mGl.BufferData, "glBufferData" },
    { (void**)&mGl.DeleteBuffers, "glDeleteBuffers" },
    { (void**)&mGl.VertexAttribPointer, "glVertexAttribPointer" },
    { (void**)&mGl.VertexAttribIPointer, "glVertexAttribIPointer" },
    { (void**)&mGl.EnableVertexAttribArray, "glEnableVertexAttribArray" },
    { (void**)&mGl.DrawArrays, "glDrawArrays" },
    { (void**)&mGl.BindFramebuffer, "glBindFramebuffer" },
    { (void**)&mGl.GenFramebuffers, "glGenFramebuffers" },
    { (void**)&mGl.DeleteFramebuffers, "glDeleteFramebuffers" },
    { (void**)&mGl.FramebufferTexture2D, "glFramebufferTexture2D" },
    { (void**)&mGl.CheckFramebufferStatus, "glCheckFramebufferStatus" },
    { (void**)&mGl.ReadPixels, "glReadPixels" },
    { (void**)&mGl.GetIntegerv, "glGetIntegerv" },
  };
  for (const Entry& e : entries)
  {
    *e.slot = (void*)getProc(e.name);
    if (*e.slot == nullptr)
    {
      std::fprintf(stderr, "[n3d-gl] missing GL entrypoint: %s\n", e.name);
      return false;
    }
  }
  return true;
}

GlRenderer::GLuint_ GlRenderer::CompileProgram(const char* vs, const char* fs)
{
  const char* version = mGles ? "#version 300 es\n" : "#version 330 core\n";
  // PRECISE: no fused multiply-add where the software rounds the product
  // (the shader5 extensions; GLSL 3.30 and ESSL 3.00 have no "precise").
  const char* prelude =
    "#if defined(GL_ARB_gpu_shader5)\n"
    "#extension GL_ARB_gpu_shader5 : enable\n"
    "#define PRECISE precise\n"
    "#elif defined(GL_EXT_gpu_shader5)\n"
    "#extension GL_EXT_gpu_shader5 : enable\n"
    "#define PRECISE precise\n"
    "#elif defined(GL_OES_gpu_shader5)\n"
    "#extension GL_OES_gpu_shader5 : enable\n"
    "#define PRECISE precise\n"
    "#else\n"
    "#define PRECISE\n"
    "#endif\n";
  const char* precision = mGles
      ? "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\nprecision highp usampler2D;\nprecision highp usampler2DArray;\n"
      : "";
  auto compile = [this, version, prelude, precision](GLenum_ type, const char* src) -> GLuint_
  {
    const char* sources[4] = { version, prelude, precision, src };
    GLuint_ sh = mGl.CreateShader(type);
    mGl.ShaderSource(sh, 4, sources, nullptr);
    mGl.CompileShader(sh);
    GLint_ ok = 0;
    mGl.GetShaderiv(sh, GL_COMPILE_STATUS_, &ok);
    if (ok == 0)
    {
      char log[4096]; GLsizei_ len = 0;
      mGl.GetShaderInfoLog(sh, sizeof(log) - 1, &len, log);
      log[len < 0 ? 0 : len] = 0;
      std::fprintf(stderr, "[n3d-gl] shader compilation failed:\n%s\n", log);
      mGl.DeleteShader(sh);
      return 0;
    }
    return sh;
  };
  GLuint_ v = compile(GL_VERTEX_SHADER_, vs);
  if (v == 0) return 0;
  GLuint_ f = compile(GL_FRAGMENT_SHADER_, fs);
  if (f == 0) { mGl.DeleteShader(v); return 0; }
  GLuint_ prog = mGl.CreateProgram();
  mGl.AttachShader(prog, v);
  mGl.AttachShader(prog, f);
  mGl.LinkProgram(prog);
  mGl.DeleteShader(v);
  mGl.DeleteShader(f);
  GLint_ ok = 0;
  mGl.GetProgramiv(prog, GL_LINK_STATUS_, &ok);
  if (ok == 0)
  {
    char log[4096]; GLsizei_ len = 0;
    mGl.GetProgramInfoLog(prog, sizeof(log) - 1, &len, log);
    log[len < 0 ? 0 : len] = 0;
    std::fprintf(stderr, "[n3d-gl] program link failed:\n%s\n", log);
    mGl.DeleteProgram(prog);
    return 0;
  }
  return prog;
}

bool GlRenderer::Init(N3DGlGetProc getProc, bool gles)
{
  mReady = false;
  mGles = gles;
  mTargets.clear();
  if (!LoadEntrypoints(getProc))
    return false;
  mTriProgram = CompileProgram(kTriVs, kTriFs);
  mComposeProgram = CompileProgram(kComposeVs, kComposeFs);
  if (mTriProgram == 0 || mComposeProgram == 0)
    return false;
  mGl.UseProgram(mTriProgram);
  mGl.Uniform1i(mGl.GetUniformLocation(mTriProgram, "uTex"), 0);
  mGl.Uniform1i(mGl.GetUniformLocation(mTriProgram, "uClut"), 1);
  mGl.Uniform1i(mGl.GetUniformLocation(mTriProgram, "uDst"), 2);
  mBlendLoc = mGl.GetUniformLocation(mTriProgram, "uBlend");
  mDstReadLoc = mGl.GetUniformLocation(mTriProgram, "uDstRead");
  mGl.UseProgram(mComposeProgram);
  mGl.Uniform1i(mGl.GetUniformLocation(mComposeProgram, "uFb0"), 0);
  mGl.Uniform1i(mGl.GetUniformLocation(mComposeProgram, "uFb1"), 1);
  mShiftLoc = mGl.GetUniformLocation(mComposeProgram, "uShift");
  mKeyLoc = mGl.GetUniformLocation(mComposeProgram, "uKey");
  mGl.UseProgram(0);

  mGl.GenVertexArrays(1, &mEmptyVao);
  mGl.GenVertexArrays(1, &mTriVao);
  mGl.BindVertexArray(mTriVao);
  mGl.GenBuffers(1, &mTriVbo);
  mGl.BindBuffer(GL_ARRAY_BUFFER_, mTriVbo);
  const GLsizei_ stride = (GLsizei_)sizeof(n3d_hw_vertex);
  const size_t floats[7] = { offsetof(n3d_hw_vertex, x), offsetof(n3d_hw_vertex, g0), offsetof(n3d_hw_vertex, g1),
                             offsetof(n3d_hw_vertex, g2), offsetof(n3d_hw_vertex, c0), offsetof(n3d_hw_vertex, c1), offsetof(n3d_hw_vertex, c2) };
  for (GLuint_ i = 0; i < 7; i++)
  {
    mGl.VertexAttribPointer(i, i == 0 ? 2 : 4, GL_FLOAT_, 0, stride, (const void*)floats[i]);
    mGl.EnableVertexAttribArray(i);
  }
  mGl.VertexAttribIPointer(7, 4, GL_UNSIGNED_INT_, stride, (const void*)offsetof(n3d_hw_vertex, st));
  mGl.EnableVertexAttribArray(7);
  mGl.BindVertexArray(0);

  auto params = [this](GLenum_ target)
  {
    mGl.TexParameteri(target, GL_TEXTURE_MIN_FILTER_, GL_NEAREST_);
    mGl.TexParameteri(target, GL_TEXTURE_MAG_FILTER_, GL_NEAREST_);
    mGl.TexParameteri(target, GL_TEXTURE_WRAP_S_, GL_CLAMP_TO_EDGE_);
    mGl.TexParameteri(target, GL_TEXTURE_WRAP_T_, GL_CLAMP_TO_EDGE_);
  };
  mGl.GenTextures(1, &mTexramTex);
  mGl.BindTexture(GL_TEXTURE_2D_ARRAY_, mTexramTex);
  params(GL_TEXTURE_2D_ARRAY_);
  mGl.TexImage3D(GL_TEXTURE_2D_ARRAY_, 0, (GLint_)GL_R16UI_, 1024, 1024, 64, 0, GL_RED_INTEGER_, GL_UNSIGNED_SHORT_, nullptr);
  mGl.GenTextures(1, &mClutTex);
  mGl.BindTexture(GL_TEXTURE_2D_, mClutTex);
  params(GL_TEXTURE_2D_);
  mGl.TexImage2D(GL_TEXTURE_2D_, 0, (GLint_)GL_R16UI_, 256, kClutRows, 0, GL_RED_INTEGER_, GL_UNSIGNED_SHORT_, nullptr);
  mGl.GenTextures(1, &mDstTex);
  mGl.BindTexture(GL_TEXTURE_2D_, mDstTex);
  params(GL_TEXTURE_2D_);
  mGl.TexImage2D(GL_TEXTURE_2D_, 0, (GLint_)GL_RGB565_, kWidth, kHeight, 0, GL_RGB_, GL_UNSIGNED_SHORT_5_6_5_, nullptr);
  if (unsigned const err = mGl.GetError())
  {
    std::fprintf(stderr, "[n3d-gl] GL error %x during initialisation\n", err);
    return false;
  }
  // the two frame buffers the game uses, so that a bad format shows now
  if (TargetAt(kFbBase) == nullptr || TargetAt(kFbBase + kFbSize) == nullptr)
    return false;
  mReady = true;
  return true;
}

void GlRenderer::Shutdown(bool contextAlive)
{
  if (mReady && contextAlive)
  {
    for (auto& [base, t] : mTargets)
    {
      mGl.DeleteFramebuffers(1, &t.fbo);
      mGl.DeleteTextures(1, &t.tex);
    }
    GLuint_ texs[3] = { mTexramTex, mClutTex, mDstTex };
    mGl.DeleteTextures(3, texs);
    GLuint_ vaos[2] = { mTriVao, mEmptyVao };
    mGl.DeleteVertexArrays(2, vaos);
    mGl.DeleteBuffers(1, &mTriVbo);
    mGl.DeleteProgram(mTriProgram);
    mGl.DeleteProgram(mComposeProgram);
  }
  mTargets.clear();
  mTriProgram = mComposeProgram = 0;
  mTriVao = mTriVbo = mEmptyVao = mTexramTex = mClutTex = mDstTex = 0;
  mReady = false;
}

// The frame buffer holding a video RAM address: RGB565 render targets of
// 640x480 back to back from 0x02000000 (the game's two are the first two),
// black when made. The driver's rasteriser draws at any address; here a
// target is snapped to its buffer.
const GlRenderer::Target* GlRenderer::TargetAt(uint32_t addr)
{
  uint32_t const base = kFbBase + ((addr - kFbBase) & 0xffffff) / kFbSize * kFbSize;
  if (base != addr && mWarnedTarget != addr)
  {
    std::fprintf(stderr, "[n3d-gl] drawing at %08x, not a frame buffer start: drawn at %08x\n", addr, base);
    mWarnedTarget = addr;
  }
  auto it = mTargets.find(base);
  if (it != mTargets.end())
    return &it->second;
  Target t;
  mGl.GenTextures(1, &t.tex);
  mGl.BindTexture(GL_TEXTURE_2D_, t.tex);
  mGl.TexParameteri(GL_TEXTURE_2D_, GL_TEXTURE_MIN_FILTER_, GL_NEAREST_);
  mGl.TexParameteri(GL_TEXTURE_2D_, GL_TEXTURE_MAG_FILTER_, GL_NEAREST_);
  mGl.TexParameteri(GL_TEXTURE_2D_, GL_TEXTURE_WRAP_S_, GL_CLAMP_TO_EDGE_);
  mGl.TexParameteri(GL_TEXTURE_2D_, GL_TEXTURE_WRAP_T_, GL_CLAMP_TO_EDGE_);
  std::vector<uint16_t> black((size_t)kWidth * kHeight, 0);
  mGl.PixelStorei(GL_UNPACK_ALIGNMENT_, 2);
  mGl.TexImage2D(GL_TEXTURE_2D_, 0, (GLint_)GL_RGB565_, kWidth, kHeight, 0, GL_RGB_, GL_UNSIGNED_SHORT_5_6_5_, black.data());
  mGl.PixelStorei(GL_UNPACK_ALIGNMENT_, 4);
  mGl.GenFramebuffers(1, &t.fbo);
  mGl.BindFramebuffer(GL_FRAMEBUFFER_, t.fbo);
  mGl.FramebufferTexture2D(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D_, t.tex, 0);
  if (mGl.CheckFramebufferStatus(GL_FRAMEBUFFER_) != GL_FRAMEBUFFER_COMPLETE_)
  {
    std::fprintf(stderr, "[n3d-gl] RGB565 frame buffer %08x incomplete\n", base);
    mGl.DeleteFramebuffers(1, &t.fbo);
    mGl.DeleteTextures(1, &t.tex);
    return nullptr;
  }
  return &mTargets.emplace(base, t).first->second;
}

void GlRenderer::UploadTexram(const uint16_t* texram)
{
  if (!mReady || texram == nullptr)
    return;
  mGl.BindTexture(GL_TEXTURE_2D_ARRAY_, mTexramTex);
  mGl.PixelStorei(GL_UNPACK_ALIGNMENT_, 2);
  mGl.PixelStorei(GL_UNPACK_ROW_LENGTH_, 0);
  for (int page = 0; page < 64; page++)
    mGl.TexSubImage3D(GL_TEXTURE_2D_ARRAY_, 0, 0, 0, page, 1024, 1024, 1, GL_RED_INTEGER_, GL_UNSIGNED_SHORT_, texram + (size_t)page * 1024 * 1024);
  mGl.PixelStorei(GL_UNPACK_ALIGNMENT_, 4);
}

// 0x30's factors (see draw_triangle): the source term comes out of the shader;
// a destination factor of 0 or 1 is the GPU's, any other is the shader's.
// True when the destination has to be read.
bool GlRenderer::SetBlend(uint32_t mode)
{
  uint32_t const fd = (mode >> 5) & 31, code = fd & 15;
  bool const dstRead = mode != 0 && (code == 2 || code == 4);
  mGl.Uniform1i(mBlendLoc, (GLint_)mode);
  mGl.Uniform1i(mDstReadLoc, dstRead ? 1 : 0);
  if (mode == 0 || dstRead)
  {
    mGl.Disable(GL_BLEND_);
    return dstRead;
  }
  bool const one = (code == 8) != ((fd & 16) != 0);
  mGl.Enable(GL_BLEND_);
  mGl.BlendEquation(GL_FUNC_ADD_);
  mGl.BlendFunc(GL_ONE_, one ? GL_ONE_ : GL_ZERO_);
  return false;
}

void GlRenderer::Draw(const n3d_hw_list& list)
{
  if (!mReady)
    return;
  mGl.Disable(GL_DEPTH_TEST_);
  mGl.Disable(GL_STENCIL_TEST_);
  mGl.Disable(GL_SCISSOR_TEST_);
  mGl.Disable(GL_BLEND_);
  mGl.Disable(GL_CULL_FACE_);
  mGl.Disable(GL_DITHER_);   // on by default: it may round the RGB565 targets either way
  mGl.ColorMask(1, 1, 1, 1);
  mGl.PixelStorei(GL_UNPACK_ROW_LENGTH_, 0);
  mGl.PixelStorei(GL_UNPACK_ALIGNMENT_, 2);

  size_t const cluts = std::min<size_t>(list.cluts.size() / 256, kClutRows);
  if (cluts < list.cluts.size() / 256)
    std::fprintf(stderr, "[n3d-gl] %zu CLUTs in a frame, %d kept\n", list.cluts.size() / 256, kClutRows);
  if (cluts != 0)
  {
    mGl.BindTexture(GL_TEXTURE_2D_, mClutTex);
    mGl.TexSubImage2D(GL_TEXTURE_2D_, 0, 0, 0, 256, (GLsizei_)cluts, GL_RED_INTEGER_, GL_UNSIGNED_SHORT_, list.cluts.data());
  }
  if (!list.verts.empty())
  {
    mGl.BindBuffer(GL_ARRAY_BUFFER_, mTriVbo);
    mGl.BufferData(GL_ARRAY_BUFFER_, (GLsizeiptr_)(list.verts.size() * sizeof(n3d_hw_vertex)), list.verts.data(), GL_STREAM_DRAW_);
  }

  // The frame buffer holding a CPU-written row: the two buffers sit back to back from 0x02000000.
  auto rowTarget = [this](uint32_t addr, int& row) -> const Target*
  {
    uint32_t const base = kFbBase + ((addr - kFbBase) & 0xffffff) / kFbSize * kFbSize;
    row = (int)((addr - base) / kFbPitch);
    return TargetAt(base);
  };

  bool triState = false;
  uint32_t bound = ~0u;
  auto bindTarget = [&](uint32_t base) -> bool
  {
    if (base == bound)
      return true;
    const Target* t = TargetAt(base);
    if (t == nullptr)
      return false;
    mGl.BindFramebuffer(GL_FRAMEBUFFER_, t->fbo);
    mGl.Viewport(0, 0, kWidth, kHeight);
    bound = base;
    return true;
  };
  for (const n3d_hw_op& op : list.ops)
  {
    switch (op.type)
    {
      case n3d_hw_op::TEX:
      {
        mGl.BindTexture(GL_TEXTURE_2D_ARRAY_, mTexramTex);
        const uint8_t* src = list.data.data() + op.data;
        for (uint32_t tile = op.first, end = op.first + op.count; tile < end; )
        {
          uint32_t const layer = tile >> 10, row = tile & 1023, n = std::min(end - tile, 1024 - row);
          mGl.TexSubImage3D(GL_TEXTURE_2D_ARRAY_, 0, 0, (GLint_)row, (GLint_)layer, 1024, (GLsizei_)n, 1, GL_RED_INTEGER_, GL_UNSIGNED_SHORT_, src);
          src += (size_t)n * 2048;
          tile += n;
        }
        break;
      }
      case n3d_hw_op::FB:
      {
        const uint8_t* src = list.data.data() + op.data;
        for (uint32_t i = 0; i < op.count; )
        {
          int row = 0;
          const Target* t = rowTarget(op.target + i * kFbPitch, row);
          if (t == nullptr)
            break;
          uint32_t const n = std::min<uint32_t>(op.count - i, (uint32_t)(kHeight - row));
          mGl.BindTexture(GL_TEXTURE_2D_, t->tex);
          mGl.TexSubImage2D(GL_TEXTURE_2D_, 0, 0, row, kWidth, (GLsizei_)n, GL_RGB_, GL_UNSIGNED_SHORT_5_6_5_, src + (size_t)i * kFbPitch);
          i += n;
        }
        bound = ~0u;   // a new target was maybe made, and bound
        break;
      }
      case n3d_hw_op::FILL:
      {
        if (!bindTarget(op.target))
          break;
        mGl.Enable(GL_SCISSOR_TEST_);
        mGl.Scissor(op.x0, op.y0, op.x1 + 1 - op.x0, op.y1 + 1 - op.y0);
        mGl.ClearColor((float)((op.data >> 11) & 31) / 31.0f, (float)((op.data >> 5) & 63) / 63.0f, (float)(op.data & 31) / 31.0f, 1.0f);
        mGl.Clear(GL_COLOR_BUFFER_BIT_);
        mGl.Disable(GL_SCISSOR_TEST_);
        break;
      }
      case n3d_hw_op::TRIS:
      {
        if (!bindTarget(op.target))
          break;
        if (!triState)
        {
          mGl.UseProgram(mTriProgram);
          mGl.BindVertexArray(mTriVao);
          mGl.ActiveTexture(GL_TEXTURE0_);
          mGl.BindTexture(GL_TEXTURE_2D_ARRAY_, mTexramTex);
          mGl.ActiveTexture(GL_TEXTURE0_ + 1);
          mGl.BindTexture(GL_TEXTURE_2D_, mClutTex);
          mGl.ActiveTexture(GL_TEXTURE0_);
          triState = true;
        }
        if (SetBlend(op.data) && op.x0 <= op.x1 && op.y0 <= op.y1)
        {
          // what the primitive covers, as it is before it is drawn
          mGl.ActiveTexture(GL_TEXTURE0_ + 2);
          mGl.BindTexture(GL_TEXTURE_2D_, mDstTex);
          mGl.CopyTexSubImage2D(GL_TEXTURE_2D_, 0, op.x0, op.y0, op.x0, op.y0, op.x1 + 1 - op.x0, op.y1 + 1 - op.y0);
          mGl.ActiveTexture(GL_TEXTURE0_);
        }
        mGl.DrawArrays(GL_TRIANGLES_, (GLint_)op.first, (GLsizei_)op.count);
        break;
      }
    }
  }
  mGl.Disable(GL_BLEND_);
  mGl.PixelStorei(GL_UNPACK_ALIGNMENT_, 4);
}

void GlRenderer::ReadBack(uint16_t* fbram)
{
  if (!mReady || fbram == nullptr)
    return;
  GLint_ previous = 0;
  mGl.GetIntegerv(GL_FRAMEBUFFER_BINDING_, &previous);
  // RGBA8: the one read format GLES guarantees. 5 and 6 bits survive the round trip.
  std::vector<uint8_t> rgba((size_t)kWidth * kHeight * 4);
  for (uint32_t i = 0; i < 2; i++)
  {
    const Target* t = TargetAt(kFbBase + i * kFbSize);
    if (t == nullptr)
      continue;
    mGl.BindFramebuffer(GL_FRAMEBUFFER_, t->fbo);
    mGl.ReadPixels(0, 0, kWidth, kHeight, GL_RGBA_, GL_UNSIGNED_BYTE_, rgba.data());
    uint16_t* const out = fbram + i * kFbSize / 2;
    for (size_t p = 0; p < (size_t)kWidth * kHeight; p++)
    {
      const uint8_t* c = &rgba[p * 4];
      out[p] = (uint16_t)((c[0] * 31 + 127) / 255 << 11 | (c[1] * 63 + 127) / 255 << 5 | (c[2] * 31 + 127) / 255);
    }
  }
  mGl.BindFramebuffer(GL_FRAMEBUFFER_, (GLuint_)previous);
}

void GlRenderer::Render(const n3d_hw_list& list, uint32_t displayBase, uint32_t colorKey, uintptr_t fbo)
{
  if (!mReady)
    return;
  Draw(list);
  uint32_t const off = (displayBase - kFbBase) & 0xffffff, first = kFbBase + off / kFbSize * kFbSize;
  const Target* shown = TargetAt(first);
  const Target* next = TargetAt(first + kFbSize);
  mGl.BindFramebuffer(GL_FRAMEBUFFER_, (GLuint_)fbo);
  mGl.Viewport(0, 0, kWidth, kHeight);
  if (shown != nullptr && next != nullptr)
  {
    mGl.UseProgram(mComposeProgram);
    mGl.Uniform1i(mShiftLoc, (GLint_)(off % kFbSize / 2));
    mGl.Uniform1i(mKeyLoc, (colorKey & 0x10000) ? (GLint_)(colorKey & 0xffff) : -1);
    mGl.ActiveTexture(GL_TEXTURE0_ + 1);
    mGl.BindTexture(GL_TEXTURE_2D_, next->tex);
    mGl.ActiveTexture(GL_TEXTURE0_);
    mGl.BindTexture(GL_TEXTURE_2D_, shown->tex);
    mGl.BindVertexArray(mEmptyVao);
    mGl.DrawArrays(GL_TRIANGLES_, 0, 3);
  }
  mGl.BindVertexArray(0);
  mGl.UseProgram(0);

  // Hand the frame over once the GPU has drawn it (see the System 23 core:
  // the frontend's frame delay cannot see GPU time, and the next frame's
  // uploads must not stall on textures still being read).
  if (void* const fence = mGl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE_, 0))
  {
    mGl.ClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT_, 100000000ull);   // 100 ms
    mGl.DeleteSync(fence);
  }
}
