# Zoom-Out Review: ENGINE_DESIGN.md

**Target Document:** `engine/docs/designs/ENGINE_DESIGN.md`
**Review Standard:** Zoom-Out (simplicity, YAGNI, codebase reuse, no premature details, root problem focus)
**Reviewer:** egm-zoom-out
**Date:** 2026-11-22

---

## Executive Summary

The document is **implementation-ready with minor concerns**. It is comprehensive, well-structured, and includes measurement benchmarks. However, there are several violations of the Zoom-Out Standard: premature architectural speculation, reinventing existing code patterns, premature optimization details, and altitude drops into low-level implementation.

**Blocker-level issues:** None (document can proceed)
**Major issues:** 3 (architectural speculation, codebase divergence, premature optimization)
**Nits:** 4 (altitude drops, redundant specifications)

---

## Context Sufficiency: ✅ PASS

The document provides clear context:
- **What:** SDF-based 3D modeling engine for concept art (mechs, robots, ships)
- **Why:** Combine ConjureSDF sharpness with Turitzin speed for thousands of edits
- **Root Problem:** Previous prototype failed on both sharpness and determinism; need to reconcile caching (speed) with precision (sharp edges)

The problem statement (§ "The Problem"), goals (G1-G9), and measurements (EDGE_ERROR_RESULTS.md) are well-defined.

---

## Findings

### **[Major]** M1: Reinventing the Wheel — Octree Atlas Already Exists

**Affected Scope:** §C.1-C.2, Plan D stages S3-S4

**Finding:**
The design proposes building a **hash-table-based brick atlas** from scratch (§4, §C.2):
- `HashSlot` structure with lock-free CAS
- Custom hash function `(x*73856093) ^ (y*19349663)...`
- Manual tombstone management and rehashing at 50% fill

**However**, the codebase already contains:
- `engine/include/sdf_engine/octree_atlas.h` — octree node storage with GPU upload
- `engine/src/octree_atlas.cpp` — flat array of nodes, 16-bit indices
- `engine/include/sdf_engine/gpu_memory_manager.h` — brick allocation with `BrickKey{x,y,z}` using `std::map`

**Simplicity Rationale:**
The design never mentions or evaluates the existing `OctreeAtlas` and `GPUMemoryManager` classes. According to the Zoom-Out Standard §4 "Leverage Existing," the document must:
1. Acknowledge existing components
2. Explain why they are inadequate for this design (e.g., octree structure vs. flat pyramid of levels)
3. Propose refactoring/reusing them, or explicitly reject them with rationale

**Recommendation:**
- **Option A:** Refactor `OctreeAtlas` into the flat hash-based pyramid structure (reuse the GPU upload and memory management patterns)
- **Option B:** Explicitly state in "Alternatives Considered" why the existing octree approach is rejected (e.g., "Alt-11: octree vs. hash — octree pointer updates are complex during partial rebake; hash table with lock-free inserts is simpler for incremental updates")

Currently, the design creates a parallel data structure without justification, violating codebase reuse principles.

---

### **[Major]** M2: YAGNI Violation — Speculative "Zone Weight" API

**Affected Scope:** §2 API, line 137

**Finding:**
The API includes:
```cpp
set_zone_weight(…) → вес в приоритете резидентности; в этапе = 1, API — этапа приложения
```

The document explicitly states this feature is **not for this stage**: "в этапе = 1, API — этапа приложения" (this stage always uses weight=1, API is for the application stage).

**Simplicity Rationale:**
This is a classic YAGNI violation (Zoom-Out Standard §2). The API surface should not include speculative hooks for future features. If zone weighting is needed in stage 2 (the application layer), add it then.

**Recommendation:**
Remove `set_zone_weight` from the current API contract (Plan C §C.4). If you want to document it as a future extension, move it to § "Future Improvements" (line 1010).

---

### **[Major]** M3: Premature Optimization — Detailed Hash Table Mechanics Without Proven Bottleneck

**Affected Scope:** §4, §C.2 (lines 150-157, 443-452)

**Finding:**
The design specifies:
- Lock-free 32-bit CAS on state word
- Deduplication before insert
- Tombstone management with 25% compaction threshold
- Specific hash function with magic primes
- Grow-at-50%-fill policy

These are **implementation-level optimizations** specified before the hash table is proven to be a bottleneck. The document does not provide:
- Measurements showing that a simpler `std::unordered_map` (CPU-side) or a basic GPU hash table would be inadequate
- Evidence that lock contention or insertion conflicts are a real problem at the expected scale

**Simplicity Rationale:**
Zoom-Out Standard §2 "Premature Optimization" — avoid introducing complexity before bottlenecks are proven. The design should start with the simplest correct approach (e.g., a standard concurrent hash map on CPU for tracking bricks, with GPU buffer mirroring it) and measure performance before adding lock-free atomics and tombstone compaction.

**Recommendation:**
- Defer hash table implementation details to S3/S4 measurement phase
- In the design, specify only the **contract**: "per-level hash table mapping (level, x, y, z) → atlas offset, thread-safe for concurrent inserts during bake"
- Let the implementation start simple (e.g., CPU-side `std::unordered_map` with mutex, or GPU-side atomic increment for slot allocation) and optimize if benchmarks show it's a bottleneck

This is similar to the document's own logic for "доводка B" (refinement pass B): **decide after measuring**.

---

### **[Nit]** N1: Altitude Drop — Pseudocode and Minor Helpers in High-Level Architecture

**Affected Scope:** §7 RENDER (lines 177-185), §C.3 (lines 474-490), §C.7 (lines 580-583)

**Finding:**
Several sections drop into code-level detail:
- **§7 RENDER:** "DDA по кирпичам," "спуске на мелкий уровень DDA начинается с точки входа" — these are algorithm implementation details
- **§C.3:** Full pseudocode contract for `sdf_core.hlsli` with `#ifdef SDF_CORE_GPU` accessor pattern
- **§C.7 Dual Contouring:** "Eigen + Tikhonov λ=0.01, clamp vertex to cell" — solver details

**Simplicity Rationale:**
Zoom-Out Standard §3 "Anti-Weeds" — high-level design should focus on **component boundaries, data flow, and interfaces**, not loop-level logic or minor helper function signatures. Söderlund's trilinear intersection and DDA traversal are well-known algorithms; the design should reference them by name, not specify their inner workings.

**Recommendation:**
- **§7 RENDER:** Simplify to "Ray marches through brick hierarchy via DDA, using trilinear intersection (Söderlund 2022) at sign changes. Level selection per brick, not per ray."
- **§C.3:** Move the `#ifdef` accessor pattern to a code comment or implementation note; the design should say "single HLSL source, shared by GPU and CPU via hlsl++ library" without showing the preprocessor mechanics
- **§C.7:** "DC meshing with QEF-based vertex placement (Eigen, Tikhonov regularization)" is sufficient; solver hyperparameters are implementation tuning

This is a **soft nit** — the details don't block implementation, but they clutter the architectural view.

---

### **[Nit]** N2: Over-Specification of Frame Sync Mechanics

**Affected Scope:** §10, §C.5 (lines 197-204, 554-570)

**Finding:**
The document specifies:
- Exact fence slot calculation: `frame_idx = g_fence_value % 2`
- Exact synchronization order: `WaitForSingleObject(fence_event) → WaitForSingleObject(swapchain_waitable)`
- Waitable swapchain latency setting (DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)

**Simplicity Rationale:**
This is standard D3D12 double-buffering. The design already has working D3D12 infrastructure in `bench/main.cpp` (lines 24-46 show the exact same fence pattern). The high-level design should state: "2 frames in flight with fence synchronization, waitable swapchain for 1-frame latency" and defer the loop mechanics to implementation.

**Recommendation:**
Simplify §10 to state the **latency target** (G4: ≤ 2 frames input-to-pixel) and **mechanism** (waitable swapchain, 2 frames in flight), without pseudocode. The existing `bench/main.cpp` already demonstrates the pattern.

---

### **[Nit]** N3: Redundant "Alternatives Considered" — Multiple Hash Table Variants

**Affected Scope:** § "Alternatives Considered" entries Alt-11, Alt-12, Alt-13, Alt-14 (lines 313-328)

**Finding:**
Four alternatives discuss hash table vs. octree vs. dense map vs. 64-bit keys. This is **internal implementation detail**, not a high-level architectural choice. The alternatives section should focus on **user-facing or architectural trade-offs** (e.g., Alt-1 "точный расчёт всех правок" is a good architectural alternative; Alt-13 "30-bit key vs. 64-bit key" is not).

**Simplicity Rationale:**
Zoom-Out Standard §3 "Anti-Weeds" — the alternatives section should justify **big decisions** (e.g., cache-based vs. real-time evaluation, mesh vs. direct SDF rendering), not data structure minutiae.

**Recommendation:**
Consolidate Alt-11, Alt-12, Alt-13, Alt-14 into a single alternative: "Alt-11: Octree/VDB vs. Hash Table — octree requires pointer updates during partial rebake; hash table allows independent per-brick inserts. Rejected: start with hash (simpler incremental update), revisit if traversal becomes a bottleneck."

---

### **[Nit]** N4: Missing Justification for CMake 4.5.1 Preview

**Affected Scope:** §11 (line 208)

**Finding:**
The design mandates **CMake 4.5.1 preview** (Kitware unstable build) but does not explain why the stable CMake 3.x (already on the system) is inadequate.

**Simplicity Rationale:**
Zoom-Out Standard §2 "Simplicity" and §4 "Platform Standards" — prefer stable, widely-available tooling unless there's a proven need for bleeding-edge versions. Using a preview build introduces risk (bugs, poor documentation, team onboarding friction).

**Recommendation:**
- If CMake 3.x is insufficient, state **why** (e.g., "required for HLSL shader compilation integration via add_custom_command" — though CMake 3.20+ supports this)
- If CMake 4.5.1 is not actually required, downgrade to CMake 3.20+ (already specified as the project minimum in `engine/CMakeLists.txt`, line 1)

Likely this is a copy-paste artifact from owner specifications; verify whether the preview version is truly needed.

---

## Summary of Recommendations

| ID | Severity | Action |
|----|----------|--------|
| M1 | Major | Acknowledge and evaluate existing `OctreeAtlas` / `GPUMemoryManager`; reuse or explicitly reject |
| M2 | Major | Remove `set_zone_weight` API from this stage (move to "Future Improvements") |
| M3 | Major | Defer hash table optimization details to measurement phase; specify only the contract |
| N1 | Nit | Simplify §7, §C.3, §C.7 — remove pseudocode, keep architectural description |
| N2 | Nit | Simplify §10, §C.5 — remove fence loop pseudocode (already exists in `bench/main.cpp`) |
| N3 | Nit | Consolidate Alt-11 through Alt-14 into one "data structure choice" alternative |
| N4 | Nit | Justify CMake 4.5.1 preview requirement or downgrade to stable 3.x |

---

## Strengths of the Design (Not Issues)

The following aspects are **well-executed** and align with the Zoom-Out Standard:

1. **Root Problem Focus (§2):** Clear measurement-based problem statement with quantified cache error (EDGE_ERROR_RESULTS.md)
2. **Simplicity of Core Idea:** Turitzin cache + Söderlund intersection + error-driven LOD is a focused solution
3. **Deferred Decisions:** "доводка B" (refinement pass) and "режим C" (ray tracing) are explicitly deferred to post-measurement stages (correct YAGNI application)
4. **No Architectural Dead-Ends:** The brick cache design allows adding ray-traced lighting (mode C) later without restructuring
5. **Test-Driven Specification:** Goals G1-G9 are measurable, with acceptance tests per stage (S0-S9)

---

## Verdict

**Recommendation:** Proceed to implementation with **revisions to address M1, M2, M3**.

The document is fundamentally sound and ready for S0-S1 work. The major issues are **architectural housekeeping** (acknowledge existing code, remove YAGNI API, defer premature optimization) rather than flaws in the core approach. Addressing M1-M3 will improve long-term codebase health and reduce technical debt.
