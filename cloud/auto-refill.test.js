import test from 'node:test';
import assert from 'node:assert/strict';
import { createAutoRefill } from './auto-refill.js';

function fixture(onChange) {
  return createAutoRefill({
    onChange,
    readBody: async req => {
      if (req.tooLarge) throw new RangeError('too large');
      return Buffer.from(req.body ?? '');
    },
    send: (_res, status, body) => ({ status, body }),
  });
}

test('is on by default and can be switched off and on', async () => {
  const autoRefill = fixture();
  assert.equal(autoRefill.enabled(), true);
  assert.deepEqual(await autoRefill.handle({ method: 'GET' }), { status: 200, body: { enabled: true } });
  assert.deepEqual(await autoRefill.handle({ method: 'POST', body: '{"enabled":false}' }),
    { status: 200, body: { enabled: false } });
  assert.equal(autoRefill.enabled(), false);
  await autoRefill.handle({ method: 'POST', body: '{"enabled":true}' });
  assert.equal(autoRefill.enabled(), true);
});

test('rejects bad input without changing the setting', async () => {
  const autoRefill = fixture();
  for (const body of ['not json', '{}', '{"enabled":"false"}', '{"enabled":0}']) {
    assert.equal((await autoRefill.handle({ method: 'POST', body })).status, 400);
  }
  assert.equal((await autoRefill.handle({ method: 'POST', tooLarge: true })).status, 413);
  assert.equal(autoRefill.enabled(), true);
});

test('reports only real changes, so the Gateway is woken when the switch flips', async () => {
  const changes = [];
  const autoRefill = fixture(enabled => changes.push(enabled));
  await autoRefill.handle({ method: 'POST', body: '{"enabled":true}' });
  await autoRefill.handle({ method: 'POST', body: '{"enabled":false}' });
  await autoRefill.handle({ method: 'POST', body: '{"enabled":false}' });
  await autoRefill.handle({ method: 'POST', body: '{"enabled":true}' });
  assert.deepEqual(changes, [false, true]);
});
