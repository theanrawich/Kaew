import { randomBytes } from 'node:crypto';
import { readFileSync } from 'node:fs';

const loginPage = readFileSync(new URL('./login.html', import.meta.url), 'utf8');
const destinations = new Set(['/', '/index.html', '/voice', '/tts', '/archify/kaew.html']);
const deployedOrigin = process.env.RENDER_EXTERNAL_URL;
const cookieName = deployedOrigin?.startsWith('https:') ? '__Host-kaew-session' : 'kaew-session';
const secureCookie = cookieName.startsWith('__Host-') ? '; Secure' : '';
const sessions = new Map();

export function sameOrigin(req) {
  return req.headers.origin === (deployedOrigin || 'http://' + req.headers.host);
}

function sessionId(req) {
  return req.headers.cookie?.split(';').map(part => part.trim())
    .find(part => part.startsWith(cookieName + '='))?.slice(cookieName.length + 1);
}

function endSession(id) {
  const session = sessions.get(id);
  if (!session) return;
  sessions.delete(id);
  clearTimeout(session.timer);
  for (const stream of session.streams) stream.end();
}

export function webSession(req) {
  const id = sessionId(req);
  const session = sessions.get(id);
  if (session?.expiresAt <= Date.now()) {
    endSession(id);
    return undefined;
  }
  return session;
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

    endSession(sessionId(req));
    const id = randomBytes(32).toString('base64url');
    const timer = setTimeout(() => endSession(id), lifetime * 1000).unref();
    sessions.set(id, {
      expiresAt: Date.now() + lifetime * 1000,
      timer,
      streams: new Set(),
      userId: result.user.id,
      accessToken: result.access_token,
    });
    setCookie(res, id, lifetime);
    res.writeHead(303, { Location: next });
    res.end();
  } catch {
    renderLogin(res, 503, next, 'ระบบเข้าสู่ระบบไม่พร้อมใช้งาน กรุณาลองใหม่');
  }
}

export function handleLogout(req, res) {
  endSession(sessionId(req));
  setCookie(res, '', 0);
  redirectToLogin(res);
}
