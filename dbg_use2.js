const http=require('node:http'),fs=require('node:fs');
const tok='agent7xp-local-config-token-0001', q='?token='+tok;
const post=b=>new Promise(res=>{const d=JSON.stringify(b);const r=http.request({host:'127.0.0.1',port:8191,path:'/config'+q,method:'POST',headers:{'content-type':'application/json','content-length':Buffer.byteLength(d)}},x=>{let s='';x.on('data',c=>s+=c);x.on('end',()=>res({c:x.statusCode,b:s}))});r.end(d);});
const get=()=>new Promise(res=>{http.get('http://127.0.0.1:8191/config.json'+q,x=>{let s='';x.on('data',c=>s+=c);x.on('end',()=>{try{res(JSON.parse(s))}catch(e){res(null)}})});});
(async()=>{
  await new Promise(r=>setTimeout(r,400));
  let g=await get(); console.log('0 default order[0:2]', g&&g.order.slice(0,2).join(','));
  let r=await post({order:'groq,llm7'}); g=await get(); console.log('1 order->groq,llm7 live', g&&g.order.slice(0,2).join(','), r.c);
  r=await post({profile:'gamma'}); console.log('2 save gamma', r.c);
  let pf=fs.existsSync('agent7xp.chain-profiles.json')? JSON.parse(fs.readFileSync('agent7xp.chain-profiles.json','utf8')).profiles : null;
  console.log('  file gamma.order[0:2]', pf&&pf.gamma&&pf.gamma.order.slice(0,2).join(','));
  r=await post({order:'kilo'}); g=await get(); console.log('3 live after kilo order', g&&g.order.slice(0,2).join(','), r.c);
  r=await post({use:'gamma'}); g=await get(); console.log('4 use gamma -> live[0:2]', g&&g.order.slice(0,2).join(','), '| activeProfile:', g&&g.activeProfile, r.c);
  g=await get(); console.log('5 config profiles:', JSON.stringify(g.profiles), 'active:', g.activeProfile);
})();
