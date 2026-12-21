#!/usr/bin/env python3
"""Read-only indirect-call census for age-engine body emitter.
Inputs: snapshot manual.tsv / manifest.tsv in this dir, .lst, groups.tsv.
Writes: sites.tsv + summary.json (analysis only; no product code changes)."""
import csv, re, json, collections, sys, statistics

LST = 'corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst'
GROUPS = '.tmp/age-abi-all/groups.tsv'
HERE = '.tmp/age-codegen/indirect-census'

# ---------- load manual indirect rows ----------
rows = []
with open(f'{HERE}/manual.tsv', encoding='utf-8', newline='') as f:
    for r in csv.DictReader(f, delimiter='\t'):
        if r['reason'] != 'indirect_call':
            continue
        ea = int(r['spot_ea'], 16)
        pend = []
        m = re.search(r'pending_push=([0-9A-Fa-fx,]+)', r['detail'])
        if m:
            pend = [int(x, 16) for x in m.group(1).split(',') if x]
        rows.append({
            'func_ea': int(r['func_ea'], 16), 'symbol': r['symbol'],
            'spot_ea': ea, 'spot_len': int(r['spot_len']),
            'form': r['form'], 'detail': r['detail'], 'pending': pend,
        })
print('indirect rows', len(rows), 'distinct funcs', len({r["func_ea"] for r in rows}))

# ---------- manifest ----------
manifest = {}
with open(f'{HERE}/manifest.tsv', encoding='utf-8', newline='') as f:
    for r in csv.DictReader(f, delimiter='\t'):
        manifest[int(r['ea'], 16)] = r

# ---------- groups ----------
groups = {}
with open(GROUPS, encoding='utf-8') as f:
    h = f.readline()
    for ln in f:
        p = ln.rstrip('\n').split('\t')
        if len(p) < 6:
            continue
        groups[int(p[0], 16)] = {'name': p[1], 'kind': p[2], 'parent': p[4], 'owner': p[5]}
print('groups', len(groups), 'site funcs not in groups',
      len({r['func_ea'] for r in rows} - set(groups)))
# ---------- group ranges (multi-range groups; shared chunks) ----------
ranges_by_group = collections.defaultdict(list)
with open('.tmp/age-abi-all/group-ranges.tsv', encoding='utf-8') as f:
    f.readline()
    for ln in f:
        p = ln.rstrip('\n').split('\t')
        if len(p) < 4:
            continue
        if p[0] == 'RANGE':
            ranges_by_group[int(p[1], 16)].append((int(p[2], 16), int(p[3], 16)))
group_eas = sorted(groups)
def extent_of(group_ea, spot_ea):
    rs = ranges_by_group.get(group_ea)
    if rs:
        for b, e in rs:
            if b <= spot_ea < e:
                return b, e, True
    for b, e, _name in chunk_ranges:
        if b <= spot_ea <= e:
            return b, e + 1, True
    i = bisect.bisect_right(group_eas, group_ea) - 1
    nxt = group_eas[i + 1] if i + 1 < len(group_eas) else 1 << 32
    if group_ea <= spot_ea < nxt:
        return group_ea, nxt, bool(rs)
    if rs:
        return group_ea, group_ea, True
    return group_ea, nxt, False
import bisect

# ---------- parse .lst ----------
line_re = re.compile(r'^(?:\.text|poly):([0-9A-Fa-f]{8})(?:\s(.*))?$')
PREFIXES = {'rep', 'repe', 'repz', 'repne', 'repnz', 'lock'}
DIRECTIVES = {'align', 'db', 'dw', 'dd', 'dq', 'dt', 'dp', 'df', 'even', 'org', 'public',
              'extrn', 'assume', 'segment', 'ends', 'proc', 'endp', 'include', 'struct',
              'struc', 'union', 'ends', 'endm', 'macro', 'local', 'label', 'bss', 'dseg',
              'cseg', 'xseg', 'if', 'else', 'endif', 'ifdef', 'ifndef', 'equ', 'textequ',
              'catstr', 'substr', 'instr', 'size', 'type', 'lengthof', 'highword',
              'lowword', 'low', 'high', 'offset', 'seg', 'end'}
instructions = []          # list of dict ea,mn,ops,prefix,comment
insn_by_ea = {}
label_by_ea = collections.defaultdict(list)
label_name_to_ea = {}
skip = collections.Counter()
for ln in open(LST, encoding='utf-8', errors='replace'):
    ln = ln.rstrip('\n')
    m = line_re.match(ln)
    if not m:
        continue
    ea = int(m.group(1), 16)
    rest = (m.group(2) or '').strip()
    if not rest:
        continue
    if rest.startswith(';'):
        continue
    if rest.startswith('.') or ' segment ' in rest.lower() or rest.lower().endswith(' segment') or ' ends' in rest.lower():
        skip['directive'] += 1
        continue
    pbody = rest.split(';')[0].rstrip()
    low = pbody.lower()
    if ' proc' in low and re.match(r'^(.*?)\s+proc(?:\s+(?:near|far))?$', pbody, re.I):
        skip['proc'] += 1
        continue
    if re.match(r'^(.*?)\s+endp$', pbody, re.I):
        skip['endp'] += 1
        continue
    if pbody.endswith(':'):
        name = pbody[:-1].strip().split()[0] if pbody[:-1].strip() else ''
        if name:
            label_by_ea[ea].append(name)
            label_name_to_ea[name.lower()] = ea
        continue
    # strip comment
    comment = ''
    semi = rest.find(';')
    if semi >= 0:
        comment = rest[semi + 1:].strip()
        rest = rest[:semi].rstrip()
        if not rest:
            continue
    toks = rest.split()
    tok = toks[0]
    if '=' in tok or tok.lower() in DIRECTIVES:
        skip['dir2'] += 1
        continue
    if len(toks) >= 2 and toks[1].lower() in {'db', 'dw', 'dd', 'dq', 'dt', 'dp', 'df'}:
        skip['data'] += 1
        continue
    prefixes = []
    while tok.lower() in PREFIXES and len(toks) > 1:
        prefixes.append(tok.lower())
        rest = rest[rest.find(tok) + len(tok):].strip()
        toks = rest.split()
        tok = toks[0]
    if tok.lower() in DIRECTIVES:
        skip[tok.lower()] += 1
        continue
    parts = rest.split(None, 1)
    mn = parts[0].lower()
    ops = parts[1].strip() if len(parts) > 1 else ''
    d = {'ea': ea, 'mn': mn, 'ops': ops, 'prefix': ' '.join(prefixes), 'comment': comment,
         'labels': list(label_by_ea.get(ea, []))}
    if ea in insn_by_ea:
        skip['dup_ea'] += 1
        # keep first, but merge labels
        insn_by_ea[ea]['labels'].extend(d['labels'])
        continue
    instructions.append(d)
    insn_by_ea[ea] = d
instructions.sort(key=lambda x: x['ea'])
order = [d['ea'] for d in instructions]
# ---------- IDA function-chunk markers (additional parent chunks) ----------
chunk_ranges = []
open_chunk = None
for ln in open(LST, encoding='utf-8', errors='replace'):
    m = line_re.match(ln.rstrip('\n'))
    if not m:
        continue
    ea = int(m.group(1), 16)
    rest = (m.group(2) or '').strip()
    if not rest.startswith(';'):
        continue
    if 'START OF FUNCTION CHUNK FOR' in rest:
        open_chunk = (ea, rest.split('FOR')[-1].strip())
    elif 'END OF FUNCTION CHUNK' in rest and open_chunk is not None:
        chunk_ranges.append((open_chunk[0], ea, open_chunk[1]))
        open_chunk = None
print('chunk ranges', len(chunk_ranges), 'unclosed', 1 if open_chunk else 0)
index_of = {ea: i for i, ea in enumerate(order)}
print('lst instrs', len(instructions), 'labels', len(label_name_to_ea), 'skip', skip.most_common(12))

# ---------- control-flow / block boundary info ----------
branch_mn = {'jmp', 'call', 'ret', 'retn', 'retf', 'loop', 'loope', 'loopne', 'jecxz', 'jcxz'}
def is_control(mn):
    if mn in branch_mn:
        return True
    if mn.startswith('j') and mn not in ('jecxz', 'jcxz'):
        return True
    return False

def target_ea_from_ops(ops):
    m = re.search(r'(?:loc|sub|def|j|lloc)_([0-9A-Fa-f]{4,8})', ops)
    if m:
        return int(m.group(1), 16)
    m = re.search(r'\b([0-9A-Fa-f]{6,8})h\b', ops)
    if m:
        return int(m.group(1), 16)
    m = re.search(r'\b(0x[0-9A-Fa-f]{4,8})\b', ops)
    if m:
        return int(m.group(1), 16)
    return None

jump_targets = set()
for d in instructions:
    if is_control(d['mn']) and d['mn'] not in ('call', 'ret', 'retn', 'retf'):
        t = target_ea_from_ops(d['ops'])
        if t is not None:
            jump_targets.add(t)
# include named labels that are jump targets by name (verify)
# function starts from groups (only those that appear in lst)
func_starts = set(groups) & set(index_of)
block_starts = set(jump_targets) | func_starts

# ---------- operand helpers ----------
REG32 = {'eax', 'ebx', 'ecx', 'edx', 'esi', 'edi', 'ebp', 'esp'}
REG8 = {'al', 'cl', 'dl', 'bl', 'ah', 'ch', 'dh', 'bh', 'spl', 'bpl', 'sil', 'dil'}
def split_ops(ops):
    out, cur, depth = [], [], 0
    for ch in ops:
        if ch == '[':
            depth += 1
        elif ch == ']':
            depth -= 1
        if ch == ',' and depth == 0:
            out.append(''.join(cur).strip()); cur = []
        else:
            cur.append(ch)
    if ''.join(cur).strip():
        out.append(''.join(cur).strip())
    return out

def strip_size(o):
    o = o.strip()
    while True:
        m = re.match(r'^(byte|word|dword|qword|tbyte|tword|xmmword|oword|mmword|large)\s+(?:ptr\s+)?', o, re.I)
        if not m:
            break
        o = o[m.end():].strip()
    o = re.sub(r'^(short|near|far)\s+', '', o, flags=re.I)
    return o

def is_plain_reg(o, regs):
    ro = o.strip().lower()
    return ro in regs

def reg_written(mn, ops, reg):
    """Return True if this instruction writes the 32/16/8-bit register `reg`
    (reg in {ecx,edx}) explicitly or implicitly."""
    parts = split_ops(ops)
    # implicit writes
    if mn == 'cdq' and reg == 'edx':
        return True
    if mn == 'cwd' and reg == 'edx':
        return True
    if mn in ('mul', 'imul', 'div', 'idiv') and len(parts) == 1 and reg in ('edx', 'eax'):
        return True
    if mn in ('loop', 'loope', 'loopne') and reg == 'ecx':
        return True
    if mn in ('rep', 'repe', 'repz', 'repne', 'repnz'):
        return False
    if not parts:
        return False
    dst = strip_size(parts[0]).lower()
    # families that write dest
    if mn in {'mov', 'movzx', 'movsx', 'movsxd', 'lea', 'add', 'sub', 'and', 'or', 'xor',
              'adc', 'sbb', 'shl', 'sal', 'shr', 'sar', 'rol', 'ror', 'rcl', 'rcr', 'inc',
              'dec', 'neg', 'not', 'bswap', 'pop'} or mn.startswith('set') or mn.startswith('cmov'):
        if '[' not in dst and ':' not in dst:
            base = dst.split()[0] if dst.split() else dst
            return base in ({reg, reg[0] + 'x', reg[0] + 'l', reg[0] + 'h'})
    if mn == 'imul' and len(parts) >= 2:
        base = strip_size(parts[0]).lower()
        if '[' not in base:
            return base in ({reg, reg[0] + 'x', reg[0] + 'l', reg[0] + 'h'})
    if mn == 'xchg':
        for p in parts:
            base = strip_size(p).lower()
            if '[' not in base and base in ({reg, reg[0] + 'x', reg[0] + 'l', reg[0] + 'h'}):
                return True
    return False

def classify_push_operand(ops):
    parts = split_ops(ops)
    if not parts:
        return ('none', '')
    o = parts[0].strip()
    lo = o.lower()
    size = ''
    m = re.search(r'\b(byte|word|dword|large)\s+(?:ptr\s+)?', o, re.I)
    if m:
        size = m.group(1).lower()
    o2 = strip_size(o)
    if '[' in o2:
        width = {'word': 2, 'dword': 4}.get(size, 4)
        return ('mem', f'{width}')
    if o2.lower() in REG32 or o2.lower() in REG8 or re.fullmatch(r'[a-z]{2}', o2.lower()):
        return ('reg', '4')
    if re.match(r'^[-+]?(0x[0-9a-f]+|[0-9][0-9a-f]*h?)$', o2, re.I):
        return ('imm', '4')
    if re.match(r'^(offset\s+)?[A-Za-z_?$.@][\w?$.@]*$', o2, re.I):
        return ('imm_symbol', '4')
    if ':' in o2:
        return ('seg', '4')
    return ('other:' + o2[:20], '4')

def mem_parts(o):
    """Return (base, index, scale, disp, abs, has_index) rough from a mem operand."""
    o = strip_size(o)
    m = re.search(r'\[(.*)\]', o)
    if not m:
        return None
    inner = m.group(1)
    toks = [t.strip().lower() for t in inner.split('+')]
    # disp may be negative '- 10h' or '10h'
    base = index = scale = None
    disp = None
    for t in toks:
        mm = re.match(r'^(-?[0-9a-f]+h|-?0x[0-9a-f]+|-?[0-9]+)$', t)
        if mm:
            disp = t
            continue
        mm = re.match(r'^([a-z]{2,3})(?:\*(\d+))?$', t)
        if mm:
            r = mm.group(1)
            if r in REG32:
                if base is None:
                    base = r
                    if mm.group(2):
                        scale = mm.group(2)
                elif index is None:
                    index = r
                    scale = mm.group(2) or scale
            continue
    return {'base': base, 'index': index, 'scale': scale, 'disp': disp,
            'abs': base is None and index is None}

# ---------- analyze each site ----------
out_rows = []
for r in rows:
    ea = r['spot_ea']
    d = insn_by_ea.get(ea)
    rr = dict(r)
    rr['func_kind'] = groups.get(r['func_ea'], {}).get('kind', '?')
    mrow = manifest.get(r['func_ea'])
    rr['func_status'] = mrow['status'] if mrow else '?'
    rr['func_ecx'] = mrow['ecx'] if mrow else '?'
    rr['func_edx'] = mrow['edx'] if mrow else '?'
    rr['func_stack_offsets'] = mrow['stack_offsets'] if mrow else '?'
    rr['pending_n'] = len(r['pending'])
    rr['in_lst'] = d is not None
    lo, hi, multi = extent_of(r['func_ea'], r['spot_ea'])
    rr['scan_low'] = lo; rr['scan_high'] = hi; rr['multi_range'] = multi
    rr['in_extent'] = lo <= r['spot_ea'] < hi
    if d is None:
        out_rows.append(rr)
        continue
    rr['lst_mn'] = d['mn']
    rr['lst_ops'] = d['ops']
    rr['lst_comment'] = d['comment']
    rr['is_block_start'] = ea in block_starts
    rr['is_cfg_target'] = ea in jump_targets
    rr['at_func_entry'] = ea == r['func_ea']
    # backward scan within same block
    idx = index_of[ea]
    writes = {'ecx': [], 'edx': []}
    last_writer = {}
    steps = 0
    entry_write = {'ecx': None, 'edx': None}
    j = idx - 1
    hit_boundary = None
    while j >= 0:
        ins = instructions[j]
        if ins['ea'] < lo:
            hit_boundary = 'range_start'
            break
        # control transfer ends previous block; do not include it
        if is_control(ins['mn']) or ins['mn'] in ('ret', 'retn', 'retf', 'jmp'):
            hit_boundary = 'prev_control'
            break
        # process this instruction (part of our block)
        steps += 1
        for reg in ('ecx', 'edx'):
            if reg_written(ins['mn'], ins['ops'], reg):
                writes[reg].append((ins['ea'], ins['mn'], ins['ops']))
        # last writer for any target reg (needed later)
        # (recompute on demand below)
        # block start: include then stop
        if ins['ea'] in block_starts:
            hit_boundary = 'block_start'
            break
        if steps > 400:
            hit_boundary = 'cap400'
            break
        j -= 1
    else:
        hit_boundary = 'func_start'
    rr['ecx_written'] = bool(writes['ecx'])
    rr['edx_written'] = bool(writes['edx'])
    # any-write scan from site back to range/function start (ignores block boundaries;
    # only used to distinguish inherited-from-entry from written-in-prior-block)
    anyw = {'ecx': False, 'edx': False}
    jj = idx - 1
    while jj >= 0:
        ins = instructions[jj]
        if ins['ea'] < lo:
            break
        for reg in ('ecx', 'edx'):
            if not anyw[reg] and reg_written(ins['mn'], ins['ops'], reg):
                anyw[reg] = True
        jj -= 1
    rr['ecx_written_any'] = anyw['ecx']
    rr['edx_written_any'] = anyw['edx']
    rr['ecx_writes'] = [(hex(a), mn, ops) for a, mn, ops in writes['ecx']]
    rr['edx_writes'] = [(hex(a), mn, ops) for a, mn, ops in writes['edx']]
    rr['ecx_last'] = writes['ecx'][0][1] if writes['ecx'] else ''
    rr['edx_last'] = writes['edx'][0][1] if writes['edx'] else ''
    rr['block_steps'] = steps
    rr['boundary'] = hit_boundary
    rr['join_like'] = rr['is_block_start'] and not rr['at_func_entry']
    # target analysis
    parts = split_ops(d['ops'])
    tgt = {}
    form = r['form']
    if form == 'call(r32)':
        oper = parts[0].lower() if parts else ''
        tgt['reg'] = oper
        # find last writer within block (or inherited)
        lw = None
        jj = idx - 1
        cnt = 0
        while jj >= 0:
            ins = instructions[jj]
            if ins['ea'] < lo:
                break
            if is_control(ins['mn']) or ins['mn'] in ('ret', 'retn', 'retf'):
                break
            cnt += 1
            if reg_written(ins['mn'], ins['ops'], oper):
                lw = ins
                break
            if ins['ea'] in block_starts:
                break
            if cnt > 400:
                break
            jj -= 1
        if lw is None:
            tgt['load'] = 'inherited'
        else:
            tgt['load'] = lw['mn']
            tgt['load_ops'] = lw['ops']
            tgt['load_ea'] = hex(lw['ea'])
            tgt['load_adjacent'] = (lw['ea'] + 0 == instructions[idx - 1]['ea']) if idx - 1 >= 0 else False
            lo = lw['ops']
            if '[' in lo:
                mp = mem_parts(lo)
                if mp:
                    tgt['load_mem'] = ('abs' if mp['abs'] else 'base')
                    tgt['load_base'] = mp['base'] or ''
                    tgt['load_index'] = mp['index'] or ''
                    tgt['load_disp'] = mp['disp'] or ''
            else:
                tgt['load_mem'] = 'none'
    elif form.startswith('call(m_'):
        oper = parts[0] if parts else ''
        mp = mem_parts(oper)
        if mp:
            tgt['base'] = mp['base'] or ''
            tgt['index'] = mp['index'] or ''
            tgt['disp'] = mp['disp'] or ''
            tgt['abs'] = mp['abs']
            tgt['vtable_like'] = bool(mp['base']) and not mp['index'] and mp['disp'] not in (None, '', '0')
            tgt['indirect_slot'] = bool(mp['base']) and not mp['index'] and mp['disp'] in (None, '', '0')
        else:
            # .lst rendered as symbol (common for abs memory/import)
            o = strip_size(oper)
            tgt['abs'] = True
            tgt['render'] = 'symbol' if re.match(r'^[A-Za-z_?$.@][\w?$.@]*$', o) else o[:40]
            tgt['symbolish'] = bool(re.match(r'^[A-Za-z_?$.@][\w?$.@]*$', o))
    rr['target'] = tgt
    # push operand classes
    classes = collections.Counter()
    widths = collections.Counter()
    push_rows = []
    for pe in r['pending']:
        pd = insn_by_ea.get(pe)
        cls, w = classify_push_operand(pd['ops']) if pd else ('not_in_lst', '')
        classes[cls] += 1
        widths[w] += 1
        push_rows.append({'ea': hex(pe), 'mn': pd['mn'] if pd else '', 'ops': pd['ops'] if pd else '',
                          'class': cls, 'width': w})
    rr['push_classes'] = dict(classes)
    rr['push_widths'] = dict(widths)
    rr['push_rows'] = push_rows
    rr['pending_n'] = len(r['pending'])
    rr['all_pushes_in_lst'] = all(pe in insn_by_ea for pe in r['pending'])
    out_rows.append(rr)

# ---------- write sites.tsv ----------
cols = ['func_ea', 'symbol', 'func_kind', 'func_status', 'func_ecx', 'func_edx',
        'func_stack_offsets', 'spot_ea', 'form', 'pending_n', 'in_lst',
        'multi_range', 'in_extent', 'scan_low', 'ecx_written_any', 'edx_written_any',
        'lst_mn', 'lst_ops',
        'lst_comment', 'is_block_start', 'is_cfg_target', 'at_func_entry', 'join_like',
        'block_steps', 'boundary', 'ecx_written', 'edx_written', 'ecx_last', 'edx_last',
        'ecx_writes', 'edx_writes', 'target', 'push_classes', 'push_widths', 'push_rows']
with open(f'{HERE}/sites.tsv', 'w', encoding='utf-8', newline='') as f:
    w = csv.writer(f, delimiter='\t')
    w.writerow(cols)
    for rr in out_rows:
        w.writerow([
            hex(rr['func_ea']), rr['symbol'], rr['func_kind'], rr['func_status'],
            rr.get('func_ecx', ''), rr.get('func_edx', ''), rr.get('func_stack_offsets', ''),
            hex(rr['spot_ea']), rr['form'], rr['pending_n'], rr.get('in_lst', False),
            rr.get('multi_range', ''), rr.get('in_extent', ''), hex(rr.get('scan_low', 0)),
            rr.get('ecx_written_any', ''), rr.get('edx_written_any', ''),
            rr.get('lst_mn', ''), rr.get('lst_ops', ''), rr.get('lst_comment', ''),
            rr.get('is_block_start', ''), rr.get('is_cfg_target', ''), rr.get('at_func_entry', ''),
            rr.get('join_like', ''), rr.get('block_steps', ''), rr.get('boundary', ''),
            rr.get('ecx_written', ''), rr.get('edx_written', ''), rr.get('ecx_last', ''),
            rr.get('edx_last', ''), json.dumps(rr.get('ecx_writes', [])),
            json.dumps(rr.get('edx_writes', [])), json.dumps(rr.get('target', {})),
            json.dumps(rr.get('push_classes', {})), json.dumps(rr.get('push_widths', {})),
            json.dumps(rr.get('push_rows', [])),
        ])
print('wrote sites.tsv rows', len(out_rows))
print('in_lst', sum(1 for r in out_rows if r.get('in_lst')), 'missing',
      sum(1 for r in out_rows if not r.get('in_lst')))

# ---------- quick summary ----------
print('\n== by form ==')
for k, v in collections.Counter(r['form'] for r in out_rows).most_common():
    print(f'  {k:20s} {v}')
print('\n== func kind ==')
for k, v in collections.Counter(r.get('func_kind') for r in out_rows).most_common():
    print(f'  {k:12s} {v}')
print('\n== func status ==')
for k, v in collections.Counter(r.get('func_status') for r in out_rows).most_common():
    print(f'  {k:22s} {v}')
print('\n== pending n ==')
for k, v in sorted(collections.Counter(r['pending_n'] for r in out_rows).items()):
    print(f'  {k:3d} {v}')
print('\n== ecx/edx ==')
for k, v in collections.Counter((r.get('ecx_written'), r.get('edx_written')) for r in out_rows).most_common():
    print(f'  ecx={k[0]} edx={k[1]} {v}')
print('\n== boundary ==')
for k, v in collections.Counter(r.get('boundary') for r in out_rows).most_common():
    print(f'  {k} {v}')
print('\n== join_like ==', collections.Counter(r.get('join_like') for r in out_rows))
print('== at_func_entry ==', collections.Counter(r.get('at_func_entry') for r in out_rows))
print('\n== target r32 regs ==')
c = collections.Counter(r.get('target', {}).get('reg') for r in out_rows if r['form'] == 'call(r32)')
print(c.most_common(20))
print('\n== target r32 load ==')
c = collections.Counter((r.get('target', {}).get('load'), r.get('target', {}).get('load_mem')) for r in out_rows if r['form'] == 'call(r32)')
for k, v in c.most_common(25):
    print(' ', k, v)
print('\n== mem base ==')
for form in ['call(m_abs32)', 'call(m_mem32)', 'call(m_ebp32)']:
    print(form)
    c = collections.Counter(r.get('target', {}).get('base', r.get('target', {}).get('render', '')) for r in out_rows if r['form'] == form)
    print(' ', c.most_common(15))
    c = collections.Counter((r.get('target', {}).get('vtable_like'), r.get('target', {}).get('indirect_slot')) for r in out_rows if r['form'] == form)
    print('  vtable_like/slot', c.most_common())
print('\n== push classes ==')
for form in ['call(r32)', 'call(m_abs32)', 'call(m_mem32)', 'call(m_ebp32)']:
    c = collections.Counter()
    for r in out_rows:
        if r['form'] == form:
            for k, v in r.get('push_classes', {}).items():
                c[k] += v
    print(form, c.most_common(10))
print('\n== missing funcs sample ==')
miss = [r for r in out_rows if not r.get('in_lst')]
print(len(miss))
for r in miss[:10]:
    print(' ', hex(r['func_ea']), r['func_kind'], hex(r['spot_ea']), r['form'])
