const http=require('node:http');
const tok='agent7xp-local-config-token-0001', q='?token='+tok;
const post=b=>new Promise(res=>{const d=JSON.stringify(b);const r=http.request({host:'127.0.0.1',port:8191,path:'/config'+q,method:'POST',headers:{'content-type':'application/json','content-length':Buffer.byteLength(d)}},x=>{let s='';x.on('data',c=>s+=c);x.on('end',()=>res(x.statusCode+' '+s.slice(0,90)))});r.end(d);});
const get=()=>new Promise(res=>{http.get('http://127.0.0.1:8191/config.json'+q,x=>{let s='';x.on('data',c=>s+=c);x.on('end',()=>{try{res(JSON.parse(s))}catch(e){res(null)}})});});
(async()=>{
  await post({order:'groq,llm7'});
  let g=await get(); console.log('A live order[0:2]', g&&g.order.slice(0,2).join(','));
  await post({profile:'beta'});
  await post({order:'llm7,groq'});
  g=await get(); console.log('B live order[0:2] after live change', g&&g.order.slice(0,2).join(','));
  const r = await post({use:'beta'});
  g=await get(); console.log('C use beta http', r.slice(0,40), '| live order[0:2]', g&&g.order.slice(0,2).join(','), '| active', g&&g.activeProfile);
})();
