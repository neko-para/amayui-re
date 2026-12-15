import fs from 'node:fs';import path from 'node:path';
const dir='.tmp/v13-wndproc/split8/on-repro'; const files=fs.readdirSync(dir).filter(f=>f.endsWith('.ll')).sort();
const want=['4EFA56','4EFA89','4EFB2E','4F1230','4F1275','505240','5069B9'].map(x=>'lift_cc_'+x);
const found=new Map();
for(const f of files){const lines=fs.readFileSync(path.join(dir,f),'utf8').split(/\r?\n/);let cur=null,start=0;for(let i=0;i<lines.length;i++){const m=lines[i].match(/^define\s+.*?@([A-Za-z0-9_$]+)\(/);if(m){cur=m[1];start=i;}if(cur&&lines[i].trim()==='}'){if(want.includes(cur)) found.set(cur,lines.slice(start,i+1));cur=null;}}}
for(const nm of want){const ls=found.get(nm); if(!ls){console.log(nm,'MISSING');continue;} const body=ls.join('\n'); const calls=[...body.matchAll(/call [^@]*@([A-Za-z0-9_$]+)/g)].map(m=>m[1]); console.log(nm,'lines='+ls.length,'fs52='+(body.match(/i64 52\b/g)||[]).length,'gs56='+(body.match(/i64 56\b/g)||[]).length,'calls='+[...new Set(calls)].join(',')); console.log('  fs contexts:', (body.match(/getelementptr i8, ptr %cpu, i64 5[26][^\n]*/g)||[]).slice(0,6).join(' | '));}
