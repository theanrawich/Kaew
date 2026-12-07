import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { createServer } from 'node:net';
import { createServer as httpServer } from 'node:http';
import { readFile, readdir } from 'node:fs/promises';
import { PGlite } from '@electric-sql/pglite';
import test from 'node:test';
import { stubWebSessionStore } from './test-support/web-session-store.js';

test('sensor API persists authenticated batches, validates replays and reloads history after restart', async (t) => {
  const db = new PGlite();
  t.after(() => db.close());
  await db.exec(`
    create role anon;
    create role authenticated;
    create role service_role;
    create schema auth;
    create table auth.users (id uuid primary key);
    create function auth.uid() returns uuid language sql stable as $$ select null::uuid $$;
    create function auth.jwt() returns jsonb language sql stable as $$ select null::jsonb $$;
  `);
  const migrations = new URL('../supabase/migrations/', import.meta.url);
  for (const file of (await readdir(migrations)).filter((file) => file.endsWith('.sql')).sort()) {
    await db.exec(await readFile(new URL(file, migrations), 'utf8'));
  }
  const allowed = await db.query(
    "select has_function_privilege('anon', 'public.kaew_store_sensor_batch(jsonb,timestamptz)', 'execute') as anon, " +
    "has_function_privilege('service_role', 'public.kaew_store_sensor_batch(jsonb,timestamptz)', 'execute') as service",
  );
  assert.deepEqual(allowed.rows[0], { anon: false, service: true });

  let databaseOffline = false;
  let dropNextWriteResponse = false;
  let releaseWrite;
  let holdWriteResponse;
  const webSessions = stubWebSessionStore();
  const rpc = httpServer(async (req, res) => {
    if (await webSessions.respond(req, res)) return;
    res.setHeader('Content-Type', 'application/json');
    if (req.url === '/auth/v1/token?grant_type=password') {
      res.end(JSON.stringify({
        expires_in: 3600, access_token: 'test-access-token',
        user: { id: 'ad122c01-a5d3-46e0-95f9-c455b5234911', app_metadata: { kaew_web: true } },
      }));
      return;
    }
    if (databaseOffline) { res.writeHead(503); res.end('{}'); return; }
    try {
      assert.equal(req.headers.apikey, 'test-supabase-key');
      const input = JSON.parse(await new Response(req).text());
      const name = req.url.split('/').at(-1);
      const methods = {
        kaew_store_sensor_batch: [input.batch, input.render_received_at],
        kaew_sensor_snapshot: [input.include_history],
        kaew_clear_sensor_data: [],
        kaew_sensor_history: [input.sensor_filter, input.from_time, input.to_time, input.before_time, input.before_ordinal, input.page_size, input.node_filter ?? null],
      };
      assert.ok(Object.hasOwn(methods, name));
      if (name === 'kaew_store_sensor_batch' && releaseWrite) await releaseWrite;
      const args = methods[name];
      const parameters = args.map((_, index) => '$' + (index + 1)).join(', ');
      const { rows } = await db.transaction(async (transaction) => {
        await transaction.exec("set local role service_role; set local timezone = 'Asia/Bangkok';");
        return transaction.query('select public.' + name + '(' + parameters + ') as payload', args);
      });
      if (dropNextWriteResponse && name === 'kaew_store_sensor_batch') {
        dropNextWriteResponse = false;
        res.destroy();
        return;
      }
      if (name === 'kaew_store_sensor_batch' && holdWriteResponse) await holdWriteResponse();
      res.end(JSON.stringify(rows[0].payload));
    } catch (error) {
      res.writeHead(error.code === '23505' ? 409 : 500);
      res.end(JSON.stringify({ code: error.code, message: error.message }));
    }
  }).listen(0, '127.0.0.1');
  await once(rpc, 'listening');
  t.after(async () => {
    rpc.closeAllConnections();
    await new Promise((resolve) => rpc.close(resolve));
  });

  let server;
  let endpoint;
  let webHeaders;
  const start = async () => {
    const listener = createServer().listen(0, '127.0.0.1');
    await once(listener, 'listening');
    const { port } = listener.address();
    await new Promise((resolve) => listener.close(resolve));
    server = spawn(process.execPath, ['cloud/server.js'], {
      env: {
        ...process.env,
        PORT: String(port),
        RENDER_EXTERNAL_URL: '',
        KAEW_DEVICE_TOKEN: 'test-gateway-token',
        SUPABASE_URL: 'http://127.0.0.1:' + rpc.address().port,
        SUPABASE_SECRET_KEY: 'test-supabase-key',
        SUPABASE_PUBLISHABLE_KEY: 'test-publishable-key',
      },
    });
    const stderr = [];
    server.stderr.on('data', (chunk) => stderr.push(chunk));
    await Promise.race([
      once(server.stdout, 'data'),
      once(server, 'exit').then(([code]) => { throw new Error('Server exited with ' + code + ': ' + stderr.join('')); }),
    ]);
    const origin = 'http://127.0.0.1:' + port;
    endpoint = origin + '/api/sensors';
    const login = await fetch(origin + '/login', {
      method: 'POST', redirect: 'manual', headers: { Origin: origin },
      body: new URLSearchParams({ username: 'admin', password: 'test-password' }),
    });
    assert.equal(login.status, 303);
    webHeaders = { Origin: origin, Cookie: login.headers.get('set-cookie').split(';')[0] };
  };
  const stop = async () => {
    if (server.exitCode !== null || server.signalCode !== null) return;
    const exited = once(server, 'exit');
    server.kill();
    await exited;
  };
  await start();
  t.after(stop);

  const post = (body) => fetch(endpoint, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', Authorization: 'Bearer test-gateway-token' },
    body: JSON.stringify(body),
  });
  const snapshot = async () => (await fetch(endpoint, { headers: webHeaders })).json();
  const measuredAt = '2026-12-03T16:00:00Z';
  const readings = [
    { id: 'gw1-101', sensor: 'tds', value: 320, unit: 'ppm', measuredAt },
    { id: 'gw1-102', sensor: 'temperature', value: 26.4, unit: '°C', measuredAt: '2026-12-03T16:00:00.125Z' },
    { id: 'gw1-103', sensor: 'water_level', value: 1, unit: '', measuredAt: null },
    { id: 'gw1-104', sensor: 'hx711', value: 482.5, unit: 'g', measuredAt },
    { id: 'gw1-105', sensor: 'tds', value: 322, unit: 'ppm', measuredAt },
  ];

  for (const headers of [{}, { Authorization: 'Bearer wrong-token' }]) {
    const denied = await fetch(endpoint, { method: 'POST', headers, body: JSON.stringify({ readings }) });
    assert.equal(denied.status, 401);
  }

  assert.equal((await post({ value: 42, sensor: 'TDS' })).status, 400);
  assert.equal((await post({ readings: [readings[0], { ...readings[1], value: 'bad' }] })).status, 400);
  assert.equal((await snapshot()).history.length, 0);

  const response = await post({ readings });
  assert.equal(response.status, 201);
  assert.deepEqual((await response.json()).acceptedIds, readings.map(({ id }) => id));
  const replay = await post({ readings });
  assert.equal(replay.status, 201);
  assert.deepEqual((await replay.json()).acceptedIds, readings.map(({ id }) => id));
  const conflict = await post({
    readings: [{ ...readings[0], id: 'uncommitted' }, { ...readings[0], value: 321 }],
  });
  assert.equal(conflict.status, 409);
  const firstHistory = await snapshot();
  assert.deepEqual(firstHistory.history.map(({ id }) => id), readings.map(({ id }) => id));
  assert.equal(firstHistory.latestBySensor.TDS.value, 322);
  assert.equal(firstHistory.latestBySensor['Water Level'].measuredAt, null);
  assert.equal(firstHistory.history[0].measuredAt, measuredAt);
  assert.notEqual(firstHistory.history[0].timestamp, measuredAt);

  const backlog = Array.from({ length: 65 }, (_, index) => ({
    ...readings[0], id: 'gw1-' + (index + 106), value: index, measuredAt: null,
  }));
  assert.equal((await post({ readings: backlog })).status, 400);
  let resumeWrite;
  releaseWrite = new Promise((resolve) => { resumeWrite = resolve; });
  let requestFinished = false;
  const waiting = post({ readings: backlog.slice(0, 64) }).then((result) => {
    requestFinished = true;
    return result;
  });
  await new Promise((resolve) => setTimeout(resolve, 60));
  assert.equal(requestFinished, false);
  resumeWrite();
  releaseWrite = undefined;
  assert.deepEqual((await (await waiting).json()).acceptedIds, backlog.slice(0, 64).map(({ id }) => id));

  databaseOffline = true;
  const failure = await post({ readings: [backlog.at(-1)] });
  assert.equal(failure.status, 503);
  assert.equal((await failure.json()).acceptedIds, undefined);
  databaseOffline = false;
  assert.equal((await post({ readings: [backlog.at(-1)] })).status, 201);

  await stop();
  await start();
  assert.equal((await snapshot()).history.length, readings.length + backlog.length);
  assert.equal((await post({ readings })).status, 201);
  assert.equal((await snapshot()).history.length, readings.length + backlog.length);
  assert.equal((await post({ readings: [{ ...readings[0], value: 1 }] })).status, 409);

  const params = new URLSearchParams({
    sensor: 'tds', from: '2026-12-03T15:59:59Z', to: '2026-12-03T16:00:01Z', limit: '1',
  });
  const page = await (await fetch(endpoint + '/history?' + params, { headers: webHeaders })).json();
  assert.deepEqual(page.readings.map(({ id }) => id), ['gw1-105']);
  assert.ok(page.nextCursor);
  params.set('cursor', page.nextCursor);
  const older = await (await fetch(endpoint + '/history?' + params, { headers: webHeaders })).json();
  assert.deepEqual(older.readings.map(({ id }) => id), ['gw1-101']);
  assert.equal(older.nextCursor, null);
  assert.equal((await fetch(endpoint + '/history?sensor=invalid', { headers: webHeaders })).status, 400);

  const stream = await fetch(endpoint + '/events', { headers: webHeaders, signal: AbortSignal.timeout(5000) });
  const reader = stream.body.getReader();
  const readSnapshotEvent = async () => {
    const { value } = await reader.read();
    return JSON.parse(Buffer.from(value).toString('utf8').split('data: ')[1]);
  };
  try {
    const payload = await readSnapshotEvent();
    assert.equal(payload.count, readings.length + backlog.length);
    assert.equal(payload.latestBySensor.TDS.value, 64);

    const reading = { ...readings[0], id: 'gw1-171', value: 88 };
    dropNextWriteResponse = true;
    assert.equal((await post({ readings: [reading] })).status, 503);
    assert.equal((await snapshot()).count, payload.count + 1);

    const retry = await post({ readings: [reading] });
    assert.equal(retry.status, 201);
    assert.deepEqual((await retry.json()).acceptedIds, ['gw1-171']);
    const recovered = await readSnapshotEvent();
    assert.equal(recovered.count, payload.count + 1);
    assert.equal(recovered.latestBySensor.TDS.value, 88);

    const delayed = { ...reading, id: 'gw1-172' };
    let releaseResponse;
    let markCommitted;
    const responseHeld = new Promise((resolve) => { releaseResponse = resolve; });
    const writeCommitted = new Promise((resolve) => { markCommitted = resolve; });
    holdWriteResponse = () => {
      markCommitted();
      return responseHeld;
    };
    const delayedPost = post({ readings: [delayed] });

    try {
      await Promise.race([
        writeCommitted,
        delayedPost.then(() => assert.fail('The upload response must wait until the clear has committed')),
      ]);
      const clear = await fetch(endpoint + '/clear', {
        method: 'POST',
        headers: { ...webHeaders, Authorization: 'Bearer test-gateway-token' },
      });
      assert.equal(clear.status, 200);
      const cleared = await readSnapshotEvent();
      assert.ok(cleared.revision > recovered.revision);
      assert.equal(cleared.count, 0);
      assert.equal(cleared.latest, null);

      releaseResponse();
      assert.equal((await delayedPost).status, 201);
      assert.deepEqual(await readSnapshotEvent(), cleared);

      const replayAfterClear = await post({ readings: [delayed] });
      assert.equal(replayAfterClear.status, 201);
      assert.deepEqual((await replayAfterClear.json()).acceptedIds, [delayed.id]);
      assert.deepEqual(await readSnapshotEvent(), cleared);
      assert.deepEqual((await snapshot()).history, []);

      const fresh = { ...reading, id: 'gw1-173' };
      assert.equal((await post({ readings: [fresh] })).status, 201);
      const resumed = await readSnapshotEvent();
      assert.equal(resumed.count, 1);
      assert.ok(resumed.revision > cleared.revision);
      assert.equal(resumed.latest.id, fresh.id);

      // Node IDs: a gateway that sends none is node 0; sensor nodes are told apart end to end.
      assert.equal(resumed.latest.nodeId, 0);
      assert.deepEqual(resumed.nodes, [0]);
      const nodeReadings = [
        { id: 'gw1-201', nodeId: 2, sensor: 'tds', value: 210, unit: 'ppm', measuredAt: null },
        { id: 'gw1-202', nodeId: 2, sensor: 'water_level', value: 0, unit: '', measuredAt: null },
        { id: 'gw1-203', nodeId: 3, sensor: 'tds', value: 330, unit: 'ppm', measuredAt: null },
      ];
      assert.equal((await post({ readings: nodeReadings })).status, 201);
      const withNodes = await readSnapshotEvent();
      assert.deepEqual(withNodes.nodes, [0, 2, 3]);
      assert.equal(withNodes.latestByNode[2].TDS.value, 210);
      assert.equal(withNodes.latestByNode[3].TDS.value, 330);
      assert.equal(withNodes.latestByNode[0].TDS.value, 88);
      assert.equal(withNodes.latestByNode[2]['Water Level'].nodeId, 2);
      assert.equal(withNodes.latestBySensor.TDS.value, 330);  // newest across nodes

      const history = async (query) => (await fetch(endpoint + '/history?' + query, { headers: webHeaders })).json();
      const range = 'from=2020-01-01T00:00:00Z&to=2100-01-01T00:00:00Z';
      assert.deepEqual((await history(range + '&node=2')).readings.map(({ id }) => id).sort(), ['gw1-201', 'gw1-202']);
      assert.deepEqual((await history(range + '&node=3&sensor=tds')).readings.map(({ nodeId }) => nodeId), [3]);
      assert.deepEqual((await history(range + '&node=0')).readings.map(({ id }) => id), ['gw1-173']);
      assert.equal((await history(range)).readings.length, 4);
      for (const node of ['251', '-1', 'abc', '01', '']) {
        assert.equal((await fetch(endpoint + '/history?node=' + node, { headers: webHeaders })).status, 400, node);
      }

      // The same ID cannot be reused for a different node, and bad node IDs are rejected.
      assert.equal((await post({ readings: [{ ...nodeReadings[0], nodeId: 3 }] })).status, 409);
      assert.equal((await post({ readings: nodeReadings.slice(0, 1) })).status, 201);
      for (const nodeId of [251, -1, 1.5, '2', null]) {
        assert.equal((await post({ readings: [{ ...nodeReadings[0], id: 'gw1-290', nodeId }] })).status, 400, String(nodeId));
      }
    } finally {
      holdWriteResponse = undefined;
      releaseResponse();
    }
  } finally {
    await reader.cancel().catch(() => {});
  }
});
