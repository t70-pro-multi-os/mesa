#!/bin/bash
# Add the job ordering round (device/hw-round.sh, device/HW-ROUND.md and the
# test programs of this folder) to a driver folder of the device bundle, as
# made by device-driver.sh:
#
#   install-round.sh ~/out/panvk-device-tests/drivers/<name>
#
# The programs come from build.sh, built into ~/work/mesa-harness/bin/hw-hardening.
set -euo pipefail
H=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
HB=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}/bin/hw-hardening
DST=${1:?usage: install-round.sh <driver folder of the bundle>}
[ -f "$DST/panfrost_icd.json" ] || { echo "no $DST/panfrost_icd.json" >&2; exit 2; }
"$H/build.sh" "$HB" > /dev/null
mkdir -p "$DST/hw/idvs"
cp "$H/device/hw-round.sh" "$H/device/HW-ROUND.md" "$DST/"
chmod +x "$DST/hw-round.sh"
for p in pvk-resubmit pvk-idvs pan-params; do
   strip -o "$DST/hw/$p" "$HB/$p"
done
cp "$HB"/idvs/*.spv "$H/idvs/cases.txt" "$DST/hw/idvs/"
du -sh "$DST/hw"
