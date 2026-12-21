#!/usr/bin/env python3
"""Read-only helpers for the indirect target-resolution census.
- PE sections / import table (IAT) / read32
- IDA .lst parse (instructions, labels, data symbols, proc ranges)
- collapsed RANGE decode with ndisasm (cached in this dir)
No product files are read for writing; everything is analysis-only.
"""
import re, os, struct, pickle, subprocess, collections, concurrent.futures

ROOT = '/Users/nekosu/Documents/Projects/amayui-re'
PE_PATH = f'{ROOT}/corpus/assets/age/AGE.EXE__dumped.sectfix.EXE'
LST_PATH = f'{ROOT}/corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst'
GROUPS_PATH = f'{ROOT}/.tmp/age-abi-all/groups.tsv'
RANGES_PATH = f'{ROOT}/.tmp/age-abi-all/group-ranges.tsv'
HERE = f'{ROOT}/.tmp/age-codegen/target-resolution-census'

# ---------------- PE ----------------
class PE:
    def __init__(self, path):
        self.d = open(path, 'rb').read()
        pe = struct.unpack_from('<I', self.d, 0x3c)[0]
        self.pe = pe
        self.imgbase = struct.unpack_from('<I', self.d, pe + 24 + 28)[0]
        nsec = struct.unpack_from('<H', self.d, pe + 6)[0]
        opt = pe + 24
        so = opt + struct.unpack_from('<H', self.d, pe + 20)[0]
        self.secs = []
        for i in range(nsec):
            o = so + i * 40
            name = self.d[o:o+8].rstrip(b'\0').decode(errors='replace')
            vs, va, rs, ro = struct.unpack_from('<IIII', self.d, o+8)
            chars = struct.unpack_from('<I', self.d, o+36)[0]
            self.secs.append(dict(name=name, va=self.imgbase+va, vs=vs, raw=ro, rs=rs, chars=chars))
        # imports
        self.iat = {}          # VA -> (dll, symbol)
        self.import_protos = {}  # VA -> prototype text (from .lst data comments, loaded later)
        self.iat_slots = set()
        self._parse_imports()
    def _rva2off(self, rva):
        va = self.imgbase + rva
        for s in self.secs:
            if s['va'] <= va < s['va'] + max(s['vs'], s['rs']):
                return s['raw'] + (va - s['va'])
        return None
    def _cstr(self, off):
        e = self.d.find(b'\0', off)
        return self.d[off:e].decode('latin1')
    def _parse_imports(self):
        off = self._rva2off(0x1c1000)  # import directory (dd 1)
        if off is None:
            return
        i = 0
        while True:
            o = off + i*20
            oft, tds, fc, name_rva, ft = struct.unpack_from('<IIIII', self.d, o)
            if oft == 0 and name_rva == 0 and ft == 0:
                break
            dll = self._cstr(self._rva2off(name_rva))
            thunk_src = ft if oft == 0 else oft
            toff = self._rva2off(thunk_src)
            j = 0
            while True:
                val = struct.unpack_from('<I', self.d, toff + j*4)[0]
                if val == 0:
                    break
                if val & 0x80000000:
                    sym = '#' + str(val & 0xffff)
                else:
                    noff = self._rva2off(val) + 2
                    e = self.d.find(b'\0', noff)
                    sym = self.d[noff:e].decode('latin1')
                ia = self.imgbase + ft + j*4
                self.iat[ia] = (dll, sym)
                self.iat_slots.add(ia)
                j += 1
            i += 1
    def read32(self, va):
        for s in self.secs:
            if s['va'] <= va < s['va'] + max(s['vs'], s['rs']):
                if va < s['va'] + s['vs']:
                    o = s['raw'] + (va - s['va'])
                    if o + 4 <= len(self.d):
                        return struct.unpack_from('<I', self.d, o)[0]
        return None
    def section_of(self, va):
        for s in self.secs:
            if s['va'] <= va < s['va'] + max(s['vs'], s['rs']):
                return s['name'] or '<noname>', bool(s['chars'] & 0x80000000)  # writable
        return None, None

# ---------------- .lst ----------------
REG32 = {'eax','ebx','ecx','edx','esi','edi','ebp','esp'}
REG16 = {'ax','bx','cx','dx','si','di','bp','sp'}
REG8 = {'al','cl','dl','bl','ah','ch','dh','bh','spl','bpl','sil','dil'}
PREFIXES = {'rep','repe','repz','repne','repnz','lock'}
DIRECTIVES = {'align','db','dw','dd','dq','dt','dp','df','even','org','public','extrn','assume',
              'segment','ends','proc','endp','include','struct','struc','union','endm','macro',
              'local','label','bss','dseg','cseg','xseg','if','else','endif','ifdef','ifndef',
              'equ','textequ','catstr','substr','instr','size','type','lengthof','highword',
              'lowword','low','high','offset','seg','end'}
ADDR_RE = re.compile(r'^(?:\.text|poly):([0-9A-Fa-f]{8})(?:\s(.*))?$')
ANY_RE = re.compile(r'^([A-Za-z0-9_.$?@]+):([0-9A-Fa-f]{8})(?:\s(.*))?$')

def strip_size(o):
    o = o.strip()
    changed = True
    while changed:
        changed = False
        m = re.match(r'^(byte|word|dword|qword|tbyte|tword|xmmword|oword|mmword|large)\s+(?:ptr\s+)?', o, re.I)
        if m:
            o = o[m.end():].strip(); changed = True
            continue
    o = re.sub(r'^(short|near|far)\s+', '', o, flags=re.I)
    return o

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

def hexval(t):
    t = t.strip()
    neg = t.startswith('-')
    if neg:
        t = t[1:]
    if t.lower().endswith('h'):
        v = int(t[:-1], 16)
    elif t.lower().startswith('0x'):
        v = int(t, 16)
    else:
        v = int(t)
    return -v if neg else v

def parse_int(t):
    t = t.strip()
    try:
        return hexval(t)
    except Exception:
        return None

def parse_proc_line(rest):
    """Return ('proc', name, start?) or ('endp',) or None."""
    pbody = rest.split(';')[0].rstrip()
    if not pbody:
        return None
    low = pbody.lower()
    m = re.match(r'^(.*?)\s+proc(?:\s+(?:near|far))?$', pbody, re.I)
    if m:
        name = m.group(1).strip()
        first = name.split()[0].lower() if name else ''
        if first in {'push','mov','lea','call','jmp','cmp','test','add','sub','xor','and','or','pop','ret','retn','nop','int3','imul','div','idiv'}:
            return None
        return ('proc', name)
    m = re.match(r'^(.*?)\s+endp$', pbody, re.I)
    if m:
        return ('endp',)
    return None

def parse_lst():
    """Parse .lst into instructions, labels, data symbols, procs."""
    pe = PE(PE_PATH)
    insns = {}            # ea -> dict(mn, ops, prefix, src='lst')
    labels = {}           # ea -> name
    data_syms = {}        # name -> ea
    data_at = {}          # ea -> (name, text, rest)
    procs = []            # [start, endp, name]
    code_syms = {}        # name -> ea
    skip = collections.Counter()
    data_comments = collections.defaultdict(list)
    for ln in open(LST_PATH, encoding='utf-8', errors='replace'):
        ln = ln.rstrip('\n')
        m = ADDR_RE.match(ln)
        if m:
            ea = int(m.group(1), 16)
            rest = (m.group(2) or '').strip()
            if not rest:
                continue
            if rest.startswith(';'):
                continue
            pbody = rest.split(';')[0].rstrip()
            if pbody.endswith(':'):
                name = pbody[:-1].strip().split()[0] if pbody[:-1].strip() else ''
                if name:
                    labels[ea] = name
                    code_syms[name] = ea
                continue
            pr = parse_proc_line(rest)
            if pr:
                if pr[0] == 'proc':
                    procs.append([ea, None, pr[1]])
                    code_syms[pr[1]] = ea
                else:
                    if procs and procs[-1][1] is None:
                        procs[-1][1] = ea
                continue
            low = pbody.lower()
            if pbody.startswith('.') or ' segment ' in low or low.endswith(' segment') or ' ends' in low:
                skip['segment/directive'] += 1
                continue
            toks = pbody.split()
            if not toks:
                continue
            tok = toks[0]
            if '=' in tok or tok.lower() in DIRECTIVES:
                skip['dir'] += 1
                continue
            if len(toks) >= 2 and toks[1].lower() in {'db','dw','dd','dq','dt','dp','df'}:
                skip['data'] += 1
                continue
            rest2 = pbody
            prefixes = []
            while tok.lower() in PREFIXES and len(toks) > 1:
                prefixes.append(tok.lower())
                rest2 = rest2[rest2.find(tok)+len(tok):].strip()
                toks = rest2.split()
                tok = toks[0]
            if tok.lower() in DIRECTIVES:
                skip[tok.lower()] += 1
                continue
            parts = rest2.split(None, 1)
            mn = parts[0].lower()
            ops = parts[1].strip() if len(parts) > 1 else ''
            if ea not in insns:
                insns[ea] = dict(ea=ea, mn=mn, ops=ops, prefix=' '.join(prefixes), src='lst')
            continue
        m2 = ANY_RE.match(ln)
        if m2:
            seg, ea_s, rest = m2.group(1), m2.group(2), (m2.group(3) or '').strip()
            ea = int(ea_s, 16)
            if not rest or rest.startswith(';'):
                if rest.startswith(';'):
                    data_comments[ea].append(rest[1:].strip())
                continue
            body = rest.split(';')[0].rstrip()
            if body.endswith(':'):
                name = body[:-1].strip()
                if name:
                    labels.setdefault(ea, name)
                    code_syms.setdefault(name, ea)
                continue
            toks = body.split()
            if len(toks) >= 2 and toks[1].lower() in {'db','dw','dd','dq','dt','dp','df'}:
                name = toks[0]
                data_syms[name] = ea
                data_at[ea] = (name, toks[1], ' '.join(toks[2:]))
                # parse prototype comment from the raw line text after ';'
                semi = rest.find(';')
                comment = rest[semi+1:].strip() if semi >= 0 else ''
                if comment:
                    data_comments[ea].append(comment)
            continue
    for ea, comments in data_comments.items():
        for comment in comments:
            if re.search(r'\(\s*(?:__\w+\s+)?\*', comment):
                pe.import_protos[ea] = comment
                break
    return dict(pe=pe, insns=insns, labels=labels, data_syms=data_syms, data_at=data_at,
                procs=procs, code_syms=code_syms, skip=skip, data_comments=data_comments)

def parse_ndisasm(line, base=0):
    m = re.match(r'^([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]+)\s+(.*)$', line)
    if not m:
        return None
    ea = int(m.group(1), 16)
    text = m.group(3).strip()
    toks = text.split(None, 1)
    if not toks:
        return None
    word = toks[0].lower()
    rest = toks[1] if len(toks) > 1 else ''
    if word in ('db','dw','dd','dq'):
        return None
    prefixes = []
    while word in PREFIXES and rest:
        prefixes.append(word)
        t2 = rest.split(None, 1)
        word = t2[0].lower()
        rest = t2[1] if len(t2) > 1 else ''
    if word in ('db','dw','dd','dq'):
        return None
    return dict(ea=ea, mn=word, ops=rest, prefix=' '.join(prefixes), src='ndisasm')

def load_groups_and_ranges():
    groups = {}
    with open(GROUPS_PATH, encoding='utf-8') as f:
        f.readline()
        for ln in f:
            p = ln.rstrip('\n').split('\t')
            if len(p) >= 6:
                groups[int(p[0], 16)] = dict(ea=int(p[0],16), name=p[1], kind=p[2],
                                             static=int(p[3]), parent=p[4], owner=p[5])
    ranges = collections.defaultdict(list)
    insn_eas = collections.defaultdict(set)
    with open(RANGES_PATH, encoding='utf-8') as f:
        f.readline()
        for ln in f:
            p = ln.rstrip('\n').split('\t')
            if len(p) < 4:
                continue
            if p[0] == 'RANGE':
                ranges[int(p[1],16)].append((int(p[2],16), int(p[3],16)))
            elif p[0] == 'INSN':
                insn_eas[int(p[1],16)].add(int(p[2],16))
    return groups, ranges, insn_eas

def decode_ranges(pe, ranges, cache_path):
    """Decode RANGE bytes with ndisasm; cache parsed instruction list per (group,b,e)."""
    if os.path.exists(cache_path):
        try:
            cached = pickle.load(open(cache_path, 'rb'))
            if cached.get('ranges') == [(g,b,e) for g,rs in ranges.items() for b,e in rs]:
                return cached['insns']
        except Exception:
            pass
    jobs = [(g,b,e) for g,rs in ranges.items() for b,e in rs]
    def ea2off(ea):
        for s in pe.secs:
            if s['va'] <= ea < s['va'] + max(s['vs'], s['rs']):
                return s['raw'] + (ea - s['va'])
        return None
    def dec(job):
        g,b,e = job
        off = ea2off(b)
        code = pe.d[off:off+(e-b)] if off is not None else b''
        try:
            r = subprocess.run(['/opt/homebrew/bin/ndisasm','-b','32','-o',hex(b),'-'],
                               input=code, capture_output=True, timeout=60)
            out = r.stdout.decode('latin1', errors='replace')
        except Exception:
            out = ''
        recs = []
        for ln in out.splitlines():
            d = parse_ndisasm(ln)
            if d:
                recs.append(d)
        return (g,b,e), recs
    insns = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
        for (g,b,e), recs in ex.map(dec, jobs):
            for d in recs:
                insns.setdefault(d['ea'], d)
    pickle.dump({'ranges': jobs, 'insns': insns}, open(cache_path, 'wb'))
    return insns

# ---------------- group instruction sets ----------------
def build_function_insns(lst, groups, ranges, insn_eas, ndisasm_insns):
    """Return group_ea -> sorted list of instruction dicts.
    Expanded proc bodies come from .lst proc ranges; chunks from explicit INSN;
    collapsed ranges from ndisasm. ndisasm is only used for EAs not in .lst."""
    # proc ranges by start, map to group_ea (proc name start)
    proc_ranges = []
    for start, endp, name in lst['procs']:
        if endp is not None:
            proc_ranges.append((start, endp+1))
    proc_ranges.sort()
    import bisect
    starts = [r[0] for r in proc_ranges]
    # explicit INSN mapping group -> eas
    explicit = {}
    for g, eas in insn_eas.items():
        for ea in eas:
            explicit[ea] = g
    all_insns = dict(ndisasm_insns)
    all_insns.update(lst['insns'])   # .lst wins for overlaps
    by_group = collections.defaultdict(dict)
    for ea, d in all_insns.items():
        g = explicit.get(ea)
        if g is not None:
            by_group[g][ea] = d
            continue
        if d.get('src') == 'lst':
            i = bisect.bisect_right(starts, ea) - 1
            if i >= 0 and proc_ranges[i][0] <= ea < proc_ranges[i][1]:
                by_group[proc_ranges[i][0]][ea] = d
                continue
        # RANGE attribution (collapsed bodies and collapsed chunks of proc groups)
        for gg, rs in ranges.items():
            if any(b <= ea < e for b, e in rs):
                by_group[gg][ea] = d
                break
    return {g: [d for _, d in sorted(v.items())] for g, v in by_group.items()}

# ---------------- operand parsing ----------------
class Operand:
    __slots__ = ('kind','reg','base','index','scale','disp','abs','seg','sym','imm','offset','raw')
    def __init__(self):
        self.kind = 'none'; self.reg = None; self.base = None; self.index = None
        self.scale = 1; self.disp = 0; self.abs = None; self.seg = None
        self.sym = None; self.imm = None; self.offset = False; self.raw = ''
    def __repr__(self):
        return f'Operand({self.kind},raw={self.raw!r})'

def _classify_reg_token(t):
    t = t.lower()
    if t in REG32: return 'r32'
    if t in REG16: return 'r16'
    if t in REG8: return 'r8'
    return None

def parse_operand_simple(text, lst, pe, for_imm_bare=False):
    """Parse an operand for the subset we need. lst may be None for ndisasm."""
    o = Operand(); o.raw = text.strip()
    s = strip_size(text.strip())
    if not s:
        return o
    # segment prefix
    m = re.match(r'^(fs|gs|cs|ds|es|ss):\s*(.*)$', s, re.I)
    if m:
        o.seg = m.group(1).lower(); s = m.group(2).strip()
    # immediate offset / bare symbol
    if '[' not in s:
        low = s.lower()
        if low.startswith('offset '):
            o.kind = 'imm'; o.offset = True
            sym = s[7:].strip()
            o.sym = sym
            o.imm = resolve_symbol(sym, lst, pe)
            return o
        if low in REG32 or low in REG16 or low in REG8:
            o.kind = 'reg'; o.reg = low
            return o
        sym = s.strip()
        if re.match(r'^[A-Za-z_?$@.][\w?$@.]*$', sym):
            addr = resolve_symbol(sym, lst, pe)
            # bare data symbol in mov = absolute memory load (IDA style)
            if addr is not None and lst is not None and is_data_symbol(sym, lst, pe):
                o.kind = 'mem'; o.abs = addr; o.sym = sym
                return o
            o.sym = sym; o.imm = addr
            o.kind = 'imm'
            return o
        v = parse_int(s)
        if v is not None:
            o.kind = 'imm'; o.imm = v
        else:
            o.kind = 'other'
        return o
    # memory operand
    o.kind = 'mem'
    inner = s[s.find('[')+1:s.rfind(']')]
    # split on + / - keeping sign
    toks = re.findall(r'[+-]?[^+-]+', inner.replace(' ', ''))
    for t in toks:
        t = t.strip()
        if not t:
            continue
        sign = -1 if t.startswith('-') else 1
        body = t[1:] if t[0] in '+-' else t
        low = body.lower()
        # var_ / arg_ (IDA frame names)
        m = re.match(r'^(var|arg)_([0-9A-Fa-f]+)$', body)
        if m:
            v = int(m.group(2), 16)
            if m.group(1) == 'var':
                o.disp += -v
            else:
                o.disp += 8 + v
            continue
        if '*' in body:
            a, b = body.split('*', 1)
            lowa = a.lower()
            if lowa in REG32:
                if o.index is None:
                    o.index = lowa
                o.scale = parse_int(b) or 1
            continue
        if low in REG32:
            if o.base is None:
                o.base = low
            elif o.index is None:
                o.index = low
            continue
        if low in REG16 or low in REG8:
            # 16-bit addressing or low reg; conservatively treat as base/index
            if o.base is None:
                o.base = low
            continue
        # immediate
        v = parse_int(body)
        if v is not None:
            o.disp += sign * v
            continue
        # symbol inside brackets
        addr = resolve_symbol(body, lst, pe)
        if addr is not None:
            o.disp += sign * addr
            o.sym = body
            continue
        # unknown token
        o.sym = body
    return o

def is_data_symbol(name, lst, pe):
    if name in lst['data_syms']:
        return True
    if name in lst['code_syms']:
        return False
    # import names
    for va, (dll, sym) in pe.iat.items():
        if sym == name:
            return True
    return False

def resolve_symbol(name, lst, pe):
    if lst is not None:
        if name in lst['data_syms']:
            return lst['data_syms'][name]
        if name in lst['code_syms']:
            return lst['code_syms'][name]
    m = re.match(r'^(?:loc|sub|def|j|lloc|locret|byte|word|dword|qword|off|unk|stru|flt|dbl|tbyte|nmemb)4?_?([0-9A-Fa-f]{4,8})$', name)
    if m:
        return int(m.group(1), 16)
    m = re.match(r'^(?:loc|sub|def|j|lloc|locret|byte|word|dword|qword|off|unk)4?_([0-9A-Fa-f]{4,8})', name)
    if m:
        return int(m.group(1), 16)
    # import name
    for va, (dll, sym) in pe.iat.items():
        if sym == name:
            return va
    return None
