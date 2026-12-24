# Bounded Yosys OPT strategy comparison

The complete protected-owner host timed out before mapping; its physical clock
remains open. The ordinary post-FSM `opt` repeats mux-tree, reduction, merge,
flip-flop, cleanup and expression passes until the design stops changing.
`opt -fast` instead repeats expression, merge, flip-flop and cleanup passes
while flip-flop optimization changes the design. It can retain more logic, so
functional equivalence and measured completion must precede any whole-host
strategy change.

Two complete components from the frozen 96-word owner RTL passed sequential
ordinary/fast equivalence with one CPU, 1 GiB and no additional swap:

| Component | Ordinary invocation | Fast invocation | Result |
|---|---:|---:|---|
| `RegisteredQueue2_3` | 0.280 s | 0.297 s | Equivalent; equal RTLIL sizes |
| `TessellationImageBankMux` | 1.665 s | 1.811 s | Equivalent; equal RTLIL sizes |

These times include container startup, reading the common RTLIL, optimization
and writing its result. They do not demonstrate a speed improvement or mapped
timing. The complete 2048+2048-ID `TessellationHostMemoryFabric` finished both
optimization variants, but its equivalence proof exceeded the 120-second
per-stage budget and remains unproven. No whole-host OPT strategy was changed.

The comparison starts from a common process-lowered, flattened, coarse-OPT/FSM
checkpoint; inferred memories are lowered identically for SAT. It retains the
complete selected hierarchy and widths, rejects external macros, and compares
named internal state and outputs with `equiv_simple`, four-step induction and
fail-closed `equiv_status -assert`. The full input RTL and all 1,229 verification
files are checked before and after use. Bound assertion execution, actual
mapped macro retention and whole-host timing remain separate requirements.
Temporary designs and owned containers are removed on success, rejection and
timeout; raw reports are not archived.

Ten CPU guard tests pass, including hierarchy rejection, proof failure,
assertion-source mutation and cleanup after a client timeout. Two additional
tests against the pinned tool pass: sequential enable/reset/cancel equivalence
and rejection of an intentionally changed state transition.

Reproduce against the matching owner's prepared RTL and pinned Yosys image:

```sh
python -B "$OWNER_ROOT/scripts/prepare_native_owner_flashsim.py" \
  --stage check --output "$OWNER_PREPARED"
python -B scripts/test_verify_yosys_opt_equivalence.py
python -B scripts/test_verify_yosys_opt_equivalence.py --image "$PINNED_YOSYS_IMAGE"
python -B scripts/verify_yosys_opt_equivalence.py "$OWNER_PREPARED/rtl" \
  --top RegisteredQueue2_3 --top TessellationImageBankMux \
  --image "$PINNED_YOSYS_IMAGE" --timeout 120
python -B "$OWNER_ROOT/scripts/prepare_native_owner_flashsim.py" \
  --stage check --output "$OWNER_PREPARED"
```

The image used Yosys 0.67+ (`a518c869e`), the same tool filesystem as the
whole-host attempt. A successful component proof does not qualify the complete
host, its assertions, clock or product frame rate.

## Optimize the streaming divider before its parent

In the two-CU GSS7/GJP6 host, the streaming divider shifts one quotient bit
per stage. Early stages have constant high bits in the fraction and error
registers. Yosys can propagate these constants one register stage per
optimization round. The `--pre-opt` comparison runs `proc` and `opt` on the
specified module before applying the ordinary coarse passes to the entire
component. The timed variant includes this extra work.

Both runs read the same elaborated RTLIL and keep the full hierarchy through
post-FSM `opt`. Each component has 22 definitions and 189 instances including
the top. The counts below cover global `opt_dff` invocations after FSM.
The times include container startup, reading RTLIL, all coarse passes through
this optimization, `check -assert` and writing the result. They exclude the
common elaboration and the proof.

| Component | Ordinary rounds | Scoped rounds | Ordinary time | Scoped time | Proven points |
|---|---:|---:|---:|---:|---:|
| `ClipFloatWeightedComponent` | 28 | 6 | 2.50 s | 1.38 s | 61,965 |
| `ClipFloatWeightedComponent_1` | 28 | 6 | 2.58 s | 1.42 s | 63,415 |

For the structural proof, both results are flattened and inferred memories
are expanded. Yosys matches the designs with `equiv_make`, combines identical
logic with `opt_merge` and cleans unused logic. The checker requires a nonempty
comparison and zero unproven points from `equiv_status -assert`. Changing a
child's enabled state transition fails the integration test even when the
parent RTL is identical. Structurally different implementations may need
additional proof methods. Whole-host synthesis keeps its original schedule.
These component times give no whole-host runtime or clock estimate.

To reproduce, set `DUT` to the joint resource-bounds model and
`PINNED_YOSYS_IMAGE` to the local hierarchy image used for that host.

```sh
python3 -B scripts/test_verify_yosys_opt_equivalence.py --image "$PINNED_YOSYS_IMAGE"
for suffix in '' _1; do
  python3 -B scripts/verify_yosys_opt_equivalence.py "$DUT/rtl" \
    --top "ClipFloatWeightedComponent${suffix}" \
    --pre-opt "ClipFloatStreamingDivider${suffix}" \
    --image "$PINNED_YOSYS_IMAGE" --timeout 120
done
```

## Expose the divider constants in RTL

The streaming divider now carries one malformed-input flag until the
exponent check needs a two-bit error code. Each radix-2 stage shifts only
the quotient bits already computed. All 24 steps, the guard and sticky
bits, and round-to-nearest-even are preserved.

The comparison used the same ordinary coarse Yosys passes on both
resource-bounds emissions. Rounds count post-FSM `opt_dff` invocations.
Each weighted component includes all 22 definitions and 189 instances.

| Component | Previous rounds | Updated rounds | Proven points |
|---|---:|---:|---:|
| `ClipFloatStreamingDivider` | 28 | 2 | 5,005 |
| `ClipFloatStreamingDivider_1` | 28 | 2 | 5,150 |
| `ClipFloatWeightedComponent` | 28 | 6 | 59,461 |
| `ClipFloatWeightedComponent_1` | 28 | 6 | 60,911 |

The checker compares top ports, flattens both optimized hierarchies for
the proof, expands synchronous reset muxes and splits vector muxes and
enabled flops into bits. It requires a nonempty structural comparison and
zero unproven points. A deliberately inverted child transition fails.
The proof covers these synthesis components only. Seven assertion-enabled
Verilator tests separately covered dense streams, bubbles, stalls,
cancellation, malformed operands, range failures, flags and packing.
The divider accepted 512 consecutive requests with a 29-cycle latency.
The weighted component sustained one result per cycle with a 64-cycle
latency. Whole-host mapping, frequency and product throughput require
their own measurements.

Set `BEFORE` and `AFTER` to the joint resource-bounds RTL directories
from `80408fad5` and the updated source, respectively. Reproduce with
the same hierarchy image as above.

```sh
python3 -B scripts/verify_yosys_opt_equivalence.py "$AFTER" --reference-rtl "$BEFORE" \
  --top ClipFloatStreamingDivider --top ClipFloatStreamingDivider_1 \
  --top ClipFloatWeightedComponent --top ClipFloatWeightedComponent_1 \
  --image "$PINNED_YOSYS_IMAGE" --timeout 120
python3 -B scripts/test_verify_yosys_opt_equivalence.py --image "$PINNED_YOSYS_IMAGE"
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simJobs=3 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.ClipFloatStreamingDividerSpec opengpu.graphics.ClipFloatWeightedComponentSpec'
```

## Divider bypass significand

The earlier post-FSM count only covers the first of two optimization
loops. After width reduction and ALUMACC, the divider propagated 23
constant zeros through a chain of enabled 24-bit significand registers.
Only a canonical NaN has a nonzero bypass significand. Stage 27 now
uses bit 1 of the delayed special-value class for its quiet bit. A malformed
operand or operation clears that class before it enters the pipeline.
Normal rounding and the extended-exponent range check retain priority.

The two-CU resource-bounds runs used hierarchy-preserving
`synth -noshare -flatten -noabc -run :fine` in the pinned image.
Both emissions used the same passes. The first count covers `opt_dff`
invocations between FSM and width reduction. The second covers those
between ALUMACC and memory lowering.

| Module | Post-FSM before → after | Post-ALUMACC before → after | Proven points |
|---|---:|---:|---:|
| `ClipFloatStreamingDivider` | 2 → 2 | 29 → 2 | 3,133 |
| `ClipFloatStreamingDivider_1` | 2 → 2 | 29 → 2 | 3,138 |
| `ClipFloatWeightedComponent` | 6 → 6 | 29 → 2 | 57,678 |
| `ClipFloatWeightedComponent_1` | 6 → 6 | 29 → 2 | 59,128 |

The proof compares the two emissions after coarse synthesis. It checks
the top and selected divider port declarations, then makes the divider's
private wire names anonymous before flattening. This lets the new logic
reuse an existing state bit without imposing a separate correspondence
on internal registers. All child logic and ports remain in the proof.
The checker expands inferred memories, normalizes reset and enable logic,
and requires `equiv_status -assert` with a nonempty set of proven points.
A negative test changes each bit of a three-bit registered result in turn.
All three changes fail both the direct and parent comparisons.

Seven assertion-enabled simulations passed, including a mixed stream of
128 ordinary, invalid and malformed requests with bubbles and stalls.
Dense streams sustained one admission per cycle with divider and weighted
component latencies of 29 and 64 cycles respectively.

Both divider variants were also mapped separately with all 25 prefix
adders, using ASAP7 TC/SLVT, a 1,000 ps period and 250 ps I/O delays.
Mapping and constraint coverage passed in all four runs. With a 4-bit tag,
area increased by 0.31% and core slack grew by 17.48 ps. With a 9-bit tag,
area fell by 0.53% and core slack decreased by 7.12 ps.

| Divider | Area before → after (µm²) | Core setup before → after (ps) | I/O setup before → after (ps) |
|---|---:|---:|---:|
| 4-bit tag | 1,822.33 → 1,827.94 | +293.016 → +310.496 | +451.776 → +451.800 |
| 9-bit tag (`_1`) | 1,907.75 → 1,897.54 | +278.669 → +271.551 | +449.574 → +451.776 |

These are synthesis results for the individual dividers. They do not
establish whole-host runtime, area, clock or frame rate.

To reproduce, set `BEFORE` to the resource-bounds RTL at `e7ce07acb`
and `AFTER` to the revised emission. Use the hierarchy image above and
a fresh `R` under `.artifacts/`. Run the two simulation suites as above.
Set `CHIPAGENT_DIR` to the matching ChipAgent checkout.

```sh
mkdir -p "$R"
python3 -B scripts/test_verify_yosys_opt_equivalence.py --image "$PINNED_YOSYS_IMAGE"
export CHIPAGENT_OPENROAD_IMAGE=opengpgpu/yosys-physical:ebf2d34fabe1
for suffix in '' _1; do
  top="ClipFloatStreamingDivider${suffix}"
  python3 -B scripts/verify_yosys_opt_equivalence.py "$AFTER" --reference-rtl "$BEFORE" \
    --full-coarse --module-ports "$top" --top "$top" --top "ClipFloatWeightedComponent${suffix}" \
    --image "$PINNED_YOSYS_IMAGE" --timeout 120
  for rtl in "$BEFORE" "$AFTER"; do
    d=$(mktemp -d "$R/divider.XXXXXXXX")
    mkdir "$d/rtl"
    cp "$rtl/$top.sv" "$rtl/BlockPrefixAdder_153.sv" "$d/rtl/"
    "$CHIPAGENT_DIR/.venv/bin/python" -B scripts/qualify_ppa.py "$d/rtl" "$top" \
      --clock clock --period-ps 1000 --io-delay .25 --synthesis-engine yosys \
      --yosys-preserve-hierarchy --docker-cpus 1 --docker-memory-gib 2 --coverage-memory-gib 2 \
      --timeout 900 --output "$d/mapped"
  done
done
```
