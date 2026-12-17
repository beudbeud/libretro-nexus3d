// Nexus 3D libretro core - hardware (GL 3.3 core / GLES 3.0) VRENDER backend.
//
// Replays the driver's per-frame list (misc/n3dhw.h) on the GPU: the texture
// RAM lives in a 64-layer integer texture in its own tiled layout, the 3D
// engine's two buffers are RGB565 render targets, and the one on show, under
// the RGB layer the CPU writes, is converted to the frontend's framebuffer the way the software path's
// palette does (5/6-bit to 8-bit by bit replication). The triangles are
// shaded with draw_triangle's integer maths. Every GL entrypoint is resolved
// through the frontend: no GL library linked.
//
// Copyright (C) 2026 Recalbox. GPLv2, see LICENSE.
#pragma once

#include <cstdint>

#include "misc/n3dhw.h"

typedef void (*N3DGlProc)();
typedef N3DGlProc (*N3DGlGetProc)(const char* sym);

class GlRenderer
{
  public:
    bool Init(N3DGlGetProc getProc, bool gles);
    void Shutdown(bool contextAlive);
    //! The whole texture RAM (64 pages of 1024 x 1024 words) and RGB layer (960 rows of 640 words).
    void UploadAll(const uint16_t* texram, const uint16_t* rgbram);
    //! Replay a frame's list, then show in fbo (640x480) the RGB layer at displayBase, and the 3D
    //! target showTarget where it holds colorKey (bit 16 on).
    void Render(const n3d_hw_list& list, uint32_t displayBase, uint32_t colorKey, uint32_t showTarget, uintptr_t fbo);
    //! Replay a list without showing anything (a save state wants what it drew).
    void Draw(const n3d_hw_list& list);
    //! The two 3D targets, one after the other, RGB565.
    void ReadBack(uint16_t* targets);
    [[nodiscard]] bool Ready() const { return mReady; }

  private:
    using GLenum_ = unsigned; using GLuint_ = unsigned; using GLint_ = int;
    using GLsizei_ = int; using GLchar_ = char; using GLboolean_ = unsigned char;
    using GLbitfield_ = unsigned; using GLsizeiptr_ = long; using GLfloat_ = float;
    struct Api
    {
      void (*Clear)(GLbitfield_);
      void (*ClearColor)(GLfloat_, GLfloat_, GLfloat_, GLfloat_);
      void (*Viewport)(GLint_, GLint_, GLsizei_, GLsizei_);
      void (*Scissor)(GLint_, GLint_, GLsizei_, GLsizei_);
      void (*Enable)(GLenum_);
      void (*Disable)(GLenum_);
      void (*BlendFunc)(GLenum_, GLenum_);
      void (*BlendEquation)(GLenum_);
      void (*ColorMask)(GLboolean_, GLboolean_, GLboolean_, GLboolean_);
      GLenum_ (*GetError)();
      void* (*FenceSync)(GLenum_, GLbitfield_);
      GLenum_ (*ClientWaitSync)(void*, GLbitfield_, unsigned long long);
      void (*DeleteSync)(void*);
      void (*GenTextures)(GLsizei_, GLuint_*);
      void (*DeleteTextures)(GLsizei_, const GLuint_*);
      void (*BindTexture)(GLenum_, GLuint_);
      void (*ActiveTexture)(GLenum_);
      void (*TexImage2D)(GLenum_, GLint_, GLint_, GLsizei_, GLsizei_, GLint_, GLenum_, GLenum_, const void*);
      void (*TexSubImage2D)(GLenum_, GLint_, GLint_, GLint_, GLsizei_, GLsizei_, GLenum_, GLenum_, const void*);
      void (*TexImage3D)(GLenum_, GLint_, GLint_, GLsizei_, GLsizei_, GLsizei_, GLint_, GLenum_, GLenum_, const void*);
      void (*TexSubImage3D)(GLenum_, GLint_, GLint_, GLint_, GLint_, GLsizei_, GLsizei_, GLsizei_, GLenum_, GLenum_, const void*);
      void (*TexParameteri)(GLenum_, GLenum_, GLint_);
      void (*CopyTexSubImage2D)(GLenum_, GLint_, GLint_, GLint_, GLint_, GLint_, GLsizei_, GLsizei_);
      void (*PixelStorei)(GLenum_, GLint_);
      GLuint_ (*CreateShader)(GLenum_);
      void (*ShaderSource)(GLuint_, GLsizei_, const GLchar_* const*, const GLint_*);
      void (*CompileShader)(GLuint_);
      void (*GetShaderiv)(GLuint_, GLenum_, GLint_*);
      void (*GetShaderInfoLog)(GLuint_, GLsizei_, GLsizei_*, GLchar_*);
      void (*DeleteShader)(GLuint_);
      GLuint_ (*CreateProgram)();
      void (*AttachShader)(GLuint_, GLuint_);
      void (*LinkProgram)(GLuint_);
      void (*GetProgramiv)(GLuint_, GLenum_, GLint_*);
      void (*GetProgramInfoLog)(GLuint_, GLsizei_, GLsizei_*, GLchar_*);
      void (*UseProgram)(GLuint_);
      void (*DeleteProgram)(GLuint_);
      GLint_ (*GetUniformLocation)(GLuint_, const GLchar_*);
      void (*Uniform1i)(GLint_, GLint_);
      void (*GenVertexArrays)(GLsizei_, GLuint_*);
      void (*BindVertexArray)(GLuint_);
      void (*DeleteVertexArrays)(GLsizei_, const GLuint_*);
      void (*GenBuffers)(GLsizei_, GLuint_*);
      void (*BindBuffer)(GLenum_, GLuint_);
      void (*BufferData)(GLenum_, GLsizeiptr_, const void*, GLenum_);
      void (*DeleteBuffers)(GLsizei_, const GLuint_*);
      void (*VertexAttribPointer)(GLuint_, GLint_, GLenum_, GLboolean_, GLsizei_, const void*);
      void (*VertexAttribIPointer)(GLuint_, GLint_, GLenum_, GLsizei_, const void*);
      void (*EnableVertexAttribArray)(GLuint_);
      void (*DrawArrays)(GLenum_, GLint_, GLsizei_);
      void (*BindFramebuffer)(GLenum_, GLuint_);
      void (*GenFramebuffers)(GLsizei_, GLuint_*);
      void (*DeleteFramebuffers)(GLsizei_, const GLuint_*);
      void (*FramebufferTexture2D)(GLenum_, GLenum_, GLenum_, GLuint_, GLint_);
      GLenum_ (*CheckFramebufferStatus)(GLenum_);
      void (*ReadPixels)(GLint_, GLint_, GLsizei_, GLsizei_, GLenum_, GLenum_, void*);
      void (*GetIntegerv)(GLenum_, GLint_*);
    };
    struct Target { GLuint_ tex = 0, fbo = 0; };

    Api mGl = {};
    bool mReady = false;
    bool mGles = false;
    GLuint_ mTriProgram = 0, mComposeProgram = 0;
    GLint_ mBlendLoc = -1, mDstReadLoc = -1, mShiftLoc = -1, mKeyLoc = -1;
    GLuint_ mTriVao = 0, mTriVbo = 0, mEmptyVao = 0;
    GLuint_ mTexramTex = 0, mClutTex = 0, mDstTex = 0, mRgbTex = 0;
    Target mTargets[2];

    bool LoadEntrypoints(N3DGlGetProc getProc);
    GLuint_ CompileProgram(const char* vs, const char* fs);
    bool MakeTargets();
    bool SetBlend(uint32_t mode);
};
