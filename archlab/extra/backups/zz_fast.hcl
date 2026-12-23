hardware pipe
program_counter f_pc
termination prog_term
stage_alias F => f, D => d, E => e, M => m

stage f { pred_pc: u64 = 0 }
stage d { stat: Stat = Bub, icode: u8 = NOP, ifun: u8 = 0, rA: u8 = RNONE, rB: u8 = RNONE, valC: u64 = 0, valP: u64 = 0 }
stage e { stat: Stat = Bub, icode: u8 = NOP, ifun: u8 = 0, fun: u8 = ADD, a: u64 = 0, b: u64 = 0, valE: u64 = 0, valA: u64 = 0, dstE: u8 = RNONE, dstM: u8 = RNONE }
stage m { stat: Stat = Bub, icode: u8 = NOP, cnd: bool = false, valE: u64 = 0, valM: u64 = 0, valA: u64 = 0, dstE: u8 = RNONE, dstM: u8 = RNONE }

:==============================: Fetch Stage :================================:

u64 f_pc = [
    M.icode == JX && !M.cnd : M.valA;
    M.icode == RET : M.valM;
    1 : F.pred_pc;
];

@set_input(imem, { pc: f_pc });

u8 f_icode = [ imem.error : NOP; 1 : imem.icode; ];
u8 f_ifun = [ imem.error : 0xf; 1 : imem.ifun; ];

bool instr_valid = f_icode in { NOP, HALT, CMOVX, IRMOVQ, RMMOVQ,
    MRMOVQ, OPQ, JX, CALL, RET, PUSHQ, POPQ, IOPQ };

Stat f_stat = [
    imem.error : Adr;
    !instr_valid : Ins;
    f_icode == HALT : Hlt;
    1 : Aok;
];

bool need_regids = f_icode in { CMOVX, OPQ, PUSHQ, POPQ, IRMOVQ, RMMOVQ, MRMOVQ, IOPQ };
bool need_valC = f_icode in { IRMOVQ, RMMOVQ, MRMOVQ, JX, CALL, IOPQ };

@set_input(pc_inc, { need_valC: need_valC, need_regids: need_regids, old_pc: f_pc });
u64 f_valP = pc_inc.new_pc;

[u8; 9] f_align = imem.align;
@set_input(ialign, { align: f_align, need_regids: need_regids });

u64 f_valC = ialign.valC;
u8 f_rA = ialign.rA;
u8 f_rB = ialign.rB;

u64 f_pred_pc = [
    f_icode in { JX, CALL } : f_valC;
    1 : f_valP;
];

@set_stage(f, { pred_pc: f_pred_pc });

@set_stage(d, {
    icode: f_icode, ifun: f_ifun, stat: f_stat,
    valC: f_valC, valP: f_valP, rA: f_rA, rB: f_rB,
});

:=======================: Decode and Execute Stage :=========================:

u8 d_srcA = [
    D.icode in { CMOVX, RMMOVQ, OPQ, PUSHQ } : D.rA;
    D.icode in { POPQ, RET } : RSP;
    1 : RNONE;
];

u8 d_srcB = [
    D.icode in { OPQ, RMMOVQ, MRMOVQ, IOPQ } : D.rB;
    D.icode in { PUSHQ, POPQ, CALL, RET } : RSP;
    1 : RNONE;
];

u8 d_dstE = [
    D.icode in { CMOVX, IRMOVQ, OPQ, IOPQ } : D.rB;
    D.icode in { PUSHQ, POPQ, CALL, RET } : RSP;
    1 : RNONE;
];

u8 d_dstM = [
    D.icode in { MRMOVQ, POPQ } : D.rA;
    1 : RNONE;
];

u64 d_rvalA = reg_file.valA;
u64 d_rvalB = reg_file.valB;
u64 e_valM = dmem.dataout;

u64 d_valA = [
    D.icode in { CALL, JX } : D.valP;
    d_srcA == E.dstM && E.icode in { MRMOVQ, POPQ } : e_valM;
    d_srcA == E.dstE && E.icode != CMOVX : E.valE;
    d_srcA == M.dstM : M.valM;
    d_srcA == M.dstE : M.valE;
    1 : d_rvalA;
];

u64 d_valB = [
    d_srcB == E.dstM && E.icode in { MRMOVQ, POPQ } : e_valM;
    d_srcB == E.dstE && E.icode != CMOVX : E.valE;
    d_srcB == M.dstM : M.valM;
    d_srcB == M.dstE : M.valE;
    1 : d_rvalB;
];

u64 aluA = [
    D.icode in { CMOVX, OPQ } : d_valA;
    D.icode in { IRMOVQ, RMMOVQ, MRMOVQ, IOPQ } : D.valC;
    D.icode in { CALL, PUSHQ } : NEG_8;
    D.icode in { RET, POPQ } : 8;
];

u64 aluB = [
    D.icode in { RMMOVQ, MRMOVQ, OPQ, CALL, PUSHQ, RET, POPQ, IOPQ } : d_valB;
    D.icode in { CMOVX, IRMOVQ } : 0;
];

u8 alufun = [
    D.icode in { OPQ, IOPQ } : D.ifun;
    1 : ADD;
];

@set_input(alu, { a: aluA, b: aluB, fun: alufun });

u64 d_valE = alu.e;
u8 d_icode = D.icode;
u8 d_ifun = D.ifun;
Stat d_stat = D.stat;

@set_stage(e, {
    stat: d_stat, icode: d_icode, ifun: d_ifun, fun: alufun,
    a: aluA, b: aluB, valE: d_valE, valA: d_valA,
    dstE: d_dstE, dstM: d_dstM,
});

:====================: Memory and Condition Code Stage :=====================:

u64 mem_addr = [
    E.icode in { RMMOVQ, PUSHQ, CALL, MRMOVQ } : E.valE;
    E.icode in { POPQ, RET } : E.valA;
];

bool mem_read = E.icode in { MRMOVQ, POPQ, RET };
bool mem_write = E.icode in { RMMOVQ, PUSHQ, CALL };
u64 mem_data = E.valA;

@set_input(dmem, { read: mem_read, write: mem_write, addr: mem_addr, datain: mem_data });

Stat e_stat = [ dmem.error : Adr; 1 : E.stat; ];

bool set_cc = E.icode in { OPQ, IOPQ } && E.stat == Aok && !(M.stat in { Adr, Ins, Hlt });

u64 cc_a = E.a;
u64 cc_b = E.b;
u64 cc_e = E.valE;
u8 cc_fun = E.fun;

@set_input(reg_cc, { a: cc_a, b: cc_b, e: cc_e, opfun: cc_fun, set_cc: set_cc });

ConditionCode cc = reg_cc.cc;

u8 e_condfun = E.ifun;

@set_input(cond, { cc: cc, condfun: e_condfun });

bool e_cnd = cond.cnd;

u8 e_dstE = [
    E.icode == CMOVX && !e_cnd : RNONE;
    1 : E.dstE;
];

u8 e_dstM = E.dstM;
u8 e_icode = E.icode;
u64 e_valE = E.valE;
u64 e_valA = E.valA;

@set_stage(m, {
    stat: e_stat, icode: e_icode, cnd: e_cnd,
    valE: e_valE, valM: e_valM, valA: e_valA,
    dstE: e_dstE, dstM: e_dstM,
});

:=============================: Write Back Stage :=============================:

u8 m_dstE = M.dstE;
u8 m_dstM = M.dstM;
u64 m_valE = M.valE;
u64 m_valM = M.valM;

@set_input(reg_file, {
    srcA: d_srcA, srcB: d_srcB,
    dstE: m_dstE, dstM: m_dstM,
    valE: m_valE, valM: m_valM,
});

Stat prog_stat = [ M.stat == Bub : Aok; 1 : M.stat; ];

bool prog_term = [ prog_stat in { Aok, Bub } : false; 1 : true ];

:========================: Pipeline Register Control :=========================:

bool branch_mispred = E.icode == JX && !e_cnd;
bool ret_harzard = RET in { D.icode, E.icode };
bool cmov_harzard = E.icode == CMOVX && E.dstE in { d_srcA, d_srcB };
bool exc_pending = e_stat in { Adr, Ins, Hlt } || M.stat in { Adr, Ins, Hlt };

bool f_bubble = false;
bool f_stall = ret_harzard || cmov_harzard;
@set_stage(f, { bubble: f_bubble, stall: f_stall });

bool d_stall = cmov_harzard;
bool d_bubble = branch_mispred || ret_harzard && !d_stall;
@set_stage(d, { stall: d_stall, bubble: d_bubble });

bool e_stall = false;
bool e_bubble = branch_mispred || cmov_harzard || exc_pending;
@set_stage(e, { stall: e_stall, bubble: e_bubble });

bool m_stall = M.stat in { Adr, Ins, Hlt };
bool m_bubble = false;
@set_stage(m, { stall: m_stall, bubble: m_bubble });
