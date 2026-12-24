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
