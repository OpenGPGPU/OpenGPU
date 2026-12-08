# Independent draw-buffer blending

The typed renderer accepts independent enable, RGB/alpha factors, RGB/alpha
equations and component write masks for four draw buffers. Blend color remains
shared. This implements the ordinary indexed controls described in
[GLES 3.2 section 15.1.5](https://registry.khronos.org/OpenGL/specs/es/3.2/es_spec_3.2.pdf#page=402);
advanced blend equations remain separate work.

Draw/state payload version 2 requires blend version 2. Its four control words
occupy GFS words 8–11 or GTD words 604–607. Container headers retain version 1,
record sizes remain 512/2560 bytes, and every legacy field keeps its offset.
Version-one payloads require zero control words; ambiguous version combinations
and nonzero reserved bits are rejected before shader/color side effects.

| Control bits | Meaning |
| --- | --- |
| 0 | Blend enable |
| 4:1, 8:5 | Source/destination RGB factor, 0–14 |
| 12:9, 16:13 | Source/destination alpha factor, 0–14 |
| 19:17, 22:20 | RGB/alpha equation, 0–4 |
| 26:23 | RGBA write mask |
| 31:27 | Reserved, zero |

The effective mask intersects the control mask with the attachment view mask.
Integer attachments bypass blending while retaining that mask. The serial and
streaming MRT stores select each location's immutable state before arithmetic;
the native single-target packet path selects buffer zero before expansion.

Native profiles expose read-only GDB1 discovery at `0x400`: eight words report
magic `0x47444201`, word count, draw-version mask `6`, four buffers, factor mask
`0x7fff`, ordinary-equation mask `0x1f`, feature mask `0x7f`, and reserved zero.
Feature bits describe independent enable/factors/equations/masks, shared blend
color, integer bypass and linear-space sRGB blending, respectively. Legacy
profiles keep the range unmapped. Generated headers publish fields and masks.

## Public OpenGL indexed blend

Linux checks all eight GDB1 words on the verified sample transport before
reporting DRM feature bit 55. Gallium uses that bit for
`GL_EXT_draw_buffers2` and `GL_ARB_draw_buffers_blend`. Ordinary sample
draws use the same four packed control words as joint draws. The color mask
also follows the original attachment view. [EXT_draw_buffers2](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_draw_buffers2.txt) · [ARB_draw_buffers_blend](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_draw_buffers_blend.txt)

Pinned Mesa 22.3.6 passed the Linux ASan/UBSan preflight at 1×, 2× and
4× with each of D24S8 and D32FS8. Two ordinary draws reused the original
four RGBA8 GEMs and the depth/stencil attachment. They changed the indexed
enables, equations, factors, channel masks and shared blend color. Slot 2
changed its shader output between draws to exercise destination retention
with GL_MIN and GL_MAX. The preflight checked both version-2 state packets,
original attachments, depth and stencil enables and modeled retirement.
The profile without GDB1 withheld both extensions.

Use the pinned Mesa producer and combined profiles from
[the sample-rate preflight](SAMPLE_RATE_SHADING.md#public-opengl-floating-point-depth-attachments).

```sh
python3 -B - "$OUT" <<'PY'
from pathlib import Path
from struct import pack
import sys
out = Path(sys.argv[1])
record = b"OGGDB001" + pack("<8I", 0x47444201, 8, 6, 4, 0x7fff, 0x1f, 0x7f, 0)
for base, result in (("joint-samples", "indexed"), ("float-depth", "indexed-float-depth")):
    (out / f"{result}.bin").write_bytes((out / f"{base}.bin").read_bytes() + record)
PY
for samples in 1 2 4; do
  "$OUT/producer/native-gl-vertex" --indexed-blend-preflight "$samples" "$OUT/indexed.bin"
  "$OUT/producer/native-gl-vertex" --indexed-blend-preflight "$samples" "$OUT/indexed-float-depth.bin"
done
"$OUT/producer/native-gl-vertex" --indexed-blend-preflight 1 "$OUT/joint-samples.bin"
python3 -B scripts/test_compute_feature_query.py
sbt 'testOnly opengpu.graphics.TypedFragmentStateReaderSpec -- -z "snapshot version two indexed buffer controls"' \
    'testOnly opengpu.graphics.IndexedDrawBufferBlendSpec -- -z "parallel=true ports=4"' \
    'testOnly opengpu.system.NativeDrawBufferBlendCapabilitiesAxiSpec -- -z "native=true lanes=4 warps=2"'
```

### Protected device replay

The assertion-enabled dual-CU GSS6/GJP6 model at `bd1dfe20b` passed the
default OpenGL draw pairs at 1× with D24S8 and 4× with D32FS8. Each pair
used the original Mesa programs and the same four 4×4 RGBA8 attachments
in one context. An independent oracle checked the version-2 state, every
color and depth/stencil sample, allocation guards, both GNY2 completions
and acknowledged cleanup. The D32FS8 replay also preserved the three
unused bytes per sample. At 1×, OpenGL `glReadPixels` matched the final
contents of all four color attachments. Product timing is tracked by P37.

Use the shared model from [ordinary Gallium sample submission](SAMPLE_RATE_SHADING.md#ordinary-gallium-sample-submission)
and the Linux producer from the preflight. Set `BRIDGE` to the Docker argv
JSON that mounts the active IPC directory and launches
`native-gl-vertex --indexed-blend-live 1 {ipc}/profile.bin {ipc}`. The
controller reads GDB1 from the DUT and adds the observed words to the
producer profile. For the D32FS8 case, set the bridge's sample count to 4
and pass `--public-gl-indexed-blend d32fs8 --samples 4` to the controller.
That case also reads GTX1 and GTO1 from the same model.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-indexed-blend d24s8 --samples 1 \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

## Native renderer qualification

65 distinct RTL checks pass across resident images, packet expansion, both
native descriptor readers, staged image admission and AXI discovery, with no
failed, canceled, ignored or pending cases. Store checks cover all 36 supported
formats, including packed/normalized/integer/sRGB targets, 1x/4x sampling,
changing masks and state, serial/four-port/eight-port backends, held snapshots,
invalid-state rejection and healthy reuse.

The parallel stores prepare six 64-bit clear-word patterns per color before
admitting tile traffic. Registered selection preserves repeating three- and
six-byte pixel phases and sixteen-byte pixel parity, while removing format
decoding from each active word port. Preparation adds 1–3 clocks per clear-start
color and 1,536 register bits before optimization; SRAM capacity is unchanged.
Both port profiles check 6,656 exact clear words, 227 masked updates and
cancellation at 51 preparation offsets, followed by healthy reuse.

Resident read and write request queues use registered two-entry capacity,
independent of the store's current readiness. Eight worker checks retain
768 consecutive quad retirements (3,072 samples in 823 clocks), including real
SRAM, ordered aliases, offered-write cancellation and fault drain. Fifteen
composed backend checks and the four native frames below pass with the same
queue policy. These results preserve the four-sample-per-clock worker gate;
the complete backend synthesis gate remains required for hardware qualification.

The explicit local native-host qualifier also passes four 4x4 frames: four
draw buffers and the single-target path, each at 1x and 4x MSAA, with two shader
draws per frame. It checks every stored color/depth byte and guard byte,
read-only discovery, allocated AXI backing, delayed write acknowledgements and
complete traffic drain. This uses two four-lane/two-warp CUs; it does not
qualify concurrent publication, Sv32, full product capacity, clock or FPS.
Full control, state-reader and staged draw-reader synthesis passes 1000 ps at
TC/SLVT with 25% input/output budgets. Core/I/O margins are +263.772/+50.500 ps,
+256.105/+418.985 ps and +141.638/+355.857 ps, respectively. The complete pixel backend still requires that hardware qualification.
A completed 127-definition screen with sixteen real SRAMs reports
core/I/O setup margins of -73.848/+146.447 ps. The subsequent empty-window
rebind change has no positive complete timing result in this functional
acceptance record. The 1000 ps target still applies. Complete qualification
also requires the remaining E32-04c and H8 public API combinations,
whole-host timing and product FPS.

```sh
sbt -J-Xmx3G -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 \
  -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.ParallelTypedTileColorStoreSpec opengpu.graphics.EightPortTypedTileColorStoreSpec opengpu.graphics.IndexedDrawBufferBlendSpec opengpu.graphics.TypedFragmentStateReaderSpec opengpu.graphics.NativeTypedGraphicsJobReaderSpec opengpu.system.NativeDrawBufferBlendCapabilitiesAxiSpec opengpu.graphics.StagedTypedImageAdmissionSpec'
bash scripts/test_scripts.sh
```

Run the native host model explicitly outside ordinary PR/nightly CI:

```sh
sbt -J-Xmx4G -J-XX:+ExitOnOutOfMemoryError \
  -Dopengpu.fullHostQualification=1 -Dopengpu.productQualification=0 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit \
  'Test / runMain opengpu.graphics.QualifyIndexedDrawBufferBlend --reports .artifacts/qualification-reports'
```

Keep temporary qualification output under `.artifacts/` while validation
and diagnosis are active.
