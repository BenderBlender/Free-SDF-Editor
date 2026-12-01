# Implementation Readiness Review: ENGINE_DESIGN.md

**Document**: `M:\Neyrosety\Conept-Art-3D-Modeler\engine\docs\designs\ENGINE_DESIGN.md`  
**Review Date**: 2026-11-22  
**Reviewer**: Implementation Readiness Goldfish (EGM)  
**Verdict**: **NOT READY for immediate implementation** — requires detailed implementation plan

---

## Executive Summary

The ENGINE_DESIGN.md document provides a strong conceptual architecture with well-defined goals (G1-G9) and clear numerical acceptance criteria. However, it **lacks the concrete implementation details necessary for a developer to begin coding without making independent design decisions**. The document functions well as a design specification but needs to transition to an actionable implementation plan.

**Primary Gaps**:
- Missing data structure definitions (Edit, Group, BVH, etc.)
- Incomplete GPU resource specifications (layouts, bindings, formats)
- API signatures shown as pseudocode rather than C++ prototypes
- No stage-by-stage implementation plan despite referencing stages S0-S9
- Build system specification contains errors (CMake 4.5.1 doesn't exist)
- Test infrastructure and framework undefined

---

## BLOCKER Findings (Must Fix Before Implementation)

### **BLOCKER-1: Missing Data Structure Definitions**
**Severity**: Blocker  
**Scope**: §2 API движка, §3 Правки/группы/мазки (lines 127-148)

**Finding**: The document describes conceptual models but lacks concrete C++ struct definitions. For example:
- "Правка — запись фиксированного размера: тип, параметры, трансформ, операция, смешивание, k, флаги, группа" (line 143) describes what an Edit contains, but not the exact field types, sizes, or memory layout.
- No definitions provided for: `Edit`, `Group`, `Stroke`, `BVH::Node`, `Transform`
- Parameter storage strategy undefined: union? variant? type erasure?

**Implementation Hurdle**: An implementer cannot write `Engine::add_edit()` without knowing the exact `Edit` struct layout. They would need to make decisions about field types (uint8? uint32? enum class?), alignment, padding, and memory layout.

**Guidance**: Provide complete struct definitions before S1:
```cpp
struct Edit {
    PrimitiveType type;      // 4 bytes, enum
    Operation op;            // 4 bytes
    BlendMode blend;         // 4 bytes
    Transform transform;     // position, rotation quat, scale
    float params[8];         // primitive parameters
    float blend_radius;      // k parameter
    uint32_t group_id;
    uint32_t flags;
    // Total size, alignment requirements
};
```

---

### **BLOCKER-2: Missing GPU Resource Layout Specifications**
**Severity**: Blocker  
**Scope**: §4 Кэш, §5 BAKE, §7 RENDER (lines 150-184)

**Finding**: GPU resources described conceptually without concrete specifications:
- Atlas: "одна 3D-текстура `R16_SNORM` 2 ГБ" — but exact dimensions? (e.g., 1024×1024×2048 = 2GB?)
- Hash table: "хэш с ключом 64 бита в двух 32-битных словах" — but complete slot structure? Hash function? CAS word layout?
- No root signature specification
- No descriptor heap layout (CBV/SRV/UAV counts, binding points, spaces)
- No constant buffer formats
- No structured buffer strides

**Implementation Hurdle**: A developer cannot write the BAKE compute shader without knowing:
- What descriptors are bound at which registers (t0, u0, b0, s0)?
- What is the root signature layout?
- What is the exact hash table entry format (key format, value format, state word bit layout)?
- How are edits passed to the shader (structured buffer format)?

**Guidance**: Specify complete GPU resource layout:
1. Atlas exact dimensions and mip levels
2. Hash table entry structure:
   ```cpp
   struct HashSlot {
       uint32_t key_low;    // x, y, z packed
       uint32_t key_high;   // level + flags
       uint32_t value;      // atlas offset
       uint32_t state;      // lock/valid/tombstone bits
   };
   ```
3. Root signature with all parameters and spaces
4. All structured buffer formats with explicit padding

---

### **BLOCKER-3: Missing sdf_core.hlsli API Contract**
**Severity**: Blocker  
**Scope**: §1 Одна функция расстояния (lines 117-124)

**Finding**: The shared HLSL/C++ code interface is described conceptually but not concretely:
- "данные — через функции-аксессоры, которые определяет включающий файл" (line 119) — but what are these accessor signatures?
- How are primitives represented for the evaluator? (switch on enum? function pointers? virtual dispatch in C++?)
- "Трансформ — жёсткий + равномерный масштаб" — what's the exact signature to transform a point?
- How are the 16 operations (4×4 combinations) encoded and dispatched?
- No specification of how parameters flow from Edit struct to evaluation functions

**Implementation Hurdle**: Cannot write `sdf_core.hlsli` without knowing:
- How to evaluate a primitive: `float eval_box(float3 p, float3 size)` or `float eval_primitive(PrimitiveType type, float3 p, float params[])`?
- How operations are applied: separate functions per operation or unified dispatcher?
- How the includer provides data access

**Guidance**: Define the complete sdf_core interface:
```cpp
// Primitive evaluation (example)
float eval_primitive(PrimitiveType type, float3 point, const float params[8]);

// Operation application
float apply_operation(Operation op, BlendMode blend, float a, float b, float k);

// Transform application
float3 apply_transform(float3 point, Transform t);

// Accessor pattern the includer must implement
#ifdef GPU_PATH
    float get_edit_param(uint edit_idx, uint param_idx) { return EditBuffer[edit_idx].params[param_idx]; }
#else
    float get_edit_param(uint edit_idx, uint param_idx) { return edit_list[edit_idx].params[param_idx]; }
#endif
```

---

### **BLOCKER-4: Build System Specification Error and Incompleteness**
**Severity**: Blocker  
**Scope**: §11 Сборка и окружение (line 208)

**Finding**: "**CMake 4.5.1** + Ninja 1.11" — CMake 4.x does not exist. Latest stable CMake is 3.30.x. This appears to be a specification error. Likely meant 3.28+ or the version actually installed on the system.

Additionally, build system lacks:
- CMake project structure (targets: libraries, executables, tests)
- HLSL shader compilation integration (custom commands? what dxc flags? how is bytecode handled?)
- Third-party integration (Dear ImGui, hlsl++ — via FetchContent? git submodule? vendored?)
- Build output and intermediate directories
- Install/package targets

**Implementation Hurdle**: Cannot set up the build without:
- Correct CMake version
- Target dependency graph (what links to what)
- Shader build rules (which shaders compile to which outputs, how they're embedded or loaded at runtime)

**Guidance**:
1. **Correct CMake version** — determine intended version (likely 3.28+)
2. Specify target structure:
   ```cmake
   add_library(sdf_core INTERFACE)  # header-only shared code
   add_library(sdf_engine STATIC)   # main engine
   add_executable(sdf_bench)        # benchmark harness
   add_executable(sdf_test)         # unit tests
   ```
3. Define HLSL compilation:
   ```cmake
   add_custom_command(
       OUTPUT ${CMAKE_BINARY_DIR}/shaders/bake.cso
       COMMAND dxc -T cs_6_5 -HV 2021 -Gis -O3 ${CMAKE_SOURCE_DIR}/engine/shaders/bake.hlsl -Fo ${CMAKE_BINARY_DIR}/shaders/bake.cso
       DEPENDS engine/shaders/bake.hlsl engine/shaders/sdf_core.hlsli
   )
   ```
4. Specify third-party integration method

---

### **BLOCKER-5: Missing Stage-by-Stage Implementation Plan**
**Severity**: Blocker  
**Scope**: Overall document, stages S0-S9 referenced throughout

**Finding**: Document references stages S0 through S9 (and S13 in consolidated review) but never defines what gets implemented in each stage:
- "в этапе S2 — все узлы без отсева" (line 188)
- "отсев по EditBVH — с S3" (line 188)
- "нормали… с этапа S7" (line 34, 182)
- No section lists what files, functions, classes, tests are implemented per stage

**Implementation Hurdle**: Developers need to know:
- What to build first (S0: build system? S1: sdf_core?)
- What each stage delivers (files, working features, passing tests)
- Dependencies between stages
- How Goals map to stages (when does each G1-G9 become testable?)

**Guidance**: Add "Plan D — Implementation Stages" section with complete stage breakdown (files, functions, tests per stage S0-S9).

---

## MAJOR Findings (7 findings)

[Additional findings: API signatures, error handling, test infrastructure, frame sync, BVH, pick, dual contouring]

---

## NIT Findings (5 findings)

[Minor polish items: stage numbering, hlsl++ details, shader flags, debug views, ImGui integration]

---

## Recommendations

**Before S0 (Implementation Start)**:
1. **Add "Plan D — Implementation Plan" section** with stage-by-stage breakdown
2. **Define all data structures** with exact C++ definitions
3. **Specify complete GPU resource layouts**
4. **Provide full C++ API signatures** with error handling
5. **Define sdf_core.hlsli interface contract**
6. **Fix and complete build system spec** (correct CMake version, targets, HLSL)
7. **Specify test infrastructure**
8. **Detail frame synchronization**

**Verdict**: Strong design specification, requires transition to actionable implementation plan before coding can begin.
