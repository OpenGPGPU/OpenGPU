#!/usr/bin/env bash
# Build a private, small counter-enabled RTL/QEMU model and matching device tree.
set -euo pipefail
repo_dir="$(cd "$(dirname "$0")/.." && pwd)"
python3 -B "$repo_dir/scripts/arti_flashsim.py" --check-env
if [ "$#" -ne 2 ]; then
    echo "usage: $0 /path/to/qemu-build /path/to/arti-generated/embedded" >&2
    exit 2
fi
qemu_build="$(cd "$1" && pwd)"
wrapper="$(cd "$2" && pwd)"
arti_work="${ARTI_WORK:-$repo_dir/../arti-work}"
firmware="${QEMU_FW_DIR:-$arti_work/qemu-pc-bios}"
dtc="${DTC:-$arti_work/arti-linux-build/scripts/dtc/dtc}"
resources="${ARTI_COUNTER_RESOURCES:-0}"
[ "$resources" = "0" ] || [ "$resources" = "1" ] || {
    echo 'ARTI_COUNTER_RESOURCES must be 0 or 1' >&2; exit 2;
}
for file in "$qemu_build/build.ninja" \
            "$wrapper/arti_rtl_model.h" "$firmware/efi-virtio.rom" "$dtc"; do
    [ -f "$file" ] || { echo "missing prerequisite: $file" >&2; exit 1; }
done
for cmd in sbt c++ ar ninja python3; do
    command -v "$cmd" >/dev/null || { echo "missing prerequisite: $cmd" >&2; exit 1; }
done
artifact_root="${ARTI_COUNTER_ARTIFACTS:-$repo_dir/.artifacts/arti-counter-model}"
mkdir -p "$artifact_root"
artifact_root="$(cd "$artifact_root" && pwd)"
run_dir="$(mktemp -d "$artifact_root/counter.XXXXXX")"
printf 'Artifacts: %s\n' "$run_dir"
resource_option=""
[ "$resources" = "0" ] || resource_option="--compute-resources"
(cd "$repo_dir" && sbt -J-Xms512m -J-Xmx4G -J-XX:ActiveProcessorCount=2 \
    "runMain opengpu.elaboration.EmitGpuTop $run_dir/rtl --width 16 --height 16 --compute-units 1 --cu-lanes 4 --cu-warps 2 --memory-axi-data-bytes 8 --atomic-counters $resource_option")
python3 -B "$repo_dir/scripts/build_arti_compute_flashsim.py" --run-dir "$run_dir" \
    --qemu-build "$qemu_build" --embedded "$wrapper"
"$run_dir/qemu-system-aarch64" -machine "virt,dumpdtb=$run_dir/original.dtb" \
    -accel tcg -cpu cortex-a53 -m 512M -L "$firmware" -display none -monitor none -serial none
python3 "$repo_dir/scripts/set_arti_guest_extent.py" "$run_dir/original.dtb" "$run_dir/guest.dtb" \
    --width 16 --height 16 --stride 64 --dtc "$dtc"
printf 'Isolated QEMU: %s/qemu-system-aarch64\nMatching DTB: %s/guest.dtb\n' "$run_dir" "$run_dir"
