/*
 * gl-idvs: the draws of idvs/cases.txt through GLES 3.1 (panfrost gallium),
 * one draw of 3 vertices per case into a 64x64 RGBA8 framebuffer object,
 * each case flushed on its own. Counterpart of pvk-idvs (PanVK): run both
 * under pandecode and compare the MALLOC_VERTEX jobs (compare-idvs.sh).
 *
 *   gl-idvs <idvs-dir>
 *
 * The shaders are idvs/cN.{vert,frag} without a #version line.
 *
 * SPDX-License-Identifier: MIT
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>

static void
die(const char *what)
{
   fprintf(stderr, "gl-idvs: %s failed (EGL 0x%x, GL 0x%x)\n", what,
           eglGetError(), glGetError());
   exit(1);
}

static char *
slurp(const char *dir, const char *name)
{
   char path[512];
   snprintf(path, sizeof(path), "%s/%s", dir, name);
   FILE *f = fopen(path, "rb");
   if (!f)
      die(path);
   fseek(f, 0, SEEK_END);
   long n = ftell(f);
   fseek(f, 0, SEEK_SET);
   char *s = calloc(1, n + 1);
   if (fread(s, 1, n, f) != (size_t)n)
      die(path);
   fclose(f);
   return s;
}

static GLuint
compile(GLenum type, const char *body)
{
   const char *src[2] = {
      "#version 310 es\n"
      "precision highp float;\n"
      "precision highp int;\n"
      "#define VID gl_VertexID\n",
      body,
   };
   GLuint s = glCreateShader(type);
   glShaderSource(s, 2, src, NULL);
   glCompileShader(s);
   GLint ok;
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      char log[2048];
      glGetShaderInfoLog(s, sizeof(log), NULL, log);
      fprintf(stderr, "%s\n", log);
      die("glCompileShader");
   }
   return s;
}

int
main(int argc, char **argv)
{
   const char *dir = argc > 1 ? argv[1] : "idvs";

   EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,
                                          EGL_DEFAULT_DISPLAY, NULL);
   EGLint major, minor;
   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor))
      die("eglInitialize");
   if (!eglBindAPI(EGL_OPENGL_ES_API))
      die("eglBindAPI");
   static const EGLint ctx_attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3,
                                     EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE};
   EGLContext ctx =
      eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctx_attr);
   if (ctx == EGL_NO_CONTEXT ||
       !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
      die("eglCreateContext");
   printf("renderer: %s\n", glGetString(GL_RENDERER));

   GLuint tex, fbo, vao;
   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
   glGenFramebuffers(1, &fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                          tex, 0);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      die("framebuffer");
   glGenVertexArrays(1, &vao);
   glBindVertexArray(vao);
   glViewport(0, 0, 64, 64);

   char *cases = slurp(dir, "cases.txt");
   for (char *line = strtok(cases, "\n"); line; line = strtok(NULL, "\n")) {
      char name[16], topo[16];
      if (line[0] == '#' || sscanf(line, "%15s %15s", name, topo) != 2)
         continue;

      char vs_name[32], fs_name[32];
      snprintf(vs_name, sizeof(vs_name), "%s.vert", name);
      snprintf(fs_name, sizeof(fs_name), "%s.frag", name);
      char *vs_src = slurp(dir, vs_name);
      char *fs_src = slurp(dir, fs_name);

      GLuint prog = glCreateProgram();
      glAttachShader(prog, compile(GL_VERTEX_SHADER, vs_src));
      glAttachShader(prog, compile(GL_FRAGMENT_SHADER, fs_src));
      glLinkProgram(prog);
      GLint ok;
      glGetProgramiv(prog, GL_LINK_STATUS, &ok);
      if (!ok)
         die("glLinkProgram");

      GLenum mode = !strcmp(topo, "points") ? GL_POINTS
                    : !strcmp(topo, "lines") ? GL_LINES
                                             : GL_TRIANGLES;
      glUseProgram(prog);
      glClearColor(0, 0, 0, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      glDrawArrays(mode, 0, mode == GL_LINES ? 2 : 3);
      glFinish();
      printf("%s: %s drawn (GL error 0x%x)\n", name, topo, glGetError());
      free(vs_src);
      free(fs_src);
   }

   eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(dpy, ctx);
   eglTerminate(dpy);
   printf("gl-idvs: OK\n");
   return 0;
}
