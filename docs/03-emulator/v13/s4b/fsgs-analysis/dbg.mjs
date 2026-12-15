import fs from 'node:fs';
import path from 'node:path';
const dir='.tmp/v13-wndproc/split8/on-repro';
const files=fs.readdirSync(dir).filter(f=>f.endsWith('.ll')).sort();
let found=[]; let count=0;
for(const f of files){const txt=fs.readFileSync(path.join(dir,f),'utf8'); const lines=txt.split(/\r?\n/); let cur=null; for(let i=0;i<lines.length;i++){const m=lines[i].match(/^define\s+.*?@([A-Za-z0-9_$]+)\(/); if(m){cur=m[1]; if(cur.includes('45EAC0')) console.log(f,i+1,cur);} if(cur&&lines[i].trim()==='}'){cur=null; count++;}}}
console.log('closed functions',count);
