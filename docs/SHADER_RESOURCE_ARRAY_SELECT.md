# Dynamic shader resource-array selection

`ShaderResourceArraySelectUnit` validates one dynamically selected entry of a
shader resource array and publishes its logical slot:

- the 32-bit index must be below the array length, the 33-bit `base + index`
  sum must stay below the stage descriptor limit, and the entry must be marked
  bound in a sixteen-entry bitmap;
- sampler arrays require a dynamically uniform index; uniform blocks, images
  and storage buffers may use divergent indices;
- zero lengths, lengths above sixteen, out-of-range indices and unbound
  entries are rejected without publishing a slot;
- the result distinguishes out-of-range, unbound and divergent-sampler faults.

300 random cases plus directed boundary cases cover the standalone selector
(`RESOURCE_ARRAY_SELECT`).

## Checked graphics sampler arrays

The five graphics emitters lower Mesa's indirect sampler operands to a
selection from the reflected array. They require one to sixteen declared,
type-compatible entries mapped to contiguous API units. The selected API
unit is then used by the existing checked sample, fetch or size instruction.

The private selector uses custom-0 `tex.select` and custom-1 `vtex.select`,
with function 62 and `funct3=0`. The vector form sets `vm=1`. `rs1` holds the
full 32-bit index. `rs2[6:0]` holds the first API unit, `rs2[11:7]` holds the
array length, and the upper bits must be zero. The result is the API unit in
`rd`. The checked texture owner admits the result only for a legal stage
namespace and bound slot, and verifies that all active lanes of a vector
issue supply the same index and descriptor. Invalid selections issue no
sampler or texel memory requests.

Original Mesa isoline, triangle and quad programs passed ASan/UBSan DRM and
Sv32 preflight. All 15 original RX programs contain the expected selector
before the texture operation. The protected graph exposed API units 94 and
95 with different texels and widths. A directed Verilator test checked
selection and a subsequent fetch, including inactive lanes, divergence,
unbound slots and malformed ranges. The independent replay oracle checks
both selected bindings and all four attachments. Composed GJP5 execution,
noncontiguous API-unit mappings, the public GLES limits and other resource
classes in the original compiler path remain pending.

Use the pinned Mesa build environment described in
[Native five-stage sources](NATIVE_FIVE_STAGE_SOURCE.md#reproduction).

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-sampler-arrays --sanitize --build "$SAMPLER_OUT"
mkdir "$SAMPLER_OUT/session"
"$SAMPLER_OUT/native-five-geometry" "$SAMPLER_OUT/sources" \
  --cpu-preflight "$SAMPLER_OUT/session" --sampler-arrays
python3 -B scripts/test_native_joint_geometry_live_oracle.py
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "select checked sampler arrays"'
python3 -B scripts/qualify_native_joint_geometry_live.py --sampler-arrays \
  --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
```
