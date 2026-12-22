# ACS: Extreme Memory and Execution Efficiency Standard

**Controlling Amendment:** Sections 51–67 impose the mandatory whole-program storage-reuse model. Sections 68–77 impose the mandatory formal-verification regime and control verification requirements throughout this standard. Section 78 imposes the controlling safety-critical engineering regime and takes precedence over optimization, performance, memory, schedule, and convenience requirements wherever they could weaken a safety obligation. Where wording conflicts, the later controlling amendment governs its subject. A project-specific exception must identify the exact correctness, concurrency, ABI, hardware, timing, proof-theoretic, safety, or external-environment constraint that prevents compliance. Convenience, readability alone, development cost, delivery pressure, or local ownership preference is not an acceptable exception.

**Version:** 1.1 Draft  
**Classification:** Mandatory Engineering Standard  
**Language:** ISO C23  
**Normative Standard:** ISO/IEC 9899:2024  
**Scope:** All source files, translation units, functions, modules, libraries, generated code, architecture interfaces, and production executables.

---

# 15. Fundamental Optimization Requirements

## 15.1 Governing Objective

Every implementation SHALL achieve the lowest practical memory consumption and execution cost while preserving complete correctness.

Performance and memory consumption are independent optimization dimensions. Neither SHALL be sacrificed without an explicitly established engineering justification.

The primary memory objective SHALL be to minimize the amount of distinct physical storage required by the program through elimination, lifetime overlap, storage overlay, in-place processing, and repeated reuse.

The primary execution objective SHALL be to minimize the work required to produce the required result.

A numerical quota is a constraint check, not an optimization method. Assigning a smaller quota, changing a limit, or declaring a module compliant SHALL NOT count as memory optimization.

The selected implementation SHALL minimize simultaneously live storage and unnecessary memory traffic. An implementation that retains separate storage for objects whose lifetimes do not overlap SHALL be rejected when safe storage overlay is practical.

## 15.2 Mandatory Optimization Priorities

Every implementation SHALL prioritize:

1. Elimination of unnecessary data and computation.
2. Minimum valid object representation.
3. Minimum object lifetime.
4. Minimum allocation and allocator overhead.
5. Minimum memory copying and movement.
6. Maximum practical memory locality.
7. Minimum algorithmic complexity.
8. Minimum unnecessary instruction execution.
9. Maximum useful instruction-level and data-level parallelism.
10. Minimum executable size consistent with execution requirements.

Optimization SHALL be applied to the entire operation, not individual source expressions in isolation.

## 15.3 Storage Reuse Is the Required Method

ACS SHALL NOT treat per-module byte quotas as the method of memory optimization.

Before adding a new buffer, array, object pool, cache, temporary, or allocation, the implementation SHALL first determine whether existing storage can be reused safely.

The implementation SHALL minimize the maximum amount of storage whose lifetimes overlap. It SHALL NOT sum the storage of mutually exclusive operations when those operations can share one correctly aligned storage region.

A memory report is evidence of what the program consumes. It is not a substitute for an architecture that reuses storage.

Platform capacity and hard execution-context stack limits SHALL still be verified. Such limits SHALL not be used to justify retaining avoidable duplicate storage.

---

# 16. Memory Minimization

## 16.1 Elimination and Reuse Before Compression

Memory SHALL first be reduced by eliminating unnecessary storage and reusing storage whose previous contents are dead.

The following sequence is mandatory before introducing additional storage:

1. Remove objects that are never read or whose results are unnecessary.
2. Remove duplicate representations of existing information.
3. Recompute inexpensive derived values instead of retaining them.
4. Shorten object lifetimes.
5. Perform the operation in place when valid.
6. Reuse an existing buffer after its final use.
7. Overlay mutually exclusive temporary objects.
8. Reuse pool slots and place free-list metadata inside unused slots where practical.
9. Reuse one workspace across sequential phases.
10. Reduce representation size only after eliminating and reusing storage.
11. Reconsider the algorithm if it still requires unnecessary simultaneous data.

Shrinking an unnecessary object is inferior to eliminating it. Allocating a second temporary buffer is inferior to proving that the first buffer can be reused.

## 16.2 Object Lifetime

Every object SHALL have the shortest lifetime consistent with its function.

Objects SHALL NOT remain allocated after their final required use.

Temporary objects SHALL be scoped to the smallest region in which they are necessary.

Intermediate results SHALL NOT be retained when recomputation is cheaper than the memory required to preserve them.

Persistent storage SHALL require an identifiable lifetime requirement.

Objects SHALL NOT be made static merely to avoid stack consumption.

## 16.3 Object Count

Every module SHALL account for the number of simultaneously live objects.

The following practices SHALL be avoided:

- Maintaining duplicate copies of the same data.
- Retaining obsolete intermediate results.
- Keeping completed requests in memory unnecessarily.
- Maintaining unused capacity without a demonstrated requirement.
- Storing values that can be derived cheaply.
- Allocating separate objects for data that can share a valid bounded representation.

Object count SHALL be included in memory analysis.

## 16.4 Memory Accounting Is Verification, Not Optimization

Memory accounting SHALL expose the actual physical storage used by the implementation. It SHALL NOT be used as a replacement for storage reuse.

Accounting SHALL include payload, padding, alignment, allocator metadata, unused pool slots, temporary workspace, stack frames, thread-local storage, runtime buffers, and dependency-owned storage.

A linker map and compiler layout reports SHALL identify static placement and object sizes. Peak simultaneous storage SHALL be calculated from object lifetimes and verified under the maximum supported concurrency.

The preferred result is not a module that fits an arbitrary quota. It is an implementation that requires fewer distinct bytes because mutually exclusive lifetimes share the same storage.

---

# 17. Type and Representation Optimization

## 17.1 Integer Storage

Integer objects SHALL use the smallest valid storage representation that satisfies their documented mathematical range and interface requirements.

Engineers SHALL determine the actual range before selecting a type.

The type `int` SHALL NOT be used automatically for every integer variable.

The type `long` SHALL NOT be selected automatically merely because it is wider on a particular implementation.

The type `long long` SHALL NOT be used when a narrower type fully satisfies the requirement and the wider representation provides no measured advantage.

The following selection procedure SHALL be followed:

| Requirement | Preferred investigation |
|---|---|
| Boolean state | `bool` |
| Small nonnegative counter | `uint8_t` or `uint16_t` |
| Bounded identifier | Smallest valid unsigned integer type |
| Fixed-width protocol value | Exact-width integer type |
| Object size | `size_t` |
| Pointer difference | `ptrdiff_t` |
| Large arithmetic value | Appropriate 32-bit or 64-bit type |
| Native computational index | Target-appropriate arithmetic type |

Exact-width types SHALL only be assumed available when the implementation provides them.

The resulting storage size SHALL be verified using `sizeof`.

## 17.2 Storage Width Versus Computation Width

Storage optimization SHALL NOT automatically dictate computation type.

Small integer objects SHALL use an appropriate computation type when promotion to that type improves execution efficiency.

Example:

```c
#include <stdint.h>
#include <stdbool.h>

struct counter {
    uint16_t value;
};

static bool counter_increment(struct counter *counter)
{
    unsigned int next = counter->value;

    if (next >= UINT16_MAX) {
        return false;
    }

    counter->value = (uint16_t)(next + 1u);
    return true;
}
```

The stored representation remains compact while the intermediate calculation uses a suitable arithmetic type.

Narrowing conversions SHALL be validated.

Repeated conversions inside hot loops SHALL be eliminated where practical.

## 17.3 Signedness

Unsigned types SHALL be preferred for values that are inherently nonnegative and for explicitly defined modular arithmetic.

Signed types SHALL be used when negative values are part of the mathematical domain.

Signed overflow SHALL never be relied upon.

Implicit signed-to-unsigned conversions SHALL NOT be used to conceal invalid ranges.

Integer promotions SHALL be considered whenever narrow integer types participate in arithmetic or bitwise operations.

## 17.4 Boolean Storage

A single Boolean variable SHALL ordinarily use `bool`.

Large Boolean collections SHALL use bitsets when reducing storage materially benefits the application.

Example:

```c
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define BIT_COUNT 65536u
#define WORD_BITS 64u
#define WORD_COUNT ((BIT_COUNT + WORD_BITS - 1u) / WORD_BITS)

static uint64_t bits[WORD_COUNT];

static bool bit_get(size_t index)
{
    const size_t word = index / WORD_BITS;
    const unsigned int shift =
        (unsigned int)(index % WORD_BITS);

    return ((bits[word] >> shift) & UINT64_C(1)) != 0;
}
```

For large collections, this reduces payload storage from one byte per value to one bit per value when using eight-bit bytes.

Bitsets SHALL be preferred when the access pattern is compatible with word-oriented operations.

Separate Boolean storage SHALL be retained when independent access, atomicity, or object-address requirements justify it.

## 17.5 Floating-Point Storage

Floating-point storage SHALL use the minimum precision that satisfies the application's documented numerical error requirements.

The following rules apply:

- `float` SHALL be evaluated before selecting `double`.
- `double` SHALL be used when the required precision or numerical stability demands it.
- `long double` SHALL require a documented numerical justification.
- Intermediate precision SHALL be evaluated separately from stored precision.
- Floating-point error accumulation SHALL be analyzed.
- Numerical stability SHALL NOT be sacrificed for a smaller representation.
- Fixed-point arithmetic MAY replace floating-point arithmetic when the value domain is bounded and all error and overflow conditions are proven.

Reduced-precision storage SHALL be considered separately from arithmetic precision.

## 17.6 Derived Values

Derived values SHALL NOT be stored automatically.

A field SHALL only be cached when its repeated recomputation costs more than the memory and maintenance overhead of retaining it.

For each cached field, the engineer SHALL determine:

- Bytes added per object.
- Number of simultaneously stored objects.
- Number of reads.
- Number of updates.
- Cost of recomputation.
- Cost of keeping the cached value consistent.

Duplicate information SHALL be removed when its storage cost exceeds its computational benefit.

---

# 18. Structure Layout Optimization

## 18.1 Mandatory Structure Analysis

Every structure used in a large collection, communication interface, or performance-critical operation SHALL have its layout inspected.

The analysis SHALL include:

- `sizeof`.
- `alignof`.
- `offsetof`.
- Member sizes.
- Member alignments.
- Internal padding.
- Trailing padding.
- Total collection footprint.

Example:

```c
#include <stddef.h>
#include <stdint.h>

struct record {
    uint64_t timestamp;
    uint16_t count;
    uint8_t state;
    uint8_t flags;
};

static_assert(sizeof(struct record) <= 16,
              "record exceeds the required target layout");
```

The assertion SHALL only be used when the target ABI explicitly requires that limit.

## 18.2 Member Ordering

Structure members SHALL be ordered to minimize padding while preserving valid interface and access requirements.

Members with larger alignment requirements SHOULD generally be placed before smaller-alignment members.

Example:

```c
struct inefficient {
    uint8_t state;
    uint64_t timestamp;
    uint16_t count;
    uint8_t flags;
};

struct compact {
    uint64_t timestamp;
    uint16_t count;
    uint8_t state;
    uint8_t flags;
};
```

The actual memory improvement SHALL be verified for each target.

When structures appear in large arrays, even small per-object improvements SHALL be calculated across the complete collection.

## 18.3 Hot and Cold Data

Frequently accessed fields SHALL be separated from large infrequently accessed fields when doing so reduces cache traffic and working-set size.

Example:

```c
#include <stdint.h>

struct entity_hot {
    uint32_t identifier;
    uint16_t state;
    uint16_t flags;
};

struct entity_cold {
    char diagnostic_message[256];
};
```

A routine that processes identifiers and states SHALL NOT be forced to traverse diagnostic payloads that it does not use.

Optional payloads SHALL NOT be embedded in every object when separate storage consumes less total memory.

## 18.4 Padding

Packed structures SHALL NOT be used as the default mechanism for reducing memory consumption.

The preferred procedure is:

1. Reorder structure members.
2. Remove redundant fields.
3. Narrow fields whose ranges permit it.
4. Separate optional payloads.
5. Evaluate alternate collection layouts.
6. Verify the resulting object size.

Packed layouts SHALL only be used within a documented platform interface where access alignment and ABI requirements are explicitly satisfied.

## 18.5 Structure Copying

Large structure copies SHALL be eliminated where ownership or lifetime permits.

Functions SHOULD receive a pointer to large immutable objects rather than unnecessarily copying the entire object.

Small structures MAY be passed by value when the target ABI handles them efficiently.

The decision SHALL be based on generated code and measured execution.

---

# 19. Data-Oriented Design

## 19.1 Contiguous Storage

Homogeneous collections SHALL use contiguous storage by default.

Arrays SHALL be preferred over linked structures when the workload primarily involves iteration, indexed access, or predictable collection capacity.

The following representations SHALL be evaluated before selecting individually allocated nodes:

1. Fixed-capacity arrays.
2. Dynamic contiguous arrays.
3. Index-based pools.
4. Ring buffers.
5. Compact sorted arrays.
6. Individually allocated linked objects.

The selected representation SHALL account for payload size, metadata, allocator overhead, cache locality, and update frequency.

## 19.2 Array of Structures

An array of structures SHALL be used when operations usually consume most members of each record together.

Example:

```c
struct particle {
    float x;
    float y;
    float z;
    float mass;
};

struct particle particles[1024];
```

This representation provides contiguous complete records.

## 19.3 Structure of Arrays

A structure of arrays SHALL be evaluated when operations repeatedly process one or a few fields across many records.

Example:

```c
struct particle_arrays {
    float x[1024];
    float y[1024];
    float z[1024];
    float mass[1024];
};
```

This layout permits contiguous access to individual attributes and may improve SIMD processing.

The engineer SHALL compare both forms when the data collection is large enough for layout to affect memory behavior.

## 19.4 Hybrid Layouts

A hybrid layout SHALL be used when groups of fields have distinct access frequencies.

Frequently accessed fields SHALL be colocated.

Infrequently accessed fields SHALL not inflate the active working set.

Hybrid designs SHALL be benchmarked against ordinary array-of-structures and structure-of-arrays layouts.

## 19.5 Index-Based References

For objects stored in a bounded contiguous pool, integer indices SHOULD replace stored pointers when this reduces reference storage.

Index width SHALL accommodate the maximum capacity and invalid-index representation.

All index accesses SHALL be bounds-validated.

A stale index SHALL NOT silently resolve to an unrelated object.

Generational handles SHALL be considered when objects can be destroyed and reused while references remain outstanding.

---

# 20. Allocation Minimization

## 20.1 Default Policy

Dynamic allocation SHALL NOT occur automatically during ordinary computational execution.

When capacity is predictable, storage SHALL be reserved within explicit bounds.

When objects share a lifetime, arena allocation SHALL be preferred over individual allocation when it reduces overhead.

When many objects have identical size and lifetime characteristics, fixed-size pools SHALL be evaluated.

General-purpose allocation SHALL only be used when the required lifetime and capacity behavior cannot be adequately served by bounded alternatives.

## 20.2 Allocation-Free Hot Paths

Performance-critical routines SHALL have zero dynamic allocations during steady-state execution unless a documented requirement makes allocation necessary.

Unexpected allocations SHALL constitute a performance regression.

Allocation frequency SHALL be measured per operation.

Temporary buffers SHALL be reused whenever their lifetimes do not overlap.

## 20.3 Arena Allocation

An arena SHALL:

- Own a bounded memory region.
- Maintain a validated allocation position.
- Satisfy each object's alignment requirement.
- Reject arithmetic overflow.
- Reject capacity exhaustion.
- Define object lifetimes.
- Provide deterministic exhaustion behavior.

An arena SHALL be released as a whole when all objects within its lifetime are no longer required.

## 20.4 Fixed-Size Pools

Fixed-size pools SHALL be evaluated for repeated allocation of similarly sized objects.

Pool metadata SHALL be minimized.

Free lists SHOULD use indices rather than full pointers when the index representation reduces metadata and remains safe.

Double release and invalid release SHALL be detected.

Allocation and release operations SHALL have bounded execution time.

## 20.5 Dynamic Collection Growth

Dynamic arrays SHALL use explicit maximum capacities.

Growth strategies SHALL be selected from actual workload and memory constraints.

Excessive over-allocation SHALL be prohibited.

Repeated small reallocations SHALL be eliminated.

The memory required during growth SHALL account for possible simultaneous existence of both old and new allocations.

A collection SHALL NOT require more simultaneous storage during reallocation than the target can provide. The growth algorithm SHALL account for the old and replacement regions coexisting.

## 20.6 Allocation Arithmetic

Every allocation-size calculation SHALL be checked for overflow.

C23 checked arithmetic SHALL be used where supported.

Example:

```c
#include <stddef.h>
#include <stdckdint.h>
#include <stdlib.h>

static void *allocate_array(
    size_t count,
    size_t element_size
)
{
    size_t total;

    if (count == 0u || element_size == 0u) {
        return NULL;
    }

    if (ckd_mul(&total, count, element_size)) {
        return NULL;
    }

    return malloc(total);
}
```

Allocation failure SHALL not leave partially initialized objects visible to other modules.

---

# 21. Stack Minimization

## 21.1 Stack Capacity Analysis

Every execution context SHALL have a statically or experimentally established maximum stack requirement that fits the target execution environment.

Stack consumption SHALL be analyzed using:

- Function frame sizes.
- Maximum call depth.
- Interrupt nesting.
- Compiler-generated temporary storage.
- ABI requirements.
- Runtime requirements.

## 21.2 Automatic Storage

Small, short-lived automatic objects SHOULD use automatic storage.

Large local arrays SHALL NOT be placed on the stack when their size creates an unacceptable frame.

Unnecessary local copies SHALL be eliminated.

Temporary objects SHALL have the narrowest practical scope.

Variable-length arrays, recursion, and unbounded stack allocation SHALL be prohibited.

## 21.3 Stack Frame Reduction

Large intermediate objects SHALL be replaced with:

- Direct output operations.
- Caller-owned workspaces.
- Reusable bounded scratch storage.
- Smaller temporary representations.

A workspace SHALL only be reused when its prior contents are no longer required and ownership is exclusive.

## 21.4 Compiler Verification

Per-function stack reports SHALL be generated for production builds where supported.

Call-graph analysis SHALL establish maximum simultaneous stack use.

A small individual function frame SHALL NOT be accepted as evidence of a safe total call stack.

---

# 22. Memory Access and Copy Reduction

## 22.1 Zero-Copy Processing

Data SHALL be processed in place whenever:

- The input remains valid.
- Mutation is permitted.
- Ownership is established.
- No later operation requires the original contents.
- The resulting aliasing behavior is valid.

Where mutation is prohibited, borrowed pointer-and-length views SHOULD be used rather than unnecessary copies.

## 22.2 Copy Reduction

Before any large copy, the implementation SHALL establish why both representations must exist simultaneously.

The preferred alternatives are:

- Direct processing of the source.
- Ownership transfer.
- Buffer reuse.
- In-place transformation.
- Bounded views.
- Smaller intermediate representations.

A memory copy SHALL never exist merely to make an interface convenient when an equally safe interface can avoid it.

## 22.3 Standard Memory Functions

Optimized standard memory functions SHALL be preferred over hand-written byte loops until measurement establishes a real advantage.

`memcpy` SHALL be used when non-overlap is guaranteed.

`memmove` SHALL be used when overlap is possible.

The selected function SHALL have a validated length.

Structure padding SHALL not be interpreted as meaningful serialized data.

## 22.4 Memory Initialization

Objects SHALL be initialized before being read.

However, memory SHALL NOT be repeatedly cleared when every affected byte is overwritten with a valid value before its next read.

Partial initialization SHALL cover every byte or member that can be read.

Security-sensitive erasure SHALL use an operation with guaranteed clearing semantics.

---

# 23. Cache and Locality Engineering

## 23.1 Sequential Traversal

Contiguous sequential traversal SHALL be preferred when the algorithm permits it.

Random access SHALL be eliminated where a sequential representation can satisfy the same requirements.

Pointer chasing SHALL be minimized.

Hot data SHALL be placed in a compact working set.

## 23.2 Working-Set Size

Every computationally intensive routine SHALL have an estimated working-set size.

The estimate SHALL include all simultaneously accessed arrays, tables, metadata, and temporary buffers.

A working set exceeding the relevant cache capacity SHALL be investigated.

Data structures SHALL not retain unrelated cold fields in frequently traversed records when separating them reduces cache traffic.

## 23.3 Cache Blocking

Large multidimensional operations SHALL use cache blocking when it improves reuse.

Block dimensions SHALL be selected based on:

- Element size.
- Number of active arrays.
- Cache capacity.
- Alignment.
- Access order.
- Concurrent working sets.

The implementation SHALL benchmark multiple block dimensions.

An arbitrary tile size SHALL not be accepted as an optimization rationale.

## 23.4 Translation Lookaside Buffer

Large scattered memory structures SHALL be evaluated for translation lookaside buffer pressure.

Reducing the number of independently accessed memory regions SHOULD be preferred when it improves locality and reduces address translation overhead.

Memory pools and contiguous arrays SHALL be evaluated before many separate allocations.

## 23.5 Alignment

Natural alignment SHALL always be respected.

Additional alignment SHALL be applied only when it benefits the target architecture or a verified vector implementation.

Alignment padding SHALL be included in memory accounting.

Cache-line padding SHALL only be introduced when false sharing has been demonstrated.

---

# 24. Algorithmic Execution Efficiency

## 24.1 Complexity Requirements

Every significant algorithm SHALL specify:

- Worst-case time complexity.
- Average-case time complexity where relevant.
- Auxiliary space complexity.
- Maximum input size.
- Maximum iteration count.
- Maximum allocation count.
- Maximum recursion depth, which SHALL be zero under ACS.

Algorithms with avoidable quadratic or higher-order complexity SHALL be replaced when a more efficient algorithm meets the same semantic requirements.

A lower-complexity algorithm SHALL not be rejected merely because its implementation requires more source code.

## 24.2 Repeated Work

The implementation SHALL eliminate:

- Repeated parsing of unchanged input.
- Repeated normalization.
- Repeated conversion.
- Repeated full-buffer scanning.
- Repeated calculation of loop-invariant values.
- Repeated searching for already validated data.
- Repeated sorting of unchanged collections.
- Redundant memory initialization.
- Redundant validation of already established immutable invariants.

Cached results SHALL have explicit invalidation rules.

## 24.3 Lookup Strategy

Search algorithms SHALL be selected according to collection size and update frequency.

For small arrays, linear search SHALL be benchmarked before adding index metadata.

For large sorted collections, binary search SHALL be evaluated.

For repeated membership checks, bitsets or indexed representations SHALL be evaluated where the value domain permits them.

For hash tables, memory overhead, load factor, collision behavior, and resize cost SHALL be included in the analysis.

## 24.4 Sorting

Sorting SHALL not be repeated when input ordering has not changed.

When data is frequently queried in a particular order, maintaining the necessary order during updates SHALL be evaluated against full repeated sorting.

Auxiliary sorting memory SHALL be included in peak memory calculations.

## 24.5 Data Reuse

Values used repeatedly SHALL be retained when retaining them costs less than recomputing them.

Values used only once SHALL not be cached without a demonstrated benefit.

The frequency of reuse SHALL be measured or established by workload analysis.

---

# 25. Loop Optimization

## 25.1 Loop Structure

Hot loops SHALL have:

- Simple bounds.
- Predictable access patterns.
- Validated input ranges.
- Minimum necessary work per iteration.
- Minimum necessary memory traffic.
- No unnecessary allocation.
- No unnecessary function dispatch.
- No redundant conversions.

A contiguous array loop SHALL be the default representation when applicable.

## 25.2 Loop Invariant Code Motion

Expressions whose inputs remain unchanged across iterations SHALL be moved outside the loop when the compiler does not already perform the transformation.

Example:

```c
const size_t end = start + count;

for (size_t i = start; i < end; ++i) {
    process(items[i]);
}
```

The calculation of `end` SHALL be validated before the loop.

## 25.3 Loop Fusion

Adjacent loops SHALL be fused when the intermediate representation is not required elsewhere.

Example:

Before:

```c
for (size_t i = 0; i < count; ++i) {
    temporary[i] = input[i] * scale;
}

for (size_t i = 0; i < count; ++i) {
    output[i] = temporary[i] + offset;
}
```

After:

```c
for (size_t i = 0; i < count; ++i) {
    output[i] = input[i] * scale + offset;
}
```

This removes the temporary array and one traversal.

The transformation SHALL preserve numerical semantics, including floating-point requirements.

## 25.4 Loop Fission

Loop fission SHALL be used when separating independent operations reduces register pressure, improves vectorization, or improves locality enough to offset the additional traversal.

## 25.5 Manual Unrolling

Manual loop unrolling SHALL NOT be used as a default technique.

Before unrolling, the engineer SHALL inspect compiler unrolling and vectorization reports.

Manual unrolling SHALL be accepted only when the resulting code provides a reproducible performance benefit without unacceptable binary growth.

## 25.6 Iteration Bounds

Loop bounds SHALL be validated and calculated without overflow.

Repeated bound calculation SHALL be eliminated when the value is invariant.

Iteration counts SHALL be bounded.

No loop SHALL rely on signed integer overflow for termination.

---

# 26. CPU Execution Optimization

## 26.1 Branch Behavior

Branches SHALL be evaluated according to their actual predictability and execution frequency.

Branchless code SHALL not automatically be preferred.

The implementation SHALL compare:

- Branch prediction cost.
- Additional arithmetic.
- Additional memory accesses.
- Register pressure.
- Generated instruction count.
- Input distribution.

An unpredictable branch may justify a branchless implementation.

A predictable branch may be cheaper than multiple unconditional operations.

## 26.2 Division and Modulo

Variable division and remainder operations SHALL be identified in hot paths.

The implementation SHALL first investigate:

- Moving the operation outside the loop.
- Reusing a previously computed result.
- Using a constant divisor.
- Selecting an algorithm that naturally avoids the operation.
- Using an applicable power-of-two representation.

Manual division replacements SHALL preserve the complete required mathematical behavior.

## 26.3 Function Dispatch

Indirect function calls SHALL be evaluated in hot paths.

When the possible implementation is statically known, unnecessary runtime dispatch SHALL be removed.

However, specialization SHALL not introduce disproportionate code duplication.

## 26.4 Computation Versus Storage

An implementation SHALL compare storing a derived result against recomputing it.

A lookup table SHALL only replace computation when its total memory and cache costs are justified.

A cached value SHALL not be retained when its update and invalidation costs exceed its computational benefit.

---

# 27. Function and Interface Optimization

## 27.1 Parameter Passing

Small scalar arguments SHOULD be passed by value.

Large read-only objects SHOULD generally be passed by pointer.

Large mutable objects SHALL use documented ownership or borrowing contracts.

The implementation SHALL avoid copying complete structures merely to pass a small subset of their fields.

## 27.2 Pointer and Length Interfaces

Variable-length memory interfaces SHALL carry an explicit element count or byte count.

C23 array parameter `static` contracts MAY be used when callers guarantee the required minimum size.

```c
void transform(
    size_t count,
    const float input[static count],
    float output[static count],
    float scale
);
```

The function SHALL not assume that an external pointer is valid merely because its length parameter is nonzero.

## 27.3 Restrict

`restrict` SHALL be considered on performance-critical pointer interfaces when the required non-aliasing contract is true.

Incorrect use SHALL be treated as undefined behavior.

## 27.4 Function Boundaries

Functions SHALL not be divided into excessive tiny calls when measurable call overhead is avoidable.

Functions SHALL not be combined into enormous routines that create excessive code size, register pressure, or instruction-cache pressure.

Inlining SHALL be determined using generated code and benchmark evidence.

## 27.5 Error Handling

Error paths SHALL not impose unnecessary work on the successful hot path.

Validation SHALL occur at appropriate interface boundaries.

Once an immutable invariant has been successfully established, redundant repeated validation SHALL be removed when the contract guarantees that the invariant remains valid.

Errors SHALL remain explicitly handled.

---

# 28. SIMD and Instruction-Level Optimization

## 28.1 Vectorization

Independent data-processing loops SHALL be written in forms that permit compiler vectorization.

The preferred approach is:

- Contiguous data.
- Independent loop iterations.
- Appropriate scalar types.
- Valid non-aliasing contracts.
- Minimal loop-carried dependencies.
- Simple iteration bounds.

Compiler vectorization reports SHALL be inspected for important loops.

## 28.2 Missed Vectorization

Every missed vectorization opportunity in a critical loop SHALL have an identified reason.

The engineer SHALL determine whether the cause is:

- Potential aliasing.
- Loop-carried dependencies.
- Irregular memory access.
- Unsupported operations.
- Misalignment.
- Unclear iteration bounds.
- Numerical semantics.

The code SHALL be restructured only when the resulting implementation preserves correctness and improves the actual workload.

## 28.3 SIMD Implementations

Architecture-specific SIMD implementations SHALL have a correct fallback wherever practical.

Vector implementations SHALL handle incomplete final blocks without reading outside valid memory.

SIMD dispatch overhead SHALL be measured for small inputs.

Manual vector intrinsics SHALL not be introduced merely because a processor supports them.

## 28.4 Instruction Selection

The resulting instructions SHALL be inspected for computationally significant routines.

Unnecessary conversions, redundant loads, repeated address calculations, excessive spills, and avoidable function calls SHALL be investigated.

Instruction count SHALL be considered alongside latency, memory stalls, and dependency chains.

---

# 29. Compiler Optimization Policy

## 29.1 Baseline

Production builds SHALL begin with a documented optimizing configuration.

The project SHALL compare relevant optimization configurations rather than automatically selecting the most aggressive option.

| Configuration | Evaluation objective |
|---|---|
| `-O2` | General performance baseline |
| `-O3` | Execution throughput |
| `-Os` | Executable size under performance constraints |
| `-Oz` | Minimum executable size where supported |

`-Ofast` SHALL be prohibited in strict ACS builds.

Compiler target flags SHALL identify the minimum supported deployment architecture.

Generic portability builds SHALL not require undocumented local CPU features.

## 29.2 Compiler Reports

Compiler optimization reports SHALL be generated for critical routines.

GCC configurations SHOULD include:

```sh
-fstack-usage
-fopt-info-vec-optimized
-fopt-info-vec-missed
```

Clang configurations SHOULD include:

```sh
-Rpass=loop-vectorize
-Rpass-missed=loop-vectorize
-Rpass-analysis=loop-vectorize
```

Stack reports and missed optimization reports SHALL be reviewed.

## 29.3 Link-Time Optimization

Link-time optimization SHALL be evaluated for production builds.

The evaluation SHALL include:

- Execution time.
- Peak memory.
- Executable size.
- Static data size.
- Compilation and linking costs.
- Public interface requirements.

LTO SHALL not automatically be enabled if its effects violate resource objectives.

## 29.4 Profile-Guided Optimization

Profile-guided optimization MAY be used when representative workload data exists.

Training workloads SHALL include realistic input sizes and execution distributions.

The resulting executable SHALL be validated against workloads not used to create the profile.

## 29.5 Generated Code

Source-level appearances SHALL not be treated as proof of optimization.

For critical routines, the generated object code SHALL be inspected for:

- Unexpected calls.
- Redundant instructions.
- Unnecessary memory loads.
- Unnecessary memory stores.
- Stack spills.
- Missed vectorization.
- Excessive register pressure.
- Unexpected code duplication.
- Unnecessary branches.
- Unnecessary runtime checks.

---

# 30. Standard Library Performance Rules

Standard-library facilities SHALL be selected according to their exact behavior and resource cost.

The existence of a standard-library function SHALL not justify its use in a hot path.

## 30.1 Memory Operations

Optimized standard memory routines SHALL be preferred over hand-written replacements until measurement establishes an advantage.

`memcpy` SHALL be used when overlap is impossible.

`memmove` SHALL be used when overlap is possible.

`memcmp` SHALL not be used to compare structures semantically when padding or representation differences matter.

`memset` SHALL not be used to establish semantic values unless the required object representations are guaranteed.

## 30.2 String Operations

Unbounded string operations SHALL be prohibited.

String lengths SHALL be retained when repeated full-string scans are more expensive than the storage required to maintain the length.

Repeated immutable strings SHOULD share existing read-only storage.

String conversions SHALL avoid intermediate copies.

Parsing SHALL operate on bounded input.

## 30.3 Formatting and Logging

Formatted output SHALL be prohibited in computational hot paths unless explicitly required.

Large formatting libraries SHALL not be linked into targets that do not require them.

Diagnostic formatting SHALL be separated from production computation.

Disabled logging SHALL not continue evaluating expensive formatting arguments.

## 30.4 Standard Input and Output

Input and output operations SHALL use explicitly bounded buffers.

Unnecessary buffering layers SHALL be eliminated.

Data SHALL not be copied repeatedly between buffers without a documented requirement.

## 30.5 Library Allocation

Library functions with hidden allocation SHALL not be used in allocation-free hot paths unless their allocation behavior is verified, bounded, and included in the storage map.

Library state, locale behavior, synchronization overhead, and error behavior SHALL be documented when they materially affect resource consumption.

---

# 31. Concurrency Resource Optimization

## 31.1 Thread Count

Thread counts SHALL be bounded.

Additional threads SHALL not be introduced when their stack usage, scheduling overhead, synchronization cost, and memory duplication exceed their throughput benefit.

## 31.2 Shared Memory

Shared objects SHALL be immutable wherever mutation is unnecessary.

Independent work SHALL use independent storage where this avoids synchronization.

Shared scratch buffers SHALL not be used concurrently without explicit ownership.

## 31.3 Atomics

Atomic operations SHALL use the weakest memory ordering that correctly satisfies the required synchronization contract.

Stronger ordering SHALL not be introduced without a demonstrated requirement.

Relaxed ordering SHALL not be used to replace necessary synchronization.

## 31.4 False Sharing

False sharing SHALL be evaluated in frequently updated concurrent data structures.

Cache-line separation SHALL only be introduced when measured contention justifies the additional memory.

## 31.5 Thread Pools

When workloads repeatedly create short-lived workers, bounded worker pools SHALL be evaluated.

Thread creation cost, per-thread stack use, synchronization, and idle resource consumption SHALL be included.

## 31.6 Queues

Queues SHALL use bounded storage.

Ring buffers SHOULD be used for bounded producer-consumer workloads when their access and synchronization requirements are satisfied.

Overflow behavior SHALL be explicit.

Queue capacity SHALL be selected using maximum workload requirements rather than arbitrary over-allocation.

---

# 32. Benchmarking and Measurement Enforcement

## 32.1 Mandatory Baselines

Every performance-critical component SHALL maintain a reproducible baseline.

The baseline SHALL record:

- Compiler.
- Compiler version.
- Compilation flags.
- Target architecture.
- ABI.
- Input data.
- Input distribution.
- Initialization conditions.
- Execution time.
- Throughput.
- Stack usage.
- Peak memory.
- Allocation count.
- Binary size.

## 32.2 Benchmark Comparability

Baseline and candidate implementations SHALL use equivalent functionality.

They SHALL use identical workloads, inputs, compiler configurations, and measurement conditions.

Benchmark results SHALL include repeated samples and measurement variability.

A faster result SHALL not be accepted when the candidate performs less work.

## 32.3 Performance Counters

Where supported, critical routines SHOULD be evaluated using:

- Processor cycles.
- Retired instructions.
- Cache misses.
- Branch mispredictions.
- Memory bandwidth.
- TLB misses.
- Context switches.
- Synchronization contention.

Performance explanations SHALL be consistent with the available measurements.

## 32.4 Regression Gates

Each project SHALL specify numerical regression thresholds before benchmarking.

A candidate exceeding an approved regression threshold SHALL fail the performance gate.

Memory regressions SHALL be detected independently from execution regressions.

Average execution time SHALL not replace worst-case timing analysis in deadline-constrained systems.

## 32.5 Optimization Proof

Every major optimization SHALL provide:

- Original implementation.
- Replacement implementation.
- Memory comparison.
- Execution comparison.
- Complexity comparison.
- Relevant generated-code inspection.
- Correctness verification.
- Explanation of the selected trade-off.

Unmeasured performance claims SHALL not be accepted.

---

# 33. Final Implementation Requirements

Every production implementation SHALL satisfy the following conditions:

**Memory**

- No unnecessary objects.
- No unnecessary duplicate data.
- No unnecessarily wide storage.
- No excessive padding.
- No unnecessary pointer indirection.
- No unnecessary allocation.
- No unnecessary temporary buffers.
- No unnecessary copying.
- No unbounded memory growth.
- No unbounded stack consumption.
- No unexplained peak-memory increase.
- No unaccounted allocator metadata.

**Execution**

- No avoidable high-complexity algorithms.
- No repeated invariant computation.
- No unnecessary traversal.
- No unnecessary parsing.
- No unnecessary conversion.
- No unnecessary function dispatch.
- No unnecessary memory initialization.
- No unnecessary synchronization.
- No unjustified branchless transformations.
- No unjustified manual unrolling.
- No unjustified assembly.
- No unexplained execution-time regression.

**Verification**

- Actual object layouts inspected.
- Object lifetimes and overlap analyzed.
- Mutually exclusive temporary storage overlaid.
- Scratch buffers reused across sequential phases.
- In-place processing used where valid.
- Allocation behavior measured.
- Stack usage verified.
- Important loops analyzed.
- Compiler optimization reports reviewed.
- Critical generated code inspected.
- Benchmarks reproducible.
- No avoidable duplicate live storage remains.

No implementation SHALL be accepted when a demonstrably superior valid implementation exists within the evaluated design space and the selected implementation violates the project's resource objectives.

**Final principle: Every byte must justify its existence. Every executed operation must justify its cost.**

---


# 34. Absolute Storage-Reuse Doctrine

This section is the controlling memory-engineering policy. It supersedes any weaker statement elsewhere in ACS that merely asks an engineer to reduce allocation or measure consumption.

## 34.1 Reuse Before Reservation

A module SHALL NOT reserve, allocate, declare, or retain a second storage region for temporary work until it has established that existing storage cannot be reused safely.

A new buffer SHALL require proof that at least one of the following is true:

- The old and new data must exist simultaneously.
- The operation is genuinely concurrent or reentrant.
- The algorithm requires independent source and destination representations.
- The external interface requires the original representation to remain unchanged.
- Reusing the existing storage would violate object lifetime, effective-type, alignment, aliasing, synchronization, or correctness requirements.

Convenience, simpler local reasoning, presumed future use, or coding style SHALL NOT justify duplicate storage.

## 34.2 One Physical Region, Many Sequential Uses

Sequential phases SHALL share storage whenever the earlier phase has completely finished using its data before the later phase begins.

The preferred design is one workspace whose contents change meaning as the program advances through mutually exclusive phases.

A workspace SHALL be reused for parsing, validation, sorting, decoding, formatting, compression, decompression, and other temporary operations when their live ranges do not overlap and their alignment requirements can be met.

The implementation SHALL NOT create one independent full-sized scratch array per phase when a single region sized for the largest simultaneously required phase is sufficient.

For mutually exclusive workspaces of sizes `A`, `B`, and `C`, the required overlaid storage is the aligned size of the largest member, not the sum of all three sizes.

The actual size SHALL be verified using the target compiler's `sizeof` and `alignof` results.

## 34.3 Lifetime Schedule

Every nontrivial temporary object SHALL be placed in a lifetime schedule.

The schedule SHALL identify:

- The operation that begins using the object.
- The final operation that reads or writes it.
- The point after which its contents are dead.
- The next object eligible to reuse its storage.
- Whether any pointer, callback, interrupt, DMA operation, or concurrent task can still access it.

Storage SHALL become reusable immediately after its last valid use and after all outstanding accesses have ended.

An object SHALL NOT be considered dead merely because the source-level variable is no longer referenced in the current function. Retained pointers, asynchronous operations, callbacks, device transfers, and other outstanding users SHALL be included.

## 34.4 Lifetime-Interference Analysis

For every group of large temporary objects, ACS SHALL require a lifetime-interference analysis.

Represent each object as a vertex. Two vertices interfere when the associated objects can be live at the same time or when their accesses can overlap.

Objects that do not interfere SHALL be considered for storage overlay.

The storage assignment SHALL respect:

- Object size.
- Alignment.
- Required representation.
- Effective type.
- Ownership.
- Reentrancy.
- Concurrency.
- Asynchronous access.

The objective is to assign non-interfering objects to the same physical storage while minimizing total backing storage.

For simple non-overlapping phase intervals, the workspace SHALL be sized for the maximum simultaneous requirement, not the sum of all phase-local requirements.

For complex control flow, the analysis SHALL use all possible execution paths, not only the common path.

## 34.5 Explicit Overlay Types

Known mutually exclusive object types SHALL use an explicit union when union storage accurately represents their use.

Example:

```c
#include <stdint.h>
#include <stddef.h>

struct parse_workspace {
    uint8_t token[512];
    size_t token_count;
};

struct sort_workspace {
    uint32_t indices[128];
    size_t partition_count;
};

struct decode_workspace {
    uint8_t window[1024];
    size_t window_position;
};

union operation_workspace {
    struct parse_workspace parse;
    struct sort_workspace sort;
    struct decode_workspace decode;
};
```

The union reserves enough storage for its largest member, subject to the implementation's alignment and layout rules.

Only the member selected for the current phase SHALL be accessed as that member. The program SHALL track the current phase when necessary and SHALL NOT read an inactive member as an unrelated type merely to reinterpret its bits.

A union SHALL NOT be used to bypass effective-type, aliasing, alignment, or representation requirements.

## 34.6 Overlay Versus Independent Objects

Two objects SHALL share union storage when all of the following are true:

- Their live ranges are mutually exclusive on every permitted execution path.
- Neither object's address is retained for use during the other's phase.
- No interrupt, callback, thread, signal handler, device, or asynchronous operation accesses one while the other is active.
- The union provides sufficient size and alignment for both.
- Accesses use the correct union member and comply with C23 rules.
- The change does not create unacceptable cache or execution costs.

If any condition is false, the objects SHALL remain separate or the execution model SHALL be changed so that their use is genuinely exclusive.

## 34.7 No Duplicate Phase Workspaces

A function SHALL NOT declare separate large local arrays for sequential stages when a single explicitly overlaid workspace can serve both stages.

A module SHALL NOT maintain separate global scratch arrays for operations that are serialized by its state machine.

A subsystem SHALL NOT provide one complete scratch workspace per function merely because each function has a different name.

The workspace SHALL belong to the operation, caller, subsystem, or execution context that controls the sequence of phases.

## 34.8 Workspace API

Functions requiring substantial temporary storage SHOULD accept a workspace supplied by the caller or the owning subsystem.

The workspace interface SHALL state:

- Required size.
- Required alignment.
- Which phase/member is used.
- Whether contents are preserved on return.
- Whether the function may retain a pointer.
- Whether calls are reentrant.
- Whether concurrent calls require separate workspaces.

The default contract SHALL be that temporary workspace contents are invalid after the operation returns unless explicitly documented otherwise.

A function SHALL NOT silently allocate a private duplicate workspace when the caller has supplied an appropriate one.

---

# 35. Static Workspace Overlays

## 35.1 Shared Module Workspace

A module with mutually exclusive operations SHOULD own one shared workspace rather than one scratch allocation per operation.

The workspace SHALL be a union of the actual phase-specific data structures or another representation whose size and alignment are formally established.

The module SHALL expose an explicit phase transition or workspace-acquisition interface.

A global shared workspace SHALL NOT be used by concurrent calls without exclusive ownership or synchronization.

## 35.2 Caller-Owned Workspace

For libraries, reusable components, and reentrant code, the caller SHOULD provide the workspace.

This avoids hidden global storage and permits the caller to reuse one workspace across multiple modules that never execute simultaneously.

The library SHALL not retain the workspace pointer after the documented call unless the interface explicitly transfers ownership.

## 35.3 Workspace Pools

When several operations may execute concurrently, allocate one workspace per simultaneously active operation, not one workspace per possible operation type.

The number of workspace instances SHALL be derived from the maximum concurrency of the execution model.

When an operation completes, its workspace SHALL return to the shared workspace pool immediately.

Idle workspace slots SHALL be reused before additional storage is obtained.

## 35.4 Reentrancy and Interrupts

A shared workspace SHALL be considered occupied from acquisition until the final access has ended.

Interrupt handlers SHALL NOT use a workspace currently owned by interrupted code unless a separate interrupt workspace exists or the access is otherwise safely serialized.

Nested calls SHALL either use a distinct workspace slot or be prohibited by the interface contract.

A module SHALL NOT claim reentrancy while using a single unprotected static scratch region.

## 35.5 Workspace Reset

Resetting a workspace SHALL update only the metadata required to make it reusable.

A complete workspace `memset` SHALL NOT be performed merely to mark the workspace free.

Each object SHALL be initialized when its next use requires initialization. Fields that are never read before being overwritten SHALL not be cleared unnecessarily.

Security-sensitive data SHALL be erased on release when the threat model or interface contract requires it. Security erasure SHALL use a method that the compiler cannot legally eliminate.

---

# 36. In-Place Algorithms Are the Default

## 36.1 In-Place Processing Requirement

An operation SHALL process data in place when the required result can be produced without retaining the original representation and without violating the interface contract.

The implementation SHALL not create a second full-size array merely to avoid modifying the first array when modification is permitted.

Before allocating an output buffer, the engineer SHALL investigate whether the output can overwrite consumed input safely.

## 36.2 Read and Write Cursors

Compaction, filtering, removal, and normalization SHALL use read/write cursors when their required ordering semantics permit in-place operation.

Example of stable in-place filtering:

```c
#include <stddef.h>

size_t compact_nonzero(int *values, size_t count)
{
    size_t write_index = 0u;

    for (size_t read_index = 0u;
         read_index < count;
         ++read_index) {
        const int value = values[read_index];

        if (value != 0) {
            if (write_index != read_index) {
                values[write_index] = value;
            }
            ++write_index;
        }
    }

    return write_index;
}
```

The retained sequence occupies the beginning of the original array. No second array is required.

The caller SHALL treat elements after the returned count as outside the valid collection unless the interface specifies otherwise.

## 36.3 In-Place Parsing

Parsers SHALL use offsets, lengths, and views into the original input when input preservation is unnecessary.

When the input may be modified, delimiters MAY be replaced with terminators and fields MAY be compacted in the same buffer.

When input preservation is required, a string-view representation SHALL be considered before allocating copied strings.

A parser SHALL NOT allocate one independent string for each token when bounded slices into the input satisfy the interface.

## 36.4 In-Place Sorting

When stable ordering is not required, an in-place sorting algorithm with bounded auxiliary storage SHOULD be preferred over an algorithm requiring a full-size temporary array.

An iterative heapsort is an available candidate when worst-case `O(n log n)` time and constant auxiliary storage are appropriate.

If stability is required, the implementation SHALL compare the memory cost of stable in-place algorithms against a bounded auxiliary-buffer implementation. Stability SHALL not be silently discarded to save memory.

The selected implementation SHALL account for call stack usage. Recursion is prohibited by ACS.

## 36.5 In-Place Transformation

Transformations SHALL overwrite source elements only after their original values are no longer needed.

For transformations where output expands, processing SHALL proceed in a direction that prevents overwriting unread input, or a bounded staging region SHALL be used.

For transformations where output contracts, forward read/write processing SHOULD be used when it preserves required ordering.

The implementation SHALL prove that read and write ranges do not corrupt unread source data.

## 36.6 In-Place Serialization

Serialization SHALL write directly into caller-provided output storage when the source must remain intact.

When source mutation is permitted and the format allows it, transformation in the original buffer SHOULD be considered.

Intermediate encoded copies SHALL be removed when the destination can be populated directly.

All destination capacity calculations SHALL be checked before writes begin.

---

# 37. Buffer Role Rotation and Ping-Pong Storage

## 37.1 Role Rotation

When an algorithm genuinely requires two working buffers, the implementation SHALL rotate their roles rather than copy complete buffers between stages.

The program SHALL exchange source and destination references or indices after each phase.

A role exchange SHALL not copy the underlying data.

## 37.2 Minimum Buffer Count

Double buffering SHALL only be used when the algorithm requires one buffer to remain readable while another is written, or when concurrent producer/consumer activity requires independent storage.

Triple buffering SHALL require a demonstrated third simultaneously live state, such as a producer, consumer, and display/device transfer all needing separate ownership.

A third buffer SHALL not be introduced merely to simplify control flow.

## 37.3 Buffer Ownership State

Every reusable buffer SHALL have an explicit state such as:

- FREE.
- FILLING.
- READY.
- PROCESSING.
- OUTPUT_PENDING.

Transitions SHALL be explicit and validated.

A buffer SHALL not be reused while any consumer, device, DMA engine, or asynchronous operation still owns it.

## 37.4 Ring Buffers

Streaming producers and consumers SHOULD use a bounded ring buffer instead of shifting remaining data after every operation.

The read and write positions SHALL be maintained as indices.

The implementation SHALL avoid copying remaining elements merely to restore the first element to index zero.

Capacity, wraparound, full/empty distinction, and concurrent access rules SHALL be explicit.

A power-of-two capacity MAY enable cheaper index wrapping, but the unused capacity introduced by rounding up SHALL be compared against conditional wrap or other bounded indexing methods.

## 37.5 Sliding Windows

Sliding-window algorithms SHALL advance indices into existing storage rather than move the entire window after every step.

A window SHALL be represented by a base index, length, and capacity where possible.

Physical compaction SHALL occur only when required to reclaim contiguous space or satisfy an external interface.

---

# 38. Fixed Pools With Overlaid Free-List Metadata

## 38.1 Metadata Inside Unused Slots

A fixed-size pool SHALL store free-list linkage inside the storage of unused slots when the slot is large enough and the representation remains correctly aligned.

This avoids a separate allocation or metadata array for each free slot.

Example:

```c
#include <stdint.h>
#include <stddef.h>

#define SLOT_COUNT 128u
#define INVALID_SLOT UINT32_MAX

struct object {
    uint32_t identifier;
    uint16_t state;
    uint16_t flags;
    uint32_t value;
};

union pool_slot {
    struct object used;
    uint32_t next_free;
};

struct object_pool {
    union pool_slot slots[SLOT_COUNT];
    uint32_t free_head;
};
```

When a slot is free, its `next_free` member stores the free-list link. When allocated, the `used` member stores the object.

The implementation SHALL access only the member corresponding to the slot's current state.

The pool SHALL not maintain a separate free-list node allocation when the unused slot itself can hold the link.

## 38.2 No Redundant Occupancy Map

A separate bitmap SHALL not be maintained when free-list structure or another existing field already provides unambiguous allocation state.

A bitmap MAY be retained when it materially improves allocation, iteration, concurrency, or corruption detection enough to justify its storage.

The comparison SHALL include bitmap size, alignment, lookup cost, and synchronization cost.

## 38.3 Size Classes

Pools SHALL be divided into a small, deliberate set of size classes when object sizes differ substantially.

A single pool sized for the largest object SHALL not be used for every smaller object when the resulting internal fragmentation is excessive.

Conversely, an excessive number of size classes SHALL not be created when their free capacity and metadata consume more memory than the saved payload.

The size-class design SHALL use actual allocation-size distributions.

## 38.4 Slot Reinitialization

On allocation, only fields required by the new object's invariant SHALL be initialized.

The pool SHALL not clear every slot byte automatically unless the object contract or security requirement requires it.

On release, the object SHALL become inaccessible before the free-list metadata is written over its storage.

All outstanding pointers or handles to a released slot SHALL be considered invalid.

## 38.5 Stale Handles

Generation counters or separate allocation tags SHALL be introduced only when stale-handle detection is required by the system's correctness contract.

Such metadata SHALL be included in the slot representation and SHALL not be duplicated elsewhere without necessity.

Generation wraparound SHALL be analyzed. A generation counter SHALL not be treated as an unlimited uniqueness guarantee.

---

# 39. Region and Phase Allocators

## 39.1 One Backing Region

When a subsystem requires many temporary objects with related lifetimes, it SHOULD obtain one bounded backing region and subdivide it rather than issue many independent allocations.

The region allocator SHALL use a bump position, checked size arithmetic, and alignment-aware placement.

Individual object release SHALL not be simulated by expensive general-purpose free-list operations when the entire phase can release the region at once.

## 39.2 Phase Reset

A phase allocator SHALL be reset only after every object allocated from that phase is dead and no pointer to the region is retained.

Reset SHALL return the allocation cursor to the start. It SHALL not clear the complete region unless required.

The next allocation SHALL initialize every field that will be read.

## 39.3 Nested Regions

Nested regions SHALL be used only when nested lifetimes are real and independently released.

A stack of region marks MAY be used to release all allocations after a mark at once.

Marks SHALL be released in valid last-in-first-out order.

A region mark SHALL not be used after its containing region has been reset.

## 39.4 Static Storage and Effective Type

A declared `unsigned char` array SHALL not be treated as a universal typed-object arena merely because it has sufficient alignment. Declared objects retain the type and effective-type constraints imposed by C.

For portable overlays of known object types, use an explicit union containing those types and access the correct member.

For a general typed arena, obtain backing storage through the approved allocated-storage mechanism and satisfy every requested alignment, bounds, object access, and effective-type requirement. Initialization and access SHALL follow ISO C23 rules.

Casting an arbitrary byte-array address to an unrelated structure pointer SHALL not be treated as a portable storage-reuse technique.

## 39.5 Region Reset and Security

Region reset SHALL not automatically zero the entire backing store.

Only newly used fields that require initialization SHALL be initialized.

When sensitive data must be erased, the region SHALL use a verified non-elidable erasure operation over the exact sensitive range.

---

# 40. Stack Slot and Automatic Storage Reuse

## 40.1 Non-Overlapping Locals

Large automatic objects in the same function SHALL be examined for mutually exclusive use.

When two large temporary objects are never needed at the same time, an explicit union SHOULD be used to make their storage overlap unambiguous rather than relying solely on compiler stack-slot reuse.

Small scalar locals MAY remain separate when this improves register allocation or generated code.

## 40.2 Lexical Scopes

Automatic objects SHALL be declared in the narrowest useful block.

Their values SHALL not be kept live beyond their final use.

Unnecessary long-lived local pointers SHALL be removed so the compiler can determine that the underlying objects are dead.

Scope reduction SHALL not be used to obscure object ownership or produce dangling pointers.

## 40.3 Stack Frame Reuse

Compiler stack-slot reuse SHALL be inspected through stack-usage reports and generated code for critical functions.

ACS SHALL not assume that two local objects share a stack slot merely because their source scopes do not overlap.

Where stack size materially affects compliance, explicit union overlay SHALL be considered.

## 40.4 No Hidden Large Temporaries

Functions SHALL not create large structure temporaries through unnecessary pass-by-value operations, aggregate expressions, or helper interfaces.

The generated code SHALL be checked for hidden copies and stack spills.

Where an existing caller object can be safely updated directly, a second full-size local copy SHALL not be created.

## 40.5 Caller-Owned Scratch

Large work arrays SHALL be passed from the caller or obtained from the owning workspace rather than independently declared in every call frame.

The workspace SHALL not be shared across simultaneous calls without separate ownership.

---

# 41. Memory Reuse Across Modules

## 41.1 Shared System Workspace

Modules that execute in a strictly serialized system phase MAY share one system workspace.

The system SHALL define which module owns the workspace at each point in the execution schedule.

A module SHALL release the workspace before another module acquires it.

The workspace SHALL not be retained across a phase transition unless the retained data is explicitly part of the transition contract.

## 41.2 Shared Workspace Interface

A shared workspace SHALL be passed explicitly or acquired through a single documented owner.

Hidden global scratch arrays are prohibited when they make reentrancy, ownership, or memory usage difficult to determine.

A shared workspace SHALL expose an acquisition and release protocol when multiple modules can request it.

## 41.3 Maximum Concurrency Determines Copies

The number of physical workspace instances SHALL equal the maximum number of operations that genuinely require simultaneous independent workspace ownership, not the number of modules or functions that use the workspace.

If the scheduler guarantees that four operations execute sequentially, one workspace SHALL be used for all four.

If two operations can overlap, at least two independent workspaces or an equivalent safe partition SHALL be provided.

## 41.4 Module Phase Scheduling

The execution schedule SHOULD be designed to increase lifetime non-overlap between large temporary regions.

Operations with large workspaces SHOULD be serialized when doing so does not violate required throughput, latency, or concurrency semantics.

A scheduler SHALL not create unnecessary simultaneous workspace ownership.

The memory saved by serialization SHALL be compared with the queueing and latency cost.

## 41.5 Shared Read-Only Data

Identical immutable tables and constants SHALL be stored once when the linker and module architecture permit sharing.

Modules SHALL not maintain private copies of the same immutable table without a demonstrated locality or protection requirement.

---

# 42. Reuse of I/O, DMA, and Device Buffers

## 42.1 Buffer Ownership

Every I/O buffer SHALL have explicit ownership states.

A buffer SHALL be reused immediately after the device, DMA engine, or consumer has completed its access and ownership has returned to the application.

The application SHALL not allocate another buffer while a suitable released buffer is available in the same pool.

## 42.2 Minimum In-Flight Buffer Count

The number of I/O buffers SHALL be the minimum number required to satisfy the actual number of simultaneous in-flight operations and required overlap.

Double buffering SHALL be used only when one buffer must be consumed while another is filled.

Triple buffering SHALL require three genuinely simultaneous ownership states.

## 42.3 DMA Safety

Buffer reuse SHALL respect DMA completion, cache coherency, alignment, and memory ordering requirements of the target platform.

A buffer SHALL not be reused merely because the submitting function has returned. Device ownership must have ended.

## 42.4 Direct I/O

Direct input into the final processing buffer SHOULD be used when the interface permits it.

An intermediate receive buffer SHALL not be introduced when the device or operating environment can safely populate the final destination directly.

Similarly, output SHALL be written from the existing valid representation when possible rather than copied into another staging buffer.

## 42.5 Staging Buffers

A staging buffer SHALL exist only when required by alignment, device constraints, ownership, format conversion, or asynchronous overlap.

Its capacity SHALL be the smallest that satisfies the transfer contract.

A large staging buffer SHALL not be allocated for a small bounded transfer merely because it is convenient.

---

# 43. Strings, Tokens, and Variable-Length Data Reuse

## 43.1 Slice Before Copy

A parser SHALL represent fields as offsets and lengths into the original input when field contents need not be independently owned.

A token SHALL not be copied into a new allocation merely to pass it to another parser or validator.

A string view SHALL remain valid only while its underlying buffer remains valid.

## 43.2 In-Place Tokenization

When input mutation is permitted, tokenization SHOULD replace delimiters in the original buffer and record token boundaries.

The parser SHALL not allocate a separate null-terminated string for every token when bounded views or in-place termination are sufficient.

## 43.3 Reusable Text Buffers

Formatting and conversion routines SHALL use a reusable caller-owned output buffer where practical.

The same text workspace SHALL be reused by sequential diagnostic and conversion operations when their lifetimes do not overlap.

A new formatting buffer SHALL not be allocated for each log message.

## 43.4 Interning

Repeated immutable strings MAY be interned when the saved duplicate payload exceeds the index, table, and lookup overhead.

The intern table SHALL have a fixed capacity or an explicit bounded growth mechanism.

Interning SHALL not be used when values are mostly unique or have short lifetimes.

## 43.5 Parsing and Validation

Validated offsets, lengths, and field boundaries SHALL be reused by subsequent processing stages.

The same input SHALL not be scanned repeatedly when one validated parse representation can be passed through the remaining pipeline.

The parse representation itself SHALL use the smallest sufficient offset and length types, provided all supported input sizes are representable.

---

# 44. Initialization Discipline for Reused Storage

## 44.1 Initialize on Acquisition

Reused storage SHALL be initialized when it is acquired for a new logical object, and only to the extent required by that object's invariants.

A pool release SHALL not clear the entire object automatically unless security or correctness requires it.

The next allocation SHALL initialize all fields that may be read before being overwritten.

## 44.2 No Redundant Full Clears

A complete array or workspace SHALL not be zeroed simply to establish a general notion of cleanliness.

The implementation SHALL identify exactly which fields are read and initialize those fields before the reads.

If all elements are overwritten before any read, an initial clear SHALL be removed.

If only a prefix is overwritten, every subsequently read element outside that prefix SHALL already have a valid value.

## 44.3 Validity Metadata

Validity bits, generation values, and occupancy markers SHALL be used only when required to distinguish valid entries from stale contents.

A separate validity array SHALL not be added when occupancy is already represented by the existing queue indices, pool free list, or state field.

## 44.4 Poisoning and Debug Builds

Debug poisoning MAY be used to reveal use-after-release and stale reads.

Debug poisoning SHALL be excluded from production execution unless required by a security or diagnostic contract.

Debug-only fills SHALL not conceal the production initialization requirements.

## 44.5 Sensitive Data

Sensitive data SHALL be erased before storage is reassigned when the security policy requires it.

The erasure range SHALL be exact and SHALL use a non-elidable operation.

General-purpose clearing of non-sensitive reusable storage is prohibited when it only adds memory traffic without establishing a required invariant.

---

# 45. Reuse Correctness and C23 Object Rules

## 45.1 Storage Reuse Does Not Relax C Semantics

Memory reuse SHALL preserve all C23 requirements for object type, effective type, alignment, pointer validity, access, and object representation.

Reusing the same address does not make an old pointer valid for a new logical object.

A pointer to a released or repurposed object SHALL not be dereferenced as though it still referred to the previous object.

## 45.2 Union Member Access

Unions SHALL be used for intentional storage overlap between known alternative representations.

The program SHALL store through and access the member corresponding to the current representation.

Reading a different member SHALL not be used as a generic conversion mechanism. Any representation reinterpretation must be explicitly justified under the C23 rules and must account for possible trap or nonportable representations.

## 45.3 Allocated Storage

Allocated storage obtained through an approved allocation function may be used for objects when the required alignment and effective-type rules are respected.

A custom region allocator SHALL preserve the provenance and alignment of the backing allocation and SHALL not return overlapping regions to simultaneously live objects.

The allocator SHALL not use arbitrary integer arithmetic to manufacture pointers.

## 45.4 Declared Character Arrays

A declared character array is not a universal portable substitute for arbitrary typed storage.

Sufficient alignment alone does not remove declared-type and effective-type requirements.

For known alternatives, use a declared union overlay. For general allocated storage, use a properly obtained allocated-storage region and conforming typed accesses.

Character access MAY be used to inspect or copy object representations as permitted by C23, but it SHALL not be used to bypass object-access constraints.

## 45.5 Pointer Invalidation

When a storage slot is released and reassigned, every pointer to the old logical object SHALL be considered invalid for that old object.

Handles SHALL be invalidated or versioned where stale references can otherwise be used.

The implementation SHALL not rely on an object's address remaining associated with the same logical identity after slot reuse.

## 45.6 Concurrency and Atomics

Storage SHALL not be reassigned while another execution context may access it.

Atomicity of a metadata field does not by itself establish ownership of the object storage.

The release/acquire protocol SHALL establish that all previous accesses have ended before the storage is reused.

## 45.7 Interrupt and Device Access

Storage referenced by an interrupt handler, DMA engine, device, signal handler, or asynchronous callback SHALL remain reserved until that access is conclusively complete.

The ordinary C function return point SHALL not be treated as proof that asynchronous access has ended.

---

# 46. Memory Reuse Verification

## 46.1 Required Artifacts

Every memory-critical subsystem SHALL provide:

- An object inventory.
- An object lifetime schedule.
- A lifetime-interference graph or equivalent proof.
- A storage overlay map.
- A workspace ownership map.
- A pool layout where pools are used.
- A concurrency and reentrancy analysis.
- A peak simultaneous-storage calculation.
- Compiler layout and stack reports.
- Tests for reuse transitions and exhaustion.

## 46.2 Overlay Verification

Tests SHALL exercise every phase transition that changes the active workspace member.

A test SHALL ensure that no pointer from a previous phase is used after storage reassignment.

Debug builds SHOULD poison retired slots and assert workspace ownership transitions.

## 46.3 Pool Verification

Pool tests SHALL cover:

- Empty pool.
- Full pool.
- Single-slot allocation and release.
- Repeated reuse of the same slot.
- Double release.
- Invalid release.
- Exhaustion.
- Maximum occupancy.
- Stale-handle rejection where applicable.

## 46.4 Reentrancy Verification

Tests SHALL execute the maximum permitted concurrent operations and verify that each has exclusive workspace ownership.

A shared workspace SHALL be tested against nested calls, interrupts, callbacks, or asynchronous completion where those behaviors are supported.

## 46.5 Reuse Regression

A change that introduces a new large buffer, duplicate workspace, new allocation, or additional in-flight buffer SHALL trigger a storage-reuse review.

The review SHALL identify why an existing region cannot be reused and why the new simultaneous storage is necessary.

## 46.6 Build Enforcement

Static analysis and review tooling SHOULD detect:

- Direct allocation outside the approved allocator.
- Repeated large local arrays.
- Duplicate static scratch buffers.
- Unbounded containers.
- Unapproved variable-length storage.
- Large structure copies.
- Unnecessary full-buffer clears.
- New workspace declarations without ownership metadata.

Findings SHALL block production when they violate mandatory reuse requirements.

---

# 47. Mandatory Storage-Reuse Review

Every new buffer, pool, workspace, cache, or large object SHALL answer these questions before acceptance:

1. Can the data be eliminated entirely?
2. Can it be computed again instead of stored?
3. Can an existing object be overwritten after its final use?
4. Can the operation run in place?
5. Can the input be represented as a pointer and length instead of copied?
6. Can two phase-local objects occupy the same union storage?
7. Can one workspace serve several sequential operations?
8. Can pool metadata live inside unused slots?
9. Can a buffer be returned to a shared pool and reused?
10. Can the scheduler serialize two large workspace users without violating required latency?
11. Can a second buffer be removed by rotating source/destination roles?
12. Is every currently live byte actually required at this point in execution?
13. Does any pointer remain after its storage has been reassigned?
14. Does any thread, interrupt, device, or callback still own the storage?
15. Does the chosen technique conform to alignment, effective-type, and aliasing rules?

A new storage region SHALL not be approved until these questions have been answered.

---

# 48. Prohibited Memory Practices

The following practices are prohibited unless an explicitly documented correctness or platform requirement makes them unavoidable:

- Allocating a new temporary buffer for every call.
- Keeping separate scratch arrays for sequential phases.
- Copying a complete array when in-place processing is valid.
- Copying input merely to tokenize or parse it when bounded views suffice.
- Allocating one node per item when a bounded contiguous pool is suitable.
- Maintaining a separate free-list allocation when free slots can store their own linkage.
- Maintaining duplicate occupancy metadata without a measured need.
- Clearing an entire buffer when only a subset requires initialization.
- Retaining dead temporary objects until function or program exit.
- Reserving a second buffer while an existing buffer is idle and reusable.
- Creating one workspace per function rather than per simultaneous execution.
- Creating one workspace per module when modules execute sequentially and can share one owner-controlled workspace.
- Using a declared byte array as arbitrary typed storage without satisfying C23 object-access rules.
- Reusing storage while an old pointer, thread, interrupt, callback, DMA operation, or device may still access it.
- Using unions as unrestricted type-punning devices.
- Introducing padding, guard regions, or metadata without accounting for their necessity.
- Adding a cache whose storage exceeds the cost of recomputing its contents without a performance justification.
- Retaining immutable duplicate tables in multiple modules without a demonstrated need.

---

# 49. Final Memory Engineering Principle

The amount of memory required by a program SHALL be determined by the maximum amount of information that must exist simultaneously, not by the sum of every temporary object declared in the source code.

Mutually exclusive operations SHALL share storage.

Temporary objects SHALL surrender storage immediately after their final use.

Workspaces SHALL be reused across sequential phases.

Pools SHALL reuse released slots.

Free-list metadata SHALL occupy unused slots when practical.

Transformations SHALL operate in place when valid.

Buffers SHALL rotate roles instead of copying their contents.

Input SHALL be referenced rather than duplicated when ownership permits.

Large temporaries SHALL not be independently allocated by every function.

The number of physical workspace instances SHALL match actual simultaneous execution, not the number of source-level operations.

Memory reuse SHALL never violate C23 object-access rules, alignment, ownership, pointer validity, or concurrency correctness.

**The governing principle is not to give every operation its own memory. The governing principle is to make each byte serve every operation that can safely use it, one lifetime at a time.**

---

# 50. Implementation Acceptance Rule

A production change that introduces a new memory region SHALL include a storage-reuse justification.

The justification SHALL identify the existing regions considered, the lifetime overlap that prevents reuse, the required alignment and type constraints, and the concurrency or asynchronous ownership constraints.

A statement that a separate buffer is simpler, more readable, or more convenient SHALL not satisfy this requirement by itself.

A change that removes a buffer, overlays two lifetimes, reuses a workspace, or eliminates a copy SHOULD include the before-and-after storage map and relevant execution measurements.

The preferred implementation is the one that performs the required work with the fewest simultaneously live bytes and the least unnecessary memory traffic, while preserving the required semantics and execution characteristics.


---

# 51. Whole-Program Minimum-Storage Doctrine

## 51.1 Primary Rule

The implementation SHALL use the smallest practical set of physical storage locations capable of representing all information that must exist simultaneously during every permitted execution.

Every object, buffer, array, cache, queue, pool, table, temporary, intermediate result, and metadata field SHALL be treated as a consumer of a finite shared storage resource.

A new physical storage region SHALL NOT be introduced merely because a new function, module, algorithmic phase, or source file needs temporary data. The implementation SHALL first attempt to assign that data to an existing storage region whose previous contents are dead and whose alignment, size, type-access, lifetime, and ownership conditions permit reuse.

The following rule is mandatory:

> A byte of storage SHALL be assigned to a new logical use as soon as the previous logical use has ended and no remaining execution context can observe or modify the previous value.

The rule applies across functions and modules, not merely within one function.

## 51.2 No Per-Module Memory Ownership by Default

Modules SHALL NOT independently reserve duplicate scratch storage when their operations are scheduled sequentially or can safely share a caller-owned workspace.

The program SHALL have a whole-program storage plan. Module boundaries SHALL describe access to that plan; they SHALL NOT automatically create new physical memory reservations.

A module requiring scratch storage SHALL receive a workspace view or storage handle from its owner, unless it proves that its state must persist independently or execute concurrently.

Module-local static scratch arrays, module-local duplicate arenas, and module-local copies of shared immutable data are prohibited when an existing program-owned region can serve the same purpose.

## 51.3 No Arbitrary Per-Module Quotas

Memory budgets SHALL NOT be treated as the optimization objective.

The optimization objective is to remove unnecessary simultaneous storage and reduce the number of distinct physical bytes required by the complete program.

Memory reports SHALL be used to identify storage, compare alternatives, and verify reductions. Passing a quota does not prove that storage has been minimized.

A smaller configured limit, a larger configured limit, or a statement that the program is “within budget” does not satisfy a storage-reuse requirement.

## 51.4 What Cannot Be Reused

Two independent values that must both remain valid and independently observable at the same time cannot occupy the same byte range.

Storage SHALL remain distinct only when simultaneous liveness, alignment, object representation, ABI, external observability, device ownership, or a required execution schedule prevents safe overlap.

Every such non-reuse case SHALL be recorded in the storage map with its specific reason. “The code is easier this way” is not sufficient.

---

# 52. Mandatory Whole-Program Storage Inventory

## 52.1 Inventory Scope

The program SHALL maintain an inventory of all nontrivial storage consumers, including:

- Static and thread-local objects.
- Automatic objects with material stack cost.
- Arrays and structure instances.
- Function-local scratch buffers.
- Module workspaces.
- Heap or custom-allocator objects.
- Arena and pool backing regions.
- Queue and ring-buffer storage.
- Parser and serializer state.
- Compression and decompression state.
- Network and file I/O buffers.
- DMA and device-transfer buffers.
- Caches and lookup tables.
- Error and diagnostic buffers.
- Library-owned buffers where discoverable.
- Alignment gaps and allocator metadata.

Scalar values held only in registers need not be assigned a byte-addressed storage slot unless they spill or are address-taken. The generated implementation SHALL be inspected when register pressure or spills are material.

## 52.2 Required Record

Each inventory entry SHALL identify:

- Logical object name and owning operation.
- Required size and alignment.
- C type or permitted representation.
- First point at which the value becomes required.
- Last point at which the value can be observed or modified.
- All pointer escapes and retained references.
- Whether the object is address-sensitive.
- Whether the object is accessed by another thread, interrupt, callback, signal handler, DMA engine, or device.
- Whether its contents must survive a phase transition.
- Which physical storage region currently serves it.
- Which other logical objects share that region at different times.

“Last source-level use” SHALL NOT automatically be treated as the end of an object's C lifetime. The analysis SHALL respect the C storage-duration and lifetime rules. Where a shorter lifetime is needed, the source SHALL express it using an appropriate inner block, helper scope, or explicit overlay representation.

## 52.3 Transitive Ownership

Storage ownership SHALL be followed through every pointer, view, handle, callback, and external interface.

A buffer is not reusable merely because the function that created it has returned. It is reusable only after every borrower, retained pointer, asynchronous operation, and device access has ended.

Returning a pointer, storing it globally, placing it in a queue, registering a callback, or submitting it to a device extends the practical ownership interval and SHALL be reflected in the inventory.

---

# 53. Mandatory Lifetime-Interference Analysis

## 53.1 Interference Model

Every storage consumer SHALL be represented as a node in a whole-program lifetime-interference model.

Two nodes SHALL interfere when their values must coexist or when either value may still be accessed while the other is in use.

An interference relation SHALL be added for at least these cases:

- Both objects are live on the same permitted execution path.
- One object is used by a callee while the other remains live in the caller.
- Two operations can execute concurrently.
- An interrupt or callback can access one object while another operation uses the candidate shared region.
- A DMA engine or device retains access.
- A pointer or view to the earlier object remains valid or may be used.
- An ABI, external interface, or address-stability contract requires a distinct stable object.
- A transaction requires both old and new values to remain available.

Objects that do not interfere SHALL be assigned to the same storage where size, alignment, type, and lifetime rules allow.

## 53.2 Storage Coloring

The implementation SHALL perform storage coloring or an equivalent explicit allocation analysis.

The analysis SHALL assign logical objects to physical regions such that:

1. Interfering objects never occupy overlapping bytes.
2. Non-interfering objects reuse the same bytes wherever legal.
3. Each region satisfies the maximum alignment requirement of its assigned objects.
4. Each region is large enough for the largest simultaneously assigned object or set of non-overlapping subobjects.
5. The allocation includes only unavoidable alignment gaps.
6. No pointer to a retired logical object is used after reassignment.

For known object types, explicit union overlays SHALL be preferred over undocumented assumptions about compiler stack-slot reuse.

For general allocated storage, allocation and typed access SHALL follow C23 allocated-storage, effective-type, alignment, and object-lifetime requirements.

## 53.3 Byte-Range Reuse

Reuse SHALL be evaluated at byte-range granularity, not only at whole-buffer granularity.

When two concurrently live objects occupy disjoint subranges of one backing region, they SHALL share the same backing region rather than cause separate backing allocations.

When a large object is dead, its entire storage extent becomes eligible for reassignment. When only part of a region is dead, that portion SHALL be considered for reuse if a correct aligned layout can be formed.

Padding and unused tails SHALL be examined for reuse by other non-overlapping data. They SHALL not be treated as free for arbitrary typed access unless object representation and C access rules permit that use.

## 53.4 Mutually Exclusive Control-Flow Paths

Objects used only on mutually exclusive branches SHALL share storage when their representations and lifetimes permit it.

An implementation SHALL NOT reserve separate maximum-sized buffers for mutually exclusive branches without proving that overlay is impossible or violates a required execution property.

A tagged union or a phase-specific workspace SHALL be used for known mutually exclusive alternatives.

## 53.5 Nested Lifetimes

Nested operations have overlapping lifetimes when the caller's data remains live while a callee executes.

A caller-owned workspace SHALL be partitioned so the callee receives only the region it needs. The callee SHALL not allocate a second copy of storage already owned by the caller.

When helper operations execute sequentially, their scratch regions SHALL be assigned to the same workspace offsets where their lifetimes do not overlap.

---

# 54. Source-Level Lifetime Control

## 54.1 Lexical Scope Is Mandatory Evidence

C automatic objects that are declared in a block generally remain within their language-defined lifetime until that block's execution ends. The fact that a variable is not used after a statement does not, by itself, end its C lifetime.

When two large automatic objects are needed in separate phases, they SHALL be placed in non-overlapping scopes or represented by an explicit overlay.

Preferred form:

```c
void process(void)
{
    {
        struct decode_workspace decode;
        decode_input(&decode);
        consume_decoded_data(&decode);
    }

    {
        struct sort_workspace sort;
        sort_results(&sort);
    }
}
```

The source scopes establish non-overlapping automatic lifetimes. The compiler's stack report SHALL verify whether the stack storage is actually reused.

This source pattern alone does not guarantee that the compiler assigns identical stack addresses. If exact overlay is required, use an explicit shared workspace representation and inspect the resulting layout.

## 54.2 Explicit Union Workspace

Known mutually exclusive object types SHALL be represented by an explicit union workspace where appropriate.

Example:

```c
#include <stdint.h>
#include <stddef.h>

struct decode_workspace {
    uint8_t input[1024];
    size_t input_length;
};

struct sort_workspace {
    uint32_t indices[256];
    size_t count;
};

union phase_workspace {
    struct decode_workspace decode;
    struct sort_workspace sort;
};

static union phase_workspace workspace;
```

The program SHALL access the member corresponding to the current phase and SHALL NOT continue accessing a previous phase's member after changing the workspace role.

The required storage is based on the union's size and alignment, not the sum of all member sizes. The actual `sizeof` and `alignof` results SHALL be checked on the target.

A union SHALL not be used as an excuse for unrestricted type punning. Each phase SHALL initialize and access its selected representation according to C23 rules.

## 54.3 Inner Blocks and Helper Functions

Large automatic objects SHALL be placed in the narrowest valid scope.

Sequential helper operations SHOULD receive a shared workspace slice rather than each declaring a separate large local array.

A helper function SHALL not retain workspace pointers after returning unless the caller's ownership contract explicitly permits it.

## 54.4 Address-Taken Locals

Taking the address of a local object can prevent register allocation and may require memory storage.

The address of a scalar local SHALL not be taken solely to simulate pass-by-reference when a value parameter or direct calculation is suitable.

Address-taken locals in hot paths SHALL be reviewed for stack and spill costs.

---

# 55. One Workspace Per Simultaneous Execution, Not Per Operation

## 55.1 Central Workspace Ownership

The program SHALL define a small number of workspace ownership domains based on actual simultaneous execution:

- One main-thread workspace for serialized main-thread phases.
- One workspace per simultaneously active worker only when workers genuinely operate concurrently.
- One interrupt workspace only where interrupt execution requires independently live temporary state.
- One device/DMA region only for storage simultaneously owned by the device.

The number of workspaces SHALL be based on maximum simultaneous owners, not the number of modules, functions, or operation types.

## 55.2 Caller-Owned Scratch

Large scratch storage SHALL be supplied by the caller or by the owning execution domain.

A function SHALL not declare its own full-size scratch buffer when the caller can provide a compatible slice of an existing workspace.

Preferred interface:

```c
struct scratch_view {
    unsigned char *data;
    size_t size;
};

bool transform(
    struct scratch_view scratch,
    const unsigned char *input,
    size_t input_size
);
```

The implementation SHALL define the typed storage and alignment contract for `scratch.data`. A byte pointer alone does not make arbitrary casts or typed object access valid.

## 55.3 Workspace Partitioning

A workspace SHALL be partitioned according to the maximum simultaneous live requirements of its current phase.

Sequential phases SHALL reuse offsets.

Nested phases SHALL receive subregions of the parent workspace. Once a child phase returns, its subregion SHALL become available to the next child.

A workspace allocator SHALL use the simplest metadata capable of satisfying the lifetime pattern. For strictly nested lifetimes, a mark-and-rewind allocator SHALL be preferred over a general free-list allocator because it avoids per-object free metadata and fragmentation.

## 55.4 Workspace Reset

A phase workspace SHALL be reset immediately after its final consumer completes.

Resetting an arena SHALL normally reset its allocation position and ownership state; it SHALL not clear every byte unless clearing is required for security or correctness.

A reset SHALL invalidate all handles and pointers into the retired region. Debug builds SHOULD detect use after reset.

## 55.5 Reentrancy

A single shared workspace SHALL not be used by nested or concurrent calls that require independent live temporary data.

If reentrancy is mandatory, the implementation SHALL either:

- Partition a single backing region into non-overlapping per-invocation slices; or
- Serialize the operation where permitted; or
- Provide one workspace for each genuinely simultaneous invocation.

The implementation SHALL not allocate one maximum-size workspace per possible call site when a smaller bounded set of execution lanes satisfies the schedule.

---

# 56. Destructive Reuse and In-Place Processing

## 56.1 In-Place First

Every transformation SHALL be designed in this order:

1. Transform the input in place.
2. Transform using a smaller scratch region.
3. Transform by streaming through a reusable buffer.
4. Transform using a shared phase workspace.
5. Allocate a second complete representation only when the preceding methods cannot preserve semantics.

A complete second copy of an input or output SHALL require an explicit proof that in-place or streaming operation is invalid.

## 56.2 Read/Write Cursor Processing

When an input can be compacted or transformed without preserving the original bytes, the implementation SHALL use read and write cursors over the same buffer.

The write cursor SHALL never overwrite input bytes that have not yet been consumed.

The algorithm SHALL prove its read/write ordering and bounds.

This pattern SHALL be preferred for:

- Whitespace removal.
- Token compaction.
- Escape-sequence decoding when output never expands beyond available capacity.
- Filtering.
- Deleting elements from packed arrays.
- In-place normalization.
- Removing redundant entries.

## 56.3 Streaming Instead of Materialization

A complete intermediate result SHALL not be materialized when the next stage can consume data incrementally.

Pipelines SHALL pass bounded chunks through one reusable buffer where the format and algorithms permit it.

Parsers SHALL consume bounded input views rather than first copying complete input into a second string.

Serializers SHALL write directly to the final destination where the destination contract permits it.

Compression and decompression SHALL use bounded streaming state rather than full-input and full-output duplicate buffers unless a format or interface requires random access to both.

## 56.4 Buffer Rotation

When two buffers are required by an algorithm, their roles SHALL be rotated by changing references or indices rather than copying their contents after each pass.

A buffer swap SHALL exchange ownership or role identifiers; it SHALL not copy the payload.

The algorithm SHALL verify that the final result is in the required buffer before returning.

## 56.5 Double Buffering

Double buffering SHALL be prohibited unless simultaneous producer/consumer progress or a hardware interface requires both buffers to be live.

When double buffering is necessary, buffer capacity SHALL be the smallest capacity that preserves the required throughput and latency.

A third buffer SHALL not be introduced by default.

---

# 57. Pools, Free Lists, and Object Compaction

## 57.1 Intrusive Free Lists

When objects occupy fixed-size slots, free-list linkage SHALL be stored inside the unused slot whenever alignment and representation permit.

The allocator SHALL not maintain a separate allocation record for each slot if the same information can safely occupy the free slot itself.

A slot SHALL have exactly one state: live object or free-list node. The program SHALL not read object fields while the slot contains free-list metadata.

A union SHALL be used for known live and free representations where required to make storage sharing explicit.

## 57.2 Pool Metadata

Pool metadata SHALL be minimized.

Separate occupancy arrays, free bitmaps, per-object allocation flags, and generation arrays SHALL not be duplicated when one representation can safely provide the required information.

If a free-list itself establishes which slots are available, a second occupancy bitmap SHALL not be retained unless needed for corruption detection, constant-time membership checks, concurrency, or another verified requirement.

Any extra metadata SHALL have an explicit purpose and measured cost.

## 57.3 Slot Size Classes

A pool SHALL not create many size classes without evidence that the classes reduce total wasted space and allocation cost.

The implementation SHALL avoid excessive internal fragmentation caused by placing small objects in oversized slots.

Where object sizes are known, storage SHALL be grouped by compatible size and alignment. Related lifetimes SHALL share the same physical pool whenever possible.

## 57.4 Dense-Array Compaction

When stable addresses are not required, deletion from a dense array SHOULD move the final live element into the vacated slot and decrement the live count.

This avoids permanent holes and avoids per-element allocation metadata.

The implementation SHALL update all references or use stable handles where required.

Raw pointers to elements SHALL not be retained across compaction.

## 57.5 Handle Design

When references must survive object movement, handles SHALL be evaluated against raw pointers.

A handle SHALL use the smallest representation that safely identifies a slot and, where required, its generation.

Generation fields SHALL not be omitted when stale-handle aliasing can cause incorrect access. Safety requirements take precedence over saving a small number of metadata bytes.

---

# 58. State, Variant, and Optional-Data Reuse

## 58.1 Tagged Variants

An object that has mutually exclusive states with different payload types SHALL use a tagged union or an equivalent shared representation.

It SHALL not reserve separate full-size payloads for states that cannot coexist.

The tag SHALL identify the currently valid representation.

Only the currently valid member SHALL be accessed under the documented union and effective-type rules.

## 58.2 Optional Payloads

Optional payloads SHALL not be embedded in every record when most records do not require them and a shared pool or compact side store consumes less total memory.

For sparse optional data, use a compact index, presence bitmap, or packed payload store only after accounting for metadata and lookup costs.

For dense optional data, inline storage MAY be smaller and faster. The selected design SHALL compare the complete aggregate representation.

## 58.3 State-Dependent Storage

A state machine SHALL reuse state-specific temporary storage across transitions.

A transition SHALL retire the previous state's temporary data before assigning the same region to the next state's representation.

State transitions SHALL explicitly invalidate stale views and pointers.

## 58.4 Sentinel Values

A sentinel MAY eliminate a separate presence field only when the sentinel is outside the complete valid value domain and the resulting representation remains unambiguous.

A valid data value SHALL not be sacrificed or silently reinterpreted as a sentinel merely to save one byte.

---

# 59. Strings, Input, and Protocol Data

## 59.1 No Duplicate Input Copies

Input SHALL be read into the final reusable input workspace whenever the source interface permits it.

Parsing SHALL operate on that buffer directly.

Tokenization SHALL use offsets or bounded views into the original input instead of allocating a separate string for each token.

The original input SHALL not be copied solely to add terminators if a pointer-and-length representation is sufficient.

## 59.2 Compact Token References

Token references SHALL use the smallest valid representation for the maximum input size.

A bounded input below the representable range of a smaller offset type SHOULD use offsets rather than full native pointers when the total token table becomes smaller and access remains efficient.

The input base address SHALL be stored once when multiple token offsets refer to the same input buffer.

A token record SHALL not store both start, end, length, pointer, and duplicate null-termination metadata when fewer fields fully represent the required view.

## 59.3 String Interning

Repeated immutable strings SHALL be stored once when deduplication reduces total payload plus index overhead.

Fixed vocabularies SHOULD use compact integer identifiers instead of repeated text.

String interning SHALL not be used when its hash table, offsets, and metadata exceed the duplicate string storage it removes.

## 59.4 Encoding and Compression

Static or persistent repeated data SHALL be evaluated for compact encoding when the reduction in stored bytes exceeds decoding tables, metadata, and runtime workspace.

Delta encoding, run-length encoding, dictionary encoding, and bit packing SHALL be considered for suitable data distributions.

Compression SHALL not be used on already incompressible data when its metadata and CPU cost increase total resource use.

## 59.5 Null Termination

A string SHALL not store both a null terminator and a separate length unless both are independently required by interfaces or operations.

When the length is already known and a pointer-length view suffices, repeated scans for the terminator SHALL be eliminated.

When a C string interface is required, the terminating null byte SHALL be included in capacity calculations.

---

# 60. Static and Read-Only Storage

## 60.1 Constant Data

Immutable data SHALL be stored once.

Identical tables, format strings, constant labels, and lookup data SHALL not be duplicated across modules.

Large constant data SHALL remain in read-only storage or nonvolatile memory where the target architecture supports it and where access cost is acceptable.

A `const` qualifier alone SHALL not be treated as proof that the object resides in ROM or flash. Linker placement SHALL be verified.

## 60.2 Runtime Copies of Constants

A constant table SHALL not be copied into RAM during startup when it can be read directly from its original read-only location.

If the target requires copying for access speed or hardware operation, the copy SHALL be justified by measured performance and accounted for as a live storage consumer.

## 60.3 Duplicate Tables

A module SHALL reference the canonical shared table rather than declaring a private duplicate.

Per-module copies of immutable lookup tables SHALL be prohibited unless the linker and binary inspection prove they are merged or a target-specific access requirement makes duplication necessary.

## 60.4 Generated Data

Generated lookup tables SHALL be deduplicated before being emitted into C source.

Generated source SHALL not create duplicate constant objects for identical data.

---

# 61. Metadata Minimization

## 61.1 Derive Instead of Store

Metadata SHALL be derived from existing state whenever the derivation is cheap and unambiguous.

Examples include:

- Array element index derived from traversal position.
- Byte length derived from element count and element size when multiplication is safe.
- End offset derived from start offset and length.
- Occupancy inferred from a valid state encoding when all states remain representable.
- Object location derived from a pool base and slot index.
- Fixed capacity derived from the declared array extent.

The same value SHALL not be stored in several forms without a measured reason.

## 61.2 Store Once

A collection-level property SHALL be stored once at collection level rather than repeated in every element.

A base pointer SHALL be stored once for a group of relative offsets.

A shared length SHALL be stored once when every member uses the same bounded source.

Per-element copies of invariant metadata SHALL be removed.

## 61.3 Intrusive Metadata

When a data object is not live, its unused payload bytes SHOULD hold the metadata needed to link or identify the free slot.

When an object becomes live, free metadata SHALL be retired before object fields are initialized.

This reuse SHALL use an explicit representation and valid alignment. The allocator SHALL not access the live object through an incompatible type.

## 61.4 Avoid Metadata-Heavy Abstractions

A general-purpose container SHALL not be used when its capacity fields, allocator pointer, iterator state, node links, or control block create unnecessary storage for a fixed and simple workload.

A specialized fixed-capacity representation SHALL be preferred when it removes metadata without weakening correctness.

---

# 62. Concurrency, Scheduling, and Memory Reduction

## 62.1 Concurrency Has a Storage Cost

Each simultaneously executing operation may require independently live state and workspace.

The implementation SHALL calculate the storage cost of concurrency before introducing additional workers, queues, in-flight requests, or asynchronous operations.

Parallelism SHALL not be introduced when its additional simultaneous storage violates the system's primary memory objective and the required throughput can be achieved through bounded serialization.

## 62.2 Serialization for Reuse

Operations with large mutually exclusive workspaces SHALL be serialized when serialization preserves required external behavior, deadline, and throughput requirements.

The scheduler SHALL reuse the same workspace for the serialized operations.

A scheduler SHALL not create a separate workspace per task type merely because tasks have different names.

## 62.3 Minimum Simultaneous In-Flight Work

The number of queued and in-flight items SHALL be the smallest number that satisfies required throughput and latency.

Queue depth SHALL not be increased speculatively.

Each additional in-flight item SHALL have its payload, metadata, and associated scratch state included in simultaneous-storage analysis.

## 62.4 Per-Thread Storage

Thread-local storage SHALL not duplicate data that is immutable and shareable.

Per-thread scratch storage SHALL be reduced to the actual simultaneous requirement of that thread.

Where workers are scheduled from a fixed pool, the workspace SHALL belong to the worker execution lane and be reused for each assigned task.

## 62.5 Interrupts and Asynchronous Operations

Interrupt and asynchronous operations SHALL use the smallest independently live storage region.

If an interrupt can preempt an operation that owns a workspace, the interrupt SHALL not reuse that workspace unless the access protocol proves that the preempted operation's data is not needed and cannot be corrupted.

DMA buffers SHALL be reused only after device ownership has ended and all required completion ordering has been established.

---

# 63. General-Purpose Allocation Prohibition

## 63.1 Direct Allocation

Portable application modules SHALL NOT call `malloc`, `calloc`, `realloc`, or `free` directly.

The standard heap SHALL not be used as the default storage strategy.

All storage requests that genuinely require runtime allocation SHALL pass through the single approved storage subsystem.

## 63.2 Approved Storage Classes

The storage subsystem SHALL provide only the allocation classes required by the actual program:

- Phase workspace for mutually exclusive temporary operations.
- Stack-like region workspace for nested temporary lifetimes.
- Fixed-size pool for recurring fixed-size objects with independent lifetimes.
- Bounded variable-size region only where object sizes genuinely vary.
- Persistent storage only for objects whose lifetimes genuinely outlast a phase.

The implementation SHALL not provide a more general allocator merely because it is convenient.

## 63.3 No Allocation for Temporary Convenience

Temporary values SHALL use existing objects, local scalar values, caller-owned workspaces, or reusable regions.

A function SHALL not allocate a heap object solely to avoid passing a workspace parameter.

A function SHALL not allocate a second copy to simplify a transformation that can operate in place.

## 63.4 Reallocation

Reallocation SHALL not be the default growth strategy.

A collection SHALL use its existing backing storage where possible.

If growth is essential, the implementation SHALL account for whether the old and new blocks coexist during the operation. The design SHALL avoid a full duplicate peak where a bounded incremental strategy, fixed block sequence, or storage handoff can meet the interface requirements.

---

# 64. C23 Object-Lifetime and Correctness Constraints on Reuse

## 64.1 Storage Reuse Does Not Cancel C Object Rules

Physical bytes may be reused only when the old object is no longer accessed and the new object can validly exist in that storage under C23 rules.

A pointer to an object SHALL not be used after that object's lifetime ends.

Every transition SHALL establish:

- The previous object's final access has completed.
- No borrower or asynchronous actor retains access.
- The new storage size is sufficient.
- The new alignment requirement is met.
- The new object's lifetime and initialization are valid.
- Subsequent accesses use permitted types and representations.

## 64.2 Character Storage Is Not a Universal Typed Arena

A declared character array SHALL not automatically be treated as a universal arena for arbitrary typed objects.

Sufficient size and alignment alone do not authorize every typed access.

Known alternatives SHALL use explicit union representations where appropriate.

General allocated storage SHALL be managed according to C23 allocated-storage and effective-type rules.

## 64.3 Union Discipline

Union storage SHALL be used to share bytes between known mutually exclusive object representations.

The implementation SHALL track which member is currently intended for access.

The program SHALL initialize the selected member and access it through valid expressions.

Union overlays SHALL not be used as unrestricted type-punning mechanisms.

## 64.4 Alignment

The shared region SHALL satisfy the strictest alignment requirement of every object assigned to it during the region's lifetime.

When a workspace contains differently aligned subregions, every offset SHALL be calculated with checked alignment arithmetic.

Alignment gaps SHALL be included in the storage map and considered for other compatible, non-overlapping objects.

## 64.5 Pointer Invalidation

At the end of a storage assignment, every pointer, view, iterator, and handle referring to the retired object SHALL be considered invalid unless the contract expressly preserves the object.

Debug builds SHOULD poison or otherwise mark retired storage. Production builds SHALL not clear the entire region merely to mark it unused unless security requires clearing.

---

# 65. Mandatory Reuse Audit for Every Change

Every change that creates, enlarges, retains, or duplicates storage SHALL trigger a reuse audit.

The review SHALL answer, with concrete references to the storage plan:

1. Can the data be eliminated?
2. Can it be derived instead of stored?
3. Can the operation consume the input directly?
4. Can the operation overwrite the input safely?
5. Can the result be streamed to the next consumer?
6. Can a previously used buffer be reused?
7. Can the same physical bytes serve an earlier or later phase?
8. Can mutually exclusive branches overlay their storage?
9. Can a union represent mutually exclusive state payloads?
10. Can the function receive a workspace slice instead of declaring local scratch?
11. Can two modules share the same workspace because they do not execute simultaneously?
12. Can the scheduler reduce simultaneous workspace ownership without violating required timing?
13. Can the collection be compacted instead of retaining holes?
14. Can index or offset references replace larger per-object references?
15. Can allocator metadata be stored inside free slots?
16. Can duplicate metadata be derived or eliminated?
17. Can immutable data be stored once and shared?
18. Can a full-size intermediate be replaced by a small streaming window?
19. Does a device, thread, callback, interrupt, or caller still own the candidate region?
20. Does the proposed overlay satisfy C23 lifetime, alignment, effective-type, and access rules?

A new storage region SHALL be rejected until each applicable question has been answered.

---

# 66. Required Whole-Program Storage Artifacts

## 66.1 Storage Map

The repository SHALL maintain a whole-program storage map showing:

- Every backing region.
- Its size and alignment.
- Its storage duration.
- Its owner.
- The logical objects assigned to it.
- The execution phases in which each logical object is live.
- The objects that overlay one another.
- The portions that remain unused and why.
- The concurrent owners, if any.

## 66.2 Lifetime Map

A lifetime map SHALL identify when each nontrivial object becomes live and ceases to be accessible.

The map SHALL include callbacks, interrupts, device transfers, queues, and retained references.

## 66.3 Overlay Map

An overlay map SHALL show which logical objects occupy the same bytes at different times.

For each overlay, it SHALL state the largest size, required alignment, and the phase transitions at which the representation changes.

## 66.4 Unreused Storage Report

Every material storage region that cannot be overlaid, compacted, shared, or eliminated SHALL appear in an unreused-storage report.

The report SHALL state the exact reason, such as:

- Values must coexist.
- Address stability is required.
- External interface requires the representation.
- Device ownership is active.
- Concurrency requires distinct instances.
- Alignment or object-access rules prevent the proposed overlay.
- The proposed reuse violates timing or externally visible behavior.

The report SHALL not use “convenience”, “future-proofing”, “just in case”, or “the module owns its own buffer” as acceptable reasons.

## 66.5 Binary and Runtime Verification

The storage plan SHALL be compared against:

- Linker map files.
- Object-size and alignment reports.
- Stack-usage reports.
- Allocation traces or allocator counters.
- Peak live-memory measurements.
- Maximum-concurrency tests.
- Maximum-input tests.

The source storage map and actual executable behavior SHALL agree. A source-level overlay that the compiler does not implement as intended SHALL be corrected or explicitly accounted for.

---

# 67. Absolute Storage-Reuse Acceptance Principle

ACS SHALL not accept a design merely because it is bounded, fits available memory, uses a custom allocator, or has a low allocation count.

The design SHALL demonstrate that it has eliminated unnecessary storage and reused every region that can safely serve more than one logical purpose.

The default presumption SHALL be that a new buffer is unnecessary until the reuse audit proves otherwise.

The default presumption SHALL be that two sequential operations share one workspace until a real lifetime, concurrency, alignment, object-access, device, or timing constraint proves otherwise.

The default presumption SHALL be that a temporary result is consumed and retired immediately rather than retained for later convenience.

The default presumption SHALL be that an input buffer is reused for subsequent processing rather than copied into another buffer.

The default presumption SHALL be that a free pool slot is reused before any new slot or backing region is created.

The default presumption SHALL be that immutable data exists once and is shared.

The default presumption SHALL be that a data structure is compacted or reused rather than allowing dead capacity to accumulate.

The program SHALL minimize the maximum number of simultaneously live bytes over every permitted execution path and concurrency state. It SHALL also minimize avoidable memory traffic caused by moving or duplicating those bytes.

**Every byte that can safely be reused SHALL be reused. Every byte that cannot be reused SHALL have a specific, verifiable reason for remaining distinct.**

---

# 68. Formal Verification Supremacy

## 68.1 Universal Verification Requirement

Formal verification SHALL be the default and controlling correctness method for every ACS system.

Every requirement, design invariant, algorithm, data representation, interface, state transition, error path, resource constraint, security property, concurrency behavior, generated artifact, build input, and production executable SHALL have an explicit verification obligation.

The obligation applies to all source files, headers, macros, templates, generated source, assembly, libraries, linker inputs, configuration, startup code, test harnesses, build scripts, and deployment artifacts that can affect the delivered behavior. No component is exempt because it is small, old, third-party, generated, difficult to analyze, or expensive to prove.

Verification SHALL cover every permitted input, every reachable state, every permitted control-flow path, every permitted thread and interrupt schedule, and every externally observable behavior. Tests over selected examples SHALL NOT satisfy this requirement.

## 68.2 Unbounded Proof Is the Required Target

The required target SHALL be an unbounded mathematical proof wherever the property is mathematically expressible and the implementation model is sufficiently defined.

Unbounded SHALL mean that the property is established for the complete declared input domain and every permitted execution, not merely for a selected maximum input, a finite test corpus, a fixed loop-unrolling depth, or a sampled set of schedules.

Loops SHALL be reasoned about with inductive invariants and, where termination is required, well-founded ranking functions. Recursive definitions and state machines SHALL receive corresponding induction or well-foundedness arguments. Concurrent systems SHALL account for every permitted interleaving or prove a sound abstraction that covers them all.

A finite machine type SHALL be modeled with its actual width and semantics. A mathematical integer model SHALL NOT silently replace C machine arithmetic. Any abstraction from the implementation to a mathematical model SHALL have a proved refinement relation.

No arbitrary input limit, iteration cap, execution-depth bound, or concurrency cap SHALL be introduced merely to make verification terminate. A bound is permitted only when it is part of the real external contract or is proved from the implementation and environment.

## 68.3 Required Property Classes

Each component SHALL be verified for every applicable property class:

1. **Functional correctness:** outputs, state changes, ordering, and externally visible effects satisfy the specification.
2. **Safety:** forbidden states and operations are unreachable, including invalid memory access, undefined behavior, invariant violation, and unauthorized action.
3. **Liveness and progress:** required operations eventually complete, with fairness and environmental assumptions stated explicitly.
4. **Termination:** routines required to terminate do so for every permitted input; total correctness SHALL be proved rather than inferred from testing.
5. **Resource correctness:** memory, stack, allocation, queue, handle, instruction, and other resource use obey proved bounds.
6. **Concurrency correctness:** synchronization, ownership, atomic ordering, and device interactions preserve their contracts for all permitted schedules.
7. **Security and confidentiality:** access-control, integrity, isolation, information-flow, and cryptographic-interface claims are formally stated and verified to the extent supported by their threat models.
8. **Numerical correctness:** arithmetic, rounding, overflow, underflow, exceptional values, and numerical error remain within specified semantics and tolerances.
9. **Interface correctness:** ABI, calling conventions, data formats, protocols, serialization, and compatibility requirements are preserved.
10. **Timing and performance:** any hard deadline, worst-case execution-time, throughput, or latency claim is proved against a model that includes the relevant processor, compiler, memory, scheduler, and environment behavior. A benchmark alone SHALL NOT establish a worst-case guarantee.

An inapplicable property class SHALL be marked not applicable with a reason. It SHALL NOT be silently omitted.

## 68.4 Specifications Must Also Be Verified

A proof that an implementation satisfies an incorrect or incomplete specification is not proof of system correctness.

Requirements SHALL be translated into precise mathematical properties with traceable identifiers. Preconditions, postconditions, invariants, state-transition rules, error semantics, environmental assumptions, and permitted nondeterminism SHALL be explicit.

The specification SHALL be checked for consistency, satisfiability, non-vacuity, and coverage of the stated requirements. The project SHALL prove that the implementation refines the specification. The correspondence between the specification and human-approved intent SHALL additionally be established through traceability, independent requirements review, acceptance scenarios, and recorded approval; a theorem about a specification cannot, by itself, prove that the specification captures what a person intended. Conflicting assumptions, impossible postconditions, unreachable preconditions, and vacuous implications SHALL be treated as specification defects.

A proof obligation SHALL NOT be discharged by assuming the property being proved, by assuming away a reachable failure, or by omitting an execution path from the model.

## 68.5 Complete Traceability

Every requirement SHALL map to one or more formal properties. Every formal property SHALL map to its assumptions, source and binary artifacts, proof obligations, proof results, and residual limitations.

Every executable behavior SHALL be covered by a property or explicitly proved unreachable. Dead or unreachable code SHALL be removed or have its unreachability proved. Unspecified behavior SHALL not be treated as harmless behavior.

---

# 69. Semantic Model and System Boundary

## 69.1 Model the Implemented System

The formal model SHALL represent the actual program, not an idealized algorithm that omits implementation details.

The model SHALL include, where applicable:

- ISO C23 integer widths, promotions, conversions, signedness, and overflow rules.
- Pointer validity, object lifetime, provenance, alignment, effective type, aliasing, and permitted object access.
- Initialization state, padding, representation, and volatile accesses.
- Floating-point format, rounding mode, NaN, infinities, signed zero, subnormals, and target-specific behavior.
- Atomic operations, memory orders, data races, thread creation, interrupts, signals, and callbacks.
- Allocation, allocator metadata, exhaustion, stack limits, and object reuse.
- ABI, calling convention, linker layout, startup and shutdown behavior.
- Runtime libraries, operating-system services, device registers, DMA, firmware, and external protocols.
- Compiler options, target features, generated code, and link-time transformations.

Where the C standard leaves behavior implementation-defined, unspecified, or undefined, the model SHALL identify the relevant case. The implementation SHALL prove that prohibited undefined behavior cannot occur under the stated preconditions. Implementation-defined behavior SHALL be tied to the exact target implementation. Unspecified behavior SHALL be modeled as all permitted choices when correctness depends on it.

## 69.2 Machine Arithmetic and Numerical Models

Bit-vector solvers SHALL be used for fixed-width machine arithmetic when wraparound, shifts, sign extension, truncation, or bitwise behavior matters. Mathematical integers MAY be used only with a proof that the abstraction preserves the implementation's behavior.

Floating-point proofs SHALL use the actual required floating-point semantics. Real arithmetic SHALL NOT be substituted for floating-point arithmetic without a proved error abstraction sufficient for the property being established.

## 69.3 Environment and Assumption Closure

Every assumption about hardware, operating systems, schedulers, devices, external inputs, networks, clocks, firmware, third-party libraries, and user behavior SHALL be recorded as an explicit contract.

Assumptions under project control SHALL themselves be proved. Assumptions outside project control SHALL be supported by a verified platform contract, certification evidence, a runtime-enforced boundary, or an explicitly recorded residual risk.

A component proof under assumptions SHALL not be reported as an unconditional whole-system proof until every assumption has been discharged or justified at the system boundary.

## 69.4 Source-to-Binary Refinement

The project SHALL verify the correspondence between source-level properties and the executable artifact.

The proof chain SHALL account for preprocessing, parsing, type checking, code generation, optimization, assembly, linking, relocation, startup, and execution wherever those stages can alter behavior.

A formally verified compiler MAY discharge the relevant compiler-correctness obligation only for the exact language subset, compiler version, options, target, and output stages covered by its theorem. Unsupported C23 constructs or unverified compiler stages SHALL remain explicit obligations. For example, CompCert's documented language coverage is not a blanket proof for every ISO C23 construct; its theorem SHALL be applied only to the supported subset and pipeline actually covered.

Where a fully verified compiler is unavailable, the project SHALL apply the strongest available combination of translation validation, generated-code inspection, independent compiler builds, binary-level analysis, and runtime evidence. These methods SHALL be labeled according to their actual assurance level; they SHALL NOT be described as a complete compiler-correctness proof.

## 69.5 Model Fidelity Gate

A proof about a model SHALL count only when the project demonstrates that the implementation is represented by that model. Unsupported language constructs, omitted libraries, abstraction gaps, missing hardware behavior, and unmodeled concurrency SHALL be recorded as unresolved obligations rather than treated as verified.

---

# 70. Mandatory Multi-Prover Architecture

## 70.1 Required Roles

ACS SHALL use the following four systems as one verification architecture. They SHALL not be treated as interchangeable tools or as a vote in which a majority result establishes correctness.

### Lean

Lean SHALL serve as a primary proof-assistant environment for formal specifications, mathematical models, inductive invariants, refinement theorems, termination arguments, and independently checked proof terms.

Every accepted Lean theorem SHALL be checked by Lean's trusted kernel. Tactics and automation SHALL be treated as untrusted proof-term producers unless separately trusted; their output must pass kernel checking.

The proof build SHALL reject `sorry`, `admit`, placeholder theorems, unapproved axioms, unreviewed unsafe declarations, and warnings that indicate incomplete proof work. The axiom dependency set of each top-level theorem SHALL be recorded and reviewed. Any axiom beyond the explicitly approved foundational basis SHALL block acceptance until justified and approved.

### HOL

For ACS, the default HOL implementation SHALL be Isabelle/HOL. A project selecting HOL4 or another HOL implementation SHALL pin the exact prover, logic, kernel, and version and provide an equivalent trust-boundary declaration.

HOL SHALL provide an independent formalization or independent checking path for the system's principal contracts, invariants, and refinement results. Isabelle/HOL SHALL also be used to reconstruct and check supported external SMT proof certificates where applicable.

Unproved assumptions, admitted theorems, oracles, axiomatizations, and trusted code-generation steps SHALL be enumerated in the theorem's dependency and trust report. An oracle result SHALL NOT be counted as a kernel-checked proof unless its soundness is independently established within the approved trusted base.

### cvc5

cvc5 SHALL act as an automated SMT engine for supported theories, including Boolean reasoning, equality with uninterpreted functions, arithmetic, bit-vectors, arrays, strings, and quantified obligations where supported by the pinned version.

Every cvc5 result used to prove a property SHALL be accompanied by the exact SMT-LIB input, solver version, options, resource limits, result, and proof artifact. An `unsat` result without an independently checked proof certificate SHALL be treated as solver evidence, not as a completed proof.

The project SHOULD export Alethe proofs and reconstruct them in Isabelle/HOL or another approved kernel-checked proof assistant. A standalone checker such as Carcara MAY be used as an additional independent check, but it SHALL NOT be treated as a formally verified checker unless its own soundness has been established to the project's approved standard. LFSC MAY be used where the selected proof rules are fully covered by the checker. Every trust step, unsupported inference, omitted theory rule, or incomplete certificate SHALL leave the obligation unproved. cvc5's internal proof checking alone SHALL NOT be treated as independent validation.

### Z3

Z3 SHALL act as a second automated SMT engine and independent counterexample/model generator for obligations supported by its pinned version.

Proof generation SHALL be enabled when supported. Every Z3 `unsat` result used for acceptance SHALL have a saved proof object or certificate and SHALL be checked by an independent proof checker or reconstructed in Lean/HOL for the exact supported fragment.

A Z3 `sat` model SHALL be checked against the original, unmodified obligation by an independent model validator before it is accepted as a counterexample. A `unknown` result, timeout, unsupported theory, missing certificate, or unchecked proof step SHALL remain unresolved.

Z3's own proof output or internal checker SHALL NOT automatically be treated as a complete independently verified proof. The project SHALL maintain a theory-and-inference coverage matrix for the exact checker used. Any verified Z3 certificate checker SHALL be used only for the exact inference rules and theories that its soundness development covers. Unsupported inference rules SHALL remain explicit obligations.

## 70.2 Mandatory Solver Cross-Checking

Every SMT obligation SHALL be submitted to both cvc5 and Z3 when both pinned versions support the same exact logic and encoding. The obligation, declarations, assumptions, bit widths, and semantics SHALL be identical.

If either solver returns `sat`, the candidate counterexample SHALL be validated and investigated. If the solvers disagree, return `unknown`, produce incompatible models, or fail to produce independently checkable certificates, the obligation SHALL fail closed and enter review.

Two matching `unsat` answers SHALL NOT substitute for proof checking. Solver agreement reduces implementation-diversity risk but does not prove that the source-to-SMT translation or specification is correct.

## 70.3 Kernel-Checked Proof Requirement

A theorem SHALL be accepted only when its final proof is checked by an approved small proof kernel or an independently validated proof checker whose soundness and supported logic are documented.

For principal safety, memory-lifetime, arithmetic, concurrency, security, and refinement theorems, ACS SHALL require independent Lean and Isabelle/HOL developments or an independently checked translation between them. Shared definitions and shared proof dependencies SHALL be identified; duplicated proof scripts over one unverified encoding do not constitute independent verification.

## 70.4 Version and Feature Pinning

Lean, Isabelle/HOL, cvc5, Z3, their libraries, proof checkers, SMT-LIB dialects, theory support, and command-line options SHALL be pinned in the repository. Any version change SHALL trigger proof regeneration, certificate rechecking, regression checks, and a trust-boundary review.

The project SHALL maintain a table of supported theories, proof formats, inference rules, and checker coverage. A tool's general capability SHALL not be assumed to imply support for every feature in a particular build.

---

# 71. Whole-Program Proof Obligations

## 71.1 Functional and State-Machine Proofs

Every public and internal function SHALL have a formal contract. Every state machine SHALL define its states, legal transitions, invariants, and terminal conditions. Every branch and exceptional return SHALL preserve the contract.

## 71.2 Memory and Object-Lifetime Proofs

The existing storage-reuse requirements in Sections 15–67 SHALL be proved, not merely inspected. Proof obligations SHALL cover bounds, alignment, object lifetime, effective type, aliasing, ownership, borrow validity, initialization, allocation arithmetic, exhaustion, release, stale handles, and every storage-overlay transition.

A storage-reuse proof SHALL establish that no old object is accessed after its lifetime ends, no live objects overlap illegally, and every assigned region satisfies the actual size and alignment requirements.

## 71.3 Arithmetic and Data-Representation Proofs

Every arithmetic operation that can affect control flow, memory extent, indexing, allocation, protocol parsing, or externally visible results SHALL be proved safe and semantically correct over its complete permitted domain.

Conversions, shifts, divisions, remainders, bounds calculations, serialization widths, and sentinel representations SHALL have explicit proof obligations. Numeric assumptions SHALL not be inferred from typical values.

## 71.4 Loop, Termination, and Progress Proofs

Every loop SHALL have an invariant sufficient to prove its safety and postcondition. Every routine required to terminate SHALL have a well-founded termination argument. Every liveness property SHALL state its fairness and scheduling assumptions.

A loop that is intended to run forever SHALL have a formal reactive contract defining its allowed transitions, resource behavior, and progress obligations; intentional nontermination SHALL not excuse unbounded memory growth or deadlock.

## 71.5 Concurrency and Asynchronous Proofs

Every shared object SHALL have a formal ownership and synchronization contract. Atomic orders, happens-before relationships, lock protocols, queue state, cancellation, callback completion, interrupt preemption, DMA ownership, and buffer retirement SHALL be proved.

Race freedom alone SHALL not be accepted as proof against deadlock, starvation, lost wakeups, stale reads, ABA errors, priority inversion, or protocol-level races. Each applicable property SHALL be a separate obligation.

## 71.6 Resource and Optimization Proofs

Memory bounds SHALL include payload, padding, alignment, allocator metadata, stack, thread-local state, temporary storage, runtime and dependency storage, and maximum simultaneous concurrency.

Execution bounds SHALL include worst-case algorithmic work and, where claimed, machine-level cost. The ACS optimization objective SHALL be treated as a constrained optimization problem. A claim of global optimality SHALL require a lower-bound or optimality proof; a benchmark showing that one candidate is faster or smaller is not an optimality proof.

## 71.7 Security and Fault-Handling Proofs

Authentication, authorization, privilege transitions, information-flow boundaries, secret handling, parsing of untrusted input, error propagation, failure atomicity, rollback, recovery, and fail-safe behavior SHALL be formally specified and verified where applicable.

---

# 72. Verification Ceiling and Maximum-Available Assurance

## 72.1 Impossibility Versus Difficulty

A proof timeout, memory exhaustion, solver `unknown`, unsupported theory, difficult invariant, unavailable engineer, or excessive development cost SHALL NOT be described as mathematical impossibility.

The project SHALL distinguish at least:

- **Mathematical impossibility or undecidability:** a rigorous argument shows that the requested property is false in the stated model, or a theorem establishes that no general decision procedure can decide the relevant property class. A false property SHALL be reported as `REFUTED`; undecidability of a general class SHALL NOT be misrepresented as proof that a particular instance is unprovable.
- **Instance-level proof limitation:** a documented limitation of the chosen logic, axioms, model, or proof method prevents the specific proof; this does not establish that the property is false or unprovable in a stronger system.
- **Tool limitation:** the selected prover or checker does not support the required language feature, theory, certificate rule, or proof format.
- **Resource limitation:** the proof attempt exceeds time, memory, storage, or compute budgets.
- **Specification limitation:** requirements or environment behavior are too ambiguous or incomplete to define the theorem.
- **Model limitation:** the implementation, hardware, library, compiler, or environment cannot be represented faithfully enough for the desired theorem.

The reason SHALL be stated precisely. “Too hard” and “not practical” are not sufficient explanations.

## 72.2 Mandatory Escalation Ladder

When a complete unbounded proof cannot immediately be produced, the project SHALL attempt the strongest available method in this order, documenting why each stronger method cannot settle the obligation:

1. **Direct unbounded proof:** prove the full theorem in Lean or HOL, using cvc5 and Z3 to discharge suitable subgoals.
2. **Compositional unbounded proof:** decompose the system into contracts and lemmas, prove each component, and discharge every assume-guarantee condition at its boundary.
3. **Inductive or invariant-based proof:** establish inductive invariants, ranking functions, simulation relations, refinement relations, and unbounded temporal properties.
4. **Sound exhaustive or abstract verification:** use exhaustive finite-state exploration where the state space is truly finite, or a sound over-approximation/abstract interpretation that proves the property for all concrete behaviors represented by the abstraction.
5. **Proof-producing model checking:** use unbounded model checking, PDR/IC3, k-induction with a proved inductive strengthening, or another method that produces a checkable invariant or certificate. A finite search depth alone is not unbounded verification.
6. **Bounded formal verification:** prove the property for an explicit finite input, state, time, or concurrency bound. State the exact bound and do not generalize beyond it.
7. **Systematic empirical evidence:** use static analyzers, compiler diagnostics, sanitizers, exhaustive tests for finite domains, property-based testing, fuzzing, fault injection, differential testing, stress tests, and runtime assertions as supplementary evidence.

The project SHALL continue down the ladder only as far as required to determine the maximum available assurance. Lower-level evidence SHALL never be relabeled as a higher-level proof.

## 72.3 Fallback Is Not an Automatic Waiver

The strongest available fallback SHALL be applied to every unresolved property. The proof dossier SHALL identify the exact unverified subset, its impact, the reason stronger proof failed, and the evidence obtained at each lower level.

A bounded proof SHALL state its bound. A test result SHALL state its test domain and corpus. A static-analysis result SHALL state whether it is sound, complete, over-approximating, or under-approximating for the target property. An unsupported solver rule SHALL remain an open obligation.

An unresolved obligation SHALL block normal conformance. Any exceptional release decision SHALL require an explicit, recorded risk acceptance by the designated authority, identify the affected requirement and defect classes, and state the remaining exposure. Such an exception SHALL NOT be described as formally verified.

---

# 73. Failure, Fault, and Bug Taxonomy

## 73.1 Core Definitions

A **fault** is a defect or incorrect condition in a requirement, design, source file, generated artifact, configuration, dependency, tool, or environment.

An **error** is an incorrect internal state produced when a fault is activated.

A **failure** is an observable deviation from the specified behavior or a violation of a required safety, security, resource, timing, or availability property.

A **bug** is a fault in any project-controlled artifact or model that can cause an error, failure, invalid proof, or false verification claim.

One fault may cause multiple errors or failures. One failure may have multiple contributing faults. Reports SHALL record both the violated property and the root cause; they SHALL not collapse every incident into a generic “logic bug.”

## 73.2 Mandatory Defect Categories

Every bug SHALL receive one or more of the following categories. The examples are minimum coverage, not permission to ignore a new failure pattern.

| ID | Category | Definition and examples |
|---|---|---|
| SPEC | Specification and requirements defect | Missing, ambiguous, contradictory, incomplete, inconsistent, non-satisfiable, vacuous, or incorrectly formalized requirement; missing exception semantics; wrong acceptance criteria. |
| REFINEMENT | Model or refinement defect | Source-to-model mismatch, unsound abstraction, omitted behavior, incorrect invariant, incorrect assumptions, invalid correspondence between source, intermediate representation, and executable. |
| FUNC | Functional or algorithmic defect | Incorrect result, state transition, ordering, branch condition, algorithm, aggregation, comparison, or error return. |
| ARITH | Arithmetic or numerical defect | Overflow, underflow, truncation, sign error, invalid shift, divide-by-zero, precision loss, unstable calculation, rounding error, invalid conversion, NaN or infinity mishandling. |
| TYPE | Type and language-semantics defect | Invalid type conversion, incompatible access, effective-type or aliasing violation, unspecified/implementation-defined behavior mishandling, undefined behavior, invalid object representation. |
| MEM | Memory-safety and lifetime defect | Out-of-bounds access, use-after-free, use-after-scope, dangling reference, double free, invalid free, uninitialized read, buffer overflow, invalid alignment, stale handle, illegal storage overlay, memory leak. |
| OWN | Ownership and resource-lifecycle defect | Double ownership, lost ownership, premature reuse, unreleased resource, retained borrow, invalid transfer, incomplete cleanup, incorrect cancellation or reclamation. |
| CONC | Concurrency and synchronization defect | Data race, race condition, deadlock, livelock, starvation, lost wakeup, ABA, TOCTOU, stale read, atomic-order error, priority inversion, unsafe reentrancy, interrupt or DMA race. |
| PROG | Termination and progress defect | Infinite loop where termination is required, non-well-founded recursion, failure to make progress, starvation, protocol stall, deadlock, livelock, or violation of a liveness contract. |
| RES | Resource and capacity defect | Unbounded memory or stack growth, allocation failure, exhaustion, overflow in size calculations, fragmentation beyond contract, queue overflow, handle exhaustion, excessive concurrency, resource leak. |
| PERF | Performance and timing defect | Proven or measured violation of a specified worst-case time, deadline, throughput, latency, memory-traffic, instruction, or optimization constraint. A mere preference for faster code is not by itself a defect unless specified. |
| IO | Input/output and protocol defect | Invalid parsing, malformed-input acceptance, serialization error, protocol-state violation, partial I/O mishandling, endian mismatch, truncation, framing error, or incorrect device interaction. |
| API | Interface and compatibility defect | Precondition/postcondition mismatch, ABI break, calling-convention mismatch, invalid ownership contract, incompatible schema, version negotiation failure, or undocumented externally visible behavior. |
| SEC | Security and confidentiality defect | Authentication or authorization bypass, privilege escalation, injection, information disclosure, secret exposure, integrity failure, insecure randomness, cryptographic misuse, side-channel leakage, or failure of a security invariant. |
| FAULT | Fault-tolerance and recovery defect | Failure to detect, contain, report, recover from, or safely degrade after an error; non-atomic update; corrupted rollback; unsafe fallback; inconsistent persistent state. |
| PORT | Platform and environment defect | Target-specific assumption failure, compiler/ABI/OS/CPU incompatibility, endianness or alignment assumption, clock or scheduling assumption failure, unsupported hardware behavior. |
| BUILD | Build, dependency, and supply-chain defect | Wrong source revision, stale generated file, incorrect compiler/linker flags, dependency substitution, compromised or unpinned dependency, nondeterministic build, missing symbol, incorrect link order, packaging or deployment mismatch. |
| CONFIG | Configuration and deployment defect | Incorrect feature flag, runtime parameter, security setting, resource limit, environment variable, linker script, hardware configuration, or deployed artifact differing from the verified artifact. |
| OBS | Observability and diagnostics defect | Missing or misleading diagnostics that violate an explicit detection, audit, traceability, or incident-response requirement; disabled logging that still causes side effects. |
| PROOF | Verification and proof-system defect | Unsound proof rule, invalid certificate, trust step, unapproved axiom/oracle, `sorry`/`admit`, unsound translation, vacuous theorem, stale proof, incorrect solver query, false counterexample, omitted obligation, incomplete checker, or misreported assurance level. |
| TOOL | Toolchain and analysis defect | Compiler, parser, analyzer, solver, proof assistant, proof checker, test harness, generator, or CI defect; wrong tool mode; unsupported feature treated as supported; result not reproducible. |

## 73.3 Exhaustive Classification Rule

No finite list can anticipate every future root cause or every novel interaction between faults. ACS therefore defines the taxonomy as exhaustive by violated-property class and causal layer, not as a claim that every imaginable exploit or implementation mistake has already been named.

A defect that does not fit an existing category SHALL be assigned `OTHER` immediately, linked to the exact failed property, and escalated for taxonomy expansion. `OTHER` SHALL NOT be used to close or dismiss a defect. Before closure, the defect SHALL be assigned a permanent category or a documented new category. An unclassified defect SHALL block conformance.

Every defect SHALL be classified by all applicable dimensions: affected requirement/property, category, root cause, activation condition, observable consequence, severity, affected versions, and verification status. Multiple category tags are required when a fault crosses layers.

## 73.4 Required Failure Record

Every detected failure, counterexample, analyzer alarm, failed test, proof rejection, solver disagreement, crash, resource exhaustion, or production incident SHALL produce a record containing:

- Unique defect identifier and category tags.
- Violated requirement and formal property identifiers.
- Expected behavior and actual or counterexample behavior.
- Minimal reproducible input or execution trace where available.
- Triggering conditions, affected states, and affected configurations.
- Root cause, contributing faults, and impact analysis.
- Proof, model, certificate, log, and artifact hashes.
- Corrective change and regression obligations.
- Reverification results for the fix and every affected dependent property.

A defect SHALL not be closed solely because a test no longer reproduces it. Closure requires a verified correction or an explicitly accepted residual-risk disposition.

---

# 74. Verification Result and Tool-Failure States

## 74.1 Mandatory Result Labels

Every property SHALL have exactly one current top-level assurance label:

- **PROVEN-UNBOUNDED:** an unbounded theorem has been checked by the approved proof kernel/checker, the implementation-to-model relation is established, and all assumptions are discharged or validly enforced.
- **PROVEN-CONDITIONAL:** the theorem is proved only under listed assumptions; those assumptions remain open at the system boundary.
- **PROVEN-BOUNDED:** the theorem is proved only for explicitly stated finite bounds.
- **PARTIAL:** some obligations are proved, but others remain open, unsupported, abstracted, or unchecked.
- **TESTED-ONLY:** empirical tests or measurements exist, but no formal proof establishes the property.
- **UNKNOWN:** the tool or method could not decide the obligation, including timeout, resource exhaustion, unsupported theory, or solver `unknown`.
- **REFUTED:** a validated counterexample or proof of negation demonstrates that the property is false.
- **INVALID:** the proof, model, query, certificate, assumptions, or artifact failed validation or is internally inconsistent.
- **STALE:** the evidence was produced for different source, specification, toolchain, configuration, or binary hashes.

Only `PROVEN-UNBOUNDED` satisfies the unbounded requirement. The other labels SHALL never be represented as a pass. `PROVEN-CONDITIONAL` MAY be promoted only after every condition is discharged or enforced and included in the system theorem.

## 74.2 Solver and Proof-Pipeline Failure Types

The verification pipeline SHALL separately report:

- `SAT-COUNTEREXAMPLE`: a satisfiable negation of the property; validate and record the model.
- `UNSAT-UNCHECKED`: solver reports unsatisfiable but no independent proof check has succeeded.
- `PROOF-REJECTED`: checker rejects the certificate or proof term.
- `PROOF-INCOMPLETE`: missing, unsupported, or trust-based inference remains.
- `SOLVER-DISAGREEMENT`: cvc5 and Z3 produce incompatible decisions or models for the same exact obligation.
- `SOLVER-UNKNOWN`: the solver explicitly returns unknown.
- `TIMEOUT`: a resource or time budget expires before a result.
- `OOM`: proof generation or checking exhausts memory.
- `UNSUPPORTED-FEATURE`: language, theory, inference, certificate, or target construct is outside tool support.
- `TRANSLATION-MISMATCH`: source, intermediate representation, SMT input, or theorem statement do not correspond.
- `ASSUMPTION-LEAK`: an unapproved premise, axiom, oracle, hypothesis, or environmental assumption is used.
- `Vacuous-PROOF`: the theorem follows only because its preconditions or assumptions are inconsistent or unreachable.
- `REPRODUCIBILITY-FAILURE`: an artifact cannot be regenerated or checked from the recorded inputs.
- `STALE-CERTIFICATE`: the proof or certificate does not correspond to the current exact inputs.

Every such state SHALL remain open until resolved or processed through Section 72. A tool failure SHALL not be converted into a correctness claim.

---

# 75. Mandatory Proof Artifacts and Reproducibility

## 75.1 Proof Dossier

Every release SHALL contain a machine-readable and human-auditable proof dossier with:

- Requirement-to-property traceability matrix.
- Formal specification and semantic model.
- Preconditions, postconditions, invariants, ranking functions, and environmental assumptions.
- Source-to-model and source-to-binary refinement evidence.
- Lean and HOL theorem sources and kernel-check results.
- cvc5 and Z3 input files, outputs, models, proof certificates, and independent-check reports.
- Solver theory/inference coverage and every unresolved rule.
- Compiler, linker, library, OS, ABI, hardware, and build configuration manifests.
- Resource and timing bounds with their mathematical derivations.
- Defect and counterexample register.
- Fallback verification report for every property not labeled `PROVEN-UNBOUNDED`.

## 75.2 Artifact Identity

Every proof SHALL be cryptographically bound to the exact hashes of the source files, headers, generated files, specification, model, dependencies, tool versions, options, build scripts, compiler inputs, linker inputs, and resulting binary to which it applies.

A change to any relevant artifact SHALL invalidate all dependent proof results until dependency analysis and rechecking establish which proofs remain valid. Unchanged-looking source text SHALL not preserve a proof when preprocessing, configuration, target, or dependencies change.

## 75.3 Reproducible Checking

A clean environment SHALL be able to rebuild and recheck the proof dossier using pinned tool versions and documented commands. CI SHALL check proof artifacts on every relevant change and SHALL fail closed on missing, stale, incomplete, or rejected evidence.

Proof generation may use complex automation. Proof acceptance SHALL depend on the checker, not on trusting the proof generator.

---

# 76. Release and Conformance Gates

A production release SHALL satisfy all of the following:

1. Every requirement and executable behavior is mapped to a formal property or proved unreachable.
2. Every safety-critical, memory-safety, arithmetic, concurrency, security, and functional property is `PROVEN-UNBOUNDED`, or has a formally documented impossibility/tool/model limitation and the maximum available fallback assurance.
3. No unapproved axiom, oracle, trust step, placeholder, unsupported inference, omitted module, or unresolved assumption is hidden in the proof chain.
4. Every SMT obligation supported by both solvers has been cross-checked by cvc5 and Z3, with proof certificates independently checked where used.
5. The source-to-model and model-to-binary relationships are justified for the exact release artifact.
6. Every unresolved defect and every non-unbounded result is present in the residual-risk register.
7. The verification dossier corresponds to the exact build being released.

A release with unresolved obligations SHALL be marked `NONCONFORMING` unless an authorized exception explicitly accepts the listed residual risk. An exception SHALL name each affected property, why unbounded proof is unavailable, the highest method completed, the remaining failure classes, the compensating controls, and the approving authority. It SHALL NOT be called full formal verification.

---

# 77. Governing Principle

ACS SHALL pursue unbounded formal proof as the default for every correctness claim, regardless of proof cost or engineering inconvenience.

When an unbounded proof cannot be obtained, ACS SHALL establish the precise reason, exhaust the strongest applicable proof methods, and retain the greatest sound assurance available. The boundary between proved and unproved behavior SHALL remain explicit.

No test suite, benchmark, solver verdict, code review, or agreement between tools SHALL be presented as a substitute for a kernel-checked proof. No proof SHALL be accepted without a faithful model, audited assumptions, and traceability to the exact implementation.

**The required standard is not “the program appears correct.” It is “every claimed property is proved over its stated domain, and every unproved part is named, bounded, and exposed.”**

---

# 78. Safety-Critical Engineering Requirements

This section establishes the controlling ACS safety regime for any system, subsystem, component, software item, operation, or change whose failure, malfunction, misuse, compromise, or unintended behavior could contribute to death, serious injury, irreversible environmental harm, major infrastructure damage, or another consequence formally classified as unacceptable. It applies to the complete system and its lifecycle: requirements, architecture, hardware, C software, firmware, sensors, actuators, power, timing, communications, external services, operators, facilities, manufacturing, supply chain, deployment, maintenance, updates, recovery, and decommissioning.

This section is mandatory whenever its applicability test is met. It supplements, and does not replace, applicable law, regulation, certification criteria, contracts, or domain-specific standards. The most stringent applicable obligation SHALL control. ACS conformance SHALL NOT be represented as regulatory certification, independent certification, or proof of overall system safety unless the corresponding authority has actually granted that status.

**Controlling rule:** Safety requirements SHALL control over every optimization, cost, schedule, throughput, availability, convenience, and memory objective in ACS. Sections 15–67 SHALL be interpreted subject to this section whenever a resource optimization could affect a safety claim. Sections 68–77 SHALL be applied to safety obligations with the additional requirements below. No exception elsewhere in ACS may weaken this section.

## 78.1 Applicability, Classification, and Criticality Allocation

A documented safety applicability assessment SHALL be completed before architecture selection. It SHALL consider direct and indirect harms, foreseeable misuse, interactions with external systems, the maximum credible consequence, exposure, duration, reversibility, affected populations, and uncertainty. The assessment SHALL cover the complete system boundary, including items described as non-safety-related whose failure could defeat, corrupt, delay, or disable a safety function.

Every safety-related function, requirement, component, interface, data source, tool, and operational procedure SHALL receive a safety classification. Classification SHALL be derived from the hazards the item can cause or control, not from its organizational ownership, software size, supplier label, or the developer's opinion. When an item supports multiple functions, it SHALL inherit the highest applicable criticality unless a verified partition prevents interference.

The project SHALL establish a consequence classification and a safety-integrity allocation before detailed design. At minimum, the classification SHALL distinguish catastrophic, critical, serious, and lower-consequence hazards. For every class, the project SHALL define required independence, verification rigor, evidence, authority, and release criteria. A lower classification SHALL require a documented argument showing why higher-consequence outcomes are not credible within the approved system boundary.

Quantitative risk targets SHALL be allocated from the system-level safety objectives and applicable external obligations. Targets SHALL identify the measure, operating mode, exposure basis, confidence level, time horizon, and assumptions. Where a probability cannot be credibly estimated, the project SHALL use conservative deterministic analysis and SHALL retain the uncertainty as an open safety obligation. A qualitative color, risk matrix cell, supplier SIL/DAL label, or unsupported numerical estimate SHALL NOT substitute for a complete risk argument.

Risk calculations SHALL account for uncertainty, data quality, common-cause failure, dependent failures, latent faults, test intervals, environmental variation, human exposure, and model limitations. Probabilities SHALL NOT be multiplied as though events were independent unless the independence claim is demonstrated. Unknown likelihood SHALL NOT be recorded as zero or treated as evidence of acceptability.

## 78.2 Independent Safety Authority and Stop-Work Power

The project SHALL appoint a Safety Authority with demonstrable competence, sufficient resources, direct access to the governing decision body, and authority independent of schedule and delivery ownership. The Safety Authority SHALL have unrestricted access to requirements, source, models, test results, incidents, suppliers, configuration records, dissenting analyses, and operational data.

The Safety Authority SHALL have explicit power to:

- Reject a safety classification, hazard closure, safety argument, verification result, waiver, or release.
- Stop development, testing, deployment, or operation when a credible uncontrolled hazard exists.
- Require additional analysis, independent testing, redesign, containment, or withdrawal from service.
- Escalate unresolved safety disagreements directly to the governing authority without approval from the delivery organization.
- Preserve and publish dissenting technical opinions in the safety record.

No manager, customer, developer, supplier, investor, operator, or schedule owner SHALL overrule a safety stop by informal direction. Only a documented decision by the formally designated governing authority, after an independent safety review, may change a stopped activity's status; such a decision SHALL NOT waive law, falsify evidence, or authorize operation with an uncontrolled catastrophic hazard.

For the highest criticality class, the safety case SHALL be reviewed by an independent board whose members did not design, implement, sell, or receive delivery-based compensation for the item under review. No individual SHALL be the sole author, verifier, safety assessor, and release approver for the same safety function. Conflicts of interest SHALL be declared and recorded.

Any worker SHALL be able to report a safety concern, near miss, assumption failure, or suspected hazard without retaliation. Reports SHALL be logged, triaged, investigated, and answered with a documented disposition. Silence, schedule pressure, or the absence of a formal defect ticket SHALL NOT be interpreted as acceptance.

## 78.3 Hazard Discovery and System-Level Analysis

Hazard analysis SHALL start before architecture selection and SHALL be updated at every major design, integration, test, deployment, and operational milestone. It SHALL be a living engineering activity, not a one-time document produced for approval.

The analysis SHALL identify hazardous system states and causal scenarios across normal operation, abnormal operation, startup, shutdown, reset, maintenance, calibration, degraded modes, emergency response, update, rollback, recovery, foreseeable misuse, and end-of-life. It SHALL examine, at minimum:

- Single-point failures, multiple failures, latent failures, cascading failures, common-cause failures, and dependent failures.
- Incorrect, absent, delayed, duplicated, corrupted, stale, contradictory, spoofed, or out-of-range data and commands.
- Loss, drift, saturation, or disagreement of sensors, clocks, power, communication, memory, storage, and actuators.
- Race conditions, ordering errors, deadlock, starvation, overload, queue exhaustion, deadline misses, and resource exhaustion.
- Partial initialization, interrupted writes, reset during state transition, brownout, watchdog activation, and recovery from corrupted state.
- Hardware aging, manufacturing variation, component substitutions, environmental extremes, electromagnetic interference, and physical degradation.
- Software defects, specification defects, compiler and toolchain faults, compromised dependencies, configuration errors, operator actions, maintenance actions, and external service failures.
- Interactions among individually compliant subsystems that can create a system-level hazard.

The project SHALL use multiple complementary analysis techniques appropriate to the system, such as functional hazard assessment, system-theoretic analysis, failure-mode and effects analysis, fault-tree analysis, event-tree analysis, dependent-failure analysis, interface analysis, and scenario-based analysis. No single method, spreadsheet, automated scan, or workshop SHALL be treated as exhaustive. At least one analysis SHALL be conducted by personnel independent of the design team for the highest criticality class.

Each hazard SHALL have a unique identifier and a record containing the hazardous condition, initiating events, causal chain, affected operating modes, worst credible consequence, severity, likelihood basis or uncertainty, exposure, safety controls, verification obligations, accountable owner, status, and residual-risk decision. The register SHALL preserve rejected hypotheses and analysis disagreements where they materially affect the safety argument.

The project SHALL search for hazards created by the safety controls themselves, including false trips, failure to trip, nuisance alarms, unsafe fallback, incorrect isolation, common power or clock dependencies, diagnostic overload, and hazards introduced by maintenance or test modes.

A hazard SHALL NOT be closed because it has not occurred, is considered unlikely without evidence, is difficult to reproduce, belongs to a supplier, or is outside a software team's ownership. Closure requires objective evidence that the hazard has been eliminated or controlled to the pre-established acceptance criteria.

## 78.4 Risk Reduction Hierarchy and Safety Architecture

Risk reduction SHALL follow this order, with each higher-order measure evaluated and documented before relying on a lower-order measure:

1. Eliminate the hazard or hazardous energy source.
2. Reduce the hazard by inherently safer architecture, physical limits, passive behavior, or simplification.
3. Prevent hazardous conditions through independent engineered safeguards and fault containment.
4. Detect faults and force a hazard-appropriate safe response within the validated time budget.
5. Use alarms, operator procedures, training, and personal protective measures only for risks that cannot reasonably be controlled by stronger measures.

Warnings, operator vigilance, documentation, and training SHALL NOT be the sole control for a catastrophic hazard when an engineered control is reasonably available. A software interlock SHALL NOT be credited as the only barrier against catastrophic harm where an independent physical or hardware control is reasonably achievable.

For every catastrophic hazard, the architecture SHALL demonstrate that no single credible failure, single erroneous command, single data corruption, single software execution path failure, or single operator omission can directly produce the catastrophic outcome. Where a single-point failure cannot be eliminated, the project SHALL provide an independently justified containment or mitigation path and obtain explicit approval from the independent safety authority before implementation is accepted. An unmitigated single-point catastrophic failure SHALL block release.

Safety functions SHALL be separated from non-safety functions to the degree required by their criticality. The project SHALL demonstrate freedom from interference in memory, execution time, scheduling, interrupts, power, clocks, communications, storage, configuration, and update paths. A logical partition alone SHALL not prove physical or temporal independence.

Where redundant channels are credited, the project SHALL demonstrate independence against common power, clocks, sensors, actuators, communication paths, memory, software defects, requirements errors, compilers, build systems, environmental conditions, maintenance actions, and systematic design faults. Diverse implementations SHALL be genuinely diverse in the failure mechanisms that matter; superficial differences in source code or programming language SHALL not establish independence.

For catastrophic hazards, a safety function SHALL not rely exclusively on the same processor, memory, clock, power source, software image, communication path, or data source whose failure it is intended to control, unless an independent analysis demonstrates that the shared dependency cannot defeat the safety function. The evidence SHALL include dependent-failure analysis, not merely an architecture diagram.

The project SHALL identify every single point of failure and every minimal cut set capable of producing a catastrophic or critical hazard. Each SHALL be eliminated, independently mitigated, or remain a release-blocking finding. Fault trees SHALL include the safety mechanisms and their failure modes, not only the primary function.

## 78.5 Safety Requirements, Contracts, and Traceability

Every hazard requiring control SHALL produce explicit, testable, and uniquely identified safety requirements. Requirements SHALL define the triggering conditions, required response, maximum response time, permitted states, prohibited states, input validity rules, fault behavior, resource bounds, and assumptions at each boundary.

Safety requirements SHALL specify both required actions and forbidden outcomes. They SHALL include state invariants, temporal properties, ordering constraints, quantitative limits, fault-tolerance requirements, and recovery conditions where applicable. Words such as "fast," "robust," "reasonable," "normally," "as needed," and "gracefully" SHALL NOT appear as acceptance criteria unless accompanied by measurable definitions.

The project SHALL maintain bidirectional, machine-checkable traceability from each hazard to its safety requirement, system architecture, subsystem allocation, source location or hardware element, interface, test, formal property, proof artifact, configuration item, operational procedure, and release claim. Every safety requirement SHALL have an owner, rationale, verification method, acceptance threshold, and evidence location.

Requirements SHALL be reviewed for ambiguity, contradiction, missing cases, infeasible timing, hidden assumptions, unverifiable language, and unsafe interactions. Requirements SHALL be validated against system hazards before design freeze. A requirement SHALL not be marked verified merely because code or tests were written to match it; the requirement itself must be shown to be correct and complete with respect to the hazard.

Assumptions SHALL be assigned identifiers, owners, expiration or review conditions, and closure evidence. Every assumption SHALL be converted into one of: a verified environmental constraint, an enforced interface contract, a monitored operational condition, or an explicitly open obligation. An assumption SHALL NOT disappear into a comment, proof precondition, supplier datasheet, test fixture, or operator procedure.

Any requirement, assumption, allocation, or hazard reclassification change SHALL trigger impact analysis across all dependent artifacts and safety claims. A change SHALL not inherit prior approval merely because its source diff is small.

## 78.6 Safe States, State Machines, and Transition Control

Every safety-related subsystem SHALL define its operating modes, legal states, legal transitions, entry conditions, exit conditions, and prohibited transitions. State models SHALL cover startup, initialization, normal operation, degraded operation, fault response, shutdown, reset, update, maintenance, recovery, and unknown or contradictory status.

For every hazardous scenario, the project SHALL specify the required safe response. A safe response MAY be a controlled shutdown, isolation, energy removal, restricted operation, continued fail-operational control, or another hazard-specific response. Immediate shutdown SHALL NOT be assumed safe without analysis. The selected response SHALL be justified against the physical process, stored energy, external dependencies, and timing constraints.

Unknown, invalid, stale, contradictory, unauthenticated, or unavailable state information SHALL never be silently interpreted as permission to continue a hazardous action. Default initialization values SHALL not authorize safety-critical actuation. Loss of a required interlock, health signal, clock, monitor, or communication channel SHALL cause the explicitly specified response.

State transitions SHALL be atomic with respect to safety invariants. Interrupted transitions SHALL leave the system in a defined, hazard-controlled state. Persistence, reset, brownout, recovery, and rollback logic SHALL be verified against torn writes, stale records, replayed commands, duplicate messages, and inconsistent subsystem state.

Manual overrides, bypasses, test modes, maintenance modes, and degraded modes SHALL be treated as safety-critical functions. Each SHALL have controlled authorization, positive indication, time or condition limits, logged entry and exit, independent constraints, and a verified return-to-service procedure. No bypass SHALL silently disable another protection layer. A bypass affecting a catastrophic safety function SHALL require independent authorization and a compensating protection demonstrated before entry.

## 78.7 Fault Tolerance, Diagnostics, and Recovery

For each credited safety mechanism, the project SHALL analyze and verify its ability to detect, isolate, contain, report, and respond to the faults for which it is credited. The analysis SHALL include dangerous undetected failure, false detection, spurious activation, delayed detection, latent failure, overload, shared dependency, and failure of the diagnostic itself.

Diagnostic coverage claims SHALL be supported by a defined fault model and representative fault-injection evidence. A percentage SHALL not be asserted without a denominator, fault assumptions, excluded modes, test method, and confidence statement. A diagnostic test SHALL not be counted as proof for faults it cannot observe.

The project SHALL establish maximum fault-detection time, fault-reaction time, repair or proof-test interval, and maximum tolerable exposure to latent faults. These intervals SHALL be derived from the hazard analysis and validated against the system's actual operating conditions. Periodic self-tests SHALL not create unsafe transients or consume resources needed for the safety function.

Recovery SHALL restore verified invariants before normal operation resumes. Automatic retry SHALL be bounded and shall not repeat an action that could accumulate energy, duplicate a transaction, or amplify a hazard. Rollback SHALL be used only when the rollback state is itself known safe. If recovery cannot be proven safe, the system SHALL remain in the specified restricted or safe condition and require authorized intervention.

Redundancy, watchdogs, voting, monitors, and failover SHALL be tested under failures of the protection mechanism itself. The system SHALL demonstrate that faults are not merely transferred to a backup path that shares the same defect or dependency.

## 78.8 Real-Time, Resource, and Numerical Safety

Every safety function SHALL have a complete timing budget. Where a physical process has a fault-tolerant time interval or equivalent reaction deadline, the sum of detection latency, scheduling delay, computation, communication, actuation, and physical response SHALL remain below that deadline with an explicitly justified margin. The margin SHALL account for uncertainty, aging, temperature, load, clock drift, interference, and degraded operation.

Worst-case execution time, interrupt latency, blocking time, jitter, end-to-end response time, and deadline behavior SHALL be established for the exact target hardware, compiler, build options, configuration, and credible workload. Average timing, desktop benchmarks, nominal operation, or unvalidated simulation SHALL not establish a safety timing claim.

Every safety-critical execution path SHALL have bounded memory, stack, queue, thread, handle, and computational demand. Allocation, exhaustion, fragmentation, overflow, queue saturation, priority inversion, lock timeout, and diagnostic overload SHALL have explicit bounded responses. A safety function SHALL not depend on unbounded allocation, unbounded retries, unbounded waiting, or a best-effort scheduler.

All arithmetic affecting control, limits, positions, timing, resource extents, sensor interpretation, actuator commands, or safety decisions SHALL have a proven valid domain and explicit handling for overflow, underflow, saturation, NaN, infinity, divide-by-zero, conversion, rounding, and invalid representation. Clamping SHALL not conceal an unsafe input or convert an invalid command into a plausible one.

Numeric tolerances, sensor uncertainty, calibration drift, quantization, accumulated error, and worst-case error propagation SHALL be included in the safety budget. Boundary values SHALL be tested and proved. A nominal value SHALL never be substituted for a worst-case bound where safety depends on the bound.

## 78.9 C Language, Software, Compiler, and Build Assurance

Safety-critical C code SHALL conform to the exact ISO C version and target implementation documented by the project. Undefined behavior SHALL be absent from the safety case. Implementation-defined and unspecified behavior SHALL be enumerated and either prohibited or explicitly constrained and verified for the exact target. Compiler extensions SHALL be identified and covered by toolchain assurance.

All safety-relevant pointer, length, lifetime, alignment, object representation, effective type, aliasing, integer conversion, arithmetic, concurrency, and error-path obligations SHALL be formally specified and verified to the maximum assurance level required by the safety classification. Passing tests or sanitizers SHALL not close an unresolved language-semantics obligation.

Safety-critical functions SHALL not depend on unchecked dynamic allocation during operation. Any permitted dynamic allocation SHALL have bounded size, bounded execution time, validated arithmetic, deterministic exhaustion behavior, and evidence that fragmentation or allocator corruption cannot defeat the safety function. Static allocation SHALL also be bounded and proven sufficient for every permitted operating mode, including degraded and fault conditions.

The project SHALL prohibit hidden failure behavior such as ignored return values, silent truncation, unchecked conversions, unbounded string operations, unspecified initialization, unvalidated external data, swallowed errors, and fallback values that authorize actuation. Assertions, logging, diagnostics, and debug-only checks SHALL not be the sole enforcement of a safety requirement. Safety controls SHALL remain active in the production build.

Compiler, linker, assembler, code generator, proof tools, static analyzers, test harnesses, and build infrastructure SHALL be treated as safety-relevant when their output or verdict contributes to a safety claim. Versions, binaries, options, plugins, scripts, environments, and dependencies SHALL be pinned and hashed. Tool qualification or independent output verification SHALL be required according to the criticality of the claim. A tool report SHALL not be trusted solely because the tool is widely used.

The exact production compiler output and linked executable SHALL be bound to the verified source, options, libraries, generated code, hardware, and configuration. Changes to optimization flags, link-time optimization, code generation, runtime libraries, linker scripts, or target features SHALL invalidate affected evidence until re-established. Hand-written assembly and architecture-specific code SHALL receive independent review and target-specific verification.

## 78.10 Hardware, Physical, Environmental, and Manufacturing Assurance

The safety case SHALL cover physical behavior, not merely the software representation of that behavior. Safety-related hardware, sensors, actuators, power sources, wiring, connectors, enclosures, mechanical restraints, and protective devices SHALL have documented requirements, tolerances, failure modes, and acceptance criteria.

The approved operating envelope SHALL be derived from the intended environment and credible excursions over the full service life. It SHALL address applicable temperature, humidity, pressure, vibration, shock, electromagnetic compatibility, electrical transients, power interruption, contamination, corrosion, wear, radiation, altitude, aging, and storage conditions. Conditions deemed inapplicable SHALL have a recorded technical basis. Testing SHALL include margins beyond nominal limits where required to demonstrate robustness.

Component ratings SHALL include derating and tolerance analysis. The project SHALL account for component aging, lot variation, supplier process changes, obsolescence, counterfeit or substituted parts, calibration drift, and maintenance variability. A component's data sheet or supplier safety label SHALL not by itself establish suitability for the assembled safety function.

Every safety-critical manufactured unit SHALL be traceable to its approved design, bill of materials, component lots, production process, calibration records, acceptance tests, deviations, and rework history. Unapproved substitutions or undocumented process changes SHALL place affected units on hold until requalification is complete.

Production acceptance tests SHALL verify safety-critical characteristics and detect manufacturing defects capable of defeating credited safeguards. Test equipment and calibration SHALL be controlled. Field-replaceable units SHALL have compatibility and configuration checks that prevent an unqualified component from being installed into a safety-critical path.

Where physical testing cannot cover the entire service envelope, the project SHALL combine validated models, representative tests, conservative margins, and monitored operating limits. Model-to-test correlation SHALL be documented. A simulation SHALL not be treated as physical evidence unless its validity for the claimed behavior is established.

## 78.11 Interface, Integration, and External Dependency Assurance

Every interface SHALL specify data meaning, units, encoding, ranges, timing, freshness, ordering, integrity, authentication, ownership, failure semantics, and behavior on partial or missing communication. Units and reference frames SHALL be explicit. Interface compatibility SHALL be verified at integration, not inferred from matching type declarations.

The project SHALL analyze end-to-end hazards across subsystem boundaries, including protocol state, clock synchronization, version mismatch, buffer ownership, queueing, backpressure, duplicate delivery, retries, stale data, partial results, and failover. A subsystem SHALL not assume that an upstream or downstream component is safe merely because it conforms to its own local contract.

External services, libraries, operating systems, networks, operators, suppliers, and facilities SHALL be treated as fallible dependencies. Each dependency SHALL have an explicit safety contract, failure model, timeout, monitoring condition, and fallback behavior. A dependency with unknown behavior SHALL not be credited as a safety control.

Integration SHALL include tests and analyses for incompatible but individually valid subsystem states, conflicting commands, timing mismatch, shared-resource contention, partial deployment, and mixed-version operation. The complete integrated system SHALL be requalified after changes that affect safety behavior.

## 78.12 Verification, Validation, and Independent Challenge

A safety verification and validation plan SHALL be approved before qualification begins. It SHALL map each safety requirement and hazard control to specific analyses, inspections, formal obligations, tests, acceptance criteria, target configurations, independence requirements, and retained evidence.

Verification SHALL establish that the implementation satisfies its specified requirements. Validation SHALL establish that the requirements and resulting system are adequate for the intended use and foreseeable operating conditions. Neither activity SHALL be substituted for the other.

The evidence set SHALL include, where applicable, requirements review, design analysis, code review, static analysis, formal proof, unit tests, integration tests, hardware-in-the-loop tests, system tests, environmental tests, stress tests, endurance tests, fault injection, robustness tests, misuse analysis, and operational rehearsal. The selected set SHALL be justified from the hazards. Source-line or branch coverage alone SHALL never establish safety coverage.

For safety-critical decision logic, structural coverage SHALL include modified condition/decision coverage or a demonstrably stronger method where applicable and technically meaningful. Any uncovered code, dead code, deactivated code, defensive branch, exception path, or untested configuration SHALL be explained and dispositioned. Coverage metrics SHALL be generated from the exact release build and independently checked.

Tests SHALL challenge the boundaries of the design, not only demonstrate nominal operation. They SHALL include valid extremes, invalid extremes, transitions, stale and contradictory inputs, concurrent events, overload, timing interference, resets, interrupted updates, fault combinations, recovery, and failure of safety mechanisms. Test oracles SHALL be independently justified; a test that compares two implementations with the same defect SHALL not be treated as conclusive.

Fault injection SHALL exercise every credited safety mechanism and each failure mode in its approved fault model to the extent physically testable. Untestable failure modes SHALL have another justified verification method and SHALL remain visible in the safety case. Destructive or hazardous tests SHALL use a controlled facility, isolation, containment, and an approved test safety plan.

For the highest criticality class, the verification team SHALL be organizationally independent of the implementation team and SHALL be able to reproduce the results from controlled artifacts. Independent reviewers SHALL actively seek counterexamples, challenge assumptions, inspect negative evidence, and attempt to falsify the safety argument. A checklist signature without substantive review SHALL not satisfy independence.

## 78.13 Formal Methods, Model Fidelity, and Proof Limits

Safety invariants, forbidden states, temporal properties, ordering rules, resource bounds, and fault-response guarantees SHALL be formalized whenever a sound method is available. The preferred claim is that no permitted execution within the justified system model can violate the stated safety property.

Every proof SHALL be tied to the exact source, generated code, compiler, target, configuration, dependencies, and assumptions to which it applies. The source-to-model, model-to-machine, and environment-boundary relationships SHALL be justified. A proof about a simplified model SHALL not be promoted to a claim about the physical system without a validated refinement argument.

All assumptions SHALL be explicit, individually owned, and discharged, enforced, monitored, or treated as unresolved. Proofs SHALL cover all permitted inputs, states, control-flow paths, task interleavings, interrupt interactions, resets, asynchronous completions, and timing bounds included in the claim. Bounded exploration SHALL be labeled bounded. Solver agreement SHALL not replace independent certificate checking where such checking is required.

Formal proof SHALL not be credited for properties omitted from the model, including unmodeled hardware behavior, physical degradation, sensor error, actuator dynamics, operator response, electromagnetic effects, manufacturing defects, or external service behavior. Such properties SHALL be supported by appropriate independent evidence and incorporated into the system-level argument.

A failed, incomplete, conditional, stale, or invalid proof SHALL remain an open obligation. A proof timeout SHALL not be converted into a pass. A proof of code correctness SHALL not by itself prove that the requirements are safe, complete, or appropriate.

## 78.14 Cybersecurity as a Safety Discipline

Cybersecurity threats SHALL be included in the hazard analysis whenever compromise could create, conceal, delay, or worsen a hazardous condition. Threat modeling SHALL cover malicious commands, unauthorized configuration, privilege escalation, data corruption, denial of service, replay, spoofing, supply-chain compromise, update compromise, credential loss, and abuse of maintenance interfaces.

Security controls SHALL preserve safety function availability and deterministic fault response. A security mechanism that can block an emergency response, exhaust a critical resource, or disable a protective function SHALL itself be treated as safety-relevant. Emergency access SHALL be authenticated, controlled, logged, time-limited, and prevented from bypassing independent safety constraints.

Updates and configuration changes SHALL authenticate origin and integrity, enforce compatibility and authorization, prevent unauthorized downgrade, and recover safely from interruption. Security patches SHALL undergo safety impact analysis and re-verification before deployment. Known exploitable vulnerabilities affecting a safety function SHALL block release or continued operation unless an independently approved containment demonstrably prevents the hazardous path.

## 78.15 Human Factors, Competence, and Operational Control

The safety analysis SHALL include operators, maintainers, installers, inspectors, emergency responders, and people exposed to the system. Procedures and interfaces SHALL be validated under realistic workload, stress, degraded visibility, noise, time pressure, fatigue, staffing, and environmental conditions as applicable.

A safety function SHALL not rely on an operator detecting an ambiguous display, interpreting an undocumented code, remembering an exceptional sequence, or acting within an unvalidated response time. Alarms SHALL identify the actual state, urgency, required action, and uncertainty. Alarm overload, conflicting indications, nuisance alarms, mode confusion, automation surprise, and loss of situational awareness SHALL be analyzed and tested.

Training and authorization SHALL be role-specific, current, and recorded. Safety-critical tasks SHALL require demonstrated competence. Staffing levels, shift handover, fatigue controls, maintenance windows, and supervision SHALL be treated as safety assumptions and verified in operation.

Operating procedures SHALL define normal limits, stop conditions, degraded operation, emergency response, safe isolation, maintenance, and return-to-service checks. The operator SHALL receive positive confirmation when a commanded safety state has actually been achieved; command issuance alone SHALL not be represented as successful actuation.

No human action SHALL be credited as the sole mitigation for a catastrophic hazard when a feasible independent engineered safeguard exists. Where human action is credited, the task, cue, available time, workload, training, probability basis, and failure consequences SHALL be explicitly justified and independently reviewed.

## 78.16 Configuration, Supply Chain, and Change Control

Every safety-relevant artifact SHALL be configuration-controlled and cryptographically identified, including requirements, source, generated code, models, proofs, test scripts, tools, build systems, dependencies, firmware, hardware revisions, component lots, calibration, parameters, deployment packages, and operating procedures.

The deployed system SHALL be shown to match the exact approved configuration. A hash alone SHALL not prove that the artifact is safe; it SHALL establish identity so that the applicable safety evidence can be tied to it. Untracked binaries, undocumented manual changes, mutable production dependencies, and unknown build inputs SHALL be prohibited.

Suppliers SHALL provide sufficient design, failure, change, test, and traceability information to substantiate every safety claim that depends on their product. Supplier audits and incoming verification SHALL be scaled to criticality. A supplier declaration SHALL not replace system-level assessment.

Every change SHALL have a safety impact assessment before approval. Changes to source, requirements, compiler, build flags, tool versions, dependencies, hardware, wiring, calibration, environment, procedures, staffing assumptions, or operational limits SHALL be presumed safety-relevant until shown otherwise. The assessment SHALL identify affected hazards, proof obligations, tests, assumptions, safety margins, and approvals.

No change SHALL enter a safety-critical deployment pipeline without required re-verification. Emergency patches SHALL use a controlled accelerated process with independent approval, explicit temporary risk controls, and a deadline for full qualification. Emergency status SHALL not become a permanent waiver.

## 78.17 Safety Case and Evidence Dossier

Before qualification or release, the project SHALL maintain a structured safety case consisting of explicit claims, subclaims, arguments, assumptions, and objective evidence. The top-level claim SHALL be scoped precisely to the system, configuration, environment, operating modes, service life, and hazards covered. The safety case SHALL identify what it does not establish.

The dossier SHALL include, at minimum:

- System boundary, intended use, foreseeable misuse, operating modes, lifecycle, and safety classification.
- Hazard register, causal analyses, risk criteria, quantitative targets where required, uncertainty, and residual-risk records.
- Safety requirements, architecture allocations, interface contracts, and bidirectional traceability.
- Design rationale, hierarchy-of-controls analysis, fault containment, independence, common-cause, and dependent-failure evidence.
- Safe-state definitions, state models, response-time budgets, resource bounds, and environmental operating envelope.
- Hardware, software, manufacturing, supplier, cybersecurity, human-factors, and operational assurance evidence.
- Formal specifications, proof results, proof limitations, model validation, toolchain assurance, and artifact hashes.
- Test procedures, raw results, coverage reports, fault-injection results, anomalies, retests, and independent review records.
- Known defects, waivers, deviations, unresolved assumptions, safety margins, residual risks, dissenting opinions, and operating restrictions.
- Exact approved configuration, release identity, authority approvals, monitoring plan, and withdrawal or stop-use criteria.

Each top-level claim SHALL be supported by a traceable argument and evidence. Compliance with a checklist, completion of a process, possession of a certificate, or agreement among team members SHALL not alone establish the claim. Evidence SHALL be current, reproducible, independently reviewable, and tied to the configuration actually deployed.

Contradictory evidence, unexplained anomalies, missing data, and failed tests SHALL be included in the dossier. Selective reporting of successful evidence while omitting negative results SHALL constitute a safety-assurance defect.

## 78.18 Qualification and Non-Waivable Release Gates

No safety-critical system SHALL be released, activated, or returned to unrestricted service until all of the following conditions are satisfied:

1. The system boundary, hazards, operating modes, criticality classifications, and risk acceptance criteria are approved.
2. Every safety requirement is allocated, bidirectionally traceable, verified, and validated as appropriate.
3. Every catastrophic and critical hazard is eliminated or controlled to its approved acceptance criteria with objective evidence.
4. No unmitigated single-point failure can produce a catastrophic hazard.
5. Credited independence, redundancy, diagnostics, safe states, and fault-containment claims are substantiated, including common-cause and dependent-failure analysis.
6. Timing, numerical, memory, stack, concurrency, power, environmental, and service-life margins are demonstrated for the approved envelope.
7. The exact production build, hardware, configuration, dependencies, tools, and deployment artifact match the approved evidence baseline.
8. Required formal proofs, tests, inspections, physical qualification, fault injection, and independent reviews are complete; all limitations are explicit.
9. No unresolved safety-critical defect, invalid proof, failed acceptance test, unvalidated assumption, or unapproved deviation remains.
10. The safety case is complete and independently reviewed, and the Safety Authority has issued written acceptance.

A catastrophic hazard with unknown or uncontrolled risk SHALL block release. An unproved safety property SHALL not be represented as proven. A residual risk may be accepted only after all feasible controls have been evaluated and implemented, the remaining risk is within pre-established criteria, uncertainty is disclosed, and the designated independent authority has approved the exact exposure and operating conditions. No waiver may authorize a violation of law, conceal an unresolved catastrophic hazard, or replace missing evidence with managerial approval.

A conditional release SHALL be treated as a separate operating configuration with explicit restrictions, monitoring, expiry, personnel authorization, and stop conditions. Restrictions SHALL be technically enforced where possible and independently verified. An expired or violated restriction SHALL automatically invalidate the release authorization.

## 78.19 In-Service Monitoring, Incident Response, and Withdrawal

Safety assurance SHALL continue for the entire operational life. The project SHALL monitor safety indicators, fault precursors, near misses, out-of-envelope operation, unexpected state transitions, repeated resets, diagnostic coverage, component degradation, field modifications, and changes in external dependencies.

The project SHALL define quantitative and qualitative stop-use thresholds before operation. Exceeding a threshold, discovering a new credible catastrophic scenario, invalidating a safety assumption, or losing a credited safeguard SHALL trigger a controlled safe response and a formal re-evaluation. The authority to quarantine, suspend, disable, recall, or withdraw affected units SHALL be assigned before release.

Every incident, near miss, unexplained anomaly, safety-related customer report, and unexpected protective-system activation SHALL be recorded and investigated. The investigation SHALL preserve raw data and configuration evidence, identify root and contributing causes, assess fleet-wide exposure, and update the hazard analysis. A lack of injury SHALL not reduce the obligation to investigate a credible hazardous event.

Corrective action SHALL be verified for the original failure and for regressions in other safety functions. Lessons learned SHALL be propagated to related products, versions, suppliers, and projects. Return to service SHALL require documented evidence that the hazard is controlled and renewed approval by the Safety Authority.

## 78.20 Safety Assurance Metrics and Independent Reassessment

The project SHALL maintain leading indicators in addition to incident counts. These SHALL include overdue hazard actions, unresolved assumptions, safety requirement defects, failed proof obligations, open safety anomalies, test escapes, repeated resets, bypass duration, diagnostic unavailability, configuration deviations, overdue maintenance, supplier changes, and safety-margin consumption.

Metrics SHALL not be optimized by reclassifying defects, suppressing reports, changing denominators, excluding difficult operating periods, or redefining acceptance criteria after results are known. Metric definitions and changes SHALL be controlled and auditable.

An independent safety reassessment SHALL occur at architecture freeze, qualification readiness, release, after any material safety change, after a significant incident, and at intervals defined by the hazard and service-life analysis. The reassessment SHALL examine whether the original assumptions remain true in actual operation and whether the controls remain effective as the system ages or its environment changes.

**Governing safety principle:** A safety-critical system is not acceptable because its design is plausible, its tests pass, its proofs compile, its supplier is reputable, or its schedule is complete. It is acceptable only when every material hazard is identified, every credited control is substantiated, every assumption is controlled, the complete deployed configuration is traceable to current evidence, and an independent authority has accepted the bounded residual risk. Where that argument cannot be made, the system SHALL NOT be released or SHALL be withdrawn from the affected operation.

---

# References and Conformance Notes

The controlling language rules are those of ISO/IEC 9899:2024 (C23), particularly the provisions governing object storage duration and lifetime, object representation, alignment, unions, allocated storage, effective type, and permitted object access.

The official WG14 project page identifies ISO/IEC 9899:2024 as C23 and lists the corresponding committee drafts. The WG14 C23 issue log records clarifications and issues concerning object access and effective type:

- [WG14 C standard revision status](https://www.open-std.org/jtc1/sc22/wg14/www/projects.html)
- [WG14 C23 issue log](https://open-std.org/jtc1/sc22/wg14/issues/c23/log.html)
- [WG14 document archive](https://www.open-std.org/jtc1/sc22/wg14/www/docs/)

## Formal Verification References

The following primary documentation informs the tool roles and limitations in Sections 68–77. Tool capabilities change; the project SHALL pin and review the exact versions used rather than relying on these links as a substitute for a version-specific coverage audit.

- [Lean Language Reference](https://lean-lang.org/doc/reference/latest/) and [Lean External Kernels](https://lean-lang.org/doc/reference/latest/External-Kernels/) describe Lean's core kernel and independent kernel-checking approaches.
- [cvc5 Alethe proof format](https://cvc5.github.io/docs/latest/proofs/output_alethe.html) describes certificate export and current supported theory fragments; [cvc5 LFSC proof format](https://cvc5.github.io/docs/latest/proofs/output_lfsc.html) documents the possibility of trust steps where proof rules are not covered.
- [cvc5 proof interfaces](https://cvc5.github.io/blog/2024/04/15/interfaces-for-understanding-cvc5.html) describe proof production, proof granularity, and internal proof checking.
- [Z3 proof-checking development](https://github.com/Z3Prover/z3/blob/master/fstar/PROOF_CHECKING.md) and the [Z3 Lean proof workspace](https://github.com/Z3Prover/z3/tree/master/lean) describe fragment-specific certificate checking; they do not establish that all Z3 proof rules and theories are covered.
- [Frama-C ACSL](https://www.frama-c.com/html/acsl.html) documents C function contracts and low-level specifications; [Frama-C WP](https://frama-c.com/fc-plugins/wp.html) documents generation and discharge of proof obligations. These tools SHALL be used only for language constructs and semantics supported by the pinned version.
- [CompCert C manual](https://compcert.org/man/manual001.html) documents its compiler-correctness theorem and supported C language scope.

These references do not replace the published ISO standard. Where a draft, compiler, or secondary reference differs from ISO/IEC 9899:2024, the published standard controls.
