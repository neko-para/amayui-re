import fs from 'node:fs';
const p=JSON.parse(fs.readFileSync('.tmp/v13-s4b/fsgs_profile.json','utf8'));
const seen=new Set(); let R={read:0,weax:0,wecx:0,other:0}; let funcs=0; let multi=0;
for(const e of p){ if(!e.fs.length) continue; const k=e.funcStart||e.root; if(seen.has(k)) continue; seen.add(k); funcs++; let w=0; for(const f of e.fs){ if(f.dir==='read')R.read++; else if(f.dir==='write'&&/eax/.test(f.ops))R.weax++; else if(f.dir==='write'&&/ecx/.test(f.ops)){R.wecx++;w++;} else R.other++; } if(w>1)multi++; }
console.log('unique funcs',funcs, R, 'funcs with >1 write ecx', multi);
