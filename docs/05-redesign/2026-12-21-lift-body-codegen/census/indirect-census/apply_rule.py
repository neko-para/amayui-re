#!/usr/bin/env python3
"""Apply the proposed call-site inference rule and write per-site rule.tsv.
R-A default: stack args = pending pushes; ecx/edx arg iff written in same basic
block; not-written-but-inherited-from-entry-ABI-param => manual; target/join/width
anomalies => manual; no .lst context => manual.
Also flags savelike pending pushes, same-symbol signature conflicts, modal outliers."""
import csv, json, collections, re

HERE = '.tmp/age-codegen/indirect-census'
LST = 'corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst'
rows = list(csv.DictReader(open(f'{HERE}/sites.tsv'), delimiter='\t'))
for r in rows:
    r['in_lst'] = r['in_lst'] == 'True'
    r['join_like'] = r['join_like'] == 'True'
    r['pending_n'] = int(r['pending_n'])
    r['push_rows'] = json.loads(r['push_rows'])
    r['target'] = json.loads(r['target'])
    for k in ('ecx_written', 'edx_written', 'ecx_written_any', 'edx_written_any'):
        r[k] = (r[k] == 'True') if r[k] in ('True', 'False') else None

addr = re.compile(r'^\.(?:text|poly):([0-9A-Fa-f]{8})\s+(.*)$')
insns = []
for ln in open(LST, encoding='utf-8', errors='replace'):
    m = addr.match(ln.rstrip('\n'))
    if not m:
        continue
    ea = int(m.group(1), 16); rest = m.group(2).strip()
    if not rest or rest.startswith(';'):
        continue
    if rest.endswith(':') or rest.startswith('.') or rest.split()[0].lower() in (
            'align', 'db', 'dw', 'dd', 'proc', 'endp', 'assume', 'public', 'extrn'):
        continue
    toks = rest.split(None, 1)
    mn = toks[0].lower()
    ops = toks[1].split(';')[0].strip() if len(toks) > 1 else ''
    insns.append((ea, mn, ops))
insns.sort()
idx_of = {ea: i for i, (ea, _, _) in enumerate(insns)}

def writes_reg(mn, ops, reg):
    dst = ops.split(',', 1)[0].strip().lower()
    if '[' in dst or ':' in dst:
        return False
    if mn in ('mov', 'movzx', 'movsx', 'lea', 'add', 'sub', 'and', 'or', 'xor', 'adc',
              'sbb', 'shl', 'shr', 'sar', 'rol', 'ror', 'inc', 'dec', 'neg', 'not',
              'bswap', 'pop', 'imul', 'xchg') or mn.startswith('set') or mn.startswith('cmov'):
        return dst in (reg, reg[0] + 'x', reg[0] + 'l', reg[0] + 'h')
    return False

# savelike: pending push of ebx/esi/edi, no prior write to that reg in function
savelike = set()
for r in rows:
    if not r['in_lst']:
        continue
    lo = int(r['scan_low'], 16)
    for p in r['push_rows']:
        if p['class'] != 'reg':
            continue
        reg = p['ops'].strip().lower()
        if reg not in ('ebx', 'esi', 'edi'):
            continue
        pea = int(p['ea'], 16)
        i = idx_of.get(pea)
        if i is None:
            continue
        prior = False
        for j in range(i - 1, -1, -1):
            ea, mn, ops = insns[j]
            if ea < lo:
                break
            if writes_reg(mn, ops, reg):
                prior = True
                break
        if not prior:
            savelike.add(r['spot_ea'])

# same-symbol signature groups for m_abs32 in .lst
def sig(r):
    return (r['pending_n'], r['ecx_written'], r['edx_written'])
by_sym = collections.defaultdict(list)
for r in rows:
    if r['form'] == 'call(m_abs32)' and r['in_lst'] and r['target'].get('symbolish'):
        by_sym[r['lst_ops'].strip()].append(r)
modal = {s: collections.Counter(sig(x) for x in v).most_common(1)[0][0] for s, v in by_sym.items()}
conf_symbols = {s for s, v in by_sym.items() if len({sig(x) for x in v}) > 1}
conf_sites = {r['spot_ea'] for s in conf_symbols for r in by_sym[s]}
outlier_sites = {r['spot_ea'] for s, v in by_sym.items() for r in v if sig(r) != modal[s]}

def rule(r):
    reasons = []
    if not r['in_lst']:
        return False, ['no_lst_context']
    if any(p['width'] != '4' for p in r['push_rows']):
        reasons.append('push_width_unknown')
    if r['pending_n'] > 16:
        reasons.append('push_gt16')
    if r['join_like']:
        reasons.append('cfg_join')
    if not r['ecx_written'] and r['func_ecx'] == 'yes' and not r['ecx_written_any']:
        reasons.append('ecx_inherited_never_written')
    if not r['edx_written'] and r['func_edx'] == 'yes' and not r['edx_written_any']:
        reasons.append('edx_inherited_never_written')
    if r['form'] == 'call(r32)' and r['target'].get('load') == 'inherited':
        reasons.append('target_inherited')
    if r['form'] == 'call(m_mem32)' and (r['target'].get('index') or not r['target'].get('vtable_like')):
        reasons.append('m_mem32_indexed_or_unknown')
    if r['form'] == 'call(m_ebp32)':
        reasons.append('stack_local_target')
    return (len(reasons) == 0), reasons

cols = ['spot_ea', 'func_ea', 'symbol', 'func_kind', 'form', 'pending_n',
        'stack_args_RA', 'ecx_arg_RA', 'edx_arg_RA', 'ruleA_auto', 'ruleA_reasons',
        'savelike_pending', 'symbol_conflict', 'import_modal_outlier',
        'rAplus_auto']
with open(f'{HERE}/rule.tsv', 'w', encoding='utf-8', newline='') as f:
    w = csv.writer(f, delimiter='\t')
    w.writerow(cols)
    for r in rows:
        ok, reasons = rule(r)
        ecx_arg = bool(r['ecx_written']) or 0
        edx_arg = bool(r['edx_written']) or 0
        rplus = ok and r['spot_ea'] not in conf_sites and r['spot_ea'] not in savelike
        w.writerow([r['spot_ea'], r['func_ea'], r['symbol'], r['func_kind'], r['form'],
                    r['pending_n'], r['pending_n'], int(ecx_arg), int(edx_arg),
                    int(ok), ';'.join(reasons), int(r['spot_ea'] in savelike),
                    int(r['spot_ea'] in conf_sites), int(r['spot_ea'] in outlier_sites),
                    int(rplus)])
print('rule.tsv rows', len(rows))
auto = sum(1 for r in rows if rule(r)[0])
print('R-A auto', auto, 'manual', len(rows) - auto)
print('R-A+ auto', sum(1 for r in rows if rule(r)[0] and r['spot_ea'] not in conf_sites and r['spot_ea'] not in savelike))
print('savelike', len(savelike), 'conflict sites', len(conf_sites), 'outlier', len(outlier_sites))
