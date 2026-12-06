import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { createServer } from 'node:http';
import { readFile } from 'node:fs/promises';
import { PGlite } from '@electric-sql/pglite';
import test from 'node:test';
import { stubWebSessionStore } from './test-support/web-session-store.js';

test('Kaew requires a Supabase login for pages, data and web controls', async (t) => {
  const measurements = new Map();
  const drinks = new Map();
  let dailyGoal = null;
  const accounts = new Map([
    ['admin', 'ad122c01-a5d3-46e0-95f9-c455b5234911'],
    ['second', '2bfc72f2-32de-4e63-816e-981ed33814b1'],
  ]);
  const webSessions = stubWebSessionStore();
  const supabase = createServer(async (req, res) => {
    if (await webSessions.respond(req, res)) return;
    const url = new URL(req.url, 'http://localhost');
    if (url.pathname === '/rest/v1/rpc/kaew_hydration_daily') {
      assert.equal(req.headers.apikey, 'test-secret-key');
      const { owner_id, new_goal_ml, drink_event_id, drink_ml } = await new Response(req).json();
      assert.equal(owner_id, accounts.get('admin'));
      if (new_goal_ml !== undefined) dailyGoal = new_goal_ml;
      if (drink_event_id && !drinks.has(drink_event_id)) drinks.set(drink_event_id, drink_ml);
      const total = [...drinks.values()].reduce((sum, ml) => sum + ml, 0);
      res.writeHead(200, { 'Content-Type': 'application/json' });
      return res.end(JSON.stringify({ date: '2026-12-06', total_today_ml: total, goal_today_ml: dailyGoal }));
    }
    if (url.pathname === '/rest/v1/kaew_body_measurements') {
      assert.equal(req.headers.apikey, 'test-publishable-key');
      const owner = req.headers.authorization?.slice('Bearer token-'.length);
      assert.ok(accounts.has(owner));
      if (req.method === 'GET') {
        const saved = measurements.get(owner);
        res.writeHead(200, { 'Content-Type': 'application/json' });
        return res.end(JSON.stringify(saved ? [saved] : []));
      }
      assert.equal(url.searchParams.get('on_conflict'), 'user_id');
      assert.equal(req.headers.prefer, 'resolution=merge-duplicates,return=minimal');
      const { user_id, weight, height } = await new Response(req).json();
      assert.equal(user_id, accounts.get(owner));
      measurements.set(owner, { weight, height });
      res.writeHead(201);
      return res.end();
    }
    assert.equal(req.url, '/auth/v1/token?grant_type=password');
    assert.equal(req.headers.apikey, 'test-publishable-key');
    const { email, password } = await new Response(req).json();
    const username = email.split('@')[0];
    assert.ok(accounts.has(username));
    res.writeHead(password === 'incorrect' ? 400 : 200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({
      expires_in: 3600,
      access_token: 'token-' + username,
      user: { id: accounts.get(username), app_metadata: { kaew_web: password === 'test-password' } },
    }));
  }).listen(0, '127.0.0.1');
  await once(supabase, 'listening');
  t.after(() => { supabase.closeAllConnections(); supabase.close(); });

  let origin;
  const startKaew = async () => {
    const server = spawn(process.execPath, ['cloud/server.js'], {
      env: {
        ...process.env,
        PORT: '0',
        RENDER_EXTERNAL_URL: 'https://kaew-cloud.onrender.com',
        SUPABASE_URL: 'http://127.0.0.1:' + supabase.address().port,
        SUPABASE_PUBLISHABLE_KEY: 'test-publishable-key',
        SUPABASE_SECRET_KEY: 'test-secret-key',
        KAEW_DEVICE_TOKEN: 'test-gateway-token',
        KAEW_GATEWAY_PROFILE_USER_ID: accounts.get('admin'),
        TYPHOON_API_KEY: '',
      },
    });
    const exited = once(server, 'exit');
    const [output] = await Promise.race([
      once(server.stdout, 'data'),
      exited.then(([code]) => { throw new Error('Kaew server exited with ' + code); }),
    ]);
    origin = 'http://127.0.0.1:' + /listening on (\d+)/.exec(output.toString())[1];
    return async () => { server.kill(); await exited; };
  };
  let stopKaew = await startKaew();
  t.after(() => stopKaew());
  const request = (path, options) => fetch(origin + path, { redirect: 'manual', ...options });
  const diagram = '/archify/kaew.html';
  const hydrationDailyPath = '/api/hydration/daily';

  assert.equal((await request('/')).headers.get('location'), '/login');
  assert.equal((await request(diagram)).headers.get('location'), '/login?next=%2Farchify%2Fkaew.html');
  assert.equal((await request('/app.js')).status, 303);
  for (const path of ['/api/voice', '/api/sensors', '/api/sensors/events', '/api/voice/events', '/api/sensors/history', '/api/body-data']) {
    assert.equal((await request(path)).status, 401, path);
  }
  for (const path of ['/api/actuator/commands', '/api/tts', '/api/sensors/clear', '/api/body-data']) {
    assert.equal((await request(path, { method: 'POST' })).status, 401, path);
  }
  assert.equal((await request('/api/tts/next')).status, 401);
  const gateway = { Authorization: 'Bearer test-gateway-token' };
  assert.equal((await request('/api/tts/next', { headers: gateway })).status, 204);
  assert.equal((await request('/api/voice', { headers: gateway })).status, 401);
  assert.equal((await request(hydrationDailyPath, { headers: gateway })).status, 401);
  assert.equal((await request(hydrationDailyPath, { method: 'POST' })).status, 401);
  assert.match(await (await request('/login')).text(), /autocomplete="current-password"/);

  const login = (password, from = 'https://kaew-cloud.onrender.com', next = diagram, username = 'ADMIN') =>
    request('/login', {
      method: 'POST',
      headers: { Origin: from },
      body: new URLSearchParams({ username, password, next }),
    });
  assert.equal((await login('test-password', 'https://other.example')).status, 403);
  assert.equal((await login('incorrect')).status, 401);
  assert.equal((await login('unapproved-user')).status, 401);
  const signedIn = await login('test-password');
  assert.equal(signedIn.status, 303);
  assert.equal(signedIn.headers.get('location'), diagram);
  const setCookie = signedIn.headers.get('set-cookie');
  assert.match(setCookie, /HttpOnly; SameSite=Lax; Secure/);
  const headers = { Cookie: setCookie.split(';')[0], Origin: 'https://kaew-cloud.onrender.com' };
  assert.equal((await request(diagram, { headers })).status, 200);
  assert.match(await (await request('/', { headers })).text(), /id="hydration-daily-form"/);

  await stopKaew();
  stopKaew = await startKaew();
  assert.equal((await request(diagram, { headers })).status, 200);
  assert.equal((await request('/api/body-data', { headers })).status, 200);

  webSessions.setAvailable(false);
  assert.equal((await request(diagram, { headers })).status, 503);
  assert.equal((await request('/logout', { method: 'POST', headers })).status, 503);
  assert.equal((await login('test-password')).status, 503);
  webSessions.setAvailable(true);
  assert.equal((await request(diagram, { headers })).status, 200);

  const saveGoal = (origin) => request(hydrationDailyPath, {
    method: 'POST',
    headers: { ...headers, Origin: origin, 'Content-Type': 'application/json' },
    body: JSON.stringify({ goal_today_ml: 1200 }),
  });
  assert.equal((await saveGoal('https://other.example')).status, 403);
  assert.equal((await saveGoal(headers.Origin)).status, 200);
  const drink = () => request('/api/hydration/decision', {
    method: 'POST',
    headers: { ...gateway, 'Content-Type': 'application/json' },
    body: JSON.stringify({ eventId: 'drink-123', estimated_drunk_ml: 90, water_left_ml: 60, max_water_ml: 190 }),
  });
  assert.equal((await drink()).status, 503);
  assert.equal((await drink()).status, 503);
  assert.deepEqual(await (await request(hydrationDailyPath, { headers })).json(), {
    date: '2026-12-06', total_today_ml: 90, goal_today_ml: 1200,
  });
  assert.equal((await request('/api/voice', { headers })).status, 200);
  assert.equal((await request('/api/tts/next', { headers })).status, 401);
  assert.equal((await request('/api/actuator/commands', {
    method: 'POST',
    headers: { ...headers, Origin: 'https://other.example' },
  })).status, 403);
  assert.equal((await login('test-password', headers.Origin, '//other.example')).headers.get('location'), '/');
  const bodyDataPath = '/api/body-data';
  const saveBodyData = (data) => request(bodyDataPath, {
    method: 'POST',
    headers: { ...headers, 'Content-Type': 'application/json' },
    body: JSON.stringify(data),
  });
  assert.equal(await (await request(bodyDataPath, { headers })).json(), null);
  assert.equal((await saveBodyData({ weight: 64.55, height: 172 })).status, 400);
  assert.equal((await saveBodyData({ weight: 64.5, height: 172 })).status, 204);
  assert.equal((await saveBodyData({ weight: 65, height: 172.1 })).status, 204);
  assert.deepEqual(await (await request(bodyDataPath, { headers })).json(), { weight: 65, height: 172.1 });
  const stream = await request('/api/voice/events', { headers, signal: AbortSignal.timeout(3000) });
  assert.equal(stream.status, 200);
  assert.equal((await request('/logout', { method: 'POST', headers })).status, 303);
  await stream.text();
  assert.equal((await request(bodyDataPath, { headers })).status, 401);
  const second = await login('test-password', headers.Origin, '/', 'second');
  assert.equal(second.status, 303);
  const secondHeaders = { Cookie: second.headers.get('set-cookie').split(';')[0] };
  assert.equal(await (await request(bodyDataPath, { headers: secondHeaders })).json(), null);
  assert.equal((await request(hydrationDailyPath, { headers: secondHeaders })).status, 403);
  assert.equal((await request('/api/voice', { headers })).status, 401);
  for (const row of webSessions.sessions.values()) row.expires_at = new Date(0).toISOString();
  assert.equal((await request(bodyDataPath, { headers: secondHeaders })).status, 401);
});

test('web session migration grants only the service role access and rolls back failed rotation', async (t) => {
  const db = new PGlite();
  t.after(() => db.close());
  const userId = 'ad122c01-a5d3-46e0-95f9-c455b5234911';
  await db.exec(`
    create role anon;
    create role authenticated;
    create role service_role bypassrls;
    create schema auth;
    create table auth.users (id uuid primary key);
  `);
  await db.query('insert into auth.users values ($1)', [userId]);
  const migration = new URL('../supabase/migrations/20261206153933_kaew_web_sessions.sql', import.meta.url);
  await db.exec(await readFile(migration, 'utf8'));
  for (const role of ['anon', 'authenticated']) {
    const { rows } = await db.query(`
      select has_table_privilege($1, 'public.kaew_web_sessions', 'SELECT,INSERT,UPDATE,DELETE') as table_access,
             has_function_privilege($1, 'public.kaew_start_web_session(text,uuid,text,timestamptz,text)', 'EXECUTE') as rotate
    `, [role]);
    assert.deepEqual(rows[0], { table_access: false, rotate: false });
  }

  await db.exec('set role service_role');
  const save = (hash, owner, expiry, previous = null) =>
    db.query('select public.kaew_start_web_session($1, $2, $3, $4, $5)',
      [hash, owner, 'test-token', expiry, previous]);
  const expiresSoon = new Date(Date.now() + 60000).toISOString();
  await save('expired', userId, new Date(0).toISOString());
  await save('previous', userId, expiresSoon);
  await assert.rejects(save('replacement', '11111111-1111-4111-8111-111111111111', expiresSoon, 'previous'),
    { code: '23503' });
  const hashes = async () => (await db.query('select session_hash from public.kaew_web_sessions')).rows;
  assert.deepEqual(await hashes(), [{ session_hash: 'previous' }]);
  await save('replacement', userId, expiresSoon, 'previous');
  assert.deepEqual(await hashes(), [{ session_hash: 'replacement' }]);
  await db.query('delete from public.kaew_web_sessions where session_hash = $1', ['replacement']);
  assert.deepEqual(await hashes(), []);
});
