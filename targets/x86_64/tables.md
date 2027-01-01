# x86-64 target description tables

Generated review document for the machine readable x86-64
System V target description. Produced by
`targets/gen_target_tables.c` from the seven `.def` files in
this directory; do not edit by hand. The description
fingerprint is 0xc08dc453 (32 bit FNV-1a over the canonicalized `.def` contents).
The same fingerprint is compiled into
`src/target_x86_64.c` and recorded in
`proof/generated/x86_64_target_description.lean`.
`scripts/verify_generated_targets.sh` regenerates all three
artifacts and fails on any difference.

## Resources

One row per register view. The 64 bit views are the family
roots. ABI flags are identical across the views of one
family.

| Id | Name | Family | Bit offset | Bits | Class | ABI flags |
| ---: | --- | ---: | ---: | ---: | --- | --- |
| 1 | RAX | 1 | 0 | 64 | INT64 | CALLER_CLOBBER RETURN |
| 2 | RCX | 2 | 0 | 64 | INT64 | CALLER_CLOBBER ARGUMENT |
| 3 | RDX | 3 | 0 | 64 | INT64 | CALLER_CLOBBER ARGUMENT |
| 4 | RBX | 4 | 0 | 64 | INT64 | CALLEE_PRESERVE |
| 5 | RSP | 5 | 0 | 64 | INT64 | STACK_POINTER RESERVED |
| 6 | RBP | 6 | 0 | 64 | INT64 | FRAME_POINTER RESERVED CALLEE_PRESERVE |
| 7 | RSI | 7 | 0 | 64 | INT64 | CALLER_CLOBBER ARGUMENT |
| 8 | RDI | 8 | 0 | 64 | INT64 | CALLER_CLOBBER ARGUMENT |
| 9 | R8 | 9 | 0 | 64 | INT64 | CALLER_CLOBBER ARGUMENT |
| 10 | R9 | 10 | 0 | 64 | INT64 | CALLER_CLOBBER ARGUMENT |
| 11 | R10 | 11 | 0 | 64 | INT64 | CALLER_CLOBBER |
| 12 | R11 | 12 | 0 | 64 | INT64 | CALLER_CLOBBER |
| 13 | R12 | 13 | 0 | 64 | INT64 | CALLEE_PRESERVE |
| 14 | R13 | 14 | 0 | 64 | INT64 | CALLEE_PRESERVE |
| 15 | R14 | 15 | 0 | 64 | INT64 | CALLEE_PRESERVE |
| 16 | R15 | 16 | 0 | 64 | INT64 | CALLEE_PRESERVE |
| 17 | AL | 1 | 0 | 8 | INT8 | CALLER_CLOBBER RETURN |
| 18 | CL | 2 | 0 | 8 | INT8 | CALLER_CLOBBER ARGUMENT |
| 19 | DL | 3 | 0 | 8 | INT8 | CALLER_CLOBBER ARGUMENT |
| 20 | BL | 4 | 0 | 8 | INT8 | CALLEE_PRESERVE |
| 21 | SIL | 7 | 0 | 8 | INT8 | CALLER_CLOBBER ARGUMENT |
| 22 | DIL | 8 | 0 | 8 | INT8 | CALLER_CLOBBER ARGUMENT |
| 23 | BPL | 6 | 0 | 8 | INT8 | FRAME_POINTER RESERVED CALLEE_PRESERVE |
| 24 | SPL | 5 | 0 | 8 | INT8 | STACK_POINTER RESERVED |
| 25 | R8B | 9 | 0 | 8 | INT8 | CALLER_CLOBBER ARGUMENT |
| 26 | R9B | 10 | 0 | 8 | INT8 | CALLER_CLOBBER ARGUMENT |
| 27 | R10B | 11 | 0 | 8 | INT8 | CALLER_CLOBBER |
| 28 | R11B | 12 | 0 | 8 | INT8 | CALLER_CLOBBER |
| 29 | R12B | 13 | 0 | 8 | INT8 | CALLEE_PRESERVE |
| 30 | R13B | 14 | 0 | 8 | INT8 | CALLEE_PRESERVE |
| 31 | R14B | 15 | 0 | 8 | INT8 | CALLEE_PRESERVE |
| 32 | R15B | 16 | 0 | 8 | INT8 | CALLEE_PRESERVE |
| 33 | AH | 1 | 8 | 8 | INT8 | CALLER_CLOBBER RETURN |
| 34 | CH | 2 | 8 | 8 | INT8 | CALLER_CLOBBER ARGUMENT |
| 35 | DH | 3 | 8 | 8 | INT8 | CALLER_CLOBBER ARGUMENT |
| 36 | BH | 4 | 8 | 8 | INT8 | CALLEE_PRESERVE |
| 37 | AX | 1 | 0 | 16 | INT16 | CALLER_CLOBBER RETURN |
| 38 | CX | 2 | 0 | 16 | INT16 | CALLER_CLOBBER ARGUMENT |
| 39 | DX | 3 | 0 | 16 | INT16 | CALLER_CLOBBER ARGUMENT |
| 40 | BX | 4 | 0 | 16 | INT16 | CALLEE_PRESERVE |
| 41 | SP | 5 | 0 | 16 | INT16 | STACK_POINTER RESERVED |
| 42 | BP | 6 | 0 | 16 | INT16 | FRAME_POINTER RESERVED CALLEE_PRESERVE |
| 43 | SI | 7 | 0 | 16 | INT16 | CALLER_CLOBBER ARGUMENT |
| 44 | DI | 8 | 0 | 16 | INT16 | CALLER_CLOBBER ARGUMENT |
| 45 | R8W | 9 | 0 | 16 | INT16 | CALLER_CLOBBER ARGUMENT |
| 46 | R9W | 10 | 0 | 16 | INT16 | CALLER_CLOBBER ARGUMENT |
| 47 | R10W | 11 | 0 | 16 | INT16 | CALLER_CLOBBER |
| 48 | R11W | 12 | 0 | 16 | INT16 | CALLER_CLOBBER |
| 49 | R12W | 13 | 0 | 16 | INT16 | CALLEE_PRESERVE |
| 50 | R13W | 14 | 0 | 16 | INT16 | CALLEE_PRESERVE |
| 51 | R14W | 15 | 0 | 16 | INT16 | CALLEE_PRESERVE |
| 52 | R15W | 16 | 0 | 16 | INT16 | CALLEE_PRESERVE |
| 53 | EAX | 1 | 0 | 32 | INT32 | CALLER_CLOBBER RETURN |
| 54 | ECX | 2 | 0 | 32 | INT32 | CALLER_CLOBBER ARGUMENT |
| 55 | EDX | 3 | 0 | 32 | INT32 | CALLER_CLOBBER ARGUMENT |
| 56 | EBX | 4 | 0 | 32 | INT32 | CALLEE_PRESERVE |
| 57 | ESP | 5 | 0 | 32 | INT32 | STACK_POINTER RESERVED |
| 58 | EBP | 6 | 0 | 32 | INT32 | FRAME_POINTER RESERVED CALLEE_PRESERVE |
| 59 | ESI | 7 | 0 | 32 | INT32 | CALLER_CLOBBER ARGUMENT |
| 60 | EDI | 8 | 0 | 32 | INT32 | CALLER_CLOBBER ARGUMENT |
| 61 | R8D | 9 | 0 | 32 | INT32 | CALLER_CLOBBER ARGUMENT |
| 62 | R9D | 10 | 0 | 32 | INT32 | CALLER_CLOBBER ARGUMENT |
| 63 | R10D | 11 | 0 | 32 | INT32 | CALLER_CLOBBER |
| 64 | R11D | 12 | 0 | 32 | INT32 | CALLER_CLOBBER |
| 65 | R12D | 13 | 0 | 32 | INT32 | CALLEE_PRESERVE |
| 66 | R13D | 14 | 0 | 32 | INT32 | CALLEE_PRESERVE |
| 67 | R14D | 15 | 0 | 32 | INT32 | CALLEE_PRESERVE |
| 68 | R15D | 16 | 0 | 32 | INT32 | CALLEE_PRESERVE |

## Register classes

Class members are enumerated in resource order.

- INT8: AL, CL, DL, BL, SIL, DIL, BPL, SPL, R8B, R9B, R10B, R11B, R12B, R13B, R14B, R15B, AH, CH, DH, BH
- INT16: AX, CX, DX, BX, SP, BP, SI, DI, R8W, R9W, R10W, R11W, R12W, R13W, R14W, R15W
- INT32: EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI, R8D, R9D, R10D, R11D, R12D, R13D, R14D, R15D
- INT64: RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15

## Opcode effects

Flags: CF PF AF ZF SF OF. The variable shift forms read CL
through the register source operand; the effect decoder
resolves that read, so it is not an implicit table entry.
`Deletable` marks the register forms; the decoder clears it
for forms with memory operands.

| Opcode | Id | Mnemonic | Operands | Control | Reads | Defined | Clobbered | Trap | Deletable | Family write | Implicit uses | Implicit defs |
| --- | ---: | --- | ---: | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| MOV | 256 | mov | 2 | NONE | | | | no | yes | yes | | |
| MOVSX | 257 | movsx | 2 | NONE | | | | no | yes | yes | | |
| MOVZX | 258 | movzx | 2 | NONE | | | | no | yes | yes | | |
| ADD | 259 | add | 2 | NONE | | CF PF AF ZF SF OF | | no | yes | yes | | |
| SUB | 260 | sub | 2 | NONE | | CF PF AF ZF SF OF | | no | yes | yes | | |
| IMUL | 261 | imul | 2 | NONE | | CF OF | PF AF ZF SF | no | yes | yes | | |
| IDIV | 262 | idiv | 1 | NONE | | | CF PF AF ZF SF OF | yes | no | yes | RAX RDX | RAX RDX |
| DIV | 263 | div | 1 | NONE | | | CF PF AF ZF SF OF | yes | no | yes | RAX RDX | RAX RDX |
| CQO | 264 | cqo | 0 | NONE | | | | no | no | yes | RAX | RDX |
| CDQ | 265 | cdq | 0 | NONE | | | | no | no | yes | EAX | EDX |
| AND | 266 | and | 2 | NONE | | CF PF AF ZF SF OF | | no | yes | yes | | |
| OR | 267 | or | 2 | NONE | | CF PF AF ZF SF OF | | no | yes | yes | | |
| XOR | 268 | xor | 2 | NONE | | CF PF AF ZF SF OF | | no | yes | yes | | |
| NOT | 269 | not | 1 | NONE | | | | no | yes | yes | | |
| NEG | 270 | neg | 1 | NONE | | CF PF AF ZF SF OF | | no | yes | yes | | |
| SHL | 271 | shl | 2 | NONE | | CF | PF AF ZF SF OF | no | yes | yes | | |
| SAR | 272 | sar | 2 | NONE | | CF | PF AF ZF SF OF | no | yes | yes | | |
| SHR | 273 | shr | 2 | NONE | | CF | PF AF ZF SF OF | no | yes | yes | | |
| CMP | 274 | cmp | 2 | NONE | | CF PF AF ZF SF OF | | no | yes | no | | |
| TEST | 275 | test | 2 | NONE | | CF PF AF ZF SF OF | | no | yes | no | | |
| SETcc | 276 | set +cc | 1 | NONE | CF PF AF ZF SF OF | | | no | yes | no | | |
| JCC | 277 | j +cc | 1 | COND_BRANCH | CF PF AF ZF SF OF | | | no | no | no | | |
| JMP | 278 | jmp | 1 | BRANCH | | | | no | no | no | | |

## Operand constraints

Register acceptance lists the bit widths the opcode can
encode; the exact width pair of one form is a rule fact.
Immediate range classes are the exact encodable ranges.

| Opcode | Slot 0 | Slot 1 | Slot 2 |
| --- | --- | --- | --- |
| MOV | reg:8,16,32,64 mem | reg:8,16,32,64 mem imm:S32 | none |
| MOVSX | reg:32,64 | reg:8,16,32 mem | none |
| MOVZX | reg:32,64 | reg:8,16 mem | none |
| ADD | reg:8,16,32,64 mem | reg:8,16,32,64 mem imm:S32 | none |
| SUB | reg:8,16,32,64 mem | reg:8,16,32,64 mem imm:S32 | none |
| IMUL | reg:8,16,32,64 | reg:8,16,32,64 mem imm:S32 | none |
| IDIV | reg:8,16,32,64 mem | none | none |
| DIV | reg:8,16,32,64 mem | none | none |
| CQO | none | none | none |
| CDQ | none | none | none |
| AND | reg:8,16,32,64 mem | reg:8,16,32,64 mem imm:S32 | none |
| OR | reg:8,16,32,64 mem | reg:8,16,32,64 mem imm:S32 | none |
| XOR | reg:8,16,32,64 mem | reg:8,16,32,64 mem imm:S32 | none |
| NOT | reg:8,16,32,64 mem | none | none |
| NEG | reg:8,16,32,64 mem | none | none |
| SHL | reg:8,16,32,64 mem | reg:8 imm:S8 | none |
| SAR | reg:8,16,32,64 mem | reg:8 imm:S8 | none |
| SHR | reg:8,16,32,64 mem | reg:8 imm:S8 | none |
| CMP | reg:8,16,32,64 mem | reg:8,16,32,64 mem imm:S32 | none |
| TEST | reg:8,16,32,64 mem | reg:8,16,32,64 mem imm:S32 | none |
| SETcc | reg:8 mem | none | none |
| JCC | none | none | none |
| JMP | none | none | none |

## Conditions

| Index | Name |
| ---: | --- |
| 0 | e |
| 1 | ne |
| 2 | l |
| 3 | le |
| 4 | g |
| 5 | ge |
| 6 | b |
| 7 | be |
| 8 | a |
| 9 | ae |

## Selector rules

Rule order is identity: the row position is the stable rule
id, and rules are only ever appended. Flags: `I` = IMM_B,
`64` = IMM64, `W` = WRITES_FLAGS, `C` = COMMUTES, `S` =
SIGNED, `U` = UNSIGNED. Slot sources: `A`, `B`, `R` =
RESULT, `R1` = RESULT_W1, `IM` = IMM, `MA` = MEM_A, `MR` =
MEM_R, `F` = FIXED, `L` = LABEL.

| Id | Op | A type | B type | Result | A locs | B locs | Flags | Width | Result resource | Cost | Recipe |
| ---: | --- | --- | --- | --- | --- | --- | --- | ---: | --- | ---: | --- |
| 0 | MOVE | INT64 | ANY_INT | INT64 |R | | S U | 0 | | 1 |MOV R,A |
| 1 | MOVE | INT32 | ANY_INT | INT32 |R | | S U | 0 | | 1 |MOV R,A |
| 2 | MOVE | INT16 | ANY_INT | INT16 |R | | S U | 0 | | 1 |MOV R,A |
| 3 | MOVE | INT8 | ANY_INT | INT8 |R | | S U | 0 | | 1 |MOV R,A |
| 4 | MOVE | INT64 | ANY_INT | INT64 |I | | I S U | 0 | | 1 |MOV R,IM |
| 5 | MOVE | INT32 | ANY_INT | INT32 |I | | I S U | 0 | | 1 |MOV R,IM |
| 6 | MOVE | INT16 | ANY_INT | INT16 |I | | I S U | 0 | | 1 |MOV R,IM |
| 7 | MOVE | INT8 | ANY_INT | INT8 |I | | I S U | 0 | | 1 |MOV R,IM |
| 8 | MOVE | INT64 | ANY_INT | INT64 |I | | I 64 S U | 0 | | 2 |MOV R,IM |
| 9 | LOAD | INT64 | ANY_INT | INT64 |M | | S U | 0 | | 1 |MOV R,MA |
| 10 | LOAD | INT32 | ANY_INT | INT32 |M | | S U | 0 | | 1 |MOV R,MA |
| 11 | LOAD | INT16 | ANY_INT | INT16 |M | | S U | 0 | | 1 |MOV R,MA |
| 12 | LOAD | INT8 | ANY_INT | INT8 |M | | S U | 0 | | 1 |MOV R,MA |
| 13 | LOAD | INT8 | ANY_INT | INT32 |M | | S | 4 | | 1 |MOVSX R,MA |
| 14 | LOAD | INT16 | ANY_INT | INT32 |M | | S | 4 | | 1 |MOVSX R,MA |
| 15 | LOAD | INT8 | ANY_INT | INT64 |M | | S | 8 | | 1 |MOVSX R,MA |
| 16 | LOAD | INT16 | ANY_INT | INT64 |M | | S | 8 | | 1 |MOVSX R,MA |
| 17 | LOAD | INT32 | ANY_INT | INT64 |M | | S | 8 | | 1 |MOVSX R,MA |
| 18 | LOAD | INT8 | ANY_INT | INT32 |M | | U | 4 | | 1 |MOVZX R,MA |
| 19 | LOAD | INT16 | ANY_INT | INT32 |M | | U | 4 | | 1 |MOVZX R,MA |
| 20 | LOAD | INT8 | ANY_INT | INT64 |M | | U | 8 | | 1 |MOVZX R,MA |
| 21 | LOAD | INT16 | ANY_INT | INT64 |M | | U | 8 | | 1 |MOVZX R,MA |
| 22 | LOAD | INT32 | ANY_INT | INT64 |M | | U | 8 | | 1 |MOVZX R,MA |
| 23 | STORE | INT64 | ANY_INT | INT64 |R | | S U | 0 | | 1 |MOV MR,A |
| 24 | STORE | INT32 | ANY_INT | INT32 |R | | S U | 0 | | 1 |MOV MR,A |
| 25 | STORE | INT16 | ANY_INT | INT16 |R | | S U | 0 | | 1 |MOV MR,A |
| 26 | STORE | INT8 | ANY_INT | INT8 |R | | S U | 0 | | 1 |MOV MR,A |
| 27 | STORE | INT64 | ANY_INT | INT64 |I | | I S U | 0 | | 2 |MOV MR,IM |
| 28 | STORE | INT32 | ANY_INT | INT32 |I | | I S U | 0 | | 2 |MOV MR,IM |
| 29 | STORE | INT16 | ANY_INT | INT16 |I | | I S U | 0 | | 2 |MOV MR,IM |
| 30 | STORE | INT8 | ANY_INT | INT8 |I | | I S U | 0 | | 2 |MOV MR,IM |
| 31 | ADD | INT64 | INT64 | INT64 |R |RI | I W C S U | 0 | | 1 |ADD R,B |
| 32 | ADD | INT32 | INT32 | INT32 |R |RI | I W C S U | 0 | | 1 |ADD R,B |
| 33 | SUB | INT64 | INT64 | INT64 |R |RI | I W S U | 0 | | 1 |SUB R,B |
| 34 | SUB | INT32 | INT32 | INT32 |R |RI | I W S U | 0 | | 1 |SUB R,B |
| 35 | AND | INT64 | INT64 | INT64 |R |RI | I W C S U | 0 | | 1 |AND R,B |
| 36 | AND | INT32 | INT32 | INT32 |R |RI | I W C S U | 0 | | 1 |AND R,B |
| 37 | OR | INT64 | INT64 | INT64 |R |RI | I W C S U | 0 | | 1 |OR R,B |
| 38 | OR | INT32 | INT32 | INT32 |R |RI | I W C S U | 0 | | 1 |OR R,B |
| 39 | XOR | INT64 | INT64 | INT64 |R |RI | I W C S U | 0 | | 1 |XOR R,B |
| 40 | XOR | INT32 | INT32 | INT32 |R |RI | I W C S U | 0 | | 1 |XOR R,B |
| 41 | MUL | INT64 | INT64 | INT64 |R |RI | I W S U | 0 | | 2 |IMUL R,B |
| 42 | MUL | INT32 | INT32 | INT32 |R |RI | I W S U | 0 | | 2 |IMUL R,B |
| 43 | DIV | INT64 | INT64 | INT64 |R |RM | W S | 0 | RAX | 8 |MOV F(RAX),A; CQO; IDIV B |
| 44 | DIV | INT32 | INT32 | INT32 |R |RM | W S | 0 | EAX | 8 |MOV F(EAX),A; CDQ; IDIV B |
| 45 | DIV | INT64 | INT64 | INT64 |R |RM | W U | 0 | RAX | 8 |MOV F(RAX),A; XOR F(EDX),F(EDX); DIV B |
| 46 | DIV | INT32 | INT32 | INT32 |R |RM | W U | 0 | EAX | 8 |MOV F(EAX),A; XOR F(EDX),F(EDX); DIV B |
| 47 | MOD | INT64 | INT64 | INT64 |R |RM | W S | 0 | RDX | 8 |MOV F(RAX),A; CQO; IDIV B |
| 48 | MOD | INT32 | INT32 | INT32 |R |RM | W S | 0 | EDX | 8 |MOV F(EAX),A; CDQ; IDIV B |
| 49 | MOD | INT64 | INT64 | INT64 |R |RM | W U | 0 | RDX | 8 |MOV F(RAX),A; XOR F(EDX),F(EDX); DIV B |
| 50 | MOD | INT32 | INT32 | INT32 |R |RM | W U | 0 | EDX | 8 |MOV F(EAX),A; XOR F(EDX),F(EDX); DIV B |
| 51 | SHL | INT64 | ANY_INT | INT64 |R |I | I W S U | 0 | | 1 |SHL R,IM |
| 52 | SHL | INT32 | ANY_INT | INT32 |R |I | I W S U | 0 | | 1 |SHL R,IM |
| 53 | SHR | INT64 | ANY_INT | INT64 |R |I | I W U | 0 | | 1 |SHR R,IM |
| 54 | SHR | INT32 | ANY_INT | INT32 |R |I | I W U | 0 | | 1 |SHR R,IM |
| 55 | SAR | INT64 | ANY_INT | INT64 |R |I | I W S | 0 | | 1 |SAR R,IM |
| 56 | SAR | INT32 | ANY_INT | INT32 |R |I | I W S | 0 | | 1 |SAR R,IM |
| 57 | SHL | INT64 | ANY_INT | INT64 |R |RM | W S U | 0 | | 3 |MOV F(CL),B; SHL R,F(CL) |
| 58 | SHL | INT32 | ANY_INT | INT32 |R |RM | W S U | 0 | | 3 |MOV F(CL),B; SHL R,F(CL) |
| 59 | SHR | INT64 | ANY_INT | INT64 |R |RM | W U | 0 | | 3 |MOV F(CL),B; SHR R,F(CL) |
| 60 | SHR | INT32 | ANY_INT | INT32 |R |RM | W U | 0 | | 3 |MOV F(CL),B; SHR R,F(CL) |
| 61 | SAR | INT64 | ANY_INT | INT64 |R |RM | W S | 0 | | 3 |MOV F(CL),B; SAR R,F(CL) |
| 62 | SAR | INT32 | ANY_INT | INT32 |R |RM | W S | 0 | | 3 |MOV F(CL),B; SAR R,F(CL) |
| 63 | NOT | INT64 | ANY_INT | INT64 |R | | S U | 0 | | 1 |NOT R |
| 64 | NOT | INT32 | ANY_INT | INT32 |R | | S U | 0 | | 1 |NOT R |
| 65 | NEG | INT64 | ANY_INT | INT64 |R | | W S U | 0 | | 1 |NEG R |
| 66 | NEG | INT32 | ANY_INT | INT32 |R | | W S U | 0 | | 1 |NEG R |
| 67 | CMP_LT | INT64 | INT64 | BOOL |R |RMI | I W S | 4 | | 3 |CMP A,B; SETccl R1; MOVZX R,R1 |
| 68 | CMP_LT | INT32 | INT32 | BOOL |R |RMI | I W S | 4 | | 3 |CMP A,B; SETccl R1; MOVZX R,R1 |
| 69 | CMP_LT | INT64 | INT64 | BOOL |R |RMI | I W U | 4 | | 3 |CMP A,B; SETccb R1; MOVZX R,R1 |
| 70 | CMP_LT | INT32 | INT32 | BOOL |R |RMI | I W U | 4 | | 3 |CMP A,B; SETccb R1; MOVZX R,R1 |
| 71 | CMP_GT | INT64 | INT64 | BOOL |R |RMI | I W S | 4 | | 3 |CMP A,B; SETccg R1; MOVZX R,R1 |
| 72 | CMP_GT | INT32 | INT32 | BOOL |R |RMI | I W S | 4 | | 3 |CMP A,B; SETccg R1; MOVZX R,R1 |
| 73 | CMP_GT | INT64 | INT64 | BOOL |R |RMI | I W U | 4 | | 3 |CMP A,B; SETcca R1; MOVZX R,R1 |
| 74 | CMP_GT | INT32 | INT32 | BOOL |R |RMI | I W U | 4 | | 3 |CMP A,B; SETcca R1; MOVZX R,R1 |
| 75 | CMP_LE | INT64 | INT64 | BOOL |R |RMI | I W S | 4 | | 3 |CMP A,B; SETccle R1; MOVZX R,R1 |
| 76 | CMP_LE | INT32 | INT32 | BOOL |R |RMI | I W S | 4 | | 3 |CMP A,B; SETccle R1; MOVZX R,R1 |
| 77 | CMP_LE | INT64 | INT64 | BOOL |R |RMI | I W U | 4 | | 3 |CMP A,B; SETccbe R1; MOVZX R,R1 |
| 78 | CMP_LE | INT32 | INT32 | BOOL |R |RMI | I W U | 4 | | 3 |CMP A,B; SETccbe R1; MOVZX R,R1 |
| 79 | CMP_GE | INT64 | INT64 | BOOL |R |RMI | I W S | 4 | | 3 |CMP A,B; SETccge R1; MOVZX R,R1 |
| 80 | CMP_GE | INT32 | INT32 | BOOL |R |RMI | I W S | 4 | | 3 |CMP A,B; SETccge R1; MOVZX R,R1 |
| 81 | CMP_GE | INT64 | INT64 | BOOL |R |RMI | I W U | 4 | | 3 |CMP A,B; SETccae R1; MOVZX R,R1 |
| 82 | CMP_GE | INT32 | INT32 | BOOL |R |RMI | I W U | 4 | | 3 |CMP A,B; SETccae R1; MOVZX R,R1 |
| 83 | CMP_EQ | INT64 | INT64 | BOOL |R |RMI | I W S U | 4 | | 3 |CMP A,B; SETcc R1; MOVZX R,R1 |
| 84 | CMP_EQ | INT32 | INT32 | BOOL |R |RMI | I W S U | 4 | | 3 |CMP A,B; SETcc R1; MOVZX R,R1 |
| 85 | CMP_NE | INT64 | INT64 | BOOL |R |RMI | I W S U | 4 | | 3 |CMP A,B; SETccne R1; MOVZX R,R1 |
| 86 | CMP_NE | INT32 | INT32 | BOOL |R |RMI | I W S U | 4 | | 3 |CMP A,B; SETccne R1; MOVZX R,R1 |
| 87 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W S | 0 | | 2 |CMP A,B; JCCl L |
| 88 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W U | 0 | | 2 |CMP A,B; JCCb L |
| 89 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W S | 0 | | 2 |CMP A,B; JCCg L |
| 90 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W U | 0 | | 2 |CMP A,B; JCCa L |
| 91 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W S | 0 | | 2 |CMP A,B; JCCle L |
| 92 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W U | 0 | | 2 |CMP A,B; JCCbe L |
| 93 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W S | 0 | | 2 |CMP A,B; JCCge L |
| 94 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W U | 0 | | 2 |CMP A,B; JCCae L |
| 95 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W S | 0 | | 2 |CMP A,B; JCC L |
| 96 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W U | 0 | | 2 |CMP A,B; JCC L |
| 97 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W S | 0 | | 2 |CMP A,B; JCCne L |
| 98 | BRANCH | ANY_INT | ANY_INT | ANY_INT |RM |RMI | I W U | 0 | | 2 |CMP A,B; JCCne L |
| 99 | JUMP | ANY_INT | ANY_INT | ANY_INT | | | S U | 0 | | 1 |JMP L |

## Allocation costs

| Weight | Value |
| --- | ---: |
| move | 1 |
| spill | 3 |
| reload | 3 |
| call_clobber | 5 |

## ABI profile

Argument sequence positions are zero based.

| Width | Position 0 | 1 | 2 | 3 | 4 | 5 | Return |
| ---: | --- | --- | --- | --- | --- | --- | --- |
| 8 | RDI | RSI | RDX | RCX | R8 | R9 | RAX |
| 4 | EDI | ESI | EDX | ECX | R8D | R9D | EAX |
| 2 | DI | SI | DX | CX | R8W | R9W | AX |
| 1 | DIL | SIL | DL | CL | R8B | R9B | AL |

Frame base: RBP. Stack pointer: RSP. Spill slot size 8
bytes, alignment 8 bytes.

## Assembly syntax

The M5 profile emits GNU assembler Intel syntax.

- Intel syntax directive: `.intel_syntax noprefix`
- Text section: `.text`
- Global label: `.globl`
- Local label: `.local`
- Alignment: `.align`
- Comment prefix: `#`
