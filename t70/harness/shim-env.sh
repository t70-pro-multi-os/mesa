# Source this:   . shim-env.sh <builddir>
#
# Sets the environment that makes PanVK of <builddir> run on the panfrost
# noop drm-shim posing as the T70 Pro's Mali-G57 (GPU id 0x9093, Valhall v9,
# Job Manager). The shim does NOT execute GPU work: readbacks are zero and
# queries never complete. Other ids for comparison: PAN_GPU_ID=7212 (G52, v7,
# JM Bifrost), PAN_GPU_ID=a867 (G610, v10, CSF).
#
# LD_PRELOAD is NOT exported (it would also load into gcc, git, ...). Run
# programs as:   shim <program> [args]
_b=$(readlink -f "${1:?usage: . shim-env.sh <builddir>}")
export SHIM_LIB=$_b/src/panfrost/drm-shim/libpanfrost_noop_drm_shim.so
export VK_ICD_FILENAMES=$_b/src/panfrost/vulkan/panfrost_devenv_icd.aarch64.json
export VK_DRIVER_FILES=$VK_ICD_FILENAMES
export VK_LOADER_LAYERS_DISABLE='~implicit~'
export PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1
export PAN_GPU_ID=${PAN_GPU_ID:-9093}
export MESA_SHADER_CACHE_DISABLE=true
unset _b
for _f in "$SHIM_LIB" "$VK_ICD_FILENAMES"; do
   [ -e "$_f" ] || echo "shim-env.sh: missing $_f (build first)" >&2
done
unset _f
shim() { LD_PRELOAD=$SHIM_LIB "$@"; }
