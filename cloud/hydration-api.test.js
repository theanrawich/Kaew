import test from 'node:test';
import assert from 'node:assert/strict';
import { createHydrationApi } from './hydration-api.js';

const event = {
  eventId: 'ab12-345',
  estimated_drunk_ml: 90,
  water_left_ml: 110,
  max_water_ml: 250,
  minutes_since_previous_drink: 50,
  local_time: '14:20',
};

function fixture(request, overrides = {}) {
  return createHydrationApi({
    token: 'test-key',
    authorizeDevice: (_req, res) => !res.unauthorized,
    readBody: async req => Buffer.from(JSON.stringify(req)),
    send: (_res, status, body) => ({ status, body }),
    request,
    ...overrides,
  });
}

function completion(value) {
  return Response.json({ choices: [{ message: { content: value } }] });
}

test('forwards the summary and returns a validated decision for the same round', async () => {
  const api = fixture(async (url, options) => {
    assert.equal(new URL(url).pathname, '/v1/chat/completions');
    const payload = JSON.parse(options.body);
    assert.equal(payload.model, 'typhoon-v2.5-30b-a3b-instruct');
    assert.match(payload.messages[0].content, /headroom limit/);
    assert.match(payload.messages[0].content, /similar to the most recent drink/);
    const input = JSON.parse(payload.messages[1].content);
    const { eventId, ...expected } = event;
    assert.deepEqual(input, expected);
    assert.equal(options.headers.Authorization, 'Bearer test-key');
    return completion('{"remind_in_minutes":25,"target_water_ml":150}');
  });
  assert.deepEqual(await api(event, {}), {
    status: 200, body: { eventId: event.eventId, remind_in_minutes: 25, target_water_ml: 150 },
  });
});

test('rejects malformed or out-of-bounds Typhoon decisions', async () => {
  for (const reply of [
    'not JSON', '{"remind_in_minutes":14,"target_water_ml":150}',
    '{"remind_in_minutes":91,"target_water_ml":150}',
    '{"remind_in_minutes":25,"target_water_ml":251}',
    '{"remind_in_minutes":25,"target_water_ml":-1}',
    '{"remind_in_minutes":25,"target_water_ml":1.5}',
    '{"remind_in_minutes":25}', '{"remind_in_minutes":25,"target_water_ml":150,"extra":true}',
  ]) {
    assert.equal((await fixture(async () => completion(reply))(event, {})).status, 502, reply);
  }
});

test('requests an initial serving and reminder when the first cup is placed', async () => {
  const api = fixture(async (_url, options) => {
    const { messages } = JSON.parse(options.body);
    assert.match(messages[0].content, /initial serving/);
    assert.deepEqual(JSON.parse(messages[1].content), {
      first_placement: true, estimated_drunk_ml: 0, water_left_ml: 0, max_water_ml: 190,
    });
    return completion('{"remind_in_minutes":20,"target_water_ml":150}');
  });
  assert.deepEqual(await api({
    eventId: 'initial-1', first_placement: true, estimated_drunk_ml: 0,
    water_left_ml: 0, max_water_ml: 190,
  }, {}), {
    status: 200, body: { eventId: 'initial-1', remind_in_minutes: 20, target_water_ml: 150 },
  });
});

test('blocks untrusted or invalid requests before contacting Typhoon', async () => {
  const api = fixture(() => assert.fail('provider should not be called'));
  assert.equal(await api(event, { unauthorized: true }), undefined);
  assert.equal((await api({ ...event, local_time: '28:59' }, {})).status, 400);
  assert.equal((await api({ ...event, estimated_drunk_ml: 0 }, {})).status, 400);
  assert.equal((await fixture(() => assert.fail(), { token: '' })(event, {})).status, 503);
});

test('provider timeouts and failures return errors so the Gateway can fall back', async () => {
  assert.equal((await fixture(async () => { throw new DOMException('timeout', 'TimeoutError'); })(event, {})).status, 504);
  assert.equal((await fixture(async () => new Response(null, { status: 429 }))(event, {})).status, 502);
});

test('records validated decision inputs and results without exposing upstream content', async () => {
  const entries = [];
  const recordDecision = (entry) => entries.push(JSON.parse(JSON.stringify(entry)));
  await fixture(async () => completion('{"remind_in_minutes":25,"target_water_ml":150}'), { recordDecision })(event, {});
  await fixture(async () => completion('invalid private provider content'), { recordDecision })(event, {});
  await fixture(async () => new Response('private upstream error', { status: 429 }), { recordDecision })(event, {});
  await fixture(async () => { throw new DOMException('timeout', 'TimeoutError'); }, { recordDecision })(event, {});
  await fixture(() => assert.fail('provider should not be called'), { recordDecision })(event, { unauthorized: true });

  assert.deepEqual(entries.map(({ timestamp, duration_ms, ...entry }) => {
    assert.ok(Number.isFinite(Date.parse(timestamp)));
    assert.ok(duration_ms >= 0);
    return entry;
  }), [
    { ...event, status: 200, remind_in_minutes: 25, target_water_ml: 150 },
    { ...event, status: 502, error: 'Invalid Typhoon decision' },
    { ...event, status: 502, error: 'Typhoon request failed', upstream_status: 429 },
    { ...event, status: 504, error: 'Typhoon decision timed out' },
  ]);
});
