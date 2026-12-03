import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { createServer } from 'node:net';
import test from 'node:test';

test('sensor API validates whole batches and confirms replays without duplicating history', async (t) => {
  const listener = createServer().listen(0, '127.0.0.1');
  await once(listener, 'listening');
  const { port } = listener.address();
  await new Promise((resolve) => listener.close(resolve));
  const server = spawn(process.execPath, ['cloud/server.js'], {
    env: { ...process.env, PORT: String(port) },
  });
  t.after(() => server.kill());
  await Promise.race([
    once(server.stdout, 'data'),
    once(server, 'exit').then(([code]) => { throw new Error(`Server exited with ${code}`); }),
  ]);

  const endpoint = `http://127.0.0.1:${port}/api/sensors`;
  const post = (body) => fetch(endpoint, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
  const snapshot = async () => (await fetch(endpoint)).json();
  const measuredAt = '2026-12-03T16:00:00Z';
  const readings = [
    { id: 'gw1-101', sensor: 'tds', value: 320, unit: 'ppm', measuredAt },
    { id: 'gw1-102', sensor: 'temperature', value: 26.4, unit: '°C', measuredAt: '2026-12-03T16:00:00.125Z' },
    { id: 'gw1-103', sensor: 'water_level', value: 1, unit: '', measuredAt: null },
    { id: 'gw1-104', sensor: 'hx711', value: 482.5, unit: 'g', measuredAt },
    { id: 'gw1-105', sensor: 'tds', value: 322, unit: 'ppm', measuredAt },
  ];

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

  const backlog = Array.from({ length: 3000 }, (_, index) => ({
    ...readings[0], id: `gw1-${index + 106}`, value: index, measuredAt: null,
  }));
  assert.equal((await post({ readings: backlog.slice(0, 65) })).status, 400);
  for (let offset = 0; offset < backlog.length; offset += 64) {
    const batch = backlog.slice(offset, offset + 64);
    const received = await post({ readings: batch });
    assert.equal(received.status, 201);
    assert.deepEqual((await received.json()).acceptedIds, batch.map(({ id }) => id));
  }
  assert.deepEqual((await snapshot()).history.map(({ id }) => id), [...readings, ...backlog].map(({ id }) => id));
});
