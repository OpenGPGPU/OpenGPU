# Explicit fragment interpolation locations

`FragmentInterpolationLocationUnit` selects the window-space location used by
`interpolateAtCenter` (the default), `interpolateAtSample`,
`interpolateAtCentroid` and `interpolateAtOffset`.

| Mode | Location | Validity |
|---|---|---|
| Center | The supplied fragment center | Always |
| Sample | The programmed position of the selected sample | Sample index below the 1/2/4 sample count |
| Centroid | The lowest covered sample position (matching `Fp32FragmentInterpolator`) | At least one covered sample under the active count |
| Offset | `center + offset` per axis through the shared clip-float adder | Finite arithmetic result |

The unit masks coverage above the active sample count before choosing the
centroid sample, and reports an arithmetic status when the offset add produces
a malformed or out-of-range result.

One directed case covers center, sample, centroid, offset, invalid sample
indices, empty coverage and held results:

```sh
sbt 'testOnly opengpu.graphics.FragmentInterpolationLocationUnitSpec'
```

`INTERP_LOCATION center=true sample=true centroid=true offsetAdd=true
invalidMasked=true`

## Evaluating a retained quad

`FragmentInterpolationQueryUnit` binds a window primitive and its original
raster quad. Each query selects a lane and a varying component and carries the
runtime sample index or offset. Coverage controls centroid selection. A valid
sample index can select any programmed location at 2× or 4×. At 1× an explicit
sample query selects the pixel center. An uncovered centroid query also uses
the center.

Offsets from −0.5 to +0.5 pixels use the raster subpixel grid. The query keeps
the edge adjustment in signed wide arithmetic through rounding, then uses the
existing perspective weights and component evaluator. Point values and flat
components retain their original bits. The owner drains accepted arithmetic on
cancellation and holds an offered reply through backpressure. [GLSL ES 3.20,
§8.14](https://registry.khronos.org/OpenGL/specs/es/3.2/GLSL_ES_Specification_3.20.pdf#page=173)

Three Verilator cases cover the four location modes, sample selection at 1×,
2× and 4×, both triangle orientations, projected lines, points, component 63,
invalid operands, extrapolation past signed64 edges, cancellation and rebinding.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.FragmentInterpolationQueryUnitSpec opengpu.graphics.FragmentInterpolationLocationUnitSpec opengpu.graphics.Fp32FragmentInterpolatorSpec'
```

## Preserving the original raster inputs

An opted-in `Fp32PrimitiveRasterEngine` publishes the original quad alongside
each shaded result. The same FIFO that tracks interpolation retirement retains
the center edges and full coverage masks. Each sample plane carries this context
with its own one-sample shading mask. A 4×4 Verilator raster test compared the
retained context against an independent coverage and edge oracle in 1×, 2× and
4× modes. It also checked pixel-rate output and a held plane during cancellation.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.RasterInterpolationContextSpec opengpu.graphics.FragmentSamplePlaneSequencerSpec opengpu.graphics.Fp32PrimitiveRasterStageSpec'
```

## Queries within prepared fragment launches

The prepared fragment stage records each admitted quad in launch order and
captures the common primitive once. A CU request uses its launch-local lane base
to find those records. CU ownership comes from the fragment task router. The
batch returns a warp result to the originating CU, keeps it stable until the
handshake and holds completion while an accepted request drains. Invalid or
cancelled requests retire an empty lane mask.

Verilator exercised two CU ports with 128 invocations, including queries across
quad boundaries, component 63, an out-of-range launch index, cancellation and
storage reuse. A prepared 4×4 draw also answered a held CU query while running a
real fragment kernel. The query values matched the independent raster oracle.
The private shader instruction, host transport and original Mesa execution of
the explicit interpolation calls remain pending.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.FragmentInterpolationBatchSpec opengpu.graphics.PreparedGeometryFragmentPipelineSpec opengpu.graphics.FragmentInterpolationQueryUnitSpec opengpu.graphics.RasterInterpolationContextSpec opengpu.graphics.VertexFragmentImageAdmissionSpec'
```
