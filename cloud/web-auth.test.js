import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { createServer } from 'node:http';
import test from 'node:test';

test('Kaew requires a Supabase login for pages, data and web controls', async (t) => {
  const supabase = createServer(async (req, res) => {
    assert.equal(req.url, '/auth/v1/token?grant_type=password');
    assert.equal(req.headers.apikey, 'test-publishable-key');
    const { email, password } = await new Response(req).json();
    assert.equal(email, 'admin@kaew-cloud.onrender.com');
    res.writeHead(password === 'incorrect' ? 400 : 200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({
      expires_in: 3600,
      user: { app_metadata: { kaew_web: password === 'test-password' } },
    }));
  }).listen(0, '127.0.0.1');
  await once(supabase, 'listening');
  t.after(() => { supabase.closeAllConnections(); supabase.close(); });

  const server = spawn(process.execPath, ['cloud/server.js'], {
    env: {
      ...process.env,
      PORT: '0',
      RENDER_EXTERNAL_URL: 'https://kaew-cloud.onrender.com',
      SUPABASE_URL: 'http://127.0.0.1:' + supabase.address().port,
      SUPABASE_PUBLISHABLE_KEY: 'test-publishable-key',
      KAEW_DEVICE_TOKEN: 'test-gateway-token',
    },
  });
  const exited = once(server, 'exit');
  t.after(async () => { server.kill(); await exited; });
  const [output] = await Promise.race([
    once(server.stdout, 'data'),
    exited.then(([code]) => { throw new Error('Kaew server exited with ' + code); }),
  ]);
  const origin = 'http://127.0.0.1:' + /listening on (\d+)/.exec(output.toString())[1];
  const request = (path, options) => fetch(origin + path, { redirect: 'manual', ...options });
  const diagram = '/archify/kaew.html';

  assert.equal((await request('/')).headers.get('location'), '/login');
  assert.equal((await request(diagram)).headers.get('location'), '/login?next=%2Farchify%2Fkaew.html');
  assert.equal((await request('/app.js')).status, 303);
  for (const path of ['/api/voice', '/api/sensors', '/api/sensors/events', '/api/sensors/history']) {
    assert.equal((await request(path)).status, 401, path);
  }
  for (const path of ['/api/actuator/commands', '/api/tts', '/api/sensors/clear']) {
    assert.equal((await request(path, { method: 'POST' })).status, 401, path);
  }
  assert.equal((await request('/api/tts/next')).status, 401);
  const gateway = { Authorization: 'Bearer test-gateway-token' };
  assert.equal((await request('/api/tts/next', { headers: gateway })).status, 204);
  assert.equal((await request('/api/voice', { headers: gateway })).status, 401);
  assert.match(await (await request('/login')).text(), /autocomplete="current-password"/);

  const login = (password, from = 'https://kaew-cloud.onrender.com', next = diagram) =>
    request('/login', {
      method: 'POST',
      headers: { Origin: from },
      body: new URLSearchParams({ username: 'ADMIN', password, next }),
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
  assert.equal((await request('/api/voice', { headers })).status, 200);
  assert.equal((await request('/api/tts/next', { headers })).status, 401);
  assert.equal((await request('/api/actuator/commands', {
    method: 'POST',
    headers: { ...headers, Origin: 'https://other.example' },
  })).status, 403);
  assert.equal((await login('test-password', headers.Origin, '//other.example')).headers.get('location'), '/');
  assert.equal((await request('/logout', { method: 'POST', headers })).status, 303);
  assert.equal((await request('/api/voice', { headers })).status, 401);
});
