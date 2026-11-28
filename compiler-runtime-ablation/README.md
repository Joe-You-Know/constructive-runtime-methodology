# CRT v1.5.0 monitoring-only ablation (CRT151), 2026-11-27

This ablation answers whether the fragment-build penalty in the published CRT1411 paired Windows experiment is caused by the debug-event execution monitor. It concerns the experimental Windows compiler runtime only; the research codec is not involved.

## Design
One `Session` and the same 120 independently rooted revisions (6/8/9/10/11/12 changed groups × 20). Each revision is built **whole** and **fragment** by three arms, each arm with its own in-memory cache:

| Arm | Compiler identity | Debug-event monitor |
|---|---|---|
| `rehash` | rehash compiler executable every build | off |
| `pinned` | session file pins: compiler + all 138 policy files + gate + policy | off |
| `monitored` | the **same** pins | **on** (gated launch, staged read-locked source) |

`monitored − pinned` changes only the monitoring step. Arm order rotates through all six permutations by revision, so each pairwise order occurs in 60 of the 120 revisions. Every contrast is also reported split by which arm ran first.

Machine and toolchain: the same Windows PC and anchors as the published CRT1411 run. Snapshot Clang 19.1.5 (`20a8e84f…`), MSVC `link.exe` 14.44.35207 (`a364af80…`), scoped policy of 138 files. The drivers were compiled with Visual Studio's bundled clang++ 19.1.5.

## Results (median paired difference, ms; 120 pairs each)

| Contrast | Whole | Fragment |
|---|---:|---:|
| monitored − pinned (wall) | +173.2 (120/120 > 0) | +860.7 (120/120 > 0) |
| ↳ compile | +91.8 | +784.8 |
| ↳ link | +81.4 | +80.5 |
| rehash − pinned (wall) | +325.6 | +332.2 |
| ↳ identity check | +328.2 | +328.3 |
| rehash − monitored (wall), the published contrast | +152.7 (published +174.6) | −531.2 (published −469.6) |

- Monitor compile cost per fragment build is 84.1 ms per compiled group (least squares; per-size medians 82.3–84.0 ms from 6 to 12 groups). The monitor costs roughly 82 ms per monitored tool launch.
- Order effect: fragment monitor cost 860.7 ms (monitored first) vs 863.4 ms (pinned first); whole 172.6 vs 173.5 ms.
- 720/720 output executables independently verified against their source (34,816 native calls each). 87,914 monitor events, no rejection.

**Interpretation:** the fragment penalty is the monitor's per-launch overhead. Fragment builds launch 7–13 tools, which outweighs the fixed ~328 ms identity-rehash saving. The implied break-even of about 3–4 launches is a prediction, not a measurement.

## CRT152: per-build process-tree memory (2026-11-28)

This is a second full run of the same design, with one Windows **Job Object per complete build**. Every process the build launches is created suspended, assigned to that job, then resumed. That covers compiler, linker and gate, and the gate's monitored child inherits the job. The driver itself is never in the job. `PeakJobMemoryUsed` is the peak **committed** memory of the whole build's process tree (not working set). The builder launches its tools sequentially, so this is a real per-build peak, not a sum of per-tool peaks. The job's accounting also counts processes per build. The driver waits for each job to drain before reading it and records the wait. This run's maximum wait was 0.5 ms, and nothing lingered.

Results (120 revisions; medians, KiB; 720/720 outputs verified; 87,915 monitor events, no rejection):

| | Whole | Fragment |
|---|---:|---:|
| Peak committed per build: rehash / pinned / monitored | 42,332 / 42,328 / 44,416 | 43,896 / 43,892 / 45,968 |
| monitored − pinned, paired | **+2,092** (120/120 > 0) | **+2,068** (120/120 > 0) |
| rehash − pinned, paired | 0 (IQR −16 … +20) | 0 (IQR −24 … +32) |
| Largest single process, monitored − pinned | +292 | −28 |
| Processes per build: rehash = pinned / monitored | 3 / 7 | groups+2 / 22–40 |

The monitor adds about 2.1 MB (≈ 4.8%) to a build's peak committed memory, consistently and independent of order. The extra comes from the gate processes running alongside the tool, not from a larger compiler: the largest single process is essentially unchanged. Per-build rehashing has no memory effect. The order splits match within 12 KiB.

Timing in this run repeats CRT151: monitored − pinned is +180.6 ms whole and +930.2 ms fragment, and rehash − pinned is about +345 ms. Absolute times in **every** arm were about 8–10% higher than in CRT151 (pinned whole 657.7 vs 602.3 ms). The run started only after no Unreal Editor process had been running for 60 s. The cause of the remaining difference is unknown, so CRT151 stays the timing reference.

Files: `crt152_memory_ablation.cpp` wraps `CreateProcessW` in the driver only and leaves the shared sources unmodified. Also `memory_ablation_report.py`, `run_memory_ablation_windows.ps1` and `memory_ablation_20261128.json`. SHA-256 as served: json fcfb7503038cd58c6415d71346d77d93057e0e61b11280d169b0c60fdc106da2 · cpp e9a0ed6adc498164c431695bea78db9dfda7eb99a88a7fffd5c9bf3f65752214 · report 91a27c78b5662915d4594125011b95d5a158f4fee558f15f24b564e28c54026b · runner b16662bcb0e9146345c27da6241bada80f2e5bdd3db5a3b8ad5b3d3416c10121.

An earlier CRT152 attempt (2026-11-28 02:27Z) stopped at build 337 of 720. That came from a fail-closed check that rejected a build whose job still held a running process at the moment it was read. The drain wait above replaced it. That attempt's partial results are not used.

## Limits
- One machine, one synthetic fixture, no independent replication.
- In CRT151, `launched_peak_kib` is the directly launched process (the gate in `monitored`), so it is not comparable across arms. Use the CRT152 job figures for memory.
- CRT152 memory is committed memory (private commit charge), not working set.
- `security_acceptance_met: false`. This is a timing ablation, not a security evaluation.
- The 13 MB monitor event log is not included. It is available on request.

## Reproduce
Place these files into an extracted v1.5.0 kit (`src/` and the kit root), then from that root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\run_ablation_windows.ps1 -Snapshot <disposable LLVM snapshot> -ExternalDependency <VS Setup Configuration DLL> -ApprovedDependencies .\approved_dependencies.tsv -Trials 20
```

The linker path and SHA default to the original machine's. Supply your own with `-Linker` and `-TrustedLinkerSha`. `-HostClang` sets the compiler used to build the drivers.

SHA-256 of the files as served from this repository: `ablation_20261127.json` 4f5e2102dd03771c3f1fd7483f4b503f79adae27a3eefc2579e2b36b8ec56411 (LF line endings; the run machine's original CRLF file is ce35455a37b34e84c9168b581a7aabe606e4b95603ed859abdfdce88e0c6a1e2, with identical content) · `crt151_monitor_ablation.cpp` 563d4a2b2f6555497825a9310c109e3b7a14d06a07d3c2daff4cd8314f615924 · `ablation_report.py` 0c5736cf22243edaccb372501667c9f40493bef24826be2b0fab259a63b08c2b · `run_ablation_windows.ps1` 5f961397bbf916265e0c8887be90c3d9027693bfbadac5548bd6dbd17cfcb9dc
