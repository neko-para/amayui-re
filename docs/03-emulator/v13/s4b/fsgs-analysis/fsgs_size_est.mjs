import fs from 'node:fs';
import path from 'node:path';
const dir='.tmp/v13-wndproc/split8/on-repro';
const files=fs.readdirSync(dir).filter(f=>f.endsWith('.ll')).sort();
const log=fs.readFileSync('docs/03-emulator/v13/split8/logs/on-repro-gen.log','utf8');
const skip=[];
for(const line of log.split(/\r?\n/)){const m=line.match(/skip 0x([0-9A-Fa-f]{6,8}) proto-dabi: fs:\/gs:/);if(m)skip.push(parseInt(m[1],16).toString(16).toUpperCase());}
const sizes=new Map(); 
for(const f of files){
  const txt=fs.readFileSync(path.join(dir,f),'utf8'); const lines=txt.split(/\r?\n/);
  let cur=null,start=0;
  for(let i=0;i<lines.length;i++){
    const m=lines[i].match(/^define\s+.*?@([A-Za-z0-9_$]+)\(/);
    if(m){cur=m[1];start=i;}
    if(cur&&lines[i].trim()==='}'){const sz=lines.slice(start,i+1).join('\n').length;sizes.set(cur,sz);cur=null;}
  }
}
let missing=0,sumOld=0,cnt=0; const oldSizes=[];
for(const ea of skip){const o=sizes.get('lift_cc_'+ea); if(o===undefined){missing++;continue;} sumOld+=o;cnt++;oldSizes.push({ea,o});}
console.log('skip roots',skip.length,'with old body',cnt,'missing',missing,'old sum',sumOld,'avg',Math.round(sumOld/cnt));
oldSizes.sort((a,b)=>b.o-a.o); console.log('largest old bodies:', oldSizes.slice(0,8).map(x=>x.ea+':'+x.o).join(', '));
let totOld=0,totAdd=0,n=0; const rats=[];
for(const nm of sizes.keys()){
  const m=nm.match(/^lift_old_([0-9A-F]+)$/); if(!m)continue;
  const ea=m[1]; const old=sizes.get('lift_old_'+ea)||0; if(!old)continue;
  const gs=sizes.get('g_'+ea+'_s')||0, g=sizes.get('g_'+ea)||0, cc=sizes.get('lift_cc_'+ea)||0;
  totOld+=old; totAdd+=gs+g+cc; n++; rats.push((gs+g+cc)/old);
}
rats.sort((a,b)=>a-b);
const med=rats[Math.floor(rats.length/2)];
console.log('specialized sampled',n,'old sum',totOld,'add sum',totAdd,'ratio avg',(totAdd/totOld).toFixed(3),'median',med.toFixed(3),'p10',rats[Math.floor(rats.length*0.1)].toFixed(3),'p90',rats[Math.floor(rats.length*0.8)].toFixed(3));
const estMed=sumOld*med, estAvg=sumOld*(totAdd/totOld);
console.log('est add bytes by old body sum: median-ratio',Math.round(estMed),'avg-ratio',Math.round(estAvg));
console.log('per-part ideal /8:',Math.round(estMed/8),Math.round(estAvg/8));
console.log('current max 20341728 + ideal:',20341728+Math.round(estMed/8),20341728+Math.round(estAvg/8));
console.log('with in-flight max 20461026 + ideal:',20461026+Math.round(estMed/8),20461026+Math.round(estAvg/8));
// also old bodies vs specialized distribution
let cntSpec=0; for(const nm of sizes.keys()) if(/^g_[0-9A-F]+_s$/.test(nm))cntSpec++;
console.log('specialized roots with g_s',cntSpec,'g funcs',[...sizes.keys()].filter(n=>/^g_[0-9A-F]+$/.test(n)).length);
