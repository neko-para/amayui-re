#!/usr/bin/env python3
"""Freeze the 5,550-group ABI denominator and its byte/instruction ranges.

Inputs (read-only):
  .tmp/age-abi-all/inputs/census_raw.json       restored from .tmp/redesign-verify
  .tmp/age-corpus-coverage/data/procs.tsv
Outputs (in .tmp/age-abi-all/):
  groups.tsv           5,550 data rows: ea name kind static_insns parent owner
  group-ranges.tsv     RANGE/INSN sidecar used by body_skeleton_gen
"""
import csv, json, re, collections, os

ROOT = os.getcwd()
HERE = os.path.join(ROOT, '.tmp', 'age-abi-all')
census = json.load(open(os.path.join(HERE, 'inputs', 'census_raw.json')))
expanded = census['expanded']
collapsed_entries = census['collapsed_entries']
collapsed_insns = census['collapsed']

# procs: no header, EA name static_insns
procs = []
for line in open('.tmp/age-corpus-coverage/data/procs.tsv'):
    p = line.rstrip('\n').split('\t')
    if len(p) >= 3:
        procs.append((int(p[0], 16), p[1], int(p[2])))
proc_names = {name for _, name, _ in procs}
proc_by_name = {name: (ea, n) for ea, name, n in procs}

# collapsed entries
collapsed_by_name = collections.defaultdict(list)
for e in collapsed_entries:
    collapsed_by_name[e['name']].append(e)
owner_names = sorted(set(collapsed_by_name) - proc_names,
                     key=lambda n: min(e['ea'] for e in collapsed_by_name[n]))
# instruction counts by owner
collapsed_count = collections.Counter(x['fn'] for x in collapsed_insns)
chunk_exp = collections.defaultdict(list)
# IDA sometimes labels a chunk with the function's display name instead of the
# `.lst` proc symbol. At 0x005198D0 the chunk comment says
# "CHUNK FOR WinMain(x,x,x,x)" and contains `_WinMain@16_SEH`; the owner proc is
# `_WinMain@16`. Keep this one evidence-backed alias explicit.
CHUNK_OWNER_ALIASES = {'WinMain(x,x,x,x)': '_WinMain@16'}
for x in expanded:
    if x.get('origin') == 'chunk' and x.get('fn'):
        owner = CHUNK_OWNER_ALIASES.get(x['fn'], x['fn'])
        chunk_exp[owner].append(x)

# label-only expanded instructions (text only, origin label/None)
label_insns = [x for x in expanded
               if x.get('seg') == '.text' and x.get('origin') in ('label', None)]
label_insns.sort(key=lambda x: x['ea'])

# Build CFG components over label-only code.
name_to_ea = {}
for x in label_insns:
    if x.get('origin') == 'label' and x.get('fn'):
        name_to_ea.setdefault(x['fn'], x['ea'])
blocks = []
cur = []
for x in label_insns:
    if cur and x['ea'] - cur[-1]['ea'] > 15:
        blocks.append(cur); cur = []
    cur.append(x)
if cur:
    blocks.append(cur)

def target_of(entry):
    m = re.search(r'\b(?:short\s+)?(loc_[0-9A-Fa-f]+|sub_[0-9A-Fa-f]+|def_[0-9A-Fa-f]+)\b',
                  entry.get('ops') or '')
    return name_to_ea.get(m.group(1)) if m else None

components = []  # list of (start_entry, list of entries)
for block in blocks:
    ea_to_idx = {x['ea']: i for i, x in enumerate(block)}
    def succs(i):
        x = block[i]
        mnem = x['mnem']
        nxt = i + 1 if i + 1 < len(block) and block[i+1]['ea'] - x['ea'] <= 15 else None
        s = []
        if mnem == 'call':
            if nxt is not None: s.append(nxt)
            return s
        if mnem == 'jmp':
            t = target_of(x)
            if t is not None and t in ea_to_idx: s.append(ea_to_idx[t])
            return s
        if mnem.startswith('j'):
            if nxt is not None: s.append(nxt)
            t = target_of(x)
            if t is not None and t in ea_to_idx: s.append(ea_to_idx[t])
            return s
        if mnem in ('retn', 'ret', 'retf', 'iret', 'ud2', 'int', 'int3', 'hlt'):
            return []
        if nxt is not None: s.append(nxt)
        return s
    visited = set()
    def dfs(st):
        stack = [st]
        while stack:
            i = stack.pop()
            if i in visited: continue
            visited.add(i)
            for j in succs(i): stack.append(j)
    starts = [0]; dfs(0)
    for i, x in enumerate(block):
        if i in visited: continue
        starts.append(i); dfs(i)
    for i, x in enumerate(block):
        if i not in visited: starts.append(i); dfs(i)
    for st in starts:
        vis = set(); stack = [st]
        while stack:
            i = stack.pop()
            if i in vis: continue
            vis.add(i)
            for j in succs(i): stack.append(j)
        members = sorted((block[i] for i in vis), key=lambda z: z['ea'])
        components.append((block[st], members))

label_groups = collections.defaultdict(list)
for start, members in components:
    start_name = start.get('fn')
    key = start_name if start_name else 'label_%08X' % start['ea']
    label_groups[key].append((start, members))

# Build group rows and sidecar.
groups = []
sidecar = []
# proc groups
for ea, name, n in procs:
    static = n
    # attributed chunks/collapsed chunks (there are only 4 proc chunk owners)
    static += collapsed_count.get(name, 0)
    static += len([x for x in chunk_exp.get(name, []) if x.get('seg') in ('.text', 'poly')])
    groups.append((ea, name, 'proc', static, '-', '-'))
    for e in collapsed_by_name.get(name, []):
        sidecar.append(('RANGE', ea, e['ea'], e['ea'] + e['len']))
    for x in chunk_exp.get(name, []):
        if x.get('seg') in ('.text', 'poly'):
            sidecar.append(('INSN', ea, x['ea'], None))

# collapsed owner groups
for name in owner_names:
    es = collapsed_by_name[name]
    function_entries = [e for e in es if e['kind'] == 'FUNCTION']
    if not function_entries:
        continue
    primary = min(function_entries, key=lambda e: e['ea'])['ea']
    static = collapsed_count.get(name, 0)
    static += len([x for x in chunk_exp.get(name, []) if x.get('seg') in ('.text', 'poly')])
    groups.append((primary, name, 'collapsed', static, '-', name))
    for e in es:
        sidecar.append(('RANGE', primary, e['ea'], e['ea'] + e['len']))
    for x in chunk_exp.get(name, []):
        if x.get('seg') in ('.text', 'poly'):
            sidecar.append(('INSN', primary, x['ea'], None))

# label-only groups (61)
for key in sorted(label_groups, key=lambda k: min(s['ea'] for s, _ in label_groups[k])):
    parts = label_groups[key]
    ea = min(s['ea'] for s, _ in parts)
    static = sum(len(members) for _, members in parts)
    groups.append((ea, key, 'label', static, '-', '-'))
    for _, members in parts:
        for x in members:
            sidecar.append(('INSN', ea, x['ea'], None))

groups.sort(key=lambda r: (r[0], r[2], r[1]))
# determinism / uniqueness
seen = set()
for r in groups:
    if r[0] in seen:
        raise SystemExit('duplicate group EA %08X' % r[0])
    seen.add(r[0])

with open(os.path.join(HERE, 'groups.tsv'), 'w', newline='') as f:
    f.write('ea\tname\tkind\tstatic_insns\tparent\towner\n')
    for ea, name, kind, static, parent, owner in groups:
        f.write('0x%08X\t%s\t%s\t%d\t%s\t%s\n' % (ea, name, kind, static, parent, owner))
with open(os.path.join(HERE, 'group-ranges.tsv'), 'w', newline='') as f:
    f.write('record\tgroup_ea\tkind_or_begin\tend\t\n')
    for rec, group_ea, a, b in sorted(sidecar):
        if rec == 'RANGE':
            f.write('RANGE\t%08X\t%08X\t%08X\n' % (group_ea, a, b))
        else:
            f.write('INSN\t%08X\t%08X\t-\n' % (group_ea, a))

print('groups', len(groups), 'game', sum(1 for r in groups if r[2] == 'proc'),
      'library', sum(1 for r in groups if r[2] != 'proc'))
print('collapsed', sum(1 for r in groups if r[2] == 'collapsed'),
      'label', sum(1 for r in groups if r[2] == 'label'))
print('static_insns total', sum(r[3] for r in groups),
      'game', sum(r[3] for r in groups if r[2] == 'proc'),
      'library', sum(r[3] for r in groups if r[2] != 'proc'))
print('label components', len(components), 'label groups', len(label_groups))
print('sidecar records', len(sidecar),
      collections.Counter(r[0] for r in sidecar))
