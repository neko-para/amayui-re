#!/usr/bin/env python3
"""Indirect-call target resolution census (read-only).
For each of the 4,325 indirect call sites (indirect_calls.tsv snapshot), trace the
target operand with simple constant/copy/global-slot/frame-slot propagation
(forward abstract interpretation over a local CFG; no points-to/object/vtable).
Writes sites.tsv in this directory. No product files are modified.
"""
import sys, os, csv, re, json, collections, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = common.ROOT
SNAP = HERE

# ------------------------------------------------------------------ utilities
def idx_of_ea(insns):
    return {d['ea']: i for i, d in enumerate(insns)}

def is_control(mn):
    if mn in ('call','jmp','ret','retn','retf','loop','loope','loopne','jecxz','jcxz'):
        return True
    if mn.startswith('j') and mn not in ('jmp',):
        return True
    return False

def is_terminator(mn):
    return mn in ('call','jmp','ret','retn','retf','loop','loope','loopne','jecxz','jcxz') or \
           (mn.startswith('j') and mn != 'jmp')

def branch_target(d, lst, pe):
    ops = d['ops']
    # IDA labels
    m = re.search(r'\b(?:loc|sub|def|j|lloc|locret)_([0-9A-Fa-f]{4,8})\b', ops)
    if m:
        return int(m.group(1), 16)
    # ndisasm absolute hex
    m = re.search(r'\b0x([0-9A-Fa-f]{4,8})\b', ops)
    if m:
        return int(m.group(1), 16)
    # IDA hex with h
    m = re.search(r'\b([0-9A-Fa-f]{6,8})h\b', ops)
    if m:
        return int(m.group(1), 16)
    return None

REG32 = common.REG32
ALIAS = {}
for r in REG32:
    ALIAS[r] = r
for r in common.REG16:
    ALIAS[r] = {'ax':'eax','bx':'ebx','cx':'ecx','dx':'edx','si':'esi','di':'edi','bp':'ebp','sp':'esp'}[r]
for r in common.REG8:
    ALIAS[r] = {'al':'eax','cl':'ecx','dl':'edx','bl':'ebx','ah':'eax','ch':'ecx','dh':'edx','bh':'ebx',
                'spl':'esp','bpl':'ebp','sil':'esi','dil':'edi'}[r]

def parse_ops(d, lst, pe):
    return [common.parse_operand_simple(x, lst, pe) for x in common.split_ops(d['ops'])] if d['ops'] else []

def writes_reg(d, lst, pe, reg):
    """Conservative explicit/implicit write check for same-block layout analysis."""
    mn = d['mn']; ops = common.split_ops(d['ops'])
    # implicit
    if mn in ('cdq','cwd') and reg == 'edx':
        return True
    if mn in ('mul','imul','div','idiv') and len(ops) == 1 and reg in ('eax','edx'):
        return True
    if mn in ('loop','loope','loopne') and reg == 'ecx':
        return True
    if not ops:
        return False
    dst = common.strip_size(ops[0])
    # destination register (include partial aliases)
    if '[' not in dst and ':' not in dst:
        low = dst.split()[0].lower() if dst.split() else dst.lower()
        if ALIAS.get(low) == reg:
            # instructions that write their first operand
            if mn in ('mov','movzx','movsx','movsxd','lea','add','sub','and','or','xor','adc','sbb',
                      'shl','sal','shr','sar','rol','ror','rcl','rcr','inc','dec','neg','not','bswap',
                      'pop','imul','xchg','cmpxchg','xadd') or mn.startswith('set') or mn.startswith('cmov'):
                return True
    if mn == 'xchg':
        for op in ops:
            low = common.strip_size(op).lower()
            if ALIAS.get(low) == reg:
                return True
    return False

# ------------------------------------------------------------------ abstract values
# value forms (tuples):
#   ('entry', reg)                       inherited from function entry
#   ('const', v)                         immediate/address constant
#   ('addr', v)                          lea/constant-folded address
#   ('abs', slot)                        load from absolute memory slot (PE initial)
#   ('frame', off)                       load from [ebp+off] whose stored value is unknown
#   ('table', base, idx_val, scale, disp, seg)
#   ('mem', base_val, idx_val, scale, disp, seg)   load from [base+index*scale+disp]
#   ('multi', frozenset(vals))
#   ('unknown', why)
#   ('arith', why)
UNKNOWN = ('unknown', '?')
def unknown(why='?'):
    return ('unknown', why)

def v_unknown():
    return UNKNOWN

def is_entry(v):
    return isinstance(v, tuple) and v and v[0] == 'entry'

def const_of(v):
    if isinstance(v, tuple) and v:
        if v[0] in ('const','addr'):
            return v[1]
    return None

def join_val(a, b):
    if a == b:
        return a
    if a is None:
        return b
    if b is None:
        return a
    # flatten multi
    def elems(x):
        if isinstance(x, tuple) and x and x[0] == 'multi':
            return set(x[1])
        return {x}
    sa, sb = elems(a), elems(b)
    if any(isinstance(x, tuple) and x and x[0] == 'unknown' for x in sa | sb):
        return UNKNOWN
    s = sa | sb
    if len(s) == 1:
        return next(iter(s))
    if len(s) > 24:
        return UNKNOWN
    return ('multi', frozenset(s))

def join_state(a, b):
    if a is None:
        return b
    if b is None:
        return a
    regs = {r: join_val(a['regs'].get(r), b['regs'].get(r)) for r in REG32}
    # frame: absent on one side => initial unknown frame value
    frame = {}
    for off in set(a['frame']) | set(b['frame']):
        va = a['frame'].get(off, ('frame', off))
        vb = b['frame'].get(off, ('frame', off))
        frame[off] = join_val(va, vb)
    glob = {}
    for slot in set(a['glob']) | set(b['glob']):
        va = a['glob'].get(slot, ('abs', slot))
        vb = b['glob'].get(slot, ('abs', slot))
        glob[slot] = join_val(va, vb)
    return {'regs': regs, 'frame': frame, 'glob': glob}

def entry_state():
    return {'regs': {r: ('entry', r) for r in REG32}, 'frame': {}, 'glob': {}}

# ------------------------------------------------------------------ instruction semantics
def eval_mem(o, st, lst, pe, seg_ok=True):
    # bare absolute symbol or [abs]
    if o.seg in ('fs', 'gs'):
        return unknown('segment')
    if o.base is None and o.index is None:
        slot = o.abs if o.abs is not None else o.disp
        if slot is None:
            return unknown('mem-noslot')
        if slot in st['glob']:
            return st['glob'][slot]
        return ('abs', slot)
    if o.base == 'ebp' and o.index is None:
        off = o.disp
        if off in st['frame']:
            return st['frame'][off]
        return ('frame', off)
    if o.base == 'esp' and o.index is None:
        return unknown('stack')
    base_val = st['regs'].get(o.base, unknown('nobase')) if o.base else ('const', 0)
    idx_val = st['regs'].get(o.index, unknown('noidx')) if o.index else None
    bc = const_of(base_val)
    ic = const_of(idx_val) if o.index else 0
    if bc is not None and (o.index is None or ic is not None):
        slot = bc + (ic or 0) * (o.scale or 1) + o.disp
        if not o.index:
            if slot in st['glob']:
                return st['glob'][slot]
            return ('abs', slot)
        # indexed but index is known constant: fold
        if slot in st['glob']:
            return st['glob'][slot]
        return ('abs', slot)
    if bc is not None and o.index is not None and ic is None:
        return ('table', bc, idx_val, o.scale or 1, o.disp, o.seg)
    return ('mem', base_val, idx_val, o.scale or 1, o.disp, o.seg)

def eval_operand(o, st, lst, pe):
    if o.kind == 'reg':
        full = ALIAS.get(o.reg)
        if full is None:
            return unknown('reg')
        v = st['regs'].get(full, unknown('reg'))
        # reading 8/16-bit part of a register cannot be tracked as the full 32-bit value
        if o.reg not in REG32:
            return unknown('subreg-read')
        return v
    if o.kind == 'imm':
        if o.imm is not None:
            return ('const', o.imm)
        return unknown('imm')
    if o.kind == 'mem':
        return eval_mem(o, st, lst, pe)
    return unknown('operand')

def assign_operand(o, val, st, lst, pe, width=4):
    if o.kind == 'reg':
        full = ALIAS.get(o.reg)
        if full is None:
            return
        if o.reg in REG32 and width == 4:
            st['regs'][full] = val
        else:
            st['regs'][full] = unknown('partial-write')
        return
    if o.kind != 'mem':
        return
    if o.seg in ('fs', 'gs'):
        return
    # frame slot
    if o.base == 'ebp' and o.index is None:
        if width == 4:
            st['frame'][o.disp] = val
        else:
            st['frame'][o.disp] = unknown('partial-store')
        return
    # absolute slot
    slot = None
    if o.base is None and o.index is None:
        slot = o.abs if o.abs is not None else o.disp
    else:
        bc = const_of(st['regs'].get(o.base, unknown('nobase'))) if o.base else 0
        if bc is not None and o.index is None:
            slot = bc + o.disp
    if slot is not None:
        if width == 4:
            st['glob'][slot] = val
        else:
            st['glob'][slot] = unknown('partial-store')
        return
    # object/table stores ignored

def width_of(o, d=None):
    # detect explicit size in the raw operand text
    m = re.match(r'^\s*(byte|word|dword|qword|tbyte|tword|xmmword|oword|mmword)\b', o.raw, re.I)
    if m:
        return {'byte':1,'word':2,'dword':4,'qword':8,'tbyte':10,'tword':10,
                'xmmword':16,'oword':16,'mmword':8}[m.group(1).lower()]
    return 4

def process_insn(d, st, lst, pe):
    mn = d['mn']
    ops_text = common.split_ops(d['ops']) if d['ops'] else []
    ops = [common.parse_operand_simple(x, lst, pe) for x in ops_text]
    if mn in ('mov', 'movzx', 'movsx', 'movsxd'):
        if len(ops) >= 2:
            val = eval_operand(ops[1], st, lst, pe)
            assign_operand(ops[0], val, st, lst, pe, width=width_of(ops[0]))
        return
    if mn == 'lea':
        if len(ops) >= 2:
            dst, mem = ops[0], ops[1]
            if mem.kind == 'mem':
                if mem.base is None and mem.index is None:
                    val = ('addr', mem.abs if mem.abs is not None else mem.disp)
                else:
                    b = st['regs'].get(mem.base, unknown('nobase')) if mem.base else ('const', 0)
                    bc = const_of(b)
                    if bc is not None and mem.index is None:
                        val = ('addr', bc + mem.disp)
                    else:
                        val = ('arith', 'lea')
            else:
                val = ('arith', 'lea')
            assign_operand(dst, val, st, lst, pe, width=4)
        return
    if mn in ('add','sub','and','or','xor','adc','sbb','shl','sal','shr','sar','rol','ror','rcl','rcr','inc','dec','neg','not'):
        if len(ops) >= 2:
            dst, src = ops[0], ops[1]
            if mn in ('xor','sub') and dst.kind == 'reg' and src.kind == 'reg' and dst.reg == src.reg:
                assign_operand(dst, ('const', 0), st, lst, pe, width=4)
                return
            cur = eval_operand(dst, st, lst, pe) if dst.kind == 'reg' else None
            sval = eval_operand(src, st, lst, pe)
            cc = const_of(cur) if cur is not None else None
            sc = const_of(sval)
            if cc is not None and sc is not None and mn in ('add','sub'):
                nv = cc + sc if mn == 'add' else cc - sc
                assign_operand(dst, ('arith', mn, nv), st, lst, pe, width=4)
            else:
                assign_operand(dst, ('arith', mn), st, lst, pe, width=4)
        elif len(ops) == 1:
            assign_operand(ops[0], ('arith', mn), st, lst, pe, width=4)
        return
    if mn == 'pop':
        if ops:
            assign_operand(ops[0], unknown('pop'), st, lst, pe, width=4)
        return
    if mn in ('push','pushad','popad','nop','endbr32'):
        return
    if mn == 'xchg':
        if len(ops) == 2 and ops[0].kind == 'reg' and ops[1].kind == 'reg':
            a = ALIAS.get(ops[0].reg); b = ALIAS.get(ops[1].reg)
            if a and b:
                va, vb = st['regs'].get(a, unknown('xchg')), st['regs'].get(b, unknown('xchg'))
                st['regs'][a] = vb; st['regs'][b] = va
        return
    if mn.startswith('cmov'):
        if len(ops) >= 2:
            dst, src = ops[0], ops[1]
            if dst.kind == 'reg':
                cur = eval_operand(dst, st, lst, pe)
                sv = eval_operand(src, st, lst, pe)
                assign_operand(dst, join_val(cur, sv), st, lst, pe, width=4)
        return
    if mn.startswith('set'):
        if ops:
            assign_operand(ops[0], unknown('setcc'), st, lst, pe, width=1)
        return
    if mn in ('cdq','cwd'):
        st['regs']['edx'] = unknown('cdq')
        return
    if mn in ('mul','imul','div','idiv'):
        if len(ops) == 1:
            st['regs']['eax'] = unknown('mul')
            st['regs']['edx'] = unknown('mul')
        elif len(ops) >= 2:
            assign_operand(ops[0], ('arith', mn), st, lst, pe, width=4)
        return
    if mn in ('call',):
        # target evaluation happens before process_insn by the driver; here clobber
        for r in ('eax','ecx','edx'):
            st['regs'][r] = unknown('call-clobber')
        return
    if mn in ('ret','retn','retf','leave'):
        return
    if mn in ('loop','loope','loopne'):
        st['regs']['ecx'] = unknown('loop')
        return
    if mn in ('rep','repe','repz','repne','repnz'):
        return
    # generic conservative: if first operand is register and mnemonic likely writes it
    if ops and ops[0].kind == 'reg':
        if mn not in ('cmp','test','bt','push','call','jmp') and not mn.startswith('j'):
            full = ALIAS.get(ops[0].reg)
            if full:
                st['regs'][full] = unknown('unmodeled:'+mn)
    return

# ------------------------------------------------------------------ CFG + dataflow
def build_cfg(insns, range_starts):
    eas = [d['ea'] for d in insns]
    eamap = {ea: i for i, ea in enumerate(eas)}
    leaders = {eas[0]}
    for rs in range_starts or ():
        if rs in eamap:
            leaders.add(rs)
    for i, d in enumerate(insns):
        mn = d['mn']
        if is_terminator(mn) or mn == 'call':
            if is_terminator(mn):
                t = branch_target(d, None, None)
                if t is not None and t in eamap:
                    leaders.add(t)
                if i + 1 < len(eas):
                    leaders.add(eas[i+1])
    blocks = []
    cur = []
    for i, ea in enumerate(eas):
        if ea in leaders and cur:
            blocks.append(cur); cur = []
        cur.append(i)
    if cur: blocks.append(cur)
    block_of = {}
    for bi, blk in enumerate(blocks):
        for i in blk:
            block_of[i] = bi
    succs = [[] for _ in blocks]
    for bi, blk in enumerate(blocks):
        last_i = blk[-1]
        d = insns[last_i]
        mn = d['mn']
        next_i = blk[-1] + 1
        has_next = next_i < len(eas)
        if mn == 'jmp':
            if '[' not in d['ops'] and not common.strip_size(d['ops']).lower() in REG32:
                t = branch_target(d, None, None)
                if t in eamap:
                    succs[bi].append(block_of[eamap[t]])
            # indirect jmp: no local successors
        elif mn in ('ret','retn','retf'):
            pass
        elif mn in ('jcc',) or (mn.startswith('j') and mn != 'jmp'):
            t = branch_target(d, None, None)
            if t in eamap:
                succs[bi].append(block_of[eamap[t]])
            if has_next:
                succs[bi].append(block_of[next_i])
        elif mn in ('loop','loope','loopne'):
            t = branch_target(d, None, None)
            if t in eamap:
                succs[bi].append(block_of[eamap[t]])
            if has_next:
                succs[bi].append(block_of[next_i])
        else:
            if has_next:
                succs[bi].append(block_of[next_i])
        # dedupe
        succs[bi] = list(dict.fromkeys(succs[bi]))
    return blocks, succs, block_of, leaders, eamap

def same_block_scan(insns, site_i, leaders, target_reg, arg_regs):
    """Scan backwards within the same block. Returns per-reg last writer index/None."""
    res = {r: None for r in set(arg_regs + [target_reg]) if r}
    j = site_i - 1
    steps = 0
    while j >= 0:
        d = insns[j]
        mn = d['mn']
        if is_control(mn):
            break
        for r in list(res):
            if res[r] is None and writes_reg(d, None, None, r):
                res[r] = j
        if d['ea'] in leaders:
            break
        steps += 1
        if steps > 400:
            break
        j -= 1
    return res

def classify_direct_writer(d, lst, pe):
    if d is None:
        return 'inherited-block', None
    mn = d['mn']
    ops = [common.parse_operand_simple(x, lst, pe) for x in common.split_ops(d['ops'])] if d['ops'] else []
    if mn in ('mov','movzx','movsx','movsxd') and len(ops) >= 2:
        src = ops[1]
        if src.kind == 'reg':
            return 'mov_reg', src.reg
        if src.kind == 'imm':
            return 'mov_imm', src.imm
        if src.kind == 'mem':
            if src.base is None and src.index is None:
                return 'mov_mem_abs', src.abs if src.abs is not None else src.disp
            if src.index is not None:
                return 'mov_mem_indexed', None
            return 'mov_mem_base', src.base
    if mn == 'lea':
        return 'lea', None
    if mn in ('add','sub','and','or','xor','adc','sbb','shl','shr','sar','rol','ror','inc','dec','neg','not'):
        return 'arith', mn
    if mn == 'pop':
        return 'pop', None
    if mn == 'xchg':
        return 'xchg', None
    if mn.startswith('cmov'):
        return 'cmov', mn
    return mn, None

# ------------------------------------------------------------------ target resolution
def resolve_val(val, pe, groups, lst, depth=0):
    """Return dict(class, ea/import/slot, detail, candidates)."""
    if depth > 4:
        return dict(cls='F', reason='depth')
    if not isinstance(val, tuple):
        return dict(cls='F', reason='nonval')
    k = val[0]
    if k in ('const', 'addr'):
        v = val[1]
        if v in groups:
            return dict(cls='A', ea=v, reason=k)
        if is_code_ea(pe, v):
            return dict(cls='C', ea=v, reason='const-code-outside-groups')
        return dict(cls='F', reason='const-not-code')
    if k == 'abs':
        slot = val[1]
        if slot in pe.iat:
            dll, sym = pe.iat[slot]
            return dict(cls='B', slot=slot, dll=dll, sym=sym, reason='iat')
        v = pe.read32(slot)
        if v is None:
            return dict(cls='F', slot=slot, reason='slot-unmapped')
        if v == 0:
            return dict(cls='F', slot=slot, reason='slot-zero')
        if v in groups:
            return dict(cls='A', ea=v, slot=slot, reason='global-slot-pe')
        if is_code_ea(pe, v):
            return dict(cls='C', ea=v, slot=slot, reason='global-slot-pe-code-outside')
        return dict(cls='F', slot=slot, reason='global-slot-value-not-code')
    if k == 'mem':
        base_val, idx_val, scale, disp, seg = val[1], val[2], val[3], val[4], val[5]
        base_class = classify_base(base_val, pe, groups, lst)
        if seg in ('fs','gs'):
            return dict(cls='F', reason='segment', base_class=base_class)
        bc = const_of(base_val)
        ic = const_of(idx_val) if idx_val is not None else 0
        if bc is not None and (idx_val is None or ic is not None):
            slot = bc + (ic or 0) * scale + disp
            return resolve_val(('abs', slot), pe, groups, lst, depth+1)
        return dict(cls='E', reason='object/vtable', base_class=base_class, base_val=base_val,
                    idx_val=idx_val, disp=disp)
    if k == 'table':
        base, idx_val, scale, disp, seg = val[1], val[2], val[3], val[4], val[5]
        if seg in ('fs','gs'):
            return dict(cls='F', reason='segment-table')
        return dict(cls='D', reason='indexed-table-const-base', base=base, idx_val=idx_val,
                    scale=scale, disp=disp)
    if k == 'frame':
        return dict(cls='F', reason='frame-slot-unknown', off=val[1])
    if k == 'entry':
        return dict(cls='F', reason='inherited-entry', reg=val[1])
    if k == 'arith':
        return dict(cls='F', reason='arithmetic', detail=str(val[1:]))
    if k == 'multi':
        vals = list(val[1])
        rs = [resolve_val(v, pe, groups, lst, depth+1) for v in vals]
        known = [r for r in rs if r['cls'] in ('A','B','C')]
        uniq = {}
        for r in known:
            key = (r['cls'], r.get('ea'), r.get('slot'), r.get('dll'), r.get('sym'))
            uniq[key] = r
        if len(uniq) == 1 and len(known) == len(rs):
            return dict(known[0])
        if len(uniq) > 1:
            return dict(cls='D', reason='multi-join', candidates=list(uniq.values()),
                        candidate_classes=sorted({r['cls'] for r in known}))
        # mixed unknown / structural
        if any(r['cls'] == 'E' for r in rs):
            return dict(cls='E', reason='multi-includes-object', candidates=rs)
        return dict(cls='F', reason='multi-unknown', candidates=rs)
    if k == 'unknown':
        return dict(cls='F', reason='unknown:'+str(val[1]))
    return dict(cls='F', reason='unhandled:'+str(k))

def classify_base(val, pe, groups, lst):
    if not isinstance(val, tuple):
        return 'unknown'
    k = val[0]
    if k in ('const','addr'):
        return 'const'
    if k == 'entry':
        return 'entry-param'
    if k == 'abs':
        return 'global-pointer-load'
    if k == 'mem':
        return 'nested-load'
    if k == 'frame':
        return 'frame-load'
    if k == 'table':
        return 'table'
    if k == 'multi':
        return 'multi'
    return k

def is_code_ea(pe, ea):
    for s in pe.secs:
        if s['va'] <= ea < s['va'] + max(s['vs'], s['rs']):
            return s['name'] in ('.text','poly')
    return False


# ------------------------------------------------------------------ extra analysis helpers
def root_kind_of(val, depth=0):
    if not isinstance(val, tuple) or not val:
        return 'unknown'
    k = val[0]
    if k == 'mem':
        return root_kind_of(val[1], depth+1) if depth < 8 else 'deep'
    if k == 'table':
        return 'indexed-table'
    if k == 'abs':
        return 'global-slot'
    if k in ('const','addr'):
        return 'const'
    if k == 'entry':
        return 'entry-param'
    if k == 'frame':
        return 'frame'
    if k == 'arith':
        return 'arith'
    if k == 'unknown':
        return 'unknown'
    if k == 'multi':
        vals = [root_kind_of(v, depth+1) for v in val[1]]
        return '/'.join(sorted(set(vals)))
    return k

def root_abs_slot(val, depth=0):
    if depth > 8 or not isinstance(val, tuple) or not val:
        return None
    k = val[0]
    if k == 'abs':
        return val[1]
    if k == 'mem':
        return root_abs_slot(val[1], depth+1)
    return None

def deep_value(val, pe, depth=0):
    """Evaluate a value using PE initial values for (nested) absolute loads.
    This is an EXTENSION beyond the conservative scope: it follows one/more
    object/vtable pointer loads that are rooted in PE-initialized global slots.
    """
    if depth > 6 or not isinstance(val, tuple) or not val:
        return None
    k = val[0]
    if k in ('const','addr'):
        return val[1]
    if k == 'abs':
        slot = val[1]
        if slot in pe.iat:
            # initial IAT value is the import thunk; not a static call target
            return None
        return pe.read32(slot)
    if k == 'mem':
        base_val, idx_val, scale, disp, seg = val[1], val[2], val[3], val[4], val[5]
        if seg in ('fs','gs'):
            return None
        b = deep_value(base_val, pe, depth+1)
        if b is None:
            return None
        if idx_val is not None:
            iv = deep_value(idx_val, pe, depth+1)
            if iv is None:
                return None
        else:
            iv = 0
        return pe.read32(b + iv*scale + disp)
    return None

def deep_class_of(val, pe, groups):
    v = deep_value(val, pe)
    if v is None:
        return 'F'
    if v in groups:
        return 'A'
    if is_code_ea(pe, v):
        return 'C'
    return 'F'

def parse_import_proto(p):
    """Parse an IDA import prototype comment. Returns (conv, nargs, varargs, args_text)."""
    if not p:
        return None
    m = re.search(r'\(\s*(__\w+)?\s*\*', p)
    conv = m.group(1) if m and m.group(1) else ''
    idx = p.rfind(')(')
    if idx >= 0:
        args = p[idx+2:-1]
    else:
        m = re.search(r'\)\s*\((.*)\)\s*$', p)
        args = m.group(1) if m else ''
    parts = []; cur = ''; depth = 0
    for ch in args:
        if ch in '([<':
            depth += 1
        elif ch in ')]>':
            depth -= 1
        if ch == ',' and depth == 0:
            parts.append(cur.strip()); cur = ''
        else:
            cur += ch
    if cur.strip():
        parts.append(cur.strip())
    n = len([x for x in parts if x and x != 'void'])
    return dict(conv=conv, nargs=n, varargs=('...' in args), args=args, nparts=len(parts))

# ------------------------------------------------------------------ main
def main():
    t0 = time.time()
    lst = common.parse_lst()
    pe = lst['pe']
    groups, ranges, insn_eas = common.load_groups_and_ranges()
    nd = common.decode_ranges(pe, ranges, os.path.join(HERE, 'collapsed_ndisasm.pkl'))
    fi = common.build_function_insns(lst, groups, ranges, insn_eas, nd)
    proto_cache = {va: parse_import_proto(p) for va, p in pe.import_protos.items()}
    print('parsed: lst insns', len(lst['insns']), 'groups', len(groups), 'funcs', len(fi), 'iat', len(pe.iat), flush=True)

    # manifest
    manifest = {}
    with open(os.path.join(SNAP, 'manifest.tsv'), encoding='utf-8') as f:
        for r in csv.DictReader(f, delimiter='\t'):
            manifest[int(r['ea'], 16)] = r
    # indirect sites
    rows = list(csv.DictReader(open(os.path.join(SNAP, 'indirect_calls.tsv'), encoding='utf-8', newline=''), delimiter='\t'))

    # group of each site's instruction map; prepare CFG/cache per function
    func_cache = {}
    site_results = {}
    site_states = {}
    errors = collections.Counter()
    for ri, r in enumerate(rows):
        fea = int(r['func_ea'], 16)
        cea = int(r['call_ea'], 16)
        feckey = fea
        if feckey not in func_cache:
            insns = fi.get(fea, [])
            rs = []
            for b, e in ranges.get(fea, []):
                rs.append(b)
            rs.append(fea)
            blocks, succs, block_of, leaders, eamap = build_cfg(insns, rs)
            func_cache[feckey] = (insns, blocks, succs, block_of, leaders, eamap)
        insns, blocks, succs, block_of, leaders, eamap = func_cache[feckey]
        # per-function dataflow (cache site states)
        if fea not in site_states:
            # process all blocks; record states for all call instructions (indirect only needed)
            n = len(insns)
            in_states = [None] * len(blocks)
            out_states = [None] * len(blocks)
            site_states[fea] = {}
            # entry block
            b0 = block_of.get(eamap.get(fea, 0), 0) if insns else 0
            in_states[b0] = entry_state()
            work = collections.deque([b0])
            in_work = {b0}
            iters = 0
            while work and iters < 200000:
                bi = work.popleft(); in_work.discard(bi)
                iters += 1
                st = in_states[bi]
                if st is None:
                    continue
                cur = {'regs': dict(st['regs']), 'frame': dict(st['frame']), 'glob': dict(st['glob'])}
                for ii in blocks[bi]:
                    d = insns[ii]
                    if d['mn'] == 'call':
                        # capture target operand state before clobber for all calls
                        ops = parse_ops(d, lst, pe)
                        tgt = None
                        if len(ops) >= 1:
                            o = ops[0]
                            if o.kind == 'reg':
                                full = ALIAS.get(o.reg)
                                tgt = cur['regs'].get(full) if full else unknown('reg')
                            elif o.kind == 'mem':
                                tgt = eval_mem(o, cur, lst, pe)
                            else:
                                tgt = unknown('call-op')
                        site_states[fea][d['ea']] = (dict(cur['regs']), dict(cur['frame']), dict(cur['glob']), tgt)
                    process_insn(d, cur, lst, pe)
                new = {'regs': cur['regs'], 'frame': cur['frame'], 'glob': cur['glob']}
                if out_states[bi] is not None and out_states[bi] != new:
                    pass
                out_states[bi] = new
                for sb in succs[bi]:
                    ns = join_state(in_states[sb], new) if in_states[sb] is not None else new
                    if in_states[sb] != ns:
                        in_states[sb] = ns
                        if sb not in in_work:
                            work.append(sb); in_work.add(sb)
            site_states[fea]['__iters__'] = iters

        # now build result for this site
        ins = insns[eamap[cea]] if cea in eamap else None
        idx = eamap.get(cea)
        stinfo = site_states[fea].get(cea)
        if idx is None or stinfo is None:
            # unreachable/no instruction; fall back to unknown
            stinfo = (None, None, None, unknown('unreachable'))
            errors['no_state'] += 1
        regs, frame, glob, tgt = stinfo
        # target register / arg regs for same-block scan
        form = r['form']
        target_reg = None
        if form == 'call(r32)':
            ops = common.split_ops(ins['ops']) if ins else []
            if ops:
                o = common.parse_operand_simple(ops[0], lst, pe)
                if o.kind == 'reg':
                    target_reg = ALIAS.get(o.reg)
        # same-block scan for ecx/edx (and target reg for direct writer)
        scan = same_block_scan(insns, idx, leaders, target_reg, ['ecx','edx'])
        # direct writer classification
        dw_i = scan.get(target_reg) if target_reg else None
        dw = insns[dw_i] if dw_i is not None else None
        dw_kind, dw_detail = classify_direct_writer(dw, lst, pe)

        # if no dataflow state, try to at least use direct writer value? leave unknown
        if form == 'call(r32)':
            val = tgt
        elif form == 'call(m_abs32)':
            m = re.search(r'target_abs=(0x[0-9A-Fa-f]+)', r['note'])
            slot = int(m.group(1), 16) if m else None
            if slot is not None:
                if glob is not None and slot in glob:
                    val = glob[slot]
                else:
                    val = ('abs', slot)
            else:
                val = tgt
        elif form == 'call(m_mem32)':
            val = tgt
        elif form == 'call(m_ebp32)':
            val = tgt
        else:
            val = tgt

        res = resolve_val(val, pe, groups, lst)
        cls = res['cls']
        base_root = ''
        deep_cls = ''
        deep_val = None
        root_slot = None
        if cls == 'E' and isinstance(val, tuple) and val and val[0] == 'mem':
            base_root = root_kind_of(val[1])
            root_slot = root_abs_slot(val[1])
            deep_val = deep_value(val, pe)
            deep_cls = deep_class_of(val, pe, groups)
        elif cls == 'E':
            base_root = root_kind_of(val)
            root_slot = root_abs_slot(val)
        # target operand detail (self site instruction / last writer)
        tgt_base_reg = ''; tgt_index_reg = ''; tgt_disp = ''; tgt_base_abs = ''
        tgt_parse = None
        if form == 'call(r32)':
            if dw is not None:
                dwops = common.split_ops(dw['ops']) if dw['ops'] else []
                if dw['mn'] in ('mov','movzx','movsx','movsxd') and len(dwops) >= 2:
                    tgt_parse = common.parse_operand_simple(dwops[1], lst, pe)
        else:
            if ins is not None and ins['ops']:
                sop = common.split_ops(ins['ops'])[0]
                tgt_parse = common.parse_operand_simple(sop, lst, pe)
        if tgt_parse is not None and tgt_parse.kind == 'mem':
            tgt_base_reg = tgt_parse.base or '(abs)'
            tgt_index_reg = tgt_parse.index or ''
            tgt_disp = tgt_parse.disp
            tgt_base_abs = tgt_parse.abs if tgt_parse.abs is not None else ''
        # target ABI / consistency (only A; others no target ABI)
        target_ea = res.get('ea')
        trow = manifest.get(target_ea) if target_ea else None
        target_abi = None
        if cls == 'A' and trow:
            so = trow.get('stack_offsets', '') or ''
            stack_n = 0 if so.strip() in ('', '-') else len([x for x in so.split(',') if x.strip()])
            target_abi = dict(ecx=trow.get('ecx') == 'yes', edx=trow.get('edx') == 'yes',
                              stack_n=stack_n, stack_offsets=so, abi_source=trow.get('abi_source'),
                              symbol=trow.get('symbol'), status=trow.get('status'))
        # slot metadata
        slot = None
        if form == 'call(m_abs32)':
            m = re.search(r'target_abs=(0x[0-9A-Fa-f]+)', r['note'])
            slot = int(m.group(1), 16) if m else None
        elif isinstance(val, tuple) and val and val[0] in ('abs','mem'):
            if val[0] == 'abs':
                slot = val[1]
        slot_section = None; slot_writable = None; slot_pe_value = None
        if slot is not None:
            slot_section, slot_writable = pe.section_of(slot)
            slot_pe_value = pe.read32(slot)
        # site layout (same-block writes; target reg excluded for call r32)
        ecx_w = scan.get('ecx') is not None and target_reg != 'ecx'
        edx_w = scan.get('edx') is not None and target_reg != 'edx'
        pending_n = int(r['stack_args']) if r['stack_args'].isdigit() else None
        pending_reliable = True
        note = r.get('note','')
        for kw in ('pending incomplete at join', 'save-like pending', 'push width'):
            if kw in note:
                pending_reliable = False

        # import prototype / B ABI
        proto = None
        b_stack = ''
        b_reg = ''
        if cls == 'B' and slot is not None:
            proto = proto_cache.get(slot)
            if proto:
                if proto['varargs']:
                    b_stack = 'unknown-varargs'
                else:
                    b_stack = 'ok' if (pending_n is not None and pending_n == proto['nargs']) else 'mismatch'
                b_reg = 'extra' if (ecx_w or edx_w) else 'ok'

        # consistency
        consistency = None; cons_detail = []
        cstack = creg_ecx = creg_edx = None
        if cls == 'A' and target_abi is not None:
            # stack
            if not pending_reliable or pending_n is None:
                cstack = 'unknown'
            elif pending_n == target_abi['stack_n']:
                cstack = 'ok'
            else:
                cstack = 'mismatch'
            cons_detail.append(f'stack pending={pending_n} target={target_abi["stack_n"]}')
            # regs
            for reg, site_w in (('ecx', ecx_w), ('edx', edx_w)):
                req = target_abi[reg]
                state_val = regs.get(reg) if regs else None
                inherited = (not site_w) and state_val is not None and state_val[0] == 'entry'
                # is inherited value available from caller's ABI?
                frow = manifest.get(int(r['func_ea'],16))
                caller_has = frow is not None and frow.get(reg) == 'yes' if frow else False
                if req and site_w:
                    stt = 'ok'
                elif req and not site_w:
                    if inherited and caller_has:
                        stt = 'inherited_ok'
                    elif inherited and not caller_has:
                        stt = 'missing'
                    elif (not inherited) and state_val is not None and state_val[0] != 'entry':
                        stt = 'earlier-block'
                    else:
                        stt = 'missing'
                elif (not req) and site_w:
                    stt = 'extra'
                else:
                    stt = 'ok'
                if reg == 'ecx': creg_ecx = stt
                else: creg_edx = stt
                cons_detail.append(f'{reg} target={int(req)} site_explicit={int(site_w)} state={stt}')
            # overall
            if cstack == 'mismatch' or creg_ecx in ('missing',) or creg_edx in ('missing',):
                consistency = '不一致'
            elif creg_ecx in ('extra',) or creg_edx in ('extra',):
                consistency = '不一致'  # strict signature mismatch; extra noted in detail
            elif cstack == 'unknown' or creg_ecx in ('earlier-block',) or creg_edx in ('earlier-block',):
                consistency = '无法判断'
            else:
                consistency = '一致'

        # existing R-A+ signature vs target ABI (A, or B with import prototype)
        ra_verdict = ''
        tgt_ecx = tgt_edx = tgt_stack = None
        if cls == 'A' and target_abi is not None:
            tgt_ecx = int(target_abi['ecx']); tgt_edx = int(target_abi['edx']); tgt_stack = target_abi['stack_n']
        elif cls == 'B' and proto is not None:
            tgt_ecx = 0; tgt_edx = 0
            tgt_stack = None if proto['varargs'] else proto['nargs']
        if tgt_ecx is not None:
            ex_ecx = int(r.get('ecx') or 0); ex_edx = int(r.get('edx') or 0)
            ex_stack = int(r.get('stack_args') or 0)
            parts = []
            if tgt_stack is None:
                parts.append(None)
            else:
                parts.append(ex_stack == tgt_stack)
            parts.append(ex_ecx == tgt_ecx)
            parts.append(ex_edx == tgt_edx)
            if all(x is True for x in parts):
                ra_verdict = 'confirmed'
            elif any(x is False for x in parts):
                ra_verdict = 'overturned'
            else:
                ra_verdict = 'unknown'
        else:
            ra_verdict = 'no-target-abi' if cls in ('B','C','D','E','F') else 'unknown'
        # resolve table candidates for D (sampled)
        table_info = ''
        cand_abi = ''
        if cls == 'D':
            cands = res.get('candidates')
            if not cands and res.get('reason') == 'indexed-table-const-base':
                cands = sample_table(res, pe, groups, lst)
            if cands:
                # derive ABI consistency among A candidates
                abis = set()
                for c in cands:
                    if c.get('cls') == 'A':
                        tr = manifest.get(c.get('ea'))
                        if tr:
                            so = tr.get('stack_offsets','') or ''
                            n = 0 if so.strip() in ('','-') else len([x for x in so.split(',') if x.strip()])
                            abis.add((tr.get('ecx')=='yes', tr.get('edx')=='yes', n))
                if len(abis) == 1:
                    cand_abi = 'same'
                elif len(abis) > 1:
                    cand_abi = 'diff'
                else:
                    cand_abi = 'unknown'
                table_info = 'n=%d cls=%s' % (len(cands), sorted({c.get('cls') for c in cands}))
        # direct source / chain text
        chain = describe_chain(val, res, pe, groups)
        row = dict(r)
        row.update({
            'insn_ea': hex(cea),
            'func_kind': groups.get(fea, {}).get('kind', '?'),
            'in_lst': (ins is not None and ins.get('src') == 'lst'),
            'target_class': cls,
            'base_root': base_root,
            'root_slot': hex(root_slot) if root_slot is not None else '',
            'deep_val': hex(deep_val) if deep_val is not None else '',
            'target_reg': target_reg or '',
            'tgt_base_reg': tgt_base_reg,
            'tgt_index_reg': tgt_index_reg,
            'tgt_disp': tgt_disp,
            'tgt_base_abs': hex(tgt_base_abs) if tgt_base_abs != '' else '',
            'deep_class': deep_cls,
            'deep_ea': hex(deep_val) if (cls=='E' and deep_cls in ('A','C') and deep_val is not None) else '',
            'proto_conv': (proto or {}).get('conv','') if proto else '',
            'proto_nargs': (proto or {}).get('nargs','') if proto else '',
            'proto_varargs': (int(proto['varargs']) if proto else ''),
            'b_stack': b_stack,
            'b_reg': b_reg,
            'ra_verdict': ra_verdict,
            'target_ea': hex(target_ea) if target_ea else '',
            'target_symbol': (target_abi or {}).get('symbol', '') if target_abi else '',
            'target_import_dll': res.get('dll',''),
            'target_import_symbol': res.get('sym',''),
            'slot': hex(slot) if slot is not None else '',
            'slot_section': slot_section or '',
            'slot_writable': '' if slot_writable is None else int(slot_writable),
            'slot_pe_value': (hex(slot_pe_value) if slot_pe_value is not None else ''),
            'direct_writer_ea': hex(dw['ea']) if dw else '',
            'direct_writer_mn': dw['mn'] if dw else '',
            'direct_writer_ops': dw['ops'] if dw else '',
            'direct_kind': dw_kind,
            'direct_detail': '' if dw_detail is None else str(dw_detail),
            'root_kind': res.get('reason',''),
            'base_kind': res.get('base_class',''),
            'chain': chain,
            'target_ecx': '' if not target_abi else int(target_abi['ecx']),
            'target_edx': '' if not target_abi else int(target_abi['edx']),
            'target_stack_n': '' if not target_abi else target_abi['stack_n'],
            'target_stack_offsets': '' if not target_abi else target_abi['stack_offsets'],
            'target_abi_source': '' if not target_abi else (target_abi['abi_source'] or ''),
            'target_status': '' if not target_abi else (target_abi['status'] or ''),
            'pending_n': '' if pending_n is None else pending_n,
            'pending_reliable': int(pending_reliable),
            'site_ecx_explicit': int(ecx_w),
            'site_edx_explicit': int(edx_w),
            'consistency': consistency or '',
            'cons_stack': cstack or '',
            'cons_ecx': creg_ecx or '',
            'cons_edx': creg_edx or '',
            'cons_detail': '; '.join(cons_detail),
            'table_info': table_info,
            'cand_abi': cand_abi,
        })
        site_results[cea] = row

    print('resolved', len(site_results), 'of', len(rows), 'errors', errors, 'time', round(time.time()-t0,1), flush=True)

    cols = ['func_ea','symbol','call_ea','form','target_kind','func_kind','in_lst',
            'status','reason','existing_ecx','existing_edx','existing_stack_args',
            'pending_n','pending_reliable','site_ecx_explicit','site_edx_explicit',
            'target_class','base_root','root_slot','deep_class','deep_val','deep_ea','target_reg','tgt_base_reg','tgt_index_reg','tgt_disp','tgt_base_abs','proto_conv','proto_nargs','proto_varargs','b_stack','b_reg','ra_verdict',
            'target_ea','target_symbol','target_import_dll','target_import_symbol',
            'slot','slot_section','slot_writable','slot_pe_value',
            'target_ecx','target_edx','target_stack_n','target_stack_offsets','target_abi_source','target_status',
            'direct_writer_ea','direct_writer_mn','direct_writer_ops','direct_kind','direct_detail',
            'root_kind','base_kind','chain',
            'consistency','cons_stack','cons_ecx','cons_edx','cons_detail',
            'table_info','cand_abi','note']
    with open(os.path.join(HERE, 'sites.tsv'), 'w', encoding='utf-8', newline='') as f:
        w = csv.writer(f, delimiter='\t')
        w.writerow(cols)
        for r in rows:
            s = site_results.get(int(r['call_ea'],16))
            if not s:
                continue
            s = dict(s)
            s['existing_ecx'] = r.get('ecx','')
            s['existing_edx'] = r.get('edx','')
            s['existing_stack_args'] = r.get('stack_args','')
            w.writerow([s.get(c,'') for c in cols])
    print('wrote sites.tsv', flush=True)

    # quick summary
    print('\n== class by form ==')
    for form in ['call(r32)','call(m_abs32)','call(m_mem32)','call(m_ebp32)']:
        c = collections.Counter(s['target_class'] for s in site_results.values() if s['form']==form)
        print(form, dict(sorted(c.items())))
    print('total', collections.Counter(s['target_class'] for s in site_results.values()))
    print('in_lst', sum(1 for s in site_results.values() if s['in_lst']),
          'src_lst', sum(1 for s in site_results.values() if s.get('in_lst')))
    print('consistency', collections.Counter(s['consistency'] for s in site_results.values()))
    print('root kinds', collections.Counter(s['root_kind'] for s in site_results.values()).most_common(30))
    print('direct kinds', collections.Counter(s['direct_kind'] for s in site_results.values()).most_common(30))
    print('base kinds', collections.Counter(s['base_kind'] for s in site_results.values()).most_common(20))
    print('cand_abi', collections.Counter(s['cand_abi'] for s in site_results.values() if s['target_class']=='D'))

def sample_table(res, pe, groups, lst, n=64):
    base = res['base']; disp = res['disp']; scale = res.get('scale',4)
    cands = []
    start = base + disp
    for i in range(n):
        v = pe.read32(start + i*scale)
        if v is None or v == 0:
            break
        if v in groups:
            cands.append(dict(cls='A', ea=v, reason='table-sample'))
        elif is_code_ea(pe, v):
            cands.append(dict(cls='C', ea=v, reason='table-sample'))
        else:
            # stop at first non-code; tables of function pointers are contiguous
            break
    return cands

def describe_chain(val, res, pe, groups):
    k = val[0] if isinstance(val, tuple) else '?'
    if k == 'abs':
        slot = val[1]
        if slot in pe.iat:
            dll, sym = pe.iat[slot]
            return f'abs[{slot:#x}] -> IAT {dll}!{sym}'
        v = pe.read32(slot)
        return f'abs[{slot:#x}] PE={v if v is None else hex(v)}'
    if k == 'mem':
        base_val = val[1]
        return f'mem<base={classify_base(base_val,pe,groups,None)} disp={val[4]:#x} idx={val[2]} scale={val[3]}>'
    if k == 'table':
        return f'table<base={val[1]:#x} scale={val[3]} disp={val[4]:#x} idx={val[2]}>'
    if k == 'const':
        return f'const {val[1]:#x}'
    if k == 'addr':
        return f'addr {val[1]:#x}'
    if k == 'entry':
        return f'entry {val[1]}'
    if k == 'frame':
        return f'frame ebp{val[1]:+#x}'
    if k == 'multi':
        return 'multi(' + ','.join(describe_chain(v, None, pe, groups) for v in list(val[1])[:4]) + ')'
    if k == 'arith':
        return f'arith {val[1:]}'
    if k == 'unknown':
        return f'unknown {val[1]}'
    return str(val)

if __name__ == '__main__':
    main()
