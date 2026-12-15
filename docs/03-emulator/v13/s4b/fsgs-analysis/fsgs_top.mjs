import fs from 'node:fs';import path from 'node:path';
const prof=JSON.parse(fs.readFileSync('.tmp/v13-s4b/fsgs_profile.json','utf8'));
const dir='.tmp/v13-wndproc/split8/on-repro'; const files=fs.readdirSync(dir).filter(f=>f.endsWith('.ll')).sort(); const sizes=new Map();
for(const f of files){const lines=fs.readFileSync(path.join(dir,f),'utf8').split(/\r?\n/);let cur=null,start=0;for(let i=0;i<lines.length;i++){const m=lines[i].match(/^define\s+.*?@([A-Za-z0-9_$]+)\(/);if(m){cur=m[1];start=i;}if(cur&&lines[i].trim()==='}'){sizes.set(cur,lines.slice(start,i+1).join('\n').length);cur=null;}}}
const rows=prof.map(p=>{const ea=p.root.replace('0x','').replace(/^0+/,'');const o=sizes.get('lift_cc_'+ea)||0;const c=p.cats||{};return {root:p.root,o,x87:c.x87||0,div:c.div||0,seg:c.seg||0,ind:c.indirectCall||0,fsN:p.fs.length};});
rows.sort((a,b)=>b.o-a.o);
console.log(rows.slice(0,15).map(r=>`${r.root} old=${r.o} x87=${r.x87} div=${r.div} seg=${r.seg} ind=${r.ind} fsN=${r.fsN}`).join('\n'));
const noXD=rows.filter(r=>!r.x87&&!r.div);
console.log('no x87/div count',noXD.length,'old sum',noXD.reduce((a,b)=>a+b.o,0));
console.log('top5 noXD sum',noXD.slice(0,5).reduce((a,b)=>a+b.o,0));
// unique function count
const uniq=new Set(prof.map(p=>p.funcStart||p.root)); console.log('unique funcs/roots',uniq.size);
