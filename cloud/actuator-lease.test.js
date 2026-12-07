import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { createServer } from 'node:net';
import { setTimeout } from 'node:timers/promises';
import test from 'node:test';

test('manual actuator requires a live hold and discards expired or released runs', { timeout: 10000 }, async (t) => {
  const listener = createServer().listen(0, '127.0.0.1');
  await once(listener, 'listening');
  const { port } = listener.address();
  await new Promise((resolve) => listener.close(resolve));

  const source = `
    import { stubWebSessionStore } from ${JSON.stringify(import.meta.resolve('./test-support/web-session-store.js'))};
    const webSessions = stubWebSessionStore();
    const fetchProvider = globalThis.fetch;
    globalThis.fetch = async (url, options) => {
      if (String(url).endsWith('/auth/v1/token?grant_type=password')) {
        return Response.json({
          expires_in: 3600, access_token: 'test-access-token',
          user: { id: 'ad122c01-a5d3-46e0-95f9-c455b5234911', app_metadata: { kaew_web: true } },
        });
      }
      return await webSessions.request(url, options) ?? fetchProvider(url, options);
    };
  `;
  const preload = 'data:text/javascript;base64,' + Buffer.from(source).toString('base64');
  const server = spawn(process.execPath, ['--import', preload, 'cloud/server.js'], {
    env: {
      ...process.env, PORT: String(port), KAEW_DEVICE_TOKEN: 'test-actuator-token',
      RENDER_EXTERNAL_URL: '', SUPABASE_URL: 'https://test-supabase.example',
      SUPABASE_PUBLISHABLE_KEY: 'test-publishable-key', SUPABASE_SECRET_KEY: 'test-secret-key',
    },
  });
  const exited = once(server, 'exit');
  t.after(async () => {
    server.kill();
    await exited;
  });
  await Promise.race([
    once(server.stdout, 'data'),
    exited.then(([code]) => { throw new Error('Actuator server exited with ' + code); }),
  ]);

  const origin = 'http://127.0.0.1:' + port;
  const endpoint = origin + '/api/actuator';
  const login = await fetch(origin + '/login', {
    method: 'POST', redirect: 'manual', headers: { Origin: origin },
    body: new URLSearchParams({ username: 'admin', password: 'test-password' }),
  });
  assert.equal(login.status, 303);
  const cookie = login.headers.get('set-cookie').split(';')[0];
  const authorization = { Authorization: 'Bearer test-actuator-token' };
  let sequence = 0;
  const command = (command, runId, clientId = 'test-client') => fetch(endpoint + '/commands', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', Origin: origin, Cookie: cookie },
    body: JSON.stringify({ command, runId, clientId, sequence: ++sequence }),
  });
  const next = () => fetch(endpoint + '/next', { headers: authorization });

  const open = await command('open');
  assert.equal(open.status, 202);
  const { id } = await open.json();
  assert.equal((await next()).status, 204, 'a lone open must not arm the relay');

  assert.equal((await command('renew', id)).status, 202);
  const active = await next();
  assert.equal(active.status, 200);
  assert.equal(active.headers.get('cache-control'), 'no-store');
  const lease = await active.json();
  assert.equal(lease.id, id);
  assert.equal(lease.command, 'hold');
  assert.ok(lease.expiresAt > Date.now());
  assert.equal((await command('pulse')).status, 409, 'a pulse cannot interrupt a hold');
  assert.equal((await command('open', undefined, 'other-client')).status, 409);
  assert.equal((await command('renew', id, 'other-client')).status, 409);

  await setTimeout(Math.max(0, lease.expiresAt - Date.now() + 30));
  assert.equal((await next()).status, 204, 'an offline Gateway must not receive an expired open');
  assert.equal((await command('renew', id)).status, 409);

  const nextOpen = await command('open');
  assert.equal(nextOpen.status, 202);
  const { id: nextId } = await nextOpen.json();
  assert.equal((await command('renew', nextId)).status, 202);
  assert.equal((await command('close', nextId, 'other-client')).status, 202);
  assert.equal((await next()).status, 200);
  assert.equal((await command('close', nextId)).status, 202);
  assert.equal((await next()).status, 204);
  assert.equal((await command('renew', nextId)).status, 409);

  // Long-poll: a Gateway that already knows the state waits for the next change.
  const idleSince = Date.now();
  const idlePoll = fetch(endpoint + '/next?since=idle', { headers: authorization });
  await setTimeout(150);
  const heldOpen = await command('open');
  const { id: heldId } = await heldOpen.json();
  const firstRenew = await command('renew', heldId);
  assert.equal((await firstRenew.json()).delivered, true, 'a waiting Gateway gets the hold before the renew returns');
  const woken = await idlePoll;
  assert.equal(woken.status, 200, 'the waiting Gateway is woken by the hold');
  assert.ok(Date.now() - idleSince < 2000);
  const heldLease = await woken.json();
  assert.equal(heldLease.id, heldId);
  assert.equal((await (await command('renew', heldId)).json()).delivered, true);

  const current = await (await next()).json();
  const heldPoll = fetch(endpoint + '/next?since=' + heldId + '@' + current.expiresAt, { headers: authorization });
  await setTimeout(100);
  const closedAt = Date.now();
  assert.equal((await command('close', heldId)).status, 202);
  assert.equal((await heldPoll).status, 204, 'close wakes the waiting Gateway');
  assert.ok(Date.now() - closedAt < 500, 'close reaches the Gateway at once');

  const pulsePoll = fetch(endpoint + '/next?since=idle', { headers: authorization });
  pulsePoll.catch(() => {});
  await setTimeout(100);
  const pulseStartedAt = Date.now();
  const pulse = await command('pulse');
  const pulseAcceptedAt = Date.now();
  assert.equal(pulse.status, 202);
  const { id: pulseId, expiresAt } = await pulse.json();
  assert.ok(expiresAt >= pulseStartedAt + 1000 && expiresAt <= pulseAcceptedAt + 1000);
  const activePulse = await pulsePoll;
  assert.equal(activePulse.status, 200);
  assert.deepEqual(await activePulse.json(), { id: pulseId, command: 'hold', expiresAt });

  assert.equal((await command('pulse')).status, 409, 'a second click cannot extend the pulse');
  assert.equal((await command('open')).status, 409, 'hold cannot replace the pulse');
  assert.equal((await command('renew', pulseId)).status, 409, 'a pulse cannot be renewed');
  assert.equal((await fetch(endpoint + '/next?since=' + pulseId + '@' + expiresAt, { headers: authorization })).status, 204);
  assert.equal((await next()).status, 204, 'an expired pulse cannot open the relay');

  // The automatic refill switch rides on the lease poll and wakes a waiting Gateway.
  const autoRefill = enabled => fetch(origin + '/api/hydration/auto-refill', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', Origin: origin, Cookie: cookie },
    body: JSON.stringify({ enabled }),
  });
  assert.equal((await next()).headers.get('x-kaew-auto-refill'), '1');
  const offSince = Date.now();
  const offPoll = fetch(endpoint + '/next?since=idle', { headers: authorization });
  await setTimeout(100);
  assert.equal((await autoRefill(false)).status, 200);
  const off = await offPoll;
  assert.equal(off.status, 204);
  assert.equal(off.headers.get('x-kaew-auto-refill'), '0');
  assert.ok(Date.now() - offSince < 2000, 'switching off must wake the Gateway');
  const onPoll = fetch(endpoint + '/next?since=idle~off', { headers: authorization });
  await setTimeout(100);
  assert.equal((await autoRefill(true)).status, 200);
  assert.equal((await onPoll).headers.get('x-kaew-auto-refill'), '1');
});
