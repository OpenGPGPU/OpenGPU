# Agent contribution rules

These contribution rules apply to the GPU repository only. Do not impose its
PR, CI or branch-protection requirements on other repositories, including
worktrees checked out under this repository's `.artifacts/` directory.

Create temporary worktrees and experimental checkouts for GPU tasks only under
this repository's `.artifacts/worktrees/` directory. Do not create `gpu-*` or
`FlashSim-*` sibling workspaces under `~/workspace`. Keep independent
repositories' primary directories in place; their location does not subject
them to the GPU PR rules. Remove ended outputs and temporary worktrees under
the cleanup rules below.

All changes must be submitted through a pull request. Work and create commits
on topic branches; never commit, merge, or push directly to `main` or `master`.
Keep existing unpublished work intact and submit it from a topic branch.
Required CI must pass before a PR is merged. Do not bypass branch protection.

Keep `Scala regression` (`.github/workflows/scala_regression.yml`) disabled.
Do not enable or trigger it: its broad test workload is intentionally disabled
because it is too large. Use the existing protected PR `Scala CI`, focused local
tests and explicitly scoped qualification runs. Unexecuted Scala/RTL, integration
or product checks remain pending; disabling this workflow does not waive them.

Keep at most two pull requests open at once, including drafts. Finish and merge
ready work before opening another PR. Prefer logical commits on an existing
topic branch over additional stacked PRs. Close superseded or deferred PRs while
preserving all unmerged source branches; reopen an existing PR when it is ready
and a slot is available.

After implementation and relevant local validation pass, automatically mark a
Codex PR ready for review (or create it without draft mode) and enable GitHub
auto-merge with the rebase method. The user has authorized this workflow; do not
ask for another merge confirmation. Preserve logical commits; do not squash.
GitHub must still require the current protected `ci-ok` check and an up-to-date
branch. Update the topic branch when needed; never bypass protection or push to
`main`/`master`. Keep genuinely unfinished implementation in draft mode.

Remove task-specific build outputs, simulation data, caches and logs as soon as
their development, validation or diagnosis use ends; do not wait for PR merge.
Verify no active process or other worktree needs the data. Preserve unpublished
source changes, shared tools or artifacts still in use, and data the user
explicitly wants kept. An unmerged PR alone is not a reason to retain generated
process data.
Check symbolic links and cross-worktree artifact references before deleting
shared outputs. An empty open-file listing alone does not establish that an
artifact is unused; a later verification step may still need it.

After a PR merges, promptly clean up its temporary local worktrees and local
topic branches. Verify the worktree is clean and no active process needs it,
and the local branch still matches the merged PR head before deleting it.
Preserve unmerged or unpublished source work. Never remove the main workspace
as part of this cleanup.

Keep GitHub's `delete_branch_on_merge` enabled. Delete a leftover remote head
only when it still matches the merged PR head and has no open PR. Preserve
branches used by active local worktrees.

# Validation documentation

Commit source changes, concise final results, relevant limits and reproducible
test commands. Do not retain or archive raw evidence or process data by default:
this includes performance logs, source manifests, emission hashes, pending/resume
records, intermediate qualification reports, evidence snapshots and duplicate
generated models. Use `.artifacts/` only for temporary files needed by active
work, then delete them when that use ends, following the cleanup rules above.
Do not append running progress diaries or commit generated process data or
frozen evidence JSONs (formerly `docs/performance/`). Documentation records only
final results, limits and reproduction commands; keep raw data only when the
user explicitly requests it.

# ARTI simulation

Run ARTI guests with FlashSim only. Verify the linked QEMU backend before
booting. If the matching FlashSim model is unavailable, leave the affected
cases pending. Within this workflow use Verilator only for separate speed
comparisons. This does not change standalone Scala or RTL development tests.

# System-level GLES compatibility

Use [ARTI](docs/FUNCTIONAL_QUALIFICATION.md#system-level-gles-compatibility)
as the final acceptance environment for system-level GLES compatibility.
Run the claimed cases in the Debian guest through the OpenGPU driver and
target RTL. Keep focused tests for development and report any cases still
awaiting ARTI validation separately.

# Development test resolution

Routine rendering tests must use frame sizes no larger than 640x480; prefer
smaller images when they cover the behavior. Use `GraphicsTestResolution` for
frame-scale fixtures. Run 1280x720 only as an explicit extended qualification
with `-Dopengpu.productQualification=1`, outside the regular PR/nightly lanes.
Keep supported RTL capacities. The GPU alignment product target remains 2 CUs at
640x480 and 60 FPS, but full six-scene 640x480 product qualification is deferred
as a final acceptance gate until simulator throughput is optimized. Do not run
or wait for that full-scene qualification in feature PRs; use focused small
frames and resource boundary checks instead. 720p and four-CU profiles are
optional extensions.
Large numeric/address inputs for bounded arithmetic or metadata boundary tests
are allowed when they do not render or exhaustively traverse a large frame.

# Local qualification environment

Before searching the machine for Verilator, firtool, sbt, Java, Mesa or the
qualification container, read [Local qualification environment](docs/LOCAL_QUALIFICATION_ENVIRONMENT.md).
It records the pinned tool paths, the shared GSS6/GJP6 model build command and
the artifact/worktree layout used by earlier sessions.
