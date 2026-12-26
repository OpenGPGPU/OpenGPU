# Local qualification environment

This file records the host toolchain and artifact layout used by the Codex
sessions to build the shared Verilator owner model and run the native/Mesa
qualification scripts. Use it before searching the machine for tools.

## Host toolchain (macOS arm64)

| Tool | Path / version |
|---|---|
| Verilator | `/opt/homebrew/Cellar/verilator/5.050/bin/verilator` — Verilator 5.050 |
| GNU Make | `/usr/bin/make` — GNU Make 3.81 |
| C/C++ compiler | `clang` / `clang++` — Apple clang 16.0.0 (Command Line Tools) |
| Java | `/opt/homebrew/opt/openjdk@21/bin/java` — OpenJDK 21.0.7 |
| sbt | `sbt` runner 2.0.4; the build uses sbt 1.10.7 from `project/build.properties` |
| Python | `python3` 3.14 |
| firtool | `~/Library/Caches/org.chipsalliance.llvm-firtool/1.158.0/bin/firtool` |

Chisel 7.15.0 (`build.sbt`) resolves firtool through
`org.chipsalliance.llvm-firtool` and caches it under
`~/Library/Caches/org.chipsalliance.llvm-firtool/<version>/bin/firtool`.
Version `1.158.0` is the one used by the recent sessions. A working copy also
exists at
`.artifacts/worktrees/p22-sampler-array-model/.artifacts/chisel-firtool-1.158.0/firtool`.

### AddressSanitizer on macOS arm64

On macOS 27.2.1 the Apple Clang 16.0.0 ASan runtime aborts before
`main` even for an empty C program. Its shadow memory setup re-enters
the allocator through dyld. LLVM 23.1.8 includes the
[Darwin fix](https://github.com/llvm/llvm-project/pull/182943).
Use the same LLVM installation to compile and link the sanitized tests.
Set `LLVM_BIN` to its binary directory. The local installation uses
`$HOME/.local/opt/opengpu-asan/llvm-23.1.8/bin`.

```sh
(
  export CC="$LLVM_BIN/clang" CXX="$LLVM_BIN/clang++" OPENGPU_TEST_SANITIZERS=1
  python3 -B scripts/test_compute_indirect_capture.py &&
  python3 -B scripts/test_compute_host.py --image-float-stage
)
```

Both CPU fixtures passed with ASan and UBSan enabled. The indirect
fixture also passed with Apple Clang 16 without sanitizers.

## Repository dependencies

- Mesa source: `depends/mesa` — pinned Mesa 22.3.6, base commit
  `234055882d7a25f843369c1022a1f5ed149b90cd`.
- Mesa build: `depends/mesa-build`.
- ARM64 sysroot (DRM/UAPI headers and libs): `depends/aarch64-root`.
- SRAM submodule: `depends/asap7_sram_0p0` at `9f5af093`.
- Pinned Mesa capability/compiler patches: `scripts/patches/mesa-22.3.6-*.patch`,
  applied by `scripts/apply_mesa_gles_uniform_patch.py` and
  `scripts/apply_mesa_uniform_index_patch.py`.
- Producer/qualification container image: `gpu-gtk-ci-check-full`
  (local id `sha256:45f7cba3a9a8042cd6e0a285d2da6baba4d0647990017c4aefa7dca2bcf5227f`).
  It has Verilator, sbt, Java and the Mesa runtime libs; it does not contain
  firtool.

## Shared GSS6/GJP6 Verilator model

Build the shared dual-CU assertion-enabled model (GSS6 graphics + GJP6 joint
sample inputs + advanced blend) with:

```sh
FIRTOOL="$HOME/Library/Caches/org.chipsalliance.llvm-firtool/1.158.0/bin/firtool"
python3 -B scripts/prepare_joint_geometry_verilator.py \
  --sample-transport --joint-sample-inputs --advanced-blend \
  --output .artifacts/<model-name> --firtool "$FIRTOOL" \
  --jobs 8 --build-memory-mib 32768
```

The output contains `rtl/`, `verilator/` (`generation.json`, `executor.json`,
`profile.json`, `sample-profile.json`, `model/native_product_driver`) and
`elaboration.log`, `lowering.log`, `verilation.log`, `compile.log`,
`probe.log`, `sample-probe.log`.

Approximate timing on this host: elaboration ~5 min, firtool lowering ~7 min,
Verilation ~5-10 min, C++ compile/link ~55 min (peak ~15 GB).

The model is bound to the `HEAD` recorded in `verilator/generation.json`.
`scripts/qualify_native_joint_geometry_live.py` rejects a model whose RTL,
native driver sources or generated model hashes differ from the sources passed
to the replay. Rebuild when any of those changes.

## Replay/qualification entry points

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut .artifacts/<model> \
  --public-gles31-sampler-array-preflight --timeout 3600

python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build .artifacts/<model>/verilator \
  --dut-dir .artifacts/<model>/rtl --timeout 10800
```

The qualify scripts archive `HEAD` and require a clean worktree, then build and
run the Mesa producer inside the pinned container using `depends/mesa` and
`depends/mesa-build`. Container mounts of `depends` at its original host path
are not visible under this Docker Desktop installation; mount it at `/deps` and
set `OPENGPU_MESA_DIR`/`OPENGPU_MESA_BUILD`/`OPENGPU_DRM_INCLUDE` accordingly
when running the producer build manually. The provided qualify scripts handle
the mounts themselves.

## Artifact/worktree conventions used by Codex

- Temporary GPU worktrees live under `.artifacts/worktrees/<task-slug>`.
- Per-task model/producer outputs live under the task worktree's `.artifacts/`
  or the main repository `.artifacts/`.
- Remove finished build/model/log outputs when their validation ends, as
  required by `AGENTS.md`. Keep this file and the pinned tool inputs.
