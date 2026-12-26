import { createServer } from 'node:http';
import { pathToFileURL } from 'node:url';
import { once } from 'node:events';
import { randomBytes } from 'node:crypto';

const opencodeSession = 'ses_' + randomBytes(16).toString('hex');

function routes(env) {
  const mk = (n,u,model,key,hdr) => ({name:n,url:u,key:key||undefined,model,hdr:hdr||undefined});
  const k1 = v => v ? [v] : [];
  const ones = {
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
      ann:env.ENABLE_OPENCODE==='1', keys:k1(env.OPENCODE_KEY),
      hdr:{
        'User-Agent':'opencode/latest/2.0.29/cli',
        'HTTP-Referer':'https://opencode.ai',
        'X-Title':'opencode',
        'X-Session-ID': env.OPENCODE_SESSION_ID || opencodeSession
      } }
  };
  const mod = (id,tier) => {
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
  };
  const chain = (order,tier) => order.flatMap(id => {
    const s = ones[id];
    if (!s) return [];
    if (s.keys.length) return s.keys.map(k => mk(s.n,s.u,mod(id,tier),k));
    if (s.ann) return [mk(s.n,s.u,mod(id,tier),undefined)];
    return [];
  });
  // Порядок «Быстро» и «Обычно»: Groq → Surplus → AnyModel → Gemini → GigaChat → DeepSeek → OpenRouter → LLM7 → Kilo.
  // «Тщательно»: Surplus первым (большая модель), дальше тот же хвост. OpenCode Zen — неофициальный
  // бесплатный маршрут (требует спец-заголовки, без Authorization), включается флагом ENABLE_OPENCODE=1.
  // Без ключа/флага маршрут пропускается.
  const fastOrder = ['groq','surplus','any','gemini','gigachat','deepseek','openrouter','opencode','llm7','kilo'];
  const deepOrder = ['surplus','groq','any','gemini','gigachat','deepseek','openrouter','opencode','llm7','kilo'];
  return new Map([
    ['agent-fast',   chain(fastOrder,'fast')],
    ['agent-normal', chain(fastOrder,'normal')],
    ['agent-deep',   chain(deepOrder,'deep')]
  ]);
}

function json(res, code, data) {
  res.writeHead(code, {'content-type':'application/json; charset=utf-8','cache-control':'no-store'});
  res.end(JSON.stringify(data));
}
const fail = (res, code, message) => json(res, code, {error:{message}});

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

export function createGateway(env, request = fetch) {
  const plans = routes(env);
  const clients = new Map((env.AGENT_TOKENS || '').split(',').map(s=>s.trim())
    .filter(Boolean).map(token=>[`Bearer ${token}`, {start:0, count:0}]));
  if (!clients.size || [...clients.keys()].some(s=>s.length < 39))
    throw Error('Set AGENT_TOKENS: at least 32 characters per client token');
  if (!plans.get('agent-fast').length) throw Error('Configure at least one provider');
  const rpm = Number(env.RPM || 12);
  if (!Number.isSafeInteger(rpm) || rpm < 1) throw Error('Invalid RPM');
  let active = 0;
  return createServer({requestTimeout:15000}, async (req,res) => {
    if (req.method === 'GET' && req.url === '/health') return json(res,200,{ok:true});
    const client = clients.get(req.headers.authorization);
    if (!client) return fail(res,401,'Неверный токен Agent7XP.');
    if (req.method === 'GET' && req.url === '/v1/models')
      return json(res,200,{object:'list',data:[...plans.keys()].map(id=>({id,object:'model'}))});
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
      const plan = plans.get(body.model);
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
  });
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const server = createGateway(process.env);
  server.listen(Number(process.env.PORT || 8080),process.env.HOST || '0.0.0.0',()=>{
    console.log('Agent7XP gateway listening',server.address().port);
  });
  process.on('SIGTERM',()=>server.close());
}
