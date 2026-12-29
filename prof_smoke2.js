const http = require('node:http');
const fs = require('node:fs');
const tok='agent7xp-local-config-token-0001', q='?token='+tok;
function post(body){return new Promise(res=>{const d=JSON.stringify(body);const r=http.request({host:'127.0.0.1',port:8191,path:'/config'+q,method:'POST',headers:{'content-type':'application/json','content-length':Buffer.byteLength(d)}},x=>{let b='';x.on('data',c=>b+=c);x.on('end',()=>res({c:x.statusCode,b}))});r.on('error',e=>res({c:'ERR',b:e.message}));r.end(d);});}
function get(){return new Promise(res=>{http.get('http://127.0.0.1:8191/config.json'+q,x=>{let b='';x.on('data',c=>b+=c);x.on('end',()=>res(JSON.parse(b)))});});}
const f='C:/Users/Admin/Documents/deepseek-harness/default-workspace/agent7xp/agent7xp.chain-profiles.json';
(async()=>{
  let g=await get(); console.log('start profiles:', JSON.stringify(g.profiles), 'active:', g.activeProfile);
  let r=await post({order:'groq,llm7'}); console.log('order->groq,llm7:', r.c, 'live:', (await get()).order.slice(0,2).join(','));
  r=await post({profile:'alpha'}); console.log('save profile alpha:', r.c, r.b.slice(0,70));
  console.log('profiles file created:', fs.existsSync(f));
  if(fs.existsSync(f)) console.log('  file profiles.alpha.order:', JSON.stringify(JSON.parse(fs.readFileSync(f,'utf8')).profiles.alpha.order.slice(0,2)));
  r=await post({order:'llm7,groq'}); console.log('live change:', r.c, (await get()).order.slice(0,2).join(','));
  r=await post({use:'alpha'}); const g2=await get(); console.log('use alpha:', r.c, '| active:', g2.activeProfile, '| order[0:2]:', g2.order.slice(0,2).join(','));
  console.log('config.json profiles list:', JSON.stringify(g2.profiles));
  r=await post({profile:'Bad Name!!'}); console.log('bad profile name ->', r.c, r.b.slice(0,40));
  r=await post({use:'nope'}); console.log('use missing profile ->', r.c, r.b.slice(0,30));
})();
