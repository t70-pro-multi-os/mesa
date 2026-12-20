/* Print the GL(ES) implementation a surfaceless EGL display gives us. Used
 * to check that Zink accepts PanVK on v9 under the drm-shim. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

int
main(int argc, char **argv)
{
   bool gl = argc > 1 && !strcmp(argv[1], "gl");
   PFNEGLGETPLATFORMDISPLAYEXTPROC get_display =
      (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
   if (!get_display) {
      fprintf(stderr, "eglGetPlatformDisplayEXT unavailable\n");
      return 1;
   }
   EGLDisplay dpy =
      get_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
   EGLint major, minor;
   if (!eglInitialize(dpy, &major, &minor)) {
      fprintf(stderr, "eglInitialize failed\n");
      return 1;
   }
   if (!eglBindAPI(gl ? EGL_OPENGL_API : EGL_OPENGL_ES_API)) {
      fprintf(stderr, "eglBindAPI failed: 0x%x\n", eglGetError());
      return 1;
   }
   const EGLint ctx_attrs[] = {
      EGL_CONTEXT_MAJOR_VERSION, gl ? 3 : 2,
      EGL_CONTEXT_MINOR_VERSION, 0,
      EGL_NONE,
   };
   EGLContext ctx =
      eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctx_attrs);
   if (ctx == EGL_NO_CONTEXT) {
      const EGLint fallback[] = {EGL_NONE};
      ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, fallback);
   }
   if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE,
                                                EGL_NO_SURFACE, ctx)) {
      fprintf(stderr, "context creation failed: 0x%x\n", eglGetError());
      return 1;
   }
   printf("EGL %d.%d\nGL_VENDOR: %s\nGL_RENDERER: %s\nGL_VERSION: %s\n"
          "GL_SHADING_LANGUAGE_VERSION: %s\n",
          major, minor, glGetString(GL_VENDOR), glGetString(GL_RENDERER),
          glGetString(GL_VERSION), glGetString(GL_SHADING_LANGUAGE_VERSION));
   printf("EGL_EXTENSIONS: %s\n", eglQueryString(dpy, EGL_EXTENSIONS));
   const GLubyte *extensions = glGetString(GL_EXTENSIONS);
   if (extensions) {
      printf("GL_EXTENSIONS: %s\n", extensions);
   } else {
      (void)glGetError();
      typedef const GLubyte *(GL_APIENTRYP get_string_i)(GLenum, GLuint);
      get_string_i get_extension = (get_string_i)eglGetProcAddress("glGetStringi");
      GLint count = 0;
      glGetIntegerv(0x821D, &count); /* GL_NUM_EXTENSIONS */
      if (!get_extension || glGetError() != GL_NO_ERROR) {
         fprintf(stderr, "GL extension enumeration failed\n");
         return 2;
      }
      printf("GL_EXTENSIONS:");
      for (GLint i = 0; i < count; ++i)
         printf(" %s", get_extension(GL_EXTENSIONS, i));
      putchar(10);
   }
   /* Limits Mesa's version computation reads (src/mesa/main/version.c);
    * -1 = the enum does not exist in this context. */
   static const struct {
      const char *name;
      GLenum pname;
   } limits[] = {
      {"MAX_TEXTURE_SIZE", 0x0D33},
      {"MAX_RENDERBUFFER_SIZE", 0x84E8},
      {"MAX_CUBE_MAP_TEXTURE_SIZE", 0x851C},
      {"MAX_3D_TEXTURE_SIZE", 0x8073},
      {"MAX_ARRAY_TEXTURE_LAYERS", 0x88FF},
      {"MAX_COLOR_ATTACHMENTS", 0x8CDF},
      {"MAX_SAMPLES", 0x8D57},
      {"MAX_VERTEX_ATTRIB_STRIDE", 0x82E5},
      {"MAX_VERTEX_UNIFORM_BLOCKS", 0x8A2B},
      {"MAX_VERTEX_TEXTURE_IMAGE_UNITS", 0x8B4C},
      {"MAX_COMPUTE_WORK_GROUP_INVOCATIONS", 0x90EB},
      {"MAX_VIEWPORTS", 0x825B},
      {"MAX_TRANSFORM_FEEDBACK_BUFFERS", 0x8E70},
      {"MAX_GEOMETRY_SHADER_INVOCATIONS", 0x8E5A},
      {"MAX_PATCH_VERTICES", 0x8E7D},
      {"MAX_CLIP_DISTANCES", 0x0D32},
   };
   for (unsigned i = 0; i < sizeof(limits) / sizeof(limits[0]); ++i) {
      GLint value = -1;
      (void)glGetError();
      glGetIntegerv(limits[i].pname, &value);
      if (glGetError() != GL_NO_ERROR)
         value = -1;
      printf("limit %s: %d\n", limits[i].name, value);
   }
   GLuint framebuffer, color;
   glGenFramebuffers(1, &framebuffer);
   glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
   glGenRenderbuffers(1, &color);
   glBindRenderbuffer(GL_RENDERBUFFER, color);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA4, 4, 4);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                             GL_RENDERBUFFER, color);
   GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   if (status != GL_FRAMEBUFFER_COMPLETE) {
      fprintf(stderr, "FBO incomplete: 0x%x\n", status);
      return 3;
   }
   glClearColor(1, 0, 0, 1);
   glClear(GL_COLOR_BUFFER_BIT);
   glFinish();
   GLenum error = glGetError();
   if (error != GL_NO_ERROR) {
      fprintf(stderr, "FBO smoke GL error: 0x%x\n", error);
      return 4;
   }
   puts("FBO smoke: OK");
   glDeleteFramebuffers(1, &framebuffer);
   glDeleteRenderbuffers(1, &color);
   eglTerminate(dpy);
   return 0;
}
