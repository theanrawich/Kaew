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

  const server = spawn(process.execPath, ['cloud/server.js'], {
    env: { ...process.env, PORT: String(port), KAEW_DEVICE_TOKEN: 'test-actuator-token' },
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

  const endpoint = 'http://127.0.0.1:' + port + '/api/actuator';
  const authorization = { Authorization: 'Bearer test-actuator-token' };
  let sequence = 0;
  const command = (command, runId, clientId = 'test-client') => fetch(endpoint + '/commands', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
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
});
