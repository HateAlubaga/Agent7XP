import { createServer } from 'node:http';
import { pathToFileURL } from 'node:url';
import { once } from 'node:events';
import { randomBytes } from 'node:crypto';
import { readFileSync, writeFileSync } from 'node:fs';

const opencodeSession = 'ses_' + randomBytes(16).toString('hex');

export const PROVIDER_IDS = ['groq','surplus','any','gemini','gigachat','deepseek','openrouter','opencode','llm7','kilo'];

const baseOrder = {
  fast: ['groq','surplus','any','gemini','gigachat','deepseek','openrouter','opencode','llm7','kilo'],
  deep: ['surplus','groq','any','gemini','gigachat','deepseek','openrouter','opencode','llm7','kilo']
};
const chainOrder = { fast: baseOrder.fast.slice(), deep: baseOrder.deep.slice() };

const orderFile = () => process.env.CHAIN_ORDER_FILE || 'chain-order.json';
function loadOrderFile(){
  try {
    const j = JSON.parse(readFileSync(orderFile(),'utf8'));
    if (Array.isArray(j.fast) && Array.isArray(j.deep)) {
      chainOrder.fast = applyOrder(j.fast);
      chainOrder.deep = applyOrder(j.deep);
      return true;
    }
  } catch {}
  return false;
}
function saveOrderFile(){ try { writeFileSync(orderFile(), JSON.stringify({fast:chainOrder.fast,deep:chainOrder.deep},null,2),'utf8'); return true; } catch { return false; } }
loadOrderFile();

export const keyEnv = id => ({
  groq:'GROQ_KEY_1 / GROQ_KEY_2', surplus:'SURPLUS_KEY', any:'ANYMODEL_KEY', gemini:'GEMINI_KEY',
  gigachat:'GIGACHAT_KEY', deepseek:'DEEPSEEK_KEY', openrouter:'OPENROUTER_KEY',
  opencode:'OPENCODE_KEY', llm7:'ENABLE_LLM7=1', kilo:'ENABLE_KILO=1'
})[id] || '';

function json(res, code, data) {
  res.writeHead(code, {'content-type':'application/json; charset=utf-8','cache-control':'no-store'});
  res.end(JSON.stringify(data));
}
const fail = (res, code, message) => json(res, code, {error:{message}});

function mk(n,u,model,key,hdr){ return {name:n,url:u,key:key||undefined,model,hdr:hdr||undefined}; }
const k1 = v => v ? [v] : [];

function slotsOf(env){
  return {
    groq:     { n:'Groq',      u:'https://api.groq.com/openai/v1/chat/completions',
      keys:[...new Set([env.GROQ_KEY_1,env.GROQ_KEY_2].filter(Boolean))] },
    surplus:  { n:'Surplus',   u:'https://api.surplusintelligence.ai/v1/chat/completions',
      keys:k1(env.SURPLUS_KEY) },
    any:      { n:'AnyModel',  u:'https://anymodel.org/v1/chat/completions',
      keys:k1(env.ANYMODEL_KEY) },
    gemini:   { n:'Gemini',    u:'https://generativelanguage.googleapis.com/v1beta/openai/chat/completions',
      keys:k1(env.GEMINI_KEY) },
    gigachat: { n:'GigaChat',  u:'https://gigachat.devices.sberbank.ru/api/v1/chat/completions',
      keys:k1(env.GIGACHAT_KEY) },
    deepseek: { n:'DeepSeek',  u:'https://api.deepseek.com/chat/completions',
      keys:k1(env.DEEPSEEK_KEY) },
    openrouter:{n:'OpenRouter',u:'https://openrouter.ai/api/v1/chat/completions',
      keys:k1(env.OPENROUTER_KEY) },
    llm7:     { n:'LLM7',      u:'https://api.llm7.io/v1/chat/completions',
      ann:env.ENABLE_LLM7==='1', keys:k1(env.LLM7_KEY) },
    kilo:     { n:'Kilo',      u:'https://ai-gateway.kilo.ai/api/v1/chat/completions',
      ann:env.ENABLE_KILO==='1', keys:k1(env.KILO_KEY) },
    opencode: { n:'OpenCode',  u:'https://opencode.ai/zen/v1/chat/completions',
      keys:k1(env.OPENCODE_KEY),
      hdr:{
        'User-Agent':'opencode/latest/2.0.29/cli',
        'HTTP-Referer':'https://opencode.ai',
        'X-Title':'opencode',
        'X-Session-ID': env.OPENCODE_SESSION_ID || opencodeSession
      } }
  };
}

function modOf(env,id,tier){
  if (id==='groq')    return tier==='fast' ? (env.GROQ_FAST||'openai/gpt-oss-20b') : (env.GROQ_DEEP||'openai/gpt-oss-120b');
  if (id==='surplus') return tier==='fast' ? (env.SURPLUS_FAST||'openai-gpt-oss-20b') : (env.SURPLUS_DEEP||'openai-gpt-oss-120b');
  if (id==='any')     return env.ANYMODEL_MODEL || 'ds/deepseek-v4-flash';
  if (id==='gemini')  return env.GEMINI_MODEL || 'gemini-3.1-flash-lite';
  if (id==='gigachat')return env.GIGACHAT_MODEL || 'GigaChat:latest';
  if (id==='deepseek')return env.DEEPSEEK_MODEL || 'deepseek-chat';
  if (id==='openrouter')return env.OPENROUTER_MODEL || 'openai/gpt-oss-120b';
  if (id==='llm7')    return env.LLM7_MODEL || 'default';
  if (id==='kilo')    return env.KILO_MODEL || 'kilo-auto/free';
  if (id==='opencode')return env.OPENCODE_MODEL || 'gpt-4o';
  return 'default';
}

function chainOf(env,tier){
  const ones = slotsOf(env);
  const order = chainOrder[tier==='deep'?'deep':'fast'];
  return order.flatMap(id => {
    const s = ones[id];
    if (!s) return [];
    if (s.keys.length) return s.keys.map(k => mk(s.n,s.u,modOf(env,id,tier),k,s.hdr));
    if (s.ann) return [mk(s.n,s.u,modOf(env,id,tier),undefined,s.hdr)];
    return [];
  });
}

function planFor(env,model){
  if (model==='agent-fast') return chainOf(env,'fast');
  if (model==='agent-normal') return chainOf(env,'normal');
  if (model==='agent-deep') return chainOf(env,'deep');
  return undefined;
}

function applyOrder(list){
  const seen = new Set();
  const out = [];
  for (const id of list){
    const s = String(id).trim();
    if (!s || !PROVIDER_IDS.includes(s) || seen.has(s)) continue;
    seen.add(s); out.push(s);
  }
  for (const id of baseOrder.fast){ if (!seen.has(id)){ seen.add(id); out.push(id); } }
  return out;
}

function routes(env) {
  return new Map([
    ['agent-fast',   chainOf(env,'fast')],
    ['agent-normal', chainOf(env,'fast')],
    ['agent-deep',   chainOf(env,'deep')]
  ]);
}

async function* content(response) {
  if (!response.headers.get('content-type')?.includes('text/event-stream')) {
    const data = await response.json();
    const text = data.choices?.[0]?.message?.content;
    if (typeof text === 'string') yield text;
    return;
  }
  let pending = '';
  for await (const part of response.body.pipeThrough(new TextDecoderStream())) {
    pending += part;
    if (pending.length > 1024 * 1024) throw Error('oversize event');
    const lines = pending.split('\n');
    pending = lines.pop();
    for (const line of lines) {
      if (!line.startsWith('data:')) continue;
      const value = line.slice(5).trim();
      if (value === '[DONE]') return;
      const event = JSON.parse(value);
      if (event.error) throw Error('upstream stream error');
      const delta = event.choices?.[0]?.delta?.content;
      if (typeof delta === 'string' && delta) yield delta;
    }
  }
  throw Error('incomplete stream');
}

function snapshotOf(env){
  const ones = slotsOf(env);
  return {
    providers: PROVIDER_IDS.map(id => {
      const s = ones[id] || { n:id, u:'', keys:[], ann:false };
      return {
        id, name:s.n, env:keyEnv(id), url:s.u,
        models:{ fast:modOf(env,id,'fast'), normal:modOf(env,id,'normal'), deep:modOf(env,id,'deep') },
        hasKey:s.keys.length>0, anonymous:s.ann,
        active: s.keys.length>0 || s.ann
      };
    }),
    order: { fast: chainOrder.fast.slice(), deep: chainOrder.deep.slice() }
  };
}

function htmlEscape(s){ return String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c]); }

function configHtml(env, applied){
  const snap = snapshotOf(env);
  const rows = snap.providers.map(p => `<tr><td><code>${htmlEscape(p.id)}</code></td><td>${htmlEscape(p.name)}</td>`+
    `<td><code>${htmlEscape(p.env)}</code></td>`+
    `<td><small>${htmlEscape(p.models.fast)}</small></td>`+
    `<td>${p.active?`<b style="color:#1a7f37">активен</b>`:`<span style="color:#b00">пропуск (нет ключа/флага)</span>`}</td></tr>`).join('\n');
  const fastVal = snap.order.fast.join(', ');
  const deepVal = snap.order.deep.join(', ');
  return `<!doctype html><html lang="ru"><head><meta charset="utf-8"><title>Agent7XP — провайдеры</title>
<style>body{font-family:system-ui,sans-serif;margin:24px;color:#222}h1{font-size:20px}table{border-collapse:collapse;margin:12px 0}td,th{border:1px solid #ccc;padding:5px 9px;font-size:13px}th{background:#f0f0f0}code{font-size:12px;background:#f4f4f4;padding:1px 4px;border-radius:3px}form{margin:8px 0}label{font-size:13px;display:block;margin:6px 0 2px}input[type=text]{width:min(640px,92%);font-size:12px;padding:5px}button{font-size:13px;padding:6px 14px;margin:4px 6px 0 0;cursor:pointer}.muted{color:#666;font-size:12.5px}#ok{color:#1a7f37;font-weight:600}</style></head><body>
<h1>Agent7XP — настройка провайдеров</h1>
<p class="muted">Порядок в цепочке <b>в памяти до рестарта реплики</b>: Railway Variables отсюда не перезаписываются. Без ключа/флага маршрут пропускается и не тратит попытку.</p>
<p><a href="/config.json" target="_blank">config.json (машиночитаемый)</a> &middot; /health — 200.</p>
<table><tr><th>id</th><th>провайдер</th><th>env-ключ</th><th>модель (fast)</th><th>статус</th></tr>
${rows}</table>
<h2>Порядок попытки</h2>
<form id="ffast"><label>Быстро / Обычно (agent-fast, agent-normal)<br><input type="text" name="fast" value="${htmlEscape(fastVal)}"></label><button type="submit">Применить</button></form>
<form id="fdeep"><label>Тщательно (agent-deep)<br><input type="text" name="deep" value="${htmlEscape(deepVal)}"></label><button type="submit">Применить</button></form>
<p id="ok" class="muted"></p>
<script>
const tok = new URLSearchParams(location.search).get('token')||'';
const q = tok ? '?token='+encodeURIComponent(tok) : '';
const lnk = document.querySelector('a[href="/config.json"]'); if(lnk) lnk.href += q;
async function send(form, field){
  const v = form.elements[field].value.split(/[,\s]+/).filter(Boolean).join(',');
  const r = await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({[field]:v})});
  const ok = document.getElementById('ok');
  ok.textContent = r.ok ? ('Применено: '+v) : ('Ошибка '+r.status);
}
document.getElementById('ffast').onsubmit=e=>{e.preventDefault();send(e.target,'fast');};
document.getElementById('fdeep').onsubmit=e=>{e.preventDefault();send(e.target,'deep');};
</script></body></html>`;
}

function tokenOk(req, clients){
  const h = req.headers.authorization;
  if (h && clients.has(h)) return true;
  try { const q = new URL(req.url,'http://x').searchParams.get('token');
    if (q && clients.has('Bearer '+q)) return true; } catch {}
  return false;
}

export function createGateway(env, request = fetch) {
  const clients = new Map((env.AGENT_TOKENS || '').split(',').map(s=>s.trim())
    .filter(Boolean).map(token=>[`Bearer ${token}`, {start:0, count:0}]));
  if (!clients.size || [...clients.keys()].some(s=>s.length < 39))
    throw Error('Set AGENT_TOKENS: at least 32 characters per client token');
  if (!planFor(env,'agent-fast').length) throw Error('Configure at least one provider');
  const rpm = Number(env.RPM || 12);
  if (!Number.isSafeInteger(rpm) || rpm < 1) throw Error('Invalid RPM');
  let active = 0;
  return createServer({requestTimeout:15000}, async (req,res) => {
    try {
      const url = new URL(req.url,'http://x');
      if (req.method === 'GET' && req.url === '/health') return json(res,200,{ok:true});
      if (url.pathname === '/config.json') {
        if (!tokenOk(req,clients)) return fail(res,401,'Неверный токен Agent7XP.');
        return json(res,200,snapshotOf(env));
      }
      if (url.pathname === '/config') {
        if (!tokenOk(req,clients)) return fail(res,401,'Неверный токен Agent7XP.');
        if (req.method === 'GET') { res.writeHead(200,{'content-type':'text/html; charset=utf-8','cache-control':'no-store'}); return res.end(configHtml(env,false)); }
        if (req.method === 'POST') {
          let body = '';
          for await (const c of req){ body += c.toString(); if (body.length>4096) break; }
          let fast = null, deep = null;
          try { const j = JSON.parse(body); fast = j.fast; deep = j.deep; } catch { const u = new URLSearchParams(body); fast = u.get('fast'); deep = u.get('deep'); }
          if (fast != null) chainOrder.fast = applyOrder(String(fast).split(/[,\s]+/));
          if (deep != null) chainOrder.deep = applyOrder(String(deep).split(/[,\s]+/));
          saveOrderFile();
          res.writeHead(200,{'content-type':'application/json; charset=utf-8','cache-control':'no-store'});
          return res.end(JSON.stringify({ok:true,order:{fast:chainOrder.fast.slice(),deep:chainOrder.deep.slice()},persisted:saveOrderFile(),note:'In-memory until replica restart; saved to chain-order.json locally.'}));
        }
        return fail(res,405,'Метод не поддерживается.');
      }
      const client = clients.get(req.headers.authorization);
      if (!client) return fail(res,401,'Неверный токен Agent7XP.');
      if (req.method === 'GET' && req.url === '/v1/models')
        return json(res,200,{object:'list',data:['agent-fast','agent-normal','agent-deep'].map(id=>({id,object:'model'}))});
      if (req.method !== 'POST' || req.url !== '/v1/chat/completions')
        return fail(res,404,'Неизвестный адрес.');
      if (Date.now()-client.start >= 60000) Object.assign(client,{start:Date.now(),count:0});
      if (++client.count > rpm || active >= 12) return fail(res,429,'Лимит запросов. Повторите через минуту.');
      active++;
      const abort = new AbortController();
      res.on('close',()=>abort.abort());
      try {
        const chunks = [];
        let size = 0;
        for await (const chunk of req) {
          size += chunk.length;
          if (size > 256*1024) return fail(res,413,'Слишком большой контекст. Начните новый чат.');
          chunks.push(chunk);
        }
        const body = JSON.parse(Buffer.concat(chunks).toString());
        const plan = planFor(env, body.model);
        if (!plan || !Array.isArray(body.messages) || !body.messages.length ||
            body.messages.length > 128 || !body.messages.every(m=>m &&
              ['system','user','assistant'].includes(m.role) && typeof m.content === 'string'))
          return fail(res,400,'Проверьте режим и сообщения.');
        const stream = body.stream === true;
        const messages = body.messages.map(({role,content})=>({role,content}));
        const max_tokens = Number.isInteger(body.max_tokens) && body.max_tokens > 0
          ? Math.min(body.max_tokens,2048) : 2048;
        const deadline = Date.now()+145000;
        for (const [index,target] of plan.entries()) {
          if (abort.signal.aborted) return;
          const headers = {'content-type':'application/json'};
          if (target.key) headers.authorization = `Bearer ${target.key}`;
          if (target.hdr) Object.assign(headers, target.hdr);
          const remaining = deadline-Date.now();
          if (remaining <= 0) break;
          const timeout = Math.min(35000,Math.floor(remaining/(plan.length-index)));
          const signal = AbortSignal.any([abort.signal,AbortSignal.timeout(timeout)]);
          try {
            const upstream = await request(target.url, {
              method:'POST', headers, redirect:'error', signal,
              body:JSON.stringify({model:target.model,messages,stream,max_tokens,temperature:0.2})
            });
            if (!upstream.ok) {
              await upstream.body?.cancel();
              console.warn(target.name,upstream.status);
              continue;
            }
            let text = '';
            for await (const piece of content(upstream)) {
              text += piece;
              if (text.length > 256*1024) throw Error('oversize answer');
              if (!stream || !text.trim()) continue;
              if (!res.headersSent) res.writeHead(200, {
                'content-type':'text/event-stream','cache-control':'no-store',
                'x-accel-buffering':'no','x-agent-provider':target.name
              });
              const event = {model:body.model,choices:[{index:0,delta:{content:piece}}]};
              if (!res.write(`data: ${JSON.stringify(event)}\n\n`)) await once(res,'drain',{signal});
            }
            if (!text.trim()) continue;
            if (stream) return res.end('data: [DONE]\n\n');
            res.setHeader('x-agent-provider',target.name);
            return json(res,200,{model:body.model,choices:[{index:0,
              message:{role:'assistant',content:text},finish_reason:'stop'}]});
          } catch {
            if (res.headersSent) return res.destroy();
            console.warn(target.name,'connection or response failed');
          }
        }
        return fail(res,502,'Ни один провайдер не ответил.');
      } catch {
        if (!res.headersSent) fail(res,400,'Ошибка запроса.');
        else res.destroy();
      } finally { active--; }
    } catch (err) {
      try { console.error('GWERR', err && err.stack || err); } catch {}
      if (!res.headersSent) fail(res,500,'Внутренняя ошибка.');
      else res.destroy();
    }
  });
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const server = createGateway(process.env);
  server.listen(Number(process.env.PORT || 8080),process.env.HOST || '0.0.0.0',()=>{
    console.log('Agent7XP gateway listening',server.address().port);
  });
  process.on('SIGTERM',()=>server.close());
}