# Candidate polygon depth-resolution policy

The attachment owner selects the resolution from the bound format and the
post-viewport primitive. The checks below cover unbiased translated planes
and signed unit offsets separately. Full raster precision remains open.
The floating representation follows GLES 3.0.6 section 3.6.2's dependence on the
primitive's maximum depth exponent, with binary32 subnormal spacing preserved.
[Official specification](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf)

| Bound depth format | Candidate FP32 resolution |
|---|---|
| D16 | `0x37804001` |
| D24, D24S8 | `0x33c00000` |
| D32F, D32FS8 | One binary32 ULP at the largest vertex depth; at least `0x00000001` |
| No depth, stencil only | Valid format, resolution unavailable |
| Reserved format or invalid active vertex depth | Invalid, resolution unavailable |

The fixed constants account for both the rounded FP32 addition and the existing
normalized fixed-depth encoder. A nominal depth-code increment can disappear
after these two rounding steps. At source depth 0.5, the immediately preceding
FP32 resolution loses the positive offset for both D16 and D24. The selected
constants produce a distinct stored code through the actual scalar service and
encoder. These checks begin after interpolation.

The [exhaustive host verifier](../scripts/verify_polygon_depth_resolution.cpp)
checks all 65,536 D16 and 16,777,216 D24 quantization cells. It finds the first and
last FP32 source in each cell and checks positive/negative offsets whose
unrounded sum remains in [0,1]. Monotonic addition and encoding make those the
limiting sources for each sign. The selected constants pass 131,070 and
33,554,429 sign checks respectively, and their immediate predecessors each have
a counterexample. The executable selects nearest/even and uses exact binary64
products of binary32 sources and at most 24-bit integer maxima.

## Translated planes

[GLES 3.2 §13.7.2](https://registry.khronos.org/OpenGL/specs/es/3.2/es_spec_3.2.pdf#page=384)
also describes the required separation of otherwise identical polygons.
Consider equal window XY and a common, exactly representable translation
by `r` of every vertex depth. The two interpolations have identical rounded
vertex differences, edge products, sums and division. Their exact final
base-plus-residual sums therefore differ by `r`. Intermediate rounding can
put one sum outside its vertex range. At interior locations the interpolator
bounds each result to its own extrema before adding offset. Since the extrema
are representable, bounding commutes with rounding and the two bounded
unrounded sums still differ by `r`. Outside helpers retain extrapolation.

For D16 the lower vertices must all be below `2^-15`. At or above that
cutoff the binary32 spacing is a multiple of `2^-38`, while `r` is an odd
multiple of `2^-39`. D24 has the same constraint at 0.5 with a step of
`3 × 2^-25`. The host verifier walks the 3 reachable D16 and 8,388,608
reachable D24 lower codes. For each it extends the first and last binary32
values to their outer rounding midpoints. Every such interval is narrower
than `r`, including ties. Thus two bounded sums cannot encode to the same
fixed code. The proof assumes interior locations, no saturation or shader
depth replacement, and an exact common shift after viewport conversion.

For floating attachments, let x be the lower bounded sum and h the
greatest depth on the lower plane. Toward-zero addition and packing
together select the greatest binary32 value no larger than x. This holds
for subnormals as well, since the final binary32 grid is a subset of the
intermediate grid. The gap to the next value is at most one ULP of h,
including at exponent transitions. A positive translation uses that ULP.
A negative translation from the upper plane uses an equal or larger step.
Thus the two encodings differ whenever both translated planes meet the
same assumptions. This argument requires the interior bound and the
directed final sum used by D32F and D32FS8.

A one-pixel RTL witness places the center one edge unit inside a triangle
of signed area 17,793,213,440. Before bounding, both D24 planes encoded to
`0x800000`. D24 and D24S8 now give `0x7fffff` and `0x800000` for the
center and the covered sample. With polygon offset disabled, all 42
pairs of translated planes (84 draws) retain distinct codes for every
covered sample and the pixel center. These cases cover all five formats,
both windings, 1×/2×/4× sampling and shifts across exponent boundaries,
including the transition from subnormal to normal depth.

A separate 252-draw check compares the exact codes at the center and all
covered sample positions of dyadic planes with
zero or signed unit offsets. It covers five formats, both windings and
1×/2×/4× sampling. The floating cases include subnormals and the predecessor
of 0.5. The original 270 signed-offset draws also pass.

```sh
mkdir -p .artifacts
clang++ -O2 -std=c++17 -ffp-contract=off -frounding-math \
  scripts/verify_polygon_depth_resolution.cpp -o .artifacts/verify-polygon-depth-resolution
.artifacts/verify-polygon-depth-resolution
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simJobs=3 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.PolygonDepthUnitRasterSpec opengpu.graphics.Fp32DepthResolutionRasterSpec opengpu.graphics.PolygonDepthResolutionSpec opengpu.graphics.FloatingDepthResolutionSpec'
```

The four hardware checks
pass on 632 unchanged source/ABI files. They cover fixed/stencil format pairs,
3,054 floating cases across all 128 usable exponent fields, mantissa boundaries,
all vertex locations, subnormal and negative-zero handling, 90 malformed active
depth cases, and six actual scalar-add/encode tie cases. Standalone emission
contains one active RTL file, with no arithmetic lane, CU or SRAM.

Invalid and unavailable bindings are distinct. The fixed-code proof does
not address shifts changed by clipping, nonuniform vertex deltas, arbitrary
outside helpers or general floating-point conformance. See the
[native raster checks](NATIVE_RASTER_CAPABILITIES.md) for attachment transport,
shader depth overrides and the scope of the public GLES draws.
