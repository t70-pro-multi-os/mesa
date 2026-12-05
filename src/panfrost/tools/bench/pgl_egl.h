/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/* Surfaceless EGL + GLES context with KHR_debug output, shared by the GL
 * measurement programs. The driver reports its shader statistics and its
 * performance warnings (perf_debug in panfrost) as debug messages, so a debug
 * context gives both without parsing stderr.
 */

#ifndef PGL_EGL_H
#define PGL_EGL_H

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>

struct pgl_egl {
   EGLDisplay dpy;
   EGLContext ctx;
};

static inline void
pgl_die(const char *what)
{
   fprintf(stderr, "%s failed (EGL 0x%x, GL 0x%x)\n", what, eglGetError(),
           glGetError());
   exit(1);
}

/* Creates a GLES major.minor debug context and makes it current. Returns
 * false if the driver does not offer that version. */
static inline bool
pgl_egl_init(struct pgl_egl *e, int major, int minor, GLDEBUGPROCKHR callback,
             void *data)
{
   EGLint emaj, emin;

   e->dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,
                                  EGL_DEFAULT_DISPLAY, NULL);
   if (e->dpy == EGL_NO_DISPLAY || !eglInitialize(e->dpy, &emaj, &emin))
      pgl_die("eglInitialize");
   if (!eglBindAPI(EGL_OPENGL_ES_API))
      pgl_die("eglBindAPI");

   const EGLint attr[] = {
      EGL_CONTEXT_MAJOR_VERSION, major,
      EGL_CONTEXT_MINOR_VERSION, minor,
      EGL_CONTEXT_OPENGL_DEBUG, callback ? EGL_TRUE : EGL_FALSE,
      EGL_NONE,
   };
   e->ctx = eglCreateContext(e->dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attr);
   if (e->ctx == EGL_NO_CONTEXT)
      return false;
   if (!eglMakeCurrent(e->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, e->ctx))
      pgl_die("eglMakeCurrent");

   if (callback) {
      PFNGLDEBUGMESSAGECALLBACKKHRPROC set_callback =
         (PFNGLDEBUGMESSAGECALLBACKKHRPROC)eglGetProcAddress(
            "glDebugMessageCallbackKHR");
      PFNGLDEBUGMESSAGECONTROLKHRPROC control =
         (PFNGLDEBUGMESSAGECONTROLKHRPROC)eglGetProcAddress(
            "glDebugMessageControlKHR");
      if (!set_callback || !control)
         pgl_die("KHR_debug");

      glEnable(GL_DEBUG_OUTPUT_KHR);
      glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR);
      control(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_TRUE);
      set_callback(callback, data);
   }

   return true;
}

static inline void
pgl_egl_finish(struct pgl_egl *e)
{
   eglMakeCurrent(e->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(e->dpy, e->ctx);
   eglTerminate(e->dpy);
}

#endif
