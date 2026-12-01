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
