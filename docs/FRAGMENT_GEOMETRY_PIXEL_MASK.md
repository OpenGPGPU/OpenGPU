# Pixel-rate fragment masks after geometry

Internal fragment ABI10 keeps the ABI5 input layout and supports shader-written
sample masks at pixel rate. Admission requires both geometry input and a
separate pixel-mask permission. Replay also requires valid GS metadata.
Sample shading and ordinary PrimitiveID each have their own permission.

With V varying slots, the input arrays carry FragCoord.xyzw, flags, coverage,
4×V varying components, PointCoord.xy, original GS PrimitiveID and captured
layer. PrimitiveID and layer occupy arrays 8+4×V and 9+4×V. The output arrays
carry four components per MRT, depth and control. Control bit 6 marks a
written sample mask and bits 10–7 carry the mask. The renderer intersects
the written mask with invocation coverage, including for helper lanes.

At 16 lanes, eight warps, 16 varying slots and four MRTs, the scratch prefix
is 47,104 bytes. The 74 input arrays and the following uniform tail are
read-only to shader stores. The private program snapshot uses the captured
owner profile to validate the actual entry suffix before mapping code RX.
The default permissions continue to admit the existing ABI versions.

## Validation

The verifier passed ASan and UBSan tests for independent permission, every
input/output slice, exact scratch extent, the read-only tail, private RX
placement and retirement. The negative controls covered permission removal
and a writable GS layer. The focused selection suite passed 183 tests.

Six focused Verilator cases passed across the ABI permission and mask
checks, primitive metadata regression and image state reader. The
full-capacity Verilator shader case also passed with both physical CUs,
16 varying slots and four MRTs at 1×, 2× and 4× sampling. It executed
PrimitiveID, layer and coverage loads and output-mask stores with resident
scratch and forced spill. It checked readback and the tail guard.

These cases qualify the fragment transport, private shader validation and
CU execution. Protected five-stage Mesa replay and frame output require
qualification with the joint host. The 640×480 at 60 FPS product target
has its own acceptance criteria.

Run the CPU checks with a Linux sanitizer toolchain.

```sh
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  python3 -B scripts/test_native_program_snapshot.py --sanitize --negative-controls
python3 -B scripts/test_changed_test_suites.py
```

Run the focused RTL and shader cases with JDK21, Verilator and the vendor
SRAM models. For an isolated worktree, set `opengpu.testSramRoot` to the
initialized repository's `depends/asap7_sram_0p0/generated/verilog`.

```sh
sbt -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 \
  'testOnly opengpu.graphics.FragmentGeometryPixelMaskAbiSpec opengpu.graphics.FragmentPrimitiveInputAbiSpec opengpu.graphics.TypedFragmentImageStateReaderSpec'
sbt -Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simJobs=1 \
  -Dopengpu.simLowMem=1 -Dopengpu.nativeGeometryPixelMaskQualification=1 \
  'testOnly opengpu.graphics.FragmentShaderStageQualificationSpec -- -z "GS pixel-mask ABI10"'
```

## Protected joint geometry

The opt-in GJP3 host publishes four read-only words at `0x600`.
They are `0x474a5003`, `0x8078ff`, `0x08100207` and `0x8ce58b2c`.
Flags bit 14 supplies pixel-mask authority for the shared three-domain image
bank. The profile uses two 16-lane, eight-warp CUs, four rendering engines
and five payload owners with twelve ports. GJP2 continues to admit ABI5
through the same private command and GNZ3 completion windows.

The protected BUILD requires the captured GJP3 permission for ABI10.
It validates the executable bytes with the same permission and records
the authorization against the private root. The prepared graph checks
the linked fragment states and carries the mask requirement into enqueue.
A host downgrade to GJP2 is rejected before cache invalidation or enqueue.

Linux sanitizer tests passed the owner lifecycle and rejected missing mask
authority and an understated ABI10 scratch prefix. Both profile decoders
rejected every single-bit change in their four-word records. Focused Verilator
tests passed ABI10 image-state admission and read-only GJP3 discovery with
GNZ3 held through POP and reset.

The original Mesa preflight passed for isoline, triangle and quad with
four 4×4 RGBA32UI attachments and all 65 uniform views per owner. It used
ASan/UBSan and the private DRM/Sv32 fixture. The first submitted graph
matched all five exact original executable views and the published ABI10
state. Fences remained pending in this CPU preflight.

The assertion-enabled compact GJP3 FlashSim host passed the original Mesa
isoline, triangle and quad replays. The independent oracle checked all four
4×4 RGBA32UI targets at 4× MSAA. The fragment shader wrote samples 0 and 2
and preserved the clear values of samples 1 and 3. Row padding, physical
allocation guards, GNZ3 retirement and acknowledged owner cleanup passed
for all three records. The compact host also passed the
[ordinary Gallium draw entry](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#ordinary-gallium-patches)
in each domain. Joint transform feedback and the two-CU VGA60 gate remain pending.

Run the private admission and independent oracle checks with the repository
Linux sanitizer toolchain.

```sh
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  python3 -B scripts/test_protected_tessellation_joint.py --sanitize --negative-controls
python3 -B scripts/test_protected_tessellation_joint_geometry_host.py
python3 -B scripts/test_protected_tessellation_joint_abi.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/test_native_mmio_capture.py --executor-root .
```

Set up the pinned Mesa compiler inputs as described in the
[original joint replay](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md).
Run the CPU preflight in a fresh output directory.

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --sanitize --build "$OUT/build"
mkdir "$OUT/session"
"$OUT/build/native-five-geometry" "$OUT/build/sources" --cpu-preflight "$OUT/session" --pixel-mask
```

Generate the compact GJP3 host and prepare an assertion-enabled model with
the [existing geometry replay toolchain](TESSELLATION_DYNAMIC_PATCH_READ.md#full-patch-geometry-dut-replay).
The replay checks samples 0 and 2 written by the original shader and samples
1 and 3 preserved at their clear values on each MRT. It also checks the
physical guards, GNZ3 and acknowledged owner cleanup.

```sh
sbt -batch "Test / runMain opengpu.system.PrepareProtectedJointOwnerHost $OUT/host.fir --compact-joint-geometry-pixel-mask"
python3 -B scripts/qualify_native_joint_geometry_live.py --build-only --shared-model \
  --jobs 3 --shard-opt=-O0 --link-flag=-Wl,-ld_classic --link-flag=-isysroot \
  --link-flag="$(xcrun --show-sdk-path)" \
  --dut-dir "$OUT/resharded" --executor-build "$OUT/executor"
python3 -B scripts/qualify_native_joint_geometry_live.py --original-pixel-mask \
  --dut-dir "$OUT/resharded" --executor-build "$OUT/executor"
```
