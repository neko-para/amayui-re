#!/usr/bin/env python3
"""Summarize sites.tsv for the indirect target-resolution census (read-only)."""
import sys, os, csv, collections, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common
HERE = os.path.dirname(os.path.abspath(__file__))
rows = list(csv.DictReader(open(os.path.join(HERE, 'sites.tsv'), encoding='utf-8'), delimiter='\t'))

def nf(rs):
    return len({r['func_ea'] for r in rs})

def reliable(note):
    return not any(k in note for k in ('pending incomplete at join','save-like pending','call at block head','push width'))

print('sites', len(rows), 'funcs', nf(rows))
print('\n# class x form')
for cls in 'ABCDEF':
    rs = [r for r in rows if r['target_class'] == cls]
    print(cls, len(rs), 'funcs', nf(rs), 'auto', sum(1 for r in rs if r['status']=='auto_inferred'),
          'manual', sum(1 for r in rs if r['status']!='auto_inferred'),
          'forms', dict(collections.Counter(r['form'] for r in rs)))
print('\n# class x status')
print(collections.Counter((r['status'], r['target_class']) for r in rows))
print('\n# r32 direct writers')
r32 = [r for r in rows if r['form']=='call(r32)']
print(collections.Counter(r['direct_kind'] for r in r32))
print('base roots for mov_mem_base', collections.Counter(r['base_root'] for r in r32 if r['direct_kind']=='mov_mem_base'))
print('base regs', collections.Counter(r['tgt_base_reg'] for r in r32))
print('disp zero/nonzero', collections.Counter(('0' if r['tgt_disp'] in ('0','') else 'nz') for r in r32 if r['direct_kind']=='mov_mem_base'))
print('r32 root', collections.Counter(r['root_kind'] for r in r32))
print('\n# refs')
print('in_lst', collections.Counter(r['in_lst'] for r in rows), 'missing by kind', collections.Counter(r['func_kind'] for r in rows if r['in_lst']=='False'))
print('\n# A')
for r in rows:
    if r['target_class']=='A':
        print(r['call_ea'], r['form'], r['symbol'], '->', r['target_ea'], r['target_symbol'],
              'targetABI', r['target_ecx'], r['target_edx'], r['target_stack_n'],
              'src', r['target_abi_source'], 'site', r['existing_ecx'], r['existing_edx'], r['existing_stack_args'],
              'verdict', r['ra_verdict'], 'cons', r['consistency'])
print('\n# B')
B = [r for r in rows if r['target_class']=='B']
print('B sites', len(B), 'funcs', nf(B), 'imports', len({r['target_import_symbol'] for r in B}),
      'dlls', collections.Counter(r['target_import_dll'] for r in B))
print('top imports', collections.Counter(r['target_import_symbol'] for r in B).most_common(12))
print('with proto', sum(1 for r in B if r['proto_nargs']), 'no proto', sum(1 for r in B if not r['proto_nargs']))
print('b_stack', collections.Counter(r['b_stack'] for r in B))
print('b_reg', collections.Counter(r['b_reg'] for r in B))
print('B existing reg extra', sum(1 for r in B if r['existing_ecx']!='0' or r['existing_edx']!='0'),
      'ok', sum(1 for r in B if r['existing_ecx']=='0' and r['existing_edx']=='0'))
print('B strict-scan reg extra', sum(1 for r in B if r['site_ecx_explicit']=='1' or r['site_edx_explicit']=='1'),
      'ok', sum(1 for r in B if r['site_ecx_explicit']=='0' and r['site_edx_explicit']=='0'))
print('B difference', sum(1 for r in B if (r['existing_ecx']!='0' or r['existing_edx']!='0') != (r['site_ecx_explicit']=='1' or r['site_edx_explicit']=='1')))
print('B auto verdict', collections.Counter(r['ra_verdict'] for r in B if r['status']=='auto_inferred'))
print('B manual stack ok & reliable broad', sum(1 for r in B if r['status']!='auto_inferred' and r['b_stack']=='ok' and reliable(r['note'])))
print('B manual stack ok & reliable broad + varargs', sum(1 for r in B if r['status']!='auto_inferred' and r['b_stack'] in ('ok','unknown-varargs') and reliable(r['note'])))
print('B all stack ok & reliable broad', sum(1 for r in B if r['b_stack']=='ok' and reliable(r['note'])))
print('\n# conflict slots')
mabs=[r for r in rows if r['form']=='call(m_abs32)']
byslot=collections.defaultdict(list)
for r in mabs: byslot[r['slot']].append(r)
conf=[(s,rs) for s,rs in byslot.items() if len({(r['existing_ecx'],r['existing_edx'],r['existing_stack_args']) for r in rs})>1]
allc=[r for s,rs in conf for r in rs]
print('conflict slots', len(conf), 'sites', len(allc), 'classes', collections.Counter(r['target_class'] for r in allc))
print('conflict B stack ok reliable broad', sum(1 for r in allc if r['target_class']=='B' and r['b_stack']=='ok' and reliable(r['note'])))
print('conflict pure approx', sum(1 for r in allc if r['status']!='auto_inferred' and 'signature conflict' in r['note'] and not any(k in r['note'] for k in ['ecx inherited','edx inherited','target register','pending incomplete','save-like','call at block head','frame_slot','target memory read'])))
print('\n# E')
E=[r for r in rows if r['target_class']=='E']
print('E', len(E), 'funcs', nf(E), 'forms', collections.Counter(r['form'] for r in E))
print('E base roots', collections.Counter(r['base_root'] for r in E).most_common(15))
print('E root slots nonzero', sum(1 for r in E if r['root_slot'] and r['root_slot']!='0x0'),
      'root0', sum(1 for r in E if r['root_slot']=='0x0'))
print('E deep', collections.Counter(r['deep_class'] for r in E))
print('\n# F')
F=[r for r in rows if r['target_class']=='F']
print('F', len(F), 'funcs', nf(F), 'forms', collections.Counter(r['form'] for r in F))
print('F roots', collections.Counter(r['root_kind'] for r in F))
print('\n# R-A+ auto')
auto=[r for r in rows if r['status']=='auto_inferred']
print('auto', len(auto), 'verdict', collections.Counter(r['ra_verdict'] for r in auto))
print('auto by class/verdict', collections.Counter((r['target_class'], r['ra_verdict']) for r in auto))
print('\n# slots')
withslot=[r for r in rows if r['slot']]
print('sites with slot', len(withslot), 'distinct', len({r['slot'] for r in withslot}),
      'sections', collections.Counter(r['slot_section'] for r in withslot),
      'writable', collections.Counter(r['slot_writable'] for r in withslot))
by=collections.defaultdict(set)
for r in withslot:
    if r['target_class']=='B': t=('B',r['target_import_dll'],r['target_import_symbol'])
    elif r['target_class']=='A': t=('A',r['target_ea'])
    elif r['target_class']=='C': t=('C',r['target_ea'])
    else: t=(r['target_class'],)
    by[r['slot']].add(t)
print('slots with multiple targets', sum(1 for s,v in by.items() if len(v)>1))
print('manual total', sum(1 for r in rows if r['status']!='auto_inferred'))
