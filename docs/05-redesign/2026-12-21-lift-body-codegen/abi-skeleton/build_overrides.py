#!/usr/bin/env python3
"""Build manual ABI overrides for the remaining 5,550-corpus manual groups.

Game manual set (old 3,813 corpus): facts56 (minus no-op false positives),
other-register functions, frameless ESP/omit-frame, frameless no-evidence
extent/control, old indirect tail thunks, eh_partial, and control-flow.
Library manual set: every group still unsupported by the body/auto rules
(except tail functions whose target becomes manual and resolves by inheritance).
Signatures come from old facts/old skeleton/.lst arg declarations (game) or
body facts (library); uncertain parts get explicit UNKNOWN markers.
"""
import csv, json, re, collections, os

ROOT = os.getcwd()
HERE = os.path.join(ROOT, '.tmp', 'age-abi-all')
rows = {int(r['ea'], 16): r for r in csv.DictReader(open(os.path.join(HERE, 'diag2', 'manifest.tsv')), delimiter='\t')}
base = {int(r['ea'], 16): r for r in csv.DictReader(open('.tmp/age-abi-simple/out/manifest.tsv'), delimiter='\t')}
old = {int(r['ea'], 16): r for r in csv.DictReader(open('.tmp/age-skeletons/out/manifest.tsv'), delimiter='\t')}
sites = {}
for line in open('.tmp/age-skeleton-lite/data/ecx_sites.jsonl'):
    r = json.loads(line); sites[int(r['entry'], 16)] = r

procs = []
for line in open('.tmp/age-corpus-coverage/data/procs.tsv'):
    p = line.rstrip('\n').split('\t')
    if len(p) >= 3: procs.append((int(p[0], 16), p[1], int(p[2])))
proc_names = {n for _, n, _ in procs}

# facts56 minus the 14 no-op false positives already checked in the F2 review.
f56 = {int(r['ea'], 16) for r in csv.DictReader(open('.tmp/age-abi-manual-budget/ecx-data/out/facts_ecx_role_56.tsv'), delimiter='\t')}
noop = {0x403D70,0x40FDE0,0x4350F0,0x459EA0,0x46CEA0,0x46CF60,0x47A050,0x481920,0x4A9D70,0x4C94D0,0x4C9FE0,0x4D2920,0x4D81B0,
        0x407CB0,0x4183F0,0x41A6C0,0x477A60,0x484670,0x4A1B30,0x4AA1D0,0x4AA3D0,0x4B52F0,0x4BF130,0x4C8EE0,
        0x40B930,0x480EC0,0x4A81E0,0x4FE545,0x406730}
facts56_manual = f56 - noop

# Game manual categories from the current diagnostic + old facts.
game_frameless_esp = {ea for ea, r in rows.items() if r['scope'] == 'game' and r['unsupported_reason'] == 'frameless_esp'}
game_noev_diag = {ea for ea, r in rows.items() if r['scope'] == 'game' and r['unsupported_reason'] == 'frameless_extent_no_evidence'}
# The 9 frameless extent/control functions with no body ABI evidence (from the old baseline).
noev_base = {ea for ea, r in base.items() if r['frame'] == 'frameless' and
             r['unsupported_reason'] in ('extent_incomplete', 'unsupported_control_flow') and
             r['ecx'] != 'yes' and r['edx'] != 'yes' and r['stack_param_count'] == '0'}
game_other_reg = {ea for ea, r in rows.items() if r['scope'] == 'game' and r['unsupported_reason'] == 'other_reg_params'}
game_eh = {ea for ea, r in rows.items() if r['scope'] == 'game' and r['unsupported_reason'] == 'eh_partial'}
game_ctrl = {ea for ea, r in rows.items() if r['scope'] == 'game' and r['unsupported_reason'] == 'unsupported_control_flow'}
# Old indirect tail thunks: facts_tail_jump with no direct target (the 10/11 manual jmp-reg thunks).
game_tail_indirect = {ea for ea, r in rows.items() if r['scope'] == 'game' and
                       old.get(ea, {}).get('status') == 'abi_fail' and
                       old.get(ea, {}).get('abi_form') == 'facts_tail_jump' and
                       r['direct_tail_targets'] == '-' and r['indirect_tail'] == 'true'}
game_manual = facts56_manual | game_other_reg | game_frameless_esp | game_noev_diag | noev_base | game_eh | game_ctrl | game_tail_indirect

# Library manual: every still-unsupported library group except unresolved tail
# functions (they should inherit once their manual target exists).
lib_manual = {ea for ea, r in rows.items() if r['scope'] == 'library' and
              r['status'] == 'unsupported' and r['unsupported_reason'] != 'tail_target_unresolved'}
manual = game_manual | lib_manual

# Old skeleton param mapping.
skel_params, skel_meta = {}, {}
text = open('.tmp/age-skeletons/out/skeleton.cpp').read()
for block in re.split(r'\n(?=// 0x[0-9A-F]+ )', text):
    m = re.search(r'// 0x([0-9A-Fa-f]+) ', block)
    if not m: continue
    ea = int(m.group(1), 16)
    pm = re.search(r'// params: ([^\n]*)', block)
    cm = re.search(r'// cleanup=(\w+) ret_imm=(\d+)', block)
    if not pm: continue
    stack, ecx = set(), False
    for tok in pm.group(1).split(';'):
        tok = tok.strip()
        if tok.startswith('this_arg='): ecx = True
        mm = re.match(r'arg(\d+)=\[ebp\+', tok)
        if mm: stack.add(int(mm.group(1)) * 4)
    skel_params[ea] = stack
    skel_meta[ea] = (ecx, cm.group(1) if cm else None, int(cm.group(2)) if cm else 0)

# .lst arg declarations per proc EA (for manual functions whose stack args are ESP-based).
arg_decl = {}
cur = None
for line in open('corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst', errors='replace'):
    m = re.match(r'^\.text:([0-9A-Fa-f]{8}) (.*)$', line.rstrip('\n'))
    if not m: continue
    ea = int(m.group(1), 16); rest = m.group(2)
    if 'proc near' in rest:
        cur = ea; arg_decl.setdefault(ea, set()); continue
    if cur is None: continue
    if 'endp' in rest:
        cur = None; continue
    mm = re.match(r'^arg_([0-9A-Fa-f]+)\s*=\s*dword ptr', rest)
    if mm:
        arg_decl[cur].add(int(mm.group(1), 16))

def body_regs(r):
    regs = set()
    if r['ecx'] == 'yes': regs.add('ECX')
    if r['edx'] == 'yes': regs.add('EDX')
    if r['other_reg_params'] not in ('-', 'NA'):
        for x in r['other_reg_params'].split(';'):
            if x: regs.add(x)
    return regs

def signature(ea):
    r = rows[ea]
    is_lib = r['scope'] == 'library'
    o = old.get(ea)
    s = sites.get(ea, {})
    live = s.get('entry_live_in_regs', []) if s.get('analysis_ok') else []
    unknown = []
    # registers
    if not is_lib and o and o['status'] == 'skeleton' and ea in skel_params:
        regs = set(live)
        if skel_meta[ea][0]: regs.add('ECX')
    elif not is_lib and live:
        regs = set(live)
    else:
        regs = body_regs(r)
    # stack offsets
    stack = set()
    if not is_lib and o and o['status'] == 'skeleton' and ea in skel_params:
        stack = set(skel_params[ea])
    elif r['stack_offsets'] not in ('-', 'NA', ''):
        stack = {int(x) for x in r['stack_offsets'].split(',')}
    elif not is_lib:
        stack = set(arg_decl.get(ea, set()))
    # cleanup / ret imm
    if not is_lib and o and o['status'] == 'skeleton':
        cleanup = skel_meta[ea][1] or 'Caller'
        ret = skel_meta[ea][2]
    else:
        ret = int(r['ret_imm']) if r['ret_imm'] not in ('NA', '') else 0
        if r['no_ret'] == 'true' or r['cleanup'] not in ('Caller', 'Callee'):
            cleanup = 'Unknown'
        else:
            cleanup = r['cleanup']
    # unknown markers
    if is_lib:
        unknown.append('regs_unconfirmed')
        if r.get('esp_memory') == 'true':
            unknown.append('esp_stack_unconfirmed')
        if r['unsupported_reason'] == 'ret_imm_conflict':
            unknown.append('ret_imm_conflict')
            cleanup, ret = 'Unknown', 0
        if r['unsupported_reason'] == 'decode_failed':
            unknown.append('decode_failed')
        if r['unsupported_reason'] == 'unsupported_control_flow':
            unknown.append('control_flow_unknown')
    else:
        if ea in noev_base or r['unsupported_reason'] == 'frameless_extent_no_evidence':
            unknown.append('abi_evidence_missing')
        if r['unsupported_reason'] == 'unsupported_control_flow':
            unknown.append('control_flow_unknown')
        if r['unsupported_reason'] == 'eh_partial':
            unknown.append('frame_unconfirmed')
        if r['unsupported_reason'] == 'frameless_esp' and not stack and not arg_decl.get(ea):
            unknown.append('esp_stack_unconfirmed')
    unknown = tuple(sorted(set(unknown)))
    ecx, edx = 'ECX' in regs, 'EDX' in regs
    extra = tuple(x for x in ('EAX', 'EBX', 'ESI', 'EDI') if x in regs)
    other = [x for x in regs if x not in ('ECX', 'EDX', 'EAX', 'EBX', 'ESI', 'EDI')]
    if other:
        unknown = tuple(sorted(set(unknown) | {'other_regs_unconfirmed'}))
    key = (rows[ea]['scope'], ecx, edx, extra, tuple(sorted(stack)), cleanup, ret)
    return key, unknown, other

groups = collections.defaultdict(list)
group_unknown = collections.defaultdict(set)
other_regs_seen = set()
for ea in sorted(manual):
    key, unknown, other = signature(ea)
    groups[key].append(ea)
    group_unknown[key].update(unknown)
    other_regs_seen.update(other)
print('manual functions', len(manual), 'game', len(manual & set(rows)) if False else sum(1 for e in manual if rows[e]['scope']=='game'),
      'library', sum(1 for e in manual if rows[e]['scope']=='library'))
print('signature groups', len(groups), 'plus handler =', len(groups)+1)
print('other regs seen', other_regs_seen)

# Handler group members.
handlers = [r for r in csv.DictReader(open('.tmp/age-abi-manual-budget/tables-data/handlers.tsv'), delimiter='\t')]
handlers.sort(key=lambda r: int(r['ea'], 16))

def fmt_stack(stack):
    return ','.join(str(x) for x in stack) if stack else '-'

out = []
out.append('# age-abi-all manual override v1')
out.append('# handler group + manual groups for the remaining 5,550-corpus manual functions')
out.append('# GROUP <TAB> name <TAB> ecx <TAB> edx <TAB> stack_offsets <TAB> cleanup <TAB> ret_imm <TAB> return_unconfirmed <TAB> note')
out.append('GROUP\thandler\t1\t0\t-\tCaller\t0\ttrue\thandler table thiscall group (544 members)')
for rr in handlers:
    out.append('MEMBER\thandler\t0x%08X' % int(rr['ea'], 16))

for idx, key in enumerate(sorted(groups), 1):
    name = 'manual_%03d' % idx
    scope, ecx, edx, extra, stack, cleanup, ret = key
    unknown = tuple(sorted(group_unknown[key]))
    out.append('GROUP\t%s\t%d\t%d\t%s\t%s\t%d\ttrue\tmanual signature group' % (
        name, 1 if ecx else 0, 1 if edx else 0, fmt_stack(stack), cleanup, ret))
    if extra:
        out.append('REGS\t%s\t%s' % (name, ','.join(x.lower() for x in extra)))
    if unknown:
        out.append('UNKNOWN\t%s\t%s' % (name, ','.join(unknown)))
    for ea in sorted(groups[key]):
        out.append('MEMBER\t%s\t0x%08X' % (name, ea))

open(os.path.join(HERE, 'manual-overrides.tsv'), 'w').write('\n'.join(out) + '\n')
print('override lines', len(out))
