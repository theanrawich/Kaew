import { createHash, randomBytes } from 'node:crypto';
import { readFileSync } from 'node:fs';

const loginPage = readFileSync(new URL('./login.html', import.meta.url), 'utf8');
const destinations = new Set(['/', '/index.html', '/voice', '/tts', '/archify/kaew.html']);
const deployedOrigin = process.env.RENDER_EXTERNAL_URL;
const cookieName = deployedOrigin?.startsWith('https:') ? '__Host-kaew-session' : 'kaew-session';
const secureCookie = cookieName.startsWith('__Host-') ? '; Secure' : '';
const openStreams = new Map();

export function sameOrigin(req) {
  return req.headers.origin === (deployedOrigin || 'http://' + req.headers.host);
}

function sessionId(req) {
  return req.headers.cookie?.split(';').map(part => part.trim())
    .find(part => part.startsWith(cookieName + '='))?.slice(cookieName.length + 1);
}

function sessionHash(req) {
  const id = sessionId(req);
  if (id && /^[A-Za-z0-9_-]{43}$/.test(id)) return hashId(id);
}

function hashId(id) {
  return createHash('sha256').update(id).digest('hex');
}

async function sessionRequest(path, method, body) {
  const key = process.env.SUPABASE_SECRET_KEY;
  if (!key || !process.env.SUPABASE_URL) throw new Error('Missing session storage configuration');
  const response = await fetch(new URL('/rest/v1/' + path, process.env.SUPABASE_URL), {
    method,
    headers: { apikey: key, 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
    signal: AbortSignal.timeout(5000),
  });
  if (!response.ok) throw new Error('Session storage request failed');
  return response;
}

export async function webSession(req) {
  const hash = sessionHash(req);
  if (!hash) return;

  const response = await sessionRequest(
    'kaew_web_sessions?select=user_id,access_token,expires_at&session_hash=eq.' + hash,
    'GET',
  );
  const [row] = await response.json();
  const expiresAt = Date.parse(row?.expires_at);
  if (expiresAt > Date.now()) {
    return { hash, expiresAt, userId: row.user_id, accessToken: row.access_token };
  }
}

function closeStreams(hash) {
  for (const stream of openStreams.get(hash) ?? []) stream.end();
}

export function trackSessionStream(req, res, session) {
  const streams = openStreams.get(session.hash) ?? new Set();
  openStreams.set(session.hash, streams);
  streams.add(res);
  const expiry = setTimeout(() => res.end(), session.expiresAt - Date.now()).unref();
  // A logout may reach another Render instance during a deployment.
  let recheck;
  const verify = async () => {
    try {
      if (!await webSession(req)) return res.end();
    } catch {
      return res.end();
    }
    if (!res.writableEnded && !res.destroyed) recheck = setTimeout(verify, 15000).unref();
  };
  recheck = setTimeout(verify, 15000).unref();
  res.once('close', () => {
    clearTimeout(expiry);
    clearTimeout(recheck);
    streams.delete(res);
    if (streams.size === 0) openStreams.delete(session.hash);
  });
}

function setCookie(res, id, maxAge) {
  res.setHeader('Set-Cookie', `${cookieName}=${id}; Path=/; Max-Age=${maxAge}; HttpOnly; SameSite=Lax${secureCookie}`);
}

export function redirectToLogin(res, next) {
  const query = destinations.has(next) && next !== '/' ? '?next=' + encodeURIComponent(next) : '';
  res.writeHead(303, { Location: '/login' + query });
  res.end();
}

function renderLogin(res, status, next, message = '') {
  res.writeHead(status, {
    'Content-Type': 'text/html; charset=utf-8',
    'Content-Security-Policy': "default-src 'none'; style-src 'unsafe-inline' https://fonts.googleapis.com; font-src https://fonts.gstatic.com; form-action 'self'; base-uri 'none'; frame-ancestors 'none'",
  });
  res.end(loginPage.replace('{{next}}', next).replace('{{message}}', message));
}

export async function handleLogin(req, res, url, readBody) {
  if (req.method === 'GET') {
    const next = url.searchParams.get('next');
    return renderLogin(res, 200, destinations.has(next) ? next : '/');
  }

  let form;
  try { form = new URLSearchParams((await readBody(req, 4096)).toString('utf8')); }
  catch { return renderLogin(res, 400, '/', 'อ่านข้อมูลเข้าสู่ระบบไม่สำเร็จ'); }
  const next = destinations.has(form.get('next')) ? form.get('next') : '/';
  const username = form.get('username')?.trim().toLowerCase() ?? '';
  const password = form.get('password') ?? '';
  const invalidLogin = 'ชื่อผู้ใช้หรือรหัสผ่านไม่ถูกต้อง';
  if (!/^[a-z0-9][a-z0-9_-]{0,31}$/.test(username) || !password || password.length > 1024) {
    return renderLogin(res, 401, next, invalidLogin);
  }

  const apiKey = process.env.SUPABASE_PUBLISHABLE_KEY;
  try {
    if (!apiKey || !process.env.SUPABASE_URL) throw new Error('Missing Supabase Auth configuration');
    const auth = await fetch(new URL('/auth/v1/token?grant_type=password', process.env.SUPABASE_URL), {
      method: 'POST',
      headers: { apikey: apiKey, 'Content-Type': 'application/json' },
      body: JSON.stringify({ email: username + '@kaew-cloud.onrender.com', password }),
      signal: AbortSignal.timeout(8000),
    });
    if (auth.status === 429) return renderLogin(res, 429, next, 'ลองเข้าสู่ระบบบ่อยเกินไป กรุณารอสักครู่');
    if (auth.status === 400 || auth.status === 401 || auth.status === 422) {
      return renderLogin(res, 401, next, invalidLogin);
    }
    if (!auth.ok) throw new Error('Supabase Auth request failed');
    const result = await auth.json();
    if (result.user?.app_metadata?.kaew_web !== true) return renderLogin(res, 401, next, invalidLogin);
    const lifetime = Math.min(result.expires_in, 3600);
    if (!Number.isSafeInteger(lifetime) || lifetime <= 0) throw new Error('Invalid Supabase session lifetime');

    if (!result.user.id || typeof result.access_token !== 'string' || !result.access_token) {
      throw new Error('Invalid Supabase session');
    }
    const previousHash = sessionHash(req);
    const id = randomBytes(32).toString('base64url');
    const expiresAt = Date.now() + lifetime * 1000;
    await sessionRequest('rpc/kaew_start_web_session', 'POST', {
      new_hash: hashId(id),
      owner_id: result.user.id,
      new_access_token: result.access_token,
      expiry: new Date(expiresAt).toISOString(),
      previous_hash: previousHash ?? null,
    });
    closeStreams(previousHash);
    setCookie(res, id, lifetime);
    res.writeHead(303, { Location: next });
    res.end();
  } catch {
    renderLogin(res, 503, next, 'ระบบเข้าสู่ระบบไม่พร้อมใช้งาน กรุณาลองใหม่');
  }
}

export async function handleLogout(req, res) {
  const hash = sessionHash(req);
  if (hash) {
    await sessionRequest('kaew_web_sessions?session_hash=eq.' + hash, 'DELETE');
    closeStreams(hash);
  }
  setCookie(res, '', 0);
  redirectToLogin(res);
}
