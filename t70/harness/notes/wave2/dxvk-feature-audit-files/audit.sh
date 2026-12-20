# bash audit.sh <base builddir> <tip builddir>: the PanVK feature audit of
# codex-dxvk-feature-audit.md (writes vulkaninfo/ and tables.md here). The
# builds it was made with, integration-all and dxvk-feature-audit of the old
# harness area, are gone; give two build.sh builds instead.
N=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)
R=$(cd "$N/../../.." && pwd)
B=${1:?usage: audit.sh <base builddir> <tip builddir>}
T=${2:?usage: audit.sh <base builddir> <tip builddir>}
python3 "$R/smoke/panvk-feature-audit.py" \
  --config base:$B:minor=5 --config base+gs:$B:minor=5:gs \
  --config tip-uapi1.1:$T --config tip:$T:minor=5 --config tip+gs:$T:minor=5:gs \
  --config v10:$T:gpu=a867 \
  --profiles-dir $N/profiles --detail base+gs --detail tip+gs --save-json $N/vulkaninfo --markdown $N/tables.md
echo rc=$?
