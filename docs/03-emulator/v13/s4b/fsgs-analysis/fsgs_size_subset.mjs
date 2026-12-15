import fs from 'node:fs';
import path from 'node:path';
const prof=JSON.parse(fs.readFileSync('.tmp/v13-s4b/fsgs_profile.json','utf8'));
const log=fs.readFileSync('docs/03-emulator/v13/split8/logs/on-repro-gen.log','utf8');
const skip=new Set();
for(const line of log.split(/\r?\n/)){const m=line.match(/skip 0x([0-9A-Fa-f]{6,8}) proto-dabi: fs:\/gs:/);if(m)skip.add(parseInt(m[1],16));}
const dir='.tmp/v13-wndproc/split8/on-repro'; const files=fs.readdirSync(dir).filter(f=>f.endsWith('.ll')).sort(); const sizes=new Map();
for(const f of files){const lines=fs.readFileSync(path.join(dir,f),'utf8').split(/\r?\n/);let cur=null,start=0;for(let i=0;i<lines.length;i++){const m=lines[i].match(/^define\s+.*?@([A-Za-z0-9_$]+)\(/);if(m){cur=m[1];start=i;}if(cur&&lines[i].trim()==='}'){sizes.set(cur,lines.slice(start,i+1).join('\n').length);cur=null;}}}
const byCats={all:0,noX87Div:0,noX87DivNoSeg:0};
for(const p of prof){const root=parseInt(p.root,16); const o=sizes.get('lift_cc_'+root.toString(16).toUpperCase())||0; byCats.all+=o; const c=p.cats||{}; if(!c.x87&&!c.div){byCats.noX87Div+=o; if(!c.seg&&!c.atomic&&!c.shiftmem) byCats.noX87DivNoSeg+=o;}}
console.log('old bytes',byCats);
// average ratio from earlier: 2.787 avg, 3.930 median
for(const [k,v] of Object.entries(byCats)) console.log(k,'est add avg',Math.round(v*2.787),'median',Math.round(v*3.93),'per8 avg',Math.round(v*2.787/8));
