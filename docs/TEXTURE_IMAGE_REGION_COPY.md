# Bounded texture image region copy

Status: standalone integrated component with directed tests on local main. It
is not wired into a native command path, driver or API and does not claim
general `glCopyImageSubData` coverage.

`TextureImageRegionCopyUnit` copies one rectangular region between two
resolved image levels. The caller supplies both `TextureImageLevelView`
records; the owner performs no descriptor fetch, mip ownership or format
conversion.

## Contract

- Both views must use the same target and format. Targets are 2D, 2D array,
  cube, cube array, 3D and buffer; packed uncompressed texels of 1, 2, 3, 4,
  6, 8, 12 or 16 bytes are accepted. Multisample and 4x4 block views, and
  differing block byte sizes, are rejected before any memory access.
- A request carries a source and destination origin and a region extent.
  2D copies require layer and depth one. 2D-array copies advance along
  `layer` and require depth one. Cube copies advance along `z` as the face
  index (0..5); cube-array copies advance along `z` as the layer-face index
  (`layer*6+face`) over `layers*6` planes. Both require layer one. 3D copies
  advance along `z` and require layer one. Buffer copies advance along `x`
  over `bufferTexels` and require height, depth and layers one. At most 4096
  texels are copied per request.
- Origins plus extents are checked against each view's dimensions before any
  memory access, including zero extents and unused axis values. Per-texel
  addresses and pitches are owned by two `TextureImageAddressUnit` instances,
  so allocation spans, row/slice/layer pitches and the 4 GiB ceiling use the
  same rules as image fetch.
- Each texel is read from up to two 64-byte lines and written back to up to
  two lines with byte masks. Reads and writes are uncached line requests; one
  request is outstanding at a time. A texel never spans more than two lines,
  because packed texels are at most 16 bytes.
- The owner does not detect overlapping source and destination byte spans.
  GLES leaves copying a region onto itself undefined; callers must guarantee
  disjoint spans.

## Results

`status` is 0 success, 1 invalid view or format, 2 invalid extent or
coordinate, 3 level bounds or pitch failure, 4 cancelled and 5 memory fault.
`texels` and `bytes` count fully written texels. `readLines` and `writeLines`
count issued line transactions. `faultSource` is 1 for a source read and 2 for
a destination write; `faultAddress` is the faulting line. Results are held
until accepted and remain unchanged under backpressure. Cancellation drains
the outstanding line request before publishing status 4.

## Directed evidence

`TextureImageRegionCopyUnitSpec` passes eight cases:

- 2D R8 copy across padded rows and line crossings, with unchanged source
  bytes and exact line counts;
- RGBA8 and RGB32F copies with independent row pitches and both-direction line
  crossings;
- two 2D-array layers and three 3D slices along their own pitches;
- one-dimensional buffer copies of six R8, RGBA8 and RGB32F texels from
  unaligned bases;
- two cube faces and three cube-array layer-faces across their plane pitches,
  including a region crossing from one cube layer into the next;
- rejection of target, format, block-byte, 2D-array-on-2D, coordinate, extent
  and unused-axis errors before any memory access;
- source-line and destination-line faults with exact fault addresses and a
  healthy reuse copy;
- held immutable completion and cancellation into a drained status-4 result.

```sh
sbt 'testOnly opengpu.graphics.TextureImageRegionCopyUnitSpec'
```

## Gallium and GLES region transfers

The Gallium callback waits for pending joint draws and uses the original
mapped resources. It validates both levels and block ranges, snapshots
the entire source rectangle across all layers, and publishes the writes
before a later draw. It can translate 2× and 4× samples between planes
and interleaved pixels. This is a driver copy. The GPU consumes the
resulting texture through its protected bindings. This path does not
submit the standalone RTL copy unit above.

The Linux transfer fixture passed under ASan and UBSan. It exercised
all four layout pairs for each sample count, overlapping layers, partial
compressed edges, compressed and plain blocks with equal byte widths,
out-of-range and misaligned requests, and publication failure. The
resource fixture checked mip attachments for all 36 color IDs and the
256-layer limit. This includes integer attachments needed for framebuffer
readback after a copy.

Two original public GLES 3.2 draws passed on the two-CU GSS6/GJP6 model
with the explicit test context. Both matched the protected input views,
shader results, API readback and retirement checks.

- In a 6×6×4 RGBA8 array, a disjoint same-image copy ended at the last
  pixel of layer 3. Two halves of that rectangle populated mip zero.
  Two other layers supplied the 2×2 and 1×1 levels. GLES read back all
  four layers and three levels and rejected out-of-range layer and mip
  requests. The GPU sampled the three levels after source deletion.
  A separate host readback compared raw ETC2/EAC blocks after a round
  trip through an RGBA32UI texture. Mesa advertises compressed/plain
  copies only with both native sample and compressed texture discovery.
- A 4× multisample copy moved a three-pixel strip from the last row of
  a 5×3 image to a 4×2 image. The checker compared all 128 original
  bytes including the green clear outside the strip. The shader fetched
  sample indices 0 through 3 and returned green, red, blue and red.

Use the [shared GSS6/GJP6 build](LOCAL_QUALIFICATION_ENVIRONMENT.md)
and the pinned Linux Mesa environment for the host tests.

```sh
python3 -B scripts/test_gallium_resource_shapes.py
CC='cc -fsanitize=address,undefined -fno-omit-frame-pointer' python3 -B scripts/test_gallium_transfers.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 --public-gles32-region-copy-draw
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 --public-gles32-multisample-copy-draw
```

## Scaling and format conversion

The typed Gallium blit reads the clipped source before changing the
destination. It supports one mip and layer per view. Nearest copies in
the same format preserve the original bits. Format conversion uses the
Mesa unpack and pack operations, with per-channel storage masks. Linear
interpolation operates on decoded floating components, including sRGB.
Integer blits require nearest filtering and matching signedness.

Linux ASan and UBSan checks exercised a flipped, scissored blit between
array layers and an overlapping row in mip 1 for each of the 36 native
color formats. The checker compared each complete allocation. Separate
cases checked masked RGB565 bits, signed and unsigned clamping, a
linear-light sRGB mean and preservation of a floating-point NaN payload.

An explicit GLES 3.2 context scaled horizontally reversed RGBA16F inputs
to 4×4, 2×2 and 1×1 RGBA8 mips. Each destination column had a separate
scissor. The test read back every level, deleted the source, then used
projected lookups in a 4×4 draw on the two-CU GSS6/GJP6 model. The
original shader inputs, output bytes, GLES readback and acknowledged
cleanup matched. The scaling and conversion ran on mapped resources.
The protected GPU draw checked visibility. The [P06 framebuffer blit
checks](NATIVE_FRAMEBUFFER_BLIT_SAMPLE_OWNER.md#actual-complete-host-execution-p06)
cover separate device blits, faults and delayed-response reset.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 --public-gles32-typed-blit-draw
```

## Remaining work

The standalone RTL unit still lacks multisample and compressed-block
copies, format conversion, overlap handling and direct API submission.
Physical timing and product throughput remain separate qualifications.
