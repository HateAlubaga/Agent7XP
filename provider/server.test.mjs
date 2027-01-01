import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtempSync, readFileSync, writeFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createGateway } from './server.mjs';

const token = 'client-test-only-000000000000000000';
process.env.SURPLUS_KEY = process.env.SURPLUS_KEY || 'test-s';
process.env.ANYMODEL_KEY = process.env.ANYMODEL_KEY || 'test-a';
process.env.ENABLE_LLM7 = process.env.ENABLE_LLM7 || '1';
process.env.ENABLE_KILO = process.env.ENABLE_KILO || '1';
const env = { AGENT_TOKENS: token, SURPLUS_KEY: 'test-s', ANYMODEL_KEY: 'test-a', ENABLE_LLM7: '1', ENABLE_KILO: '1' };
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
test('missing provider configuration fails closed in open and token modes',()=>{
  assert.throws(()=>createGateway({AGENT_TOKENS:''}),/provider/);
  assert.throws(()=>createGateway({AGENT_TOKENS:token}),/provider/);
});
test('open mode serves configuration without a token', async t => {
  const server = createGateway({SURPLUS_KEY:'test-s'}, async () => good());
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  const response = await fetch(`http://127.0.0.1:${server.address().port}/config.json`);
  assert.equal(response.status, 200);
  assert.equal((await response.json()).providers.find(p => p.id === 'surplus').hasKey, true);
});
function tempStore(t, order, extra = {}) {
  const dir = mkdtempSync(join(tmpdir(), 'a7-gateway-'));
  const orderPath = join(dir, 'order.json');
  writeFileSync(orderPath, JSON.stringify({order, ...extra}));
  const oldOrder = process.env.CHAIN_ORDER_FILE;
  const oldProfiles = process.env.CHAIN_PROFILES_FILE;
  process.env.CHAIN_ORDER_FILE = orderPath;
  process.env.CHAIN_PROFILES_FILE = join(dir, 'profiles.json');
  t.after(() => {
    if (oldOrder === undefined) delete process.env.CHAIN_ORDER_FILE; else process.env.CHAIN_ORDER_FILE = oldOrder;
    if (oldProfiles === undefined) delete process.env.CHAIN_PROFILES_FILE; else process.env.CHAIN_PROFILES_FILE = oldProfiles;
    rmSync(dir, {recursive:true, force:true});
  });
  return orderPath;
}
async function configServer(t, env) {
  const server = createGateway(env, async () => good());
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  return `http://127.0.0.1:${server.address().port}`;
}
test('three windows save providers, custom API, model and order', async t => {
  const orderPath = tempStore(t, ['cloudru','gigachat','llm7'], {set:{llm7:'1'}});
  const base = await configServer(t, process.env);
  const save = body => fetch(base + '/config', {method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify(body)});
  let response = await save({provider:{id:'custom1', patch:{name:'Мой API', url:'https://example.test/v1', key:'sk-test', model:'my-model'}}});
  assert.equal(response.status, 200);
  response = await save({routes:[{id:'tfg',provider:'custom1'},{id:'geo',provider:'cloudru'},{id:'agent7xp',provider:'llm7'}]});
  assert.equal(response.status, 200);
  let snap = await (await fetch(base + '/config.json')).json();
  assert.deepEqual(snap.routes.map(r => [r.id,r.provider]), [['tfg','custom1'],['geo','cloudru'],['agent7xp','llm7']]);
  const custom = snap.providers.find(p => p.id === 'custom1');
  assert.equal(custom.name, 'Мой API');
  assert.equal(custom.url, 'https://example.test/v1');
  assert.equal(custom.model, 'my-model');
  assert.equal(custom.hasKey, true);
  assert.equal(custom.active, true);
  const base2 = await configServer(t, process.env);
  snap = await (await fetch(base2 + '/config.json')).json();
  assert.deepEqual(snap.routes.map(r => r.id), ['tfg','geo','agent7xp']);
  assert.equal(snap.providers.find(p => p.id === 'custom1').model, 'my-model');
  assert.equal(snap.providers.find(p => p.id === 'custom1').hasKey, true);
  const file = JSON.parse(readFileSync(orderPath,'utf8'));
  assert.equal(file.providers.custom1.key, 'sk-test');
});
test('model list uses provider authorization and custom endpoint', async t => {
  const calls = [];
  const server = createGateway({CUSTOM1_URL:'https://api.example.test/v1', CUSTOM1_KEY:'secret'}, async (url, opts) => {
    calls.push({url, auth:opts.headers.authorization});
    return Response.json({data:[{id:'model-a'},{id:'model-b'}]});
  });
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  const response = await fetch(`http://127.0.0.1:${server.address().port}/config/models?provider=custom1`);
  assert.deepEqual(await response.json(), {models:['model-a','model-b']});
  assert.deepEqual(calls, [{url:'https://api.example.test/v1/models', auth:'Bearer secret'}]);
});
test('assistant page is one chat without manual panels or localStorage', async t => {
  const base = await configServer(t, {SURPLUS_KEY:'test-s'});
  const html = await (await fetch(base + '/config')).text();
  assert.match(html, /Agent7XP — помощник/);
  assert.match(html, /Tokens for Good/);
  assert.match(html, /\/config\/assistant/);
  assert.doesNotMatch(html, /localStorage/);
  assert.doesNotMatch(html, /data-provider=/);
});
test('assistant executes actions and never exposes saved secrets', async t => {
  const orderPath = tempStore(t, ['surplus']);
  const calls = [];
  const server = createGateway(process.env, async (url, opts) => {
    calls.push({url, body:JSON.parse(opts.body)});
    return Response.json({choices:[{message:{content:'{"action":"set_proxy","url":"http://user-{country}:secret@proxy.example:8080","country":"de"}'}}]});
  });
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  const base = `http://127.0.0.1:${server.address().port}`;
  const response = await fetch(base + '/config/assistant', {
    method:'POST', headers:{'content-type':'application/json'},
    body:JSON.stringify({messages:[{role:'user', content:'Установи прокси http://user-{country}:secret@proxy.example:8080 Германия'}]})
  });
  const result = await response.json();
  assert.equal(response.status, 200);
  assert.equal(result.action, 'set_proxy');
  assert.equal(result.state.proxy.country, 'DE');
  assert.equal(result.state.proxy.url, 'http://proxy.example:8080');
  assert.doesNotMatch(JSON.stringify(result), /secret|user-\{country\}/);
  const snap = await (await fetch(base + '/config.json')).json();
  assert.equal(snap.proxy.country, 'DE');
  assert.doesNotMatch(JSON.stringify(snap), /secret|user-\{country\}/);
  const file = JSON.parse(readFileSync(orderPath, 'utf8'));
  assert.equal(file.proxy.country, 'DE');
  assert.match(file.proxy.url, /secret/);
  assert.equal(calls.length, 0, 'URL from message must be applied deterministically, not by the model');
});
test('assistant asks for a proxy URL instead of looping when none is configured', async t => {
  const orderPath = tempStore(t, ['surplus']);
  const calls = [];
  const server = createGateway(process.env, async (url, opts) => { calls.push(url); return Response.json({choices:[{message:{content:'ok'}}]}); });
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  const base = `http://127.0.0.1:${server.address().port}`;
  const response = await fetch(base + '/config/assistant', {
    method:'POST', headers:{'content-type':'application/json', authorization: `Bearer ${token}`},
    body:JSON.stringify({messages:[{role:'user', content:'Настрой Германию'}]})
  });
  const result = await response.json();
  assert.equal(response.status, 200);
  assert.equal(result.action, 'set_proxy');
  assert.match(result.reply, /пришли один URL вида/i);
  assert.equal(result.error, undefined, JSON.stringify(result));
  assert.equal(calls.length, 0, 'no proxy URL — the assistant must answer itself, not call the model');
  const file = JSON.parse(readFileSync(orderPath, 'utf8'));
  assert.equal(file.proxy.country, '');
  assert.equal(file.proxy.url, '');
});
test('assistant names the model it answers through', async t => {
  tempStore(t, ['surplus']);
  const calls = [];
  const server = createGateway(process.env, async () => { calls.push(1); return Response.json({choices:[{message:{content:'ok'}}]}); });
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  const base = `http://127.0.0.1:${server.address().port}`;
  const response = await fetch(base + '/config/assistant', {
    method:'POST', headers:{'content-type':'application/json', authorization:`Bearer ${token}`},
    body:JSON.stringify({messages:[{role:'user', content:'Какая ты модель?'}]})
  });
  const result = await response.json();
  assert.equal(result.action, 'status');
  assert.match(result.reply, /Отвечаю через:/);
  assert.doesNotMatch(result.reply, /секрет|sk-/i);
  assert.equal(calls.length, 0, 'model info must not call the model');
});
test('assistant saves provider keys server-side without returning them', async t => {
  tempStore(t, ['surplus']);
  const server = createGateway(process.env, async () => Response.json({choices:[{message:{content:'{"action":"set_provider","id":"custom1","key":"sk-secret","url":"https://api.example.com/v1","model":"my-model"}'}}]}));
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  const base = `http://127.0.0.1:${server.address().port}`;
  const result = await (await fetch(base + '/config/assistant', {
    method:'POST', headers:{'content-type':'application/json'},
    body:JSON.stringify({messages:[{role:'user', content:'Сохрани мой API'}]})
  })).json();
  assert.equal(result.state.providers.find(p => p.id === 'custom1').hasKey, true);
  assert.doesNotMatch(JSON.stringify(result), /sk-secret/);
  const snap = await (await fetch(base + '/config.json')).json();
  assert.doesNotMatch(JSON.stringify(snap), /sk-secret/);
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

async function assistantWithAction(t, action, extra = {}, request, content = 'Проверка') {
  const orderPath = tempStore(t, ['surplus', 'gemini'], extra);
  const previousSurplus = process.env.SURPLUS_KEY;
  process.env.SURPLUS_KEY = 'test-s';
  t.after(() => {
    if (previousSurplus === undefined) delete process.env.SURPLUS_KEY;
    else process.env.SURPLUS_KEY = previousSurplus;
  });
  const server = createGateway(process.env, request || (async () => Response.json({
    choices:[{message:{content:JSON.stringify(action)}}]
  })));
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  const base = `http://127.0.0.1:${server.address().port}`;
  const result = await (await fetch(base + '/config/assistant', {
    method:'POST', headers:{'content-type':'application/json'},
    body:JSON.stringify({messages:[{role:'user', content}]})
  })).json();
  return {result, file:JSON.parse(readFileSync(orderPath,'utf8')), base};
}

test('assistant preserves explicit provider order', async t => {
  const {result, file} = await assistantWithAction(t, {action:'set_order', order:['gemini','groq']});
  assert.deepEqual(result.state.order.slice(0, 2), ['gemini','groq']);
  assert.deepEqual(file.order.slice(0, 2), ['gemini','groq']);
});

test('assistant executes plain Russian commands without relying on model wording', async t => {
  const noModel = async () => { throw new Error('model should not be called'); };
  const {result, file} = await assistantWithAction(t, null, {}, noModel,
    'Поставь первым Groq, затем Surplus, затем AnyModel');
  assert.equal(result.action, 'set_order', JSON.stringify(result));
  assert.deepEqual(result.state.order.slice(0, 3), ['groq','surplus','any']);
  assert.deepEqual(file.order.slice(0, 3), ['groq','surplus','any']);
  assert.equal(file.orderExplicit, true);

  const status = await assistantWithAction(t, null, {}, noModel, 'Покажи статус');
  assert.equal(status.result.action, 'status');
  assert.match(status.result.reply, /Активны:/);
});

test('assistant changes proxy country from plain Russian', async t => {
  const noModel = async () => { throw new Error('model should not be called'); };
  const {result, file} = await assistantWithAction(t, null, {
    proxy:{url:'http://user-{country}:secret@proxy.example:8080', country:'US'}
  }, noModel, 'Смени страну на Германию через прокси');
  assert.equal(result.action, 'set_proxy', JSON.stringify(result));
  assert.equal(result.state.proxy.country, 'DE');
  assert.equal(file.proxy.country, 'DE');
});

test('fixed proxy requires a new URL before changing country', async t => {
  const {result, file} = await assistantWithAction(t, {action:'set_proxy', country:'DE'}, {
    proxy:{url:'http://user:secret@proxy.example:8080', country:'US'}
  });
  assert.equal(result.error, true, JSON.stringify(result));
  assert.match(result.reply, /без переменной \{country\}/);
  assert.equal(result.state.proxy.country, 'US');
  assert.equal(file.proxy.country, 'US');
});

test('assistant rejects private provider URLs', async t => {
  const {result, file} = await assistantWithAction(t, {
    action:'set_provider', id:'custom1', url:'http://127.0.0.1:8080/v1', key:'sk-private'
  });
  assert.equal(result.error, true);
  assert.match(result.reply, /недоступен/);
  assert.equal(file.providers.custom1, undefined);
  assert.doesNotMatch(JSON.stringify(result), /sk-private/);
});

test('TFG client uses streamable HTTP headers and reports an empty queue', async t => {
  const calls = [];
  const request = async (url, opts) => {
    if (url !== 'https://tokensforgood.ai/mcp') {
      return Response.json({choices:[{message:{content:'{"action":"tfg_run_now"}'}}]});
    }
    const body = JSON.parse(opts.body);
    calls.push({url, headers:opts.headers, body});
    const sse = value => new Response('event: message\ndata: ' + JSON.stringify(value) + '\n\n', {
      headers:{'content-type':'text/event-stream', 'mcp-session-id':'test-session'}
    });
    if (body.method === 'initialize') {
      return sse({jsonrpc:'2.0', id:body.id, result:{protocolVersion:'2025-06-18', capabilities:{}}});
    }
    if (body.method === 'notifications/initialized') return new Response(null, {status:202});
    const text = body.params.name === 'claim_org' ? 'No orgs available' : 'No assignment available';
    return sse({jsonrpc:'2.0', id:body.id, result:{content:[{type:'text', text}]}});
  };
  const {base} = await assistantWithAction(t, {action:'tfg_run_now'}, {tfg:{key:'tfg-test'}}, request);
  let state;
  for (let i = 0; i < 40; i++) {
    await new Promise(resolve => setTimeout(resolve, 25));
    state = await (await fetch(base + '/config.json')).json();
    if (state.tfg.lastStatus === 'empty') break;
  }
  assert.equal(state.tfg.lastStatus, 'empty');
  assert.ok(calls.every(call => call.headers.accept === 'application/json, text/event-stream'));
  assert.ok(calls.every(call => call.headers['X-TFG-Api-Key'] === 'tfg-test'));
  assert.equal(calls[0].headers['MCP-Protocol-Version'], undefined);
  assert.ok(calls.slice(1).every(call => call.headers['MCP-Protocol-Version'] === '2025-06-18'));
  assert.ok(calls.slice(1).every(call => call.headers['Mcp-Session-Id'] === 'test-session'));
  assert.ok(calls.some(call => call.body.params && call.body.params.name === 'claim_org'));
});

test('TFG validation uses the structured claim id, not a random UUID in text', async t => {
  const claimId = '123e4567-e89b-42d3-a456-426614174000';
  const decoyId = 'aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee';
  const calls = [];
  let llmCalls = 0;
  const request = async (url, opts) => {
    if (url !== 'https://tokensforgood.ai/mcp') {
      llmCalls++;
      const content = llmCalls === 1
        ? '{"action":"tfg_run_now"}'
        : '{"validated_reports":[],"validation_notes":"ok","estimated_tokens":10}';
      return Response.json({choices:[{message:{content}}]});
    }
    const body = JSON.parse(opts.body);
    calls.push(body);
    const sse = value => new Response('data: ' + JSON.stringify(value) + '\n\n', {headers:{'content-type':'text/event-stream'}});
    if (body.method === 'initialize') {
      return sse({jsonrpc:'2.0', id:body.id, result:{protocolVersion:'2025-06-18', capabilities:{}}});
    }
    if (body.method === 'notifications/initialized') return new Response(null, {status:202});
    if (body.params.name === 'get_next_validation') {
      return sse({jsonrpc:'2.0', id:body.id, result:{
        content:[{type:'text', text:'Задание ' + decoyId}],
        structuredContent:{claim_id:claimId}
      }});
    }
    if (body.params.name === 'get_methodology') {
      return sse({jsonrpc:'2.0', id:body.id, result:{content:[{type:'text', text:'Методика'}]}});
    }
    if (body.params.name === 'submit_validation') {
      assert.equal(body.params.arguments.claim_id, claimId);
      return sse({jsonrpc:'2.0', id:body.id, result:{content:[{type:'text', text:'ok'}]}});
    }
    throw new Error('unexpected TFG call ' + body.params.name);
  };
  const {base} = await assistantWithAction(t, {action:'tfg_run_now'}, {tfg:{key:'tfg-test'}}, request);
  let state;
  for (let i = 0; i < 40; i++) {
    await new Promise(resolve => setTimeout(resolve, 25));
    state = await (await fetch(base + '/config.json')).json();
    if (state.tfg.lastStatus === 'validated') break;
  }
  assert.equal(state.tfg.lastStatus, 'validated', JSON.stringify(state.tfg));
  assert.ok(calls.some(call => call.params && call.params.name === 'submit_validation'));
});
