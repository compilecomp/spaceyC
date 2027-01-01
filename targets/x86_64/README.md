# x86-64 target description definition files

This directory holds the machine readable description of the x86-64
System V target: the sole authority for resource identities, classes,
operand constraints, opcode effects, ABI roles, allocation costs, and
online selector rules (design sections 5.5.2, 5.6.2, 9.2). The
generator `targets/gen_target_tables.c` reads the seven `.def` files
below and emits three artifacts from this one source:

- `src/target_x86_64.c`, the compiled in C tables that `src/target.c`
  serves through the accessors of `src/target.h`.
- `proof/generated/x86_64_target_description.lean`, the declarative
  Lean definitions for the proof stack.
- `targets/x86_64/tables.md`, the human readable review table.

`scripts/verify_generated_targets.sh` regenerates all three artifacts
into a temporary directory and fails when the checked in files differ.
The seven `.def` files map one to one onto the generated table groups.
Never edit a generated file; edit the `.def` files and regenerate.

## Files

| File | Content |
| --- | --- |
| `registers.def` | One row per register view: id, spelling, family, bit range, class, ABI flags. |
| `instructions.def` | Opcode identity, writer mnemonics, operand counts, condition table. |
| `effects.def` | Static effect facts per opcode: flags read, defined, clobbered; control flow; trap, DCE, and family write properties; implicit resources. |
| `constraints.def` | Per opcode and slot: accepted register widths, memory, immediates, and the exact immediate range class. |
| `selector_rules.def` | One record per selection rule with its emission recipe. |
| `allocation_costs.def` | The four allocator cost weights. |
| `abi_sysv.def` | Argument and return sequences, frame base, stack pointer, spill geometry, assembly syntax, target name. |

## Format

The files are plain ASCII text, line oriented, and trivially
parseable. A `#` character starts a comment that runs to the end of
the line, except inside a quoted value (the assembly comment prefix
is itself a `#`); comments may occupy a whole line or follow data.
Every data line is a record: a record keyword followed by `key =
value` or `key = value` fields separated by spaces. Values are
names, numbers, or comma separated lists. Quoted values are used
only where the value contains spaces or a `#` (the assembly syntax
directives and the target name). Field order within a record is
free, but the RECORD order is identity: resource rows, opcode rows,
and rule records are numbered by file order, and
`src/target_x86_64.h` pins the resource and opcode order.

The record keywords are:

- `resource` in `registers.def`: fields `id`, `name`, `family`,
  `offset` (bit offset inside the family), `bits` (bit width),
  `class` (a comma list of one to four of `INT8`, `INT16`, `INT32`,
  `INT64`; the M5 description uses exactly one per view), `abi` (a
  comma list of `STACK_POINTER`, `FRAME_POINTER`, `RESERVED`,
  `CALLER_CLOBBER`, `CALLEE_PRESERVE`, `ARGUMENT`, `RETURN`). The
  generated `SC_GenResource` carries the memberships as an explicit
  `class_count` plus `class_ids` entries: class ids start at 0
  (`INT8`), so no terminator value exists and the count is the
  authority.
- `opcode` in `instructions.def`: fields `id`, `name`, `mnemonic`,
  `operands` (maximum machine operand count), `cond_suffix`
  (`yes` or `no`; `yes` composes the mnemonic with the condition
  name, so `set` plus `ne` renders as `setne`).
- `condition` in `instructions.def`: fields `id`, `name`. The
  condition indices are the aux payload of SETcc and JCC records and
  are pinned by `src/target_x86_64.h`.
- `effect` in `effects.def`: field `opcode` plus `read`, `defined`,
  `clobbered` (comma lists of `CF`, `PF`, `AF`, `ZF`, `SF`, `OF` or
  `NONE`), `control` (`NONE`, `COND_BRANCH`, `BRANCH`, `RETURN`),
  `trap`, `observable`, `barrier`, `deletable`, `family_write`
  (`yes` or `no`), and `implicit_read`, `implicit_write` (comma lists
  of resource names or `NONE`).
- `constraint` in `constraints.def`: field `opcode` plus `slot0`,
  `slot1`, `slot2`. A slot is `none` or a `|` separated list of
  `reg:` with a comma list of bit widths (8, 16, 32, 64), `mem`, and
  `imm:` with a range class (`S8`, `S16`, `S32`, `U32`, `U64`,
  `none`). The register width list is the union the opcode can
  encode; the exact width pair of one instruction form is a rule
  fact, not an opcode fact. The generated
  `sc_gen_x86_64_accepts_register` cell encodes the widths as class
  bits, as pinned by `src/target_x86_64.h`: bit 0 `INT8`, bit 1
  `INT16`, bit 2 `INT32`, bit 3 `INT64`.
- `rule` in `selector_rules.def`, terminated by `end`: fields `op`
  (an `SC_SemanticOp` name), `a_type`, `b_type`, `result_type`
  (type class names), `a_locs`, `b_locs` (comma lists of `REG`,
  `MEM`, `IMM`, or `NONE`), `flags` (comma list of `IMM_B`, `IMM64`,
  `WRITES_FLAGS`, `COMMUTES`, `SIGNED`, `UNSIGNED`), `width` (result
  width in bytes, 0 meaning operand width), `res` (fixed result
  resource name or `none`), `cost`. Between the `rule` line and
  `end`, up to four `step` lines give the emission recipe in order:
  fields `op` (an opcode name), `cond` (a condition name or `none`),
  `slots` (per slot source: `A`, `B`, `RESULT`, `RESULT_W1`,
  `RESULT_W2`, `RESULT_W4`, `RESULT_W8`, `IMM`, `MEM_A`, `MEM_R`,
  `FIXED`, `LABEL`, or `NONE` for an empty slot list), `widths` (per
  slot access width in bytes, 0 meaning the width of the concrete
  operand bound to the slot at instantiation), and `res` (per slot
  fixed resource name for `FIXED` slots, `none` otherwise).
- `argseq` and `return` in `abi_sysv.def`, plus the plain keys
  `frame_base`, `stack_pointer`, `spill_size`, `spill_align`, `name`,
  and the `syntax_intel`, `syntax_text`, `syntax_globl`,
  `syntax_local`, `syntax_align`, `syntax_comment` keys.

## Worked examples

One complete record (or record group) per file, copied from the
checked in content.

`registers.def`, the frame pointer family root and one partial view
of the same family (every view carries the family ABI flags):

    resource id=6 name=RBP family=6 offset=0 bits=64 class=INT64 abi=FRAME_POINTER,RESERVED,CALLEE_PRESERVE
    resource id=58 name=EBP family=6 offset=0 bits=32 class=INT32 abi=FRAME_POINTER,RESERVED,CALLEE_PRESERVE

`instructions.def`, one opcode row and the last condition row
(`cond_suffix=yes` composes `set` with the condition name at write
time, so `set` plus `ae` renders as `setae`):

    opcode id=276 name=SETcc mnemonic=set operands=1 cond_suffix=yes
    condition id=9 name=ae

`effects.def`, the two operand multiply (defines CF and OF, leaves
PF AF ZF SF undefined, register forms are deletable):

    effect opcode=IMUL read=NONE defined=CF,OF clobbered=PF,AF,ZF,SF control=NONE trap=no observable=no deletable=yes barrier=no family_write=yes implicit_read=NONE implicit_write=NONE

`constraints.def`, the shift forms (destination register or memory,
count an imm8 or the CL register):

    constraint opcode=SHL slot0=reg:8,16,32,64|mem slot1=reg:8|imm:S8 slot2=none

`selector_rules.def`, the signed 8 byte less than comparison (three
steps: compare, set the 1 byte view of the result, zero extend):

    rule op=CMP_LT a_type=INT64 b_type=INT64 result_type=BOOL a_locs=REG b_locs=REG,MEM,IMM flags=SIGNED,IMM_B,WRITES_FLAGS width=4 res=none cost=3
      step op=CMP cond=none slots=A,B widths=0,0 res=none,none
      step op=SETcc cond=l slots=RESULT_W1 widths=1 res=none
      step op=MOVZX cond=none slots=RESULT,RESULT_W1 widths=0,1 res=none,none
    end

`allocation_costs.def` is complete as it stands:

    move = 1
    spill = 3
    reload = 3
    call_clobber = 5

`abi_sysv.def`, the 8 byte argument sequence, the 8 byte return, and
the frame facts:

    argseq width=8 regs=RDI,RSI,RDX,RCX,R8,R9
    return width=8 reg=RAX
    frame_base = RBP
    stack_pointer = RSP
    spill_size = 8
    spill_align = 8

## Semantics conventions

The rule record carries two conventions that the frozen header
`src/target.h` leaves to the description vocabulary:

- Signedness. `SC_SelectorRule.flags` is 16 bits and the header pins
  only the four low bits (`IMM_B`, `IMM64`, `WRITES_FLAGS`,
  `COMMUTES`). This description defines bit 4 as `SIGNED` and bit 5
  as `UNSIGNED`: a rule applies to a signed operation, an unsigned
  operation, or both. Every rule carries at least one of the two
  bits, and the selector disambiguates the signed and unsigned
  comparison and division rules through them. The generated
  `src/target_x86_64.c` documents the same bits in its header
  comment.
- Tied destination. A recipe step that writes `RESULT` while operand
  A has no other slot means operand A is tied to the destination.
  The selector directs the result allocation to the resource holding
  A when A is in a register, and emits a materializing move of A
  into the result resource first when A is immediate or in memory.
  That move is selector legalization (design 5.6.6), not part of the
  recipe.

Two further conventions hold across the description:

- Recipe slot width 0 means the width of the concrete operand bound
  to the slot at instantiation. Nonzero widths are fixed access
  widths, used for `FIXED` resources and the `RESULT_W1` byte views
  of the comparison recipes.
- The `IMM` slot source carries the immediate of the operation:
  operand B for binary operations, operand A for `MOVE` and `STORE`.
  The `IMM_B` flag marks every rule that accepts an immediate in
  either position.

## Fingerprint

The description fingerprint is the 32 bit FNV-1a hash (offset basis
2166136261, prime 16777619) over the concatenation of the seven
canonicalized `.def` contents in this fixed order: `registers.def`,
`instructions.def`, `effects.def`, `constraints.def`,
`selector_rules.def`, `allocation_costs.def`, `abi_sysv.def`.
Canonicalization strips comments and trailing whitespace and drops
empty lines, so formatting only changes do not change identity. Every
generated artifact records the fingerprint in its header, the
generated C tables expose it as `sc_gen_x86_64_fingerprint`, and
`tests/target/target_test.c` recomputes it from the `.def` files and
compares.

## Validation

The generator validates the parsed description against the identity
contract of `src/target_x86_64.h` before emitting anything: resource
ids and order, opcode ids and order, condition indices, class ids,
family and bit range sanity, rule recipe references, semantic op
coverage, and the ABI sequences. The generator itself includes no
repository header (the mandated build command for build tooling
carries `-Isrc -Iscstd`, and the src headers reach each other as
`scstd/base.h`, which needs the repository root on the include
path): it carries the frozen identity values as local constants,
and the generated `src/target_x86_64.c` static asserts every one of
them against the real header enums, so a drifted copy fails the
build. `src/target.c` then runs the full soundness validation of
design section 9.11 on the compiled in tables at activation time. A
`.def` edit that violates any layer fails the build instead of
producing a miscompiling backend.
