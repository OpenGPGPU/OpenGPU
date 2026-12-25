#!/usr/bin/env bash
# Build an isolated, small storage-and-texture-enabled ARTI/QEMU model. Never modify QEMU inputs.
set -euo pipefail
repo_dir="$(cd "$(dirname "$0")/.." && pwd)"
python3 -B "$repo_dir/scripts/arti_flashsim.py" --check-env
if [ "$#" -ne 3 ]; then
  echo "usage: $0 /path/to/qemu-build /path/to/qemu-source /path/to/arti-generated/embedded" >&2
  exit 2
fi
qemu_build="$(cd "$1" && pwd)"
qemu_source="$(cd "$2" && pwd)"
wrapper="$(cd "$3" && pwd)"
for file in "$qemu_build/build.ninja" "$qemu_source/hw/misc/libarti_rtl_model.a" \
            "$wrapper/arti_rtl_model.h"; do
  [ -f "$file" ] || { echo "missing prerequisite: $file" >&2; exit 1; }
done
for cmd in sbt c++ ninja ar python3; do
  command -v "$cmd" >/dev/null || { echo "missing prerequisite: $cmd" >&2; exit 1; }
done
model_feature="${ARTI_STORAGE_ATOMICS:-0}"
if [[ "$model_feature" != 0 && "$model_feature" != 1 ]]; then
  echo 'ARTI_STORAGE_ATOMICS must be 0 or 1' >&2; exit 2
fi
model_arg=""
if [[ "$model_feature" = 1 ]]; then model_arg=" storage-atomics"; fi
mkdir -p "$repo_dir/.artifacts"
run_dir="$(mktemp -d "$repo_dir/.artifacts/compute-resources-model.XXXXXX")"
printf 'Artifacts: %s\n' "$run_dir"
(cd "$repo_dir" && sbt -J-Xmx4G -J-XX:ActiveProcessorCount=2 \
  'set Compile / unmanagedSources += baseDirectory.value / "scripts" / "EmitComputeResourcesArti.scala"' \
  "runMain opengpu.elaboration.EmitComputeResourcesArti $run_dir/rtl$model_arg")
python3 -B "$repo_dir/scripts/build_arti_compute_flashsim.py" --run-dir "$run_dir" \
    --qemu-build "$qemu_build" --embedded "$wrapper" --qemu-source "$qemu_source"
printf 'Isolated QEMU: %s/qemu-system-aarch64\n' "$run_dir"
