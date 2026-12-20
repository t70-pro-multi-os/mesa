# Source this:   . shim-gl-env.sh <builddir>
#
# shim-env.sh (SHIM_LIB, PAN_GPU_ID, MESA_SHADER_CACHE_DISABLE, `shim <cmd>`)
# plus what makes an EGL/GLES program use the panfrost gallium driver of
# <builddir> instead of the system Mesa:
#   __EGL_VENDOR_LIBRARY_FILENAMES  the build's libEGL_mesa (glvnd build), so
#                                   libglvnd never loads the system vendor
#   LD_LIBRARY_PATH                 the build's libgallium (and libEGL /
#                                   libGLESv2 of a non-glvnd build)
#   DRIRC_CONFIGDIR                 the driconf files of the build's source
#                                   tree (meson-info; MESA_SRC, default
#                                   ~/src/mesa, if the build has none)
#   EGL_PLATFORM=surfaceless
# Check with `shim ~/work/mesa-harness/bin/smoke/gles-smoke --info` (built by
# smoke/build-gl.sh): the "driver:" line must be the libgallium of <builddir>.
_gb=$(readlink -f "${1:?usage: . shim-gl-env.sh <builddir>}")
# shellcheck disable=SC1091
. "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/shim-env.sh" "$_gb"
_gs=$(sed -n 's/.*"source": *"\([^"]*\)".*/\1/p' "$_gb/meson-info/meson-info.json" 2>/dev/null | head -1)
[ -n "$_gs" ] || _gs=${MESA_SRC:-$HOME/src/mesa}
if [ -e "$_gb/src/egl/devenv_glvnd_egl.json" ]; then
   export __EGL_VENDOR_LIBRARY_FILENAMES=$_gb/src/egl/devenv_glvnd_egl.json
else
   unset __EGL_VENDOR_LIBRARY_FILENAMES
fi
export LD_LIBRARY_PATH=$_gb/src/gallium/targets/dri:$_gb/src/egl:$_gb/src/mapi/es2api${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
export DRIRC_CONFIGDIR=$_gs/src/util:$_gs/src/gallium/drivers/panfrost
export EGL_PLATFORM=surfaceless
export GL_BUILD_DIR=$_gb
[ -e "$_gb/src/gallium/targets/dri" ] || echo "shim-gl-env.sh: $_gb has no gallium driver (build first)" >&2
unset _gb _gs
