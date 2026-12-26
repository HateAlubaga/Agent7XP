import test from 'node:test';
import assert from 'node:assert/strict';
import { createGateway } from './server.mjs';

const token = 'client-test-only-000000000000000000';
const env = { AGENT_TOKENS: token, SURPLUS_KEY: 'test-s', ANYMODEL_KEY: 'test-a',
  ENABLE_LLM7: '1', ENABLE_KILO: '1' };
const payload = { model: 'agent-fast', messages: [{role:'user', content:'ping'}] };
async function setup(t, respond, config = env) {
  const calls = [];
  const server = createGateway(config, async (url, opts) => {
    calls.push({url, key:opts.headers.authorization, ...JSON.parse(opts.body)});
    return respond(calls.length);
  });
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  const post = (body=payload, key=token) => fetch(`http://127.0.0.1:${server.address().port}/v1/chat/completions`, {
    method:'POST', headers:{authorization:`Bearer ${key}`}, body:JSON.stringify(body)
  });
  return {calls,post};
}
const good = () => Response.json({choices:[{message:{content:'ok'}}]});
test('no open relay or arbitrary models', async t => {
  const {post,calls} = await setup(t,good);
  assert.equal((await post(payload,'bad')).status,401);
  assert.equal((await post({...payload, model:'other'})).status,400);
  assert.equal(calls.length,0);
});
test('paid failures and blank output fall back without forwarding credentials', async t => {
  const {post,calls} = await setup(t,n => n===4 ? good() : n===3 ?
    Response.json({choices:[{message:{content:' '}}]}) : new Response('private',{status:429}));
  const result = await post({...payload, max_tokens:999999, extra:'ignored'});
  assert.equal((await result.json()).choices[0].message.content,'ok');
  assert.deepEqual(calls.map(x=>x.key),['Bearer test-s','Bearer test-a',undefined,undefined]);
  assert.deepEqual(calls.map(x=>x.model),['openai-gpt-oss-120b','ds/deepseek-v4-flash','default','kilo-auto/free']);
  assert.ok(calls.every(x=>x.max_tokens<=2048 && !x.extra));
});
test('per-client limit and SSE response', async t=>{
  const {post,calls} = await setup(t,good,{...env,RPM:'1'});
  const reply=await post({...payload,model:'agent-normal',stream:true});
  assert.match(await reply.text(),/data: .*"content":"ok".*\n\ndata: \[DONE\]/);
  assert.equal(calls[0].key,'Bearer test-s');
  assert.equal((await post()).status,429);
});
test('public fallback disabled by default; upstream response stays private', async t=>{
  const {post,calls}=await setup(t,()=>new Response('private',{status:503}),{AGENT_TOKENS:token,SURPLUS_KEY:'a'});
  const res=await post();
  assert.equal(res.status,502);
  assert.doesNotMatch(await res.text(),/private/);
  assert.equal(calls.length,1);
});
test('deep mode relays UTF-8 SSE split across network chunks', async t=>{
  const raw = new TextEncoder().encode('data: {"choices":[{"delta":{"content":"Привет"}}]}\r\n\r\ndata: [DONE]\n\n');
  const {post,calls} = await setup(t,()=>new Response(new ReadableStream({
    start(controller) {
      for (const byte of raw) controller.enqueue(Uint8Array.of(byte));
      controller.close();
    }
  }),{headers:{'content-type':'text/event-stream; charset=utf-8'}}));
  const response = await post({...payload,stream:true,model:'agent-deep'});
  assert.match(await response.text(),/Привет/);
  assert.equal(calls[0].model,'openai-gpt-oss-120b');
  assert.equal(calls.length,1);
});
test('invalid configuration fails closed',()=>{
  assert.throws(()=>createGateway({...env,AGENT_TOKENS:''}),/AGENT_TOKENS/);
  assert.throws(()=>createGateway({AGENT_TOKENS:token}),/provider/);
});
test('independent Groq profiles then Gemini before anonymous backups',async t=>{
  const {post,calls}=await setup(t,n=>n===3?good():new Response(null,{status:503}),{
    AGENT_TOKENS:token,GROQ_KEY_1:'first',GROQ_KEY_2:'second',GEMINI_KEY:'third',ENABLE_KILO:'1'
  });
  assert.equal((await post()).status,200);
  assert.deepEqual(calls.map(x=>x.key),['Bearer first','Bearer second','Bearer third']);
  assert.deepEqual(calls.map(x=>new URL(x.url).hostname),['api.groq.com','api.groq.com','generativelanguage.googleapis.com']);
});
test('normal mode tries both Groq 120b keys, Surplus 120b, own key, then free backups',async t=>{
  const {post,calls}=await setup(t,n=>n===7?good():new Response(null,{status:503}),{
    AGENT_TOKENS:token,GROQ_KEY_1:'g1',GROQ_KEY_2:'g2',SURPLUS_KEY:'s',ANYMODEL_KEY:'a',
    GEMINI_KEY:'m',ENABLE_LLM7:'1',ENABLE_KILO:'1'
  });
  assert.equal((await post({...payload,model:'agent-normal'})).status,200);
  assert.deepEqual(calls.map(x=>x.model),[
    'openai/gpt-oss-120b','openai/gpt-oss-120b','openai-gpt-oss-120b','ds/deepseek-v4-flash',
    'gemini-3.1-flash-lite','default','kilo-auto/free']);
});
