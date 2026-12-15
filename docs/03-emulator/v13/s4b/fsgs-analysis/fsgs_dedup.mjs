import fs from 'node:fs';
const p=JSON.parse(fs.readFileSync('.tmp/v13-s4b/fsgs_profile.json','utf8'));
const m=new Map();
for(const e of p){ if(!e.fs.length) continue; const k=e.funcStart||e.root; if(!m.has(k)) m.set(k,{read:0,weax:0,wecx:0,other:0,roots:[]}); const x=m.get(k); for(const f of e.fs){ if(f.dir==='read')x.read++; else if(f.dir==='write'&&/eax/.test(f.ops))x.weax++; else if(f.dir==='write'&&/ecx/.test(f.ops))x.wecx++; else x.other++; } x.roots.push(e.root);}
let R={read:0,weax:0,wecx:0,other:0};
for(const [k,x] of m){ for(const q of Object.keys(R)) R[q]+=x[q]; }
console.log('unique funcs with fs',m.size, R);
console.log('unique funcs with write ecx >1:', [...m.values()].filter(x=>x.wecx>1).length, 'max writeEcx', Math.max(...[...m.values()].map(x=>x.wecx)));
console.log('unique funcs with extra other forms:', [...m.values()].filter(x=>x.other>0).length);
// list 234? roots mapped to same function
console.log('roots per func >1:', [...m.entries()].filter(([k,x])=>x.roots.length>1).map(([k,x])=>k+':'+x.roots.labels).slice(0,3));
