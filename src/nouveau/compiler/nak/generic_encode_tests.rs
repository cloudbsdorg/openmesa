// Copyright (c) 2026 REVYTECH, Inc.
// SPDX-License-Identifier: MIT

// CloudBSD fork: the exact words of the LD, ST, ATOM and RED of the generic
// address (MemSpace::Generic) on SM 70 and later.
//
// Each expected word is built by Emit below, which writes the fields the way
// the emitter of Mesa does, field by field, with the position and the width
// the emitter gives them.  The source is MIT: src/gallium/drivers/nouveau/
// codegen/nv50_ir_emit_gv100.cpp, functions emitLD, emitST, emitATOM (with its
// compare-exchange form) and emitRED, helpers emitLDSTs, emitADDR, emitGPR,
// emitPRED and emitInsn (the opcode in the low bits and the guard predicate
// PT in bits 12 to 14), and nv50_ir.h for the operation numbers.  The emitter
// covers the chips up to 0x190 (Ada, SM 89): the words of SM 70 to 89 are its
// words.  For SM 90 and later nothing in the tree gives the fields; the
// encoder writes the same words and the test says so by name: the first run
// of the generic instructions on the hardware decides (step 0).
//
// The scheduling bits of an instruction (105 and above) are not the emitter's
// business and are not compared.

use crate::ir::*;
use compiler::cfg::CFGBuilder;
use rustc_hash::FxBuildHasher;

/// The fields of one 128-bit instruction, written as the emitter writes them.
#[derive(Debug, PartialEq)]
struct Emit([u32; 4]);

impl Emit {
    /// emitInsn(op): the opcode, and the guard predicate PT (7, not negated).
    fn insn(op: u32) -> Self {
        let mut e = Emit([op, 0, 0, 0]);
        e.field(12, 3, 7);
        e
    }

    /// emitField(b, s, v)
    fn field(&mut self, b: usize, s: usize, v: u64) {
        for i in 0..s {
            let pos = b + i;
            let bit = ((v >> i) & 1) as u32;
            self.0[pos / 32] =
                (self.0[pos / 32] & !(1 << (pos % 32))) | (bit << (pos % 32));
        }
    }

    /// emitGPR(pos, value): a register number, 8 bits.
    fn gpr(&mut self, pos: usize, id: u32) {
        self.field(pos, 8, id as u64);
    }

    /// emitLDSTs(pos, type): the size and the sign of the access, 3 bits.
    fn ldsts(&mut self, pos: usize, ty: MemType) {
        let data = match ty {
            MemType::U8 => 0,
            MemType::I8 => 1,
            MemType::U16 => 2,
            MemType::I16 => 3,
            MemType::B32 => 4,
            MemType::B64 => 5,
            MemType::B128 => 6,
        };
        self.field(pos, 3, data);
    }

    /// The order fields of emitLD and emitST (strong, at the GPU).
    fn order_gpu(&mut self, sm: u8) {
        if sm < 80 {
            self.field(79, 2, 2); // .CONSTANT/./.STRONG/.MMIO
            self.field(77, 2, 2); // .CTA/.SM/.GPU/.SYS
        } else {
            self.field(77, 4, 0x7); // .STRONG.GPU
        }
    }

    /// The order fields of emitATOM and emitRED (strong, at the system).
    fn order_sys(&mut self, sm: u8) {
        if sm < 80 {
            self.field(79, 2, 2);
            self.field(77, 2, 3);
        } else {
            self.field(77, 4, 0xa); // .STRONG.SYS
        }
    }
}

/// emitInsn writes nothing above bit 104; the scheduling bits are masked.
fn masked(w: [u32; 4]) -> [u32; 4] {
    [w[0], w[1], w[2], w[3] & 0x1ff]
}

fn encode_one(op: impl Into<Instr>, sm: u8) -> [u32; 4] {
    let mut label_alloc = LabelAllocator::new();
    let block = BasicBlock {
        label: label_alloc.alloc(),
        uniform: true,
        instrs: vec![op.into()],
    };

    let mut cfg = CFGBuilder::<_, _, FxBuildHasher>::new();
    cfg.add_node(0, block);

    let f = Function {
        ssa_alloc: SSAValueAllocator::new(),
        phi_alloc: PhiAllocator::new(),
        blocks: cfg.as_cfg(true),
    };

    let info = ShaderInfo {
        max_warps_per_sm: 0,
        num_gprs: 0,
        num_control_barriers: 0,
        num_instrs: 0,
        num_static_cycles: 0,
        num_spills_to_mem: 0,
        num_fills_from_mem: 0,
        num_spills_to_reg: 0,
        num_fills_from_reg: 0,
        slm_size: 0,
        max_crs_depth: 0,
        uses_global_mem: true,
        writes_global_mem: true,
        uses_fp64: false,
        stage: ShaderStageInfo::Compute(ComputeShaderInfo {
            local_size: [32, 1, 1],
            smem_size: 0,
        }),
        io: ShaderIoInfo::None,
    };

    let sm = ShaderModelInfo::new(sm, 0);
    let s = Shader {
        sm: &sm,
        info,
        functions: vec![f],
    };
    let code = s.sm.encode_shader(&s);
    masked([code[0], code[1], code[2], code[3]])
}

/// The SMs of the emitter (SM 70 to 89), and the ones after it.
const EMITTER_SMS: [u8; 5] = [70, 75, 80, 86, 89];
const AFTER_EMITTER_SMS: [u8; 3] = [90, 100, 120];

const MEM_TYPES: [MemType; 7] = [
    MemType::U8,
    MemType::I8,
    MemType::U16,
    MemType::I16,
    MemType::B32,
    MemType::B64,
    MemType::B128,
];

const OFFSETS: [i32; 4] = [0, 0x10, -4, 0x7fff_fff0];

fn gpr(idx: u32, comps: u8) -> RegRef {
    RegRef::new(RegFile::GPR, idx, comps)
}

fn ld_instr(ty: MemType, offset: i32) -> OpLd {
    OpLd {
        dst: Dst::Reg(gpr(5, 1)),
        addr: SrcRef::Reg(gpr(8, 2)).into(),
        uniform_addr: Src::ZERO,
        pred: true.into(),
        offset,
        stride: OffsetStride::X1,
        access: MemAccess {
            mem_type: ty,
            space: MemSpace::Generic,
            order: MemOrder::Strong(MemScope::GPU),
            eviction_priority: MemEvictionPriority::Normal,
        },
    }
}

fn st_instr(ty: MemType, offset: i32) -> OpSt {
    OpSt {
        addr: SrcRef::Reg(gpr(8, 2)).into(),
        uniform_addr: Src::ZERO,
        data: SrcRef::Reg(gpr(12, 1)).into(),
        offset,
        stride: OffsetStride::X1,
        access: MemAccess {
            mem_type: ty,
            space: MemSpace::Generic,
            order: MemOrder::Strong(MemScope::GPU),
            eviction_priority: MemEvictionPriority::Normal,
        },
    }
}

/// The words of emitLD: opcode 0x980, the type at 73, the 64-bit flag at 72,
/// the address register at 24 and its 32-bit offset at 32, the destination
/// at 16.  The emitter sets nothing at bits 81 to 87.
fn emitter_ld(sm: u8, ty: MemType, offset: i32) -> [u32; 4] {
    let mut e = Emit::insn(0x980);
    e.order_gpu(sm);
    e.ldsts(73, ty);
    e.field(72, 1, 1);
    e.gpr(24, 8);
    e.field(32, 32, offset as u32 as u64);
    e.gpr(16, 5);
    masked(e.0)
}

/// The words of emitST: opcode 0x385; the data register is at bit 64 (not 32
/// as in NAK's global store) and the offset is 32 bits at 32.
fn emitter_st(sm: u8, ty: MemType, offset: i32) -> [u32; 4] {
    let mut e = Emit::insn(0x385);
    e.order_gpu(sm);
    e.ldsts(73, ty);
    e.field(72, 1, 1);
    e.gpr(64, 12);
    e.gpr(24, 8);
    e.field(32, 32, offset as u32 as u64);
    masked(e.0)
}

fn test_ld_st(sms: &[u8]) {
    for &sm in sms {
        for ty in MEM_TYPES {
            for offset in OFFSETS {
                assert_eq!(
                    encode_one(ld_instr(ty, offset), sm),
                    emitter_ld(sm, ty, offset),
                    "ld SM{sm} {ty:?} {offset:#x}"
                );
                assert_eq!(
                    encode_one(st_instr(ty, offset), sm),
                    emitter_st(sm, ty, offset),
                    "st SM{sm} {ty:?} {offset:#x}"
                );
            }
        }
    }
}

#[test]
fn generic_ld_st_words_of_the_emitter() {
    test_ld_st(&EMITTER_SMS);
}

#[test]
fn generic_ld_st_words_after_the_emitter_are_unverified() {
    // Nothing in the tree gives the fields of SM 90 and later: the encoder
    // writes the words of the emitter's last chip, and step 0 decides.
    test_ld_st(&AFTER_EMITTER_SMS);
}

/// The type number of emitATOM and emitRED (73, 3 bits).
fn atom_type_number(ty: AtomType) -> u64 {
    match ty {
        AtomType::U32 => 0,
        AtomType::I32 => 1,
        AtomType::U64 => 2,
        AtomType::F32 => 3,
        AtomType::I64 => 5,
        _ => panic!("no generic atom of this type in the emitter"),
    }
}

/// The operation number of nv50_ir.h (SUBOP_ATOM_*).
fn atom_op_number(op: AtomOp) -> u64 {
    match op {
        AtomOp::Add => 0,
        AtomOp::Min => 1,
        AtomOp::Max => 2,
        AtomOp::Inc => 3,
        AtomOp::Dec => 4,
        AtomOp::And => 5,
        AtomOp::Or => 6,
        AtomOp::Xor => 7,
        AtomOp::Exch => 8, // emitATOM: "if EXCH, subOp = 8"
        AtomOp::CmpExch(_) => panic!("a separate opcode"),
    }
}

fn atom_instr(dst: Dst, op: AtomOp, ty: AtomType, offset: i32) -> OpAtom {
    OpAtom {
        dst,
        addr: SrcRef::Reg(gpr(8, 2)).into(),
        uniform_address: Src::ZERO,
        cmpr: SrcRef::Reg(gpr(14, 1)).into(),
        data: SrcRef::Reg(gpr(12, 1)).into(),
        atom_op: op,
        atom_type: ty,
        addr_offset: offset,
        addr_stride: OffsetStride::X1,
        mem_space: MemSpace::Generic,
        mem_order: MemOrder::Strong(MemScope::System),
        mem_eviction_priority: MemEvictionPriority::Normal,
    }
}

/// emitATOM, the form without compare-exchange: opcode 0x38a, the operation
/// at 87 (4 bits), the type at 73, the predicate PT at 81, the 64-bit flag at
/// 72, the data at 32, the address register at 24 with a 24-bit offset at 40,
/// the destination at 16.  No eviction priority.
fn emitter_atom(sm: u8, op: AtomOp, ty: AtomType, offset: i32) -> [u32; 4] {
    let mut e = Emit::insn(0x38a);
    e.field(87, 4, atom_op_number(op));
    e.field(73, 3, atom_type_number(ty));
    e.field(81, 3, 7);
    e.order_sys(sm);
    e.field(72, 1, 1);
    e.gpr(32, 12);
    e.gpr(24, 8);
    e.field(40, 24, offset as u32 as u64);
    e.gpr(16, 5);
    masked(e.0)
}

/// emitATOM, compare-exchange: opcode 0x38b, the type at 73 (U32 0, U64 2),
/// the compare value at 32 and the new value at 64.
fn emitter_cas(sm: u8, ty: AtomType, offset: i32) -> [u32; 4] {
    let mut e = Emit::insn(0x38b);
    e.field(73, 3, atom_type_number(ty));
    e.gpr(64, 12);
    e.field(81, 3, 7);
    e.order_sys(sm);
    e.field(72, 1, 1);
    e.gpr(32, 14);
    e.gpr(24, 8);
    e.field(40, 24, offset as u32 as u64);
    e.gpr(16, 5);
    masked(e.0)
}

/// emitRED: opcode 0x98e, the operation at 87 (3 bits), the eviction
/// priority normal at 84, the type at 73.  The emitter writes no destination;
/// NAK writes RZ (255) in bits 16 to 23 and says so here.
fn emitter_red(sm: u8, op: AtomOp, ty: AtomType, offset: i32) -> [u32; 4] {
    let mut e = Emit::insn(0x98e);
    e.field(87, 3, atom_op_number(op));
    e.field(84, 3, 1);
    e.order_sys(sm);
    e.field(73, 3, atom_type_number(ty));
    e.field(72, 1, 1);
    e.gpr(32, 12);
    e.gpr(24, 8);
    e.field(40, 24, offset as u32 as u64);
    e.gpr(16, 255); // NAK: Dst::None is RZ; the emitter leaves 0
    masked(e.0)
}

const ATOM_OPS: [AtomOp; 9] = [
    AtomOp::Add,
    AtomOp::Min,
    AtomOp::Max,
    AtomOp::Inc,
    AtomOp::Dec,
    AtomOp::And,
    AtomOp::Or,
    AtomOp::Xor,
    AtomOp::Exch,
];

const ATOM_TYPES: [AtomType; 4] =
    [AtomType::U32, AtomType::I32, AtomType::U64, AtomType::I64];

/// Clear the type field (bits 73 to 76) of the words.  From SM 90 NAK numbers
/// the atomic types its own way (int and float are told apart by opcode, I64
/// is 3), and nothing in the tree says what the generic atom takes there: the
/// words after the emitter are compared without it, and step 0 decides.
fn without_type(mut w: [u32; 4], skip: bool) -> [u32; 4] {
    if skip {
        w[2] &= !(0xf << 9); // bits 73 to 76 are bits 9 to 12 of word 2
    }
    w
}

/// One atom and one red of the emitter, for an operation, a type and an offset.
fn check_atom_and_red(sm: u8, op: AtomOp, ty: AtomType, offset: i32) {
    let skip = sm >= 90;
    let atom = atom_instr(Dst::Reg(gpr(5, 1)), op, ty, offset);
    assert_eq!(
        without_type(encode_one(atom, sm), skip),
        without_type(emitter_atom(sm, op, ty, offset), skip),
        "atom SM{sm} {op} {ty} {offset:#x}"
    );
    // emitRED has a 3-bit operation: no exchange.
    if op == AtomOp::Exch {
        return;
    }
    let red = atom_instr(Dst::None, op, ty, offset);
    assert_eq!(
        without_type(encode_one(red, sm), skip),
        without_type(emitter_red(sm, op, ty, offset), skip),
        "red SM{sm} {op} {ty} {offset:#x}"
    );
}

/// The compare-exchange of the emitter, for a type.
fn check_cas(sm: u8, ty: AtomType) {
    let skip = sm >= 90;
    let cas = atom_instr(
        Dst::Reg(gpr(5, 1)),
        AtomOp::CmpExch(AtomCmpSrc::Separate),
        ty,
        0x10,
    );
    assert_eq!(
        without_type(encode_one(cas, sm), skip),
        without_type(emitter_cas(sm, ty, 0x10), skip),
        "cas SM{sm} {ty}"
    );
}

fn test_atom(sms: &[u8]) {
    for &sm in sms {
        for ty in ATOM_TYPES {
            for offset in [0, 0x10, -4] {
                for op in ATOM_OPS {
                    check_atom_and_red(sm, op, ty, offset);
                }
            }
        }
        check_cas(sm, AtomType::U32);
        check_cas(sm, AtomType::U64);
    }
}

#[test]
fn generic_atom_and_red_words_of_the_emitter() {
    test_atom(&EMITTER_SMS);
    // the float add of the emitter (type 3); from SM 90 NAK numbers it its own way
    for sm in EMITTER_SMS {
        check_atom_and_red(sm, AtomOp::Add, AtomType::F32, 0x10);
    }
}

#[test]
fn generic_atom_and_red_words_after_the_emitter_are_unverified() {
    test_atom(&AFTER_EMITTER_SMS);
}

/// The opcodes are the generic ones and none is the opcode NAK's global
/// access uses (LDG 0x381/0x981, STG 0x386/0x986, ATOMG 0x3a8/0x9a8/0x3a9).
#[test]
fn generic_opcodes_are_not_the_global_ones() {
    for sm in EMITTER_SMS {
        let ld = encode_one(ld_instr(MemType::B32, 0), sm)[0] & 0xfff;
        let st = encode_one(st_instr(MemType::B32, 0), sm)[0] & 0xfff;
        let atom = encode_one(
            atom_instr(Dst::Reg(gpr(5, 1)), AtomOp::Add, AtomType::U32, 0),
            sm,
        )[0] & 0xfff;
        assert_eq!((ld, st, atom), (0x980, 0x385, 0x38a));
    }
}

#[test]
#[should_panic(expected = "generic memory access needs SM 70")]
fn generic_ld_is_refused_before_sm70() {
    // SM 50 to 62 have no launch in libnvrm to test them on.
    encode_one(ld_instr(MemType::B32, 0), 50);
}
