# Primitive bounding box state and conservative culling

Mesa maintains the public GLES state. The
[public draw check](#public-gles-bounding-box) covers the implementation
that retains fragments outside the hint. Separate RTL components implement
optional culling and projection. The following input validation rules
apply to those components.

## Contract

- The state is eight clip-space floats: minimum and maximum X/Y/Z/W. The
  default `(-1,-1,-1,1)` to `(1,1,1,1)` covers the full clip volume.
- Values are not clamped to any fixed range. They must be finite, and each
  minimum must be less than or equal to its maximum; otherwise the load is
  rejected and the published box is marked invalid.
- A load may replace both planes with a tessellation control patch override.
  The caller supplies a complete pair; partial component writes are not
  represented here.
- `PrimitiveClipBounds` computes the component-wise minimum and maximum of a
  triangle's clip positions and marks the result unusable when any component
  is NaN.
- `PrimitiveBoundingBoxCull` reports culling only when the published box is
  valid, the primitive bounds are usable, and the two are disjoint on at least
  one of X, Y, Z or W. Straddling primitives and invalid or unusable inputs are
  never culled, so retaining fragments outside the hint stays legal.
- Results and published state are held; loads under backpressure remain
  stable.

## Window-space bounds

`PrimitiveBoundingBoxWindow` projects the sixteen min/max box vertices by
`x/w` and `y/w` and applies the GL viewport transform with a fused
multiply-add, in GL window coordinates with Y upward. When every `w` is
positive the reported X/Y minima and maxima are floored and ceiled to fragment
boundaries, with half the primitive size added or subtracted: half the point
size for points, half the rounded line width for lines and zero for triangles.
If any `w` is not positive, or a projection is non-finite, the owner reports
the full viewport and clears `exact`; the hint then culls nothing. Inputs are
validated (box state, viewport, and point/line size) before any arithmetic.

## Directed evidence

`PrimitiveBoundingBoxSpec` passes two cases and
`PrimitiveBoundingBoxWindowSpec` passes two:

- the default full-frustum box, a wide replacement box, a patch override,
  minimum-greater-than-maximum, non-finite values and an unsupported version,
  with held results;
- exact component bounds for a mixed-sign triangle, NaN unusability, culling
  for disjoint X and W ranges, retention of a straddling primitive, and
  refusal to cull for unusable bounds or an invalid box.

```sh
sbt 'testOnly opengpu.graphics.PrimitiveBoundingBoxSpec'
```

## Tessellation primitive union

`PrimitiveBoundingBoxUnionUnit` unions up to eight tessellation-primitive
clip-space boxes. Valid boxes contribute componentwise floating-point minima
and maxima; an empty valid set reports an empty result. NaN in a contributing
box, a count outside 1..8, or valid bits above the count reject the request.
200 random finite sets with infinities plus NaN/empty/malformed cases cover the
union (`BOUNDING_BOX_UNION`).

## Public GLES bounding box

The public path stores the hint in Mesa. It leaves raster coverage to the
ordinary clip, viewport and scissor rules. The standalone cull and
projection units above are separate from this path. The
[ES 3.2 rules in §13.2](https://registry.khronos.org/OpenGL/specs/es/3.2/es_spec_3.2.pdf)
permit retaining fragments outside the hint.

A robust GLES 3.2 context read the default eight floats with guard words
on either side. `glPrimitiveBoundingBoxEXT` replaced them with
`(-4,-3,-2,0.5)` to `(3,4,5,1.5)`. The core command restored the default
for the first draw. The OES command set `(0.75,0.75,0,1)` to `(1,1,0.25,1)`
for the second draw. Each update was queried before drawing.

Both draws used the same five-stage program, vertices, UBO and selector
on the two-CU GSS7/GJP6 model. The smaller box misses the central
scissor. Each of the four fresh 4×4 RGBA32UI attachments retained the
same 16 red samples in its central 2×2 region. The device check compared
all 4096 bytes of each allocation, including untouched samples and padding,
and verified distinct fences, retirement and cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --timeout 3600 --public-gles32-bounding-box-draw
```

[TCS writes and reads](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#tcs-primitive-bounding-box)
and [linker accounting](MOBILE_GPU_RESOURCE_LIMITS.md#public-tessellation-and-geometry-output-limits)
are tested separately. All eight built-in components count toward the
120-component patch budget. Tighter clipping around nonpositive W and
product qualification remain outside this result.
