import fs from 'node:fs';
const log = fs.readFileSync('docs/03-emulator/v13/split8/logs/on-repro-gen.log','utf8');
const roots = [];
for (const line of log.split(/\r?\n/)) {
  const m = line.match(/skip 0x([0-9A-Fa-f]{6,8}) proto-dabi: fs:\/gs:/);
  if (m) roots.push(parseInt(m[1],16));
}
const lstPath = 'corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst';
const lst = fs.readFileSync(lstPath,'utf8').split(/\r?\n/);
const procs = [], endps = [];
const startByEa = new Map(), lineByEaFirst = new Map();
for (let i=0;i<lst.length;i++) {
  const m = lst[i].match(/^\.text:([0-9A-F]{8})/);
  if (m) { const ea=parseInt(m[1],16); if(!lineByEaFirst.has(ea)) lineByEaFirst.set(ea,i); }
  const p = lst[i].match(/^\.text:([0-9A-F]{8}) (\S+) proc near/);
  if (p) { const ea=parseInt(p[1],16); procs.push({ea, name:p[2], line:i}); startByEa.set(ea,i); }
  if (/^\.text:[0-9A-F]{8} \S+ endp\s*$/.test(lst[i])) endps.push(i);
}
function nextEndp(startLine){ let lo=0,hi=endps.length-1,best=endps.length-1; while(lo<=hi){const mid=(lo+hi)>>1; if(endps[mid]>=startLine){best=mid;hi=mid-1;}else lo=mid+1;} return endps[best]; }
function enclosing(root) {
  if (startByEa.has(root)) { const s=startByEa.get(root); return {kind:'proc', rootStart:root, startLine:s, endLine:nextEndp(s)}; }
  const line = lineByEaFirst.get(root);
  if (line === undefined) return {kind:'notfound'};
  if (/COLLAPSED FUNCTION/.test(lst[line])) return {kind:'collapsed', line, name:(lst[line].match(/COLLAPSED FUNCTION (\S+)/)||[])[1]};
  let lo=0,hi=procs.length-1,best=-1;
  while(lo<=hi){const mid=(lo+hi)>>1;if(procs[mid].line<=line){best=mid;lo=mid+1;}else hi=mid-1;}
  if (best<0) return {kind:'no-proc', line};
  const st=procs[best]; const end=nextEndp(st.line);
  if (line > end) return {kind:'outside', line, start:st.ea};
  return {kind:'interior', rootStart:st.ea, startLine:st.line, endLine:end};
}
const x87 = /^(fld|fst|fstp|fild|fist|fistp|fadd|fsub|fmul|fdiv|fcom|fcomp|fxch|fnstsw|fstsw|fldcw|fnstcw|fstcw|fwait|finit|fninit|fsave|fnsave|frstor|fldz|fld1|fldpi|fldl2e|fldl2t|fldlg2|fldln2|fabs|fchs|fsqrt|fsin|fcos|fptan|fpatan|f2xm1|fyl2x|fyl2xp1|fprem|fprem1|fscale|fxtract|fbld|fbstp|ffree|fdecstp|fincstp|fnop|fcmove|fcmovne|fcmovb|fcmovbe|fcmovnb|fcmovnbe|fcmovu|fcmovnu|fucom|fucomp|fucompp|fcompp|fcomi|fcomip|fucomi|fucomip)\b/;
const sse = /^(movaps|movups|movss|movsd|movlps|movhps|movlhps|movhlps|movd|movq|addss|addps|addsd|addpd|subss|subps|subsd|subpd|mulss|mulps|mulsd|mulpd|divss|divps|divsd|divpd|maxss|minss|sqrtss|sqrtsd|rcpss|rsqrtss|xorps|pxor|andps|andnps|orps|shufps|unpcklps|unpckhps|cvtsi2ss|cvtsi2sd|cvttss2si|cvttsd2si|cvtss2si|cvtsd2si|comiss|comisd|ucomiss|ucomisd|ldmxcsr|stmxcsr|prefetcht0|prefetcht1|prefetcht2|prefetchnta|sfence|lfence|mfence|emms|movntps|movntq|movdqa|movdqu|paddb|paddw|paddd|paddq|psubb|psubw|psubd|psubq|pmullw|pmulhw|pmulld|psllw|pslld|psllq|psrlw|psrld|psrlq|pand|pandn|por|punpcklbw|punpcklwd|punpckldq|packsswb|packuswb|pcmpgtb|pcmpgtw|pcmpgtd|pcmpeqb|pcmpeqw|pcmpeqd|pinsrw|pextrw|pmovmskb|pmaxsw|pminsw|pmulhuw|psadbw|movntdq|movnti|maskmovdqu|clflush)\b/;
const segReg = /(?:^|[,\s])(cs|ds|es|fs|gs|ss)(?=$|[,\s;])/;
const cats = {x87:0,sse:0,div:0,atomic:0,seg:0,shiftmem:0,indirectCall:0};
const perRoot = [];
const siteForms = [];
for (const root of roots) {
  const enc = enclosing(root);
  if (!enc || enc.kind === 'collapsed' || enc.kind === 'notfound' || enc.kind === 'no-proc' || enc.kind==='outside') { perRoot.push({root, enc, cats:null, fs:[]}); continue; }
  const lines = lst.slice(enc.startLine, enc.endLine+1);
  const e = {x87:0,sse:0,div:0,atomic:0,seg:0,shiftmem:0,indirectCall:0,lock:0,cmpxchg:0,xchgmem:0};
  const fsforms = [];
  for (const l of lines) {
    const im = l.match(/^\.text:[0-9A-F]{8}\s+([a-z][a-z0-9]*)\s*(.*)$/);
    if (!im) continue;
    const mn = im[1], ops = im[2].replace(/;.*$/,'').trim();
    if (x87.test(mn)) e.x87++;
    if (sse.test(mn)) e.sse++;
    if (/^(div|idiv)$/.test(mn)) e.div++;
    if (/^lock$/.test(mn)) { e.atomic++; e.lock++; }
    if (/^(cmpxchg|cmpxchg8b|xadd)$/.test(mn)) { e.atomic++; e.cmpxchg++; }
    if (mn==='xchg' && /\[/.test(ops)) { e.atomic++; e.xchgmem++; }
    if (segReg.test(ops) && !/\b(fs|gs):/.test(ops)) e.seg++;
    if (/^(shl|shr|sal|sar|rol|ror|rcl|rcr)$/.test(mn) && /\[/.test(ops) && /\bcl\b/.test(ops)) e.shiftmem++;
    if (mn==='call') {
      const op0 = ops.split(',')[0].trim();
      if (/^\[|^e?[abcd]x$|^e?[sd]i$|^e?[sb]p$/.test(op0)) e.indirectCall++;
    }
    if (/\b(fs|gs):/.test(ops)) {
      const seg = /fs:/.test(ops) ? 'fs' : 'gs';
      const off = (ops.match(new RegExp(seg+':([^\\s,\\]]*)'))||[])[1]||'';
      const isZero = /^(0h?|0)$/i.test(off);
      const dest = ops.split(',')[0].trim();
      const dir = mn==='mov' ? (dest.includes(seg+':') ? 'write' : 'read') : 'other';
      const form = {seg, off:isZero?'0':off, isZero, mn, ops:ops.replace(/\s+/g,' '), dir};
      fsforms.push(form); siteForms.push({root, ...form});
    }
  }
  perRoot.push({root, enc, cats:e, fs:fsforms});
  for (const k of Object.keys(cats)) if (e[k]>0) cats[k]++;
}
const collapsed = perRoot.filter(p=>!p.cats);
console.log('roots', roots.length, 'proc', perRoot.filter(p=>p.enc.kind==='proc').length, 'interior', perRoot.filter(p=>p.enc.kind==='interior').length, 'collapsed/other', collapsed.length);
console.log('collapsed/other:', collapsed.map(p=>'0x'+p.root.toString(16).toUpperCase().padStart(8,'0')+' '+p.enc.kind+' '+(p.enc.name||'')).join('; '));
console.log('roots with other blocker category:', JSON.stringify(cats));
console.log('roots with all fs/gs forms fs:0:', perRoot.filter(p=>p.fs && p.fs.length && p.fs.every(f=>f.seg==='fs'&&f.isZero)).length);
console.log('roots with any fs forms:', perRoot.filter(p=>p.fs && p.fs.length).length);
console.log('roots with any gs:', perRoot.filter(p=>p.fs && p.fs.some(f=>f.seg==='gs')).length);
console.log('roots with non-zero fs/gs offset:', perRoot.filter(p=>p.fs && p.fs.some(f=>!f.isZero)).length);
console.log('roots with fs/gs write:', perRoot.filter(p=>p.fs && p.fs.some(f=>f.dir==='write')).length);
console.log('roots with fs/gs other mnemonic:', perRoot.filter(p=>p.fs && p.fs.some(f=>f.dir==='other')).length);
console.log('distinct fs/gs forms:');
const agg=new Map();
for (const s of siteForms){const k=s.seg+' '+(s.isZero?'0':s.off)+' '+s.mn+' '+s.dir+' ['+s.ops+']';agg.set(k,(agg.get(k)||0)+1);}
for (const [k,v] of [...agg].sort((a,b)=>b[1]-a[1])) console.log(v,k);
const breakdown={}; for(const p of perRoot){if(!p.cats)continue; for(const [k,v] of Object.entries(p.cats)) if(v>0) breakdown[k]=(breakdown[k]||0)+1;} console.log('roots with any scanned other category:', perRoot.filter(p=>p.cats && Object.values(p.cats).some(v=>v>0)).length, 'breakdown:',JSON.stringify(breakdown));
const onlyFS = perRoot.filter(p=>p.cats && !p.cats.x87 && !p.cats.sse && !p.cats.div && !p.cats.atomic && !p.cats.shiftmem && !p.cats.seg);
console.log('roots with only fs/gs (no x87/SSE/div/atomic/shiftmem/seg):', onlyFS.length);
const onlyFS_allno = perRoot.filter(p=>p.cats && Object.values(p.cats).every(v=>v===0));
console.log('roots with all scanned categories zero:', onlyFS_allno.length);
fs.writeFileSync('.tmp/v13-s4b/fsgs_profile.json', JSON.stringify(perRoot.map(p=>({root:'0x'+p.root.toString(16).toUpperCase().padStart(8,'0'),kind:p.enc.kind,funcStart:p.enc.rootStart?('0x'+p.enc.rootStart.toString(16).toUpperCase().padStart(8,'0')):null,cats:p.cats,fs:p.fs})), null, 1));
