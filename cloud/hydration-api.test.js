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
    status: 200, body: { eventId: event.eventId, remind_in_minutes: 25, target_water_ml: 150, fallback_minutes: 15 },
  });
});

test('rejects malformed or out-of-bounds Typhoon decisions', async () => {
  for (const reply of [
    'not JSON', '{"remind_in_minutes":25.5,"target_water_ml":150}',
    '{"remind_in_minutes":"25","target_water_ml":150}',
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
    status: 200, body: { eventId: 'initial-1', remind_in_minutes: 20, target_water_ml: 150, fallback_minutes: 15 },
  });
});

test('asks Typhoon for the next reminder when the cup returns without a drink', async () => {
  const api = fixture(async (_url, options) => {
    const { messages } = JSON.parse(options.body);
    assert.match(messages[0].content, /no_drink/);
    assert.deepEqual(JSON.parse(messages[1].content), {
      no_drink: true, estimated_drunk_ml: 0, water_left_ml: 120, max_water_ml: 190,
      minutes_since_previous_drink: 35,
    });
    return completion('{"remind_in_minutes":15,"target_water_ml":150}');
  });
  const noDrink = {
    eventId: 'idle-1', no_drink: true, estimated_drunk_ml: 0, water_left_ml: 120,
    max_water_ml: 190, minutes_since_previous_drink: 35,
  };
  assert.deepEqual(await api(noDrink, {}), {
    status: 200, body: { eventId: 'idle-1', remind_in_minutes: 15, target_water_ml: 150, fallback_minutes: 15 },
  });
  const rejecting = fixture(() => assert.fail('provider should not be called'));
  for (const bad of [
    { ...noDrink, estimated_drunk_ml: 30 }, { ...noDrink, first_placement: true }, { ...noDrink, no_drink: false },
  ]) assert.equal((await rejecting(bad, {})).status, 400);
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

test('gives the Typhoon refill request at most 20 seconds', async (t) => {
  const deadline = t.mock.method(AbortSignal, 'timeout', () => AbortSignal.abort(new DOMException('timeout', 'TimeoutError')));
  const api = fixture(async (_url, { signal }) => signal.throwIfAborted());
  assert.equal((await api(event, {})).status, 504);
  assert.deepEqual(deadline.mock.calls.map(({ arguments: args }) => args), [[20_000]]);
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
    { ...event, status: 200, remind_in_minutes: 25, target_water_ml: 150, auto_refill: true },
    { ...event, status: 502, error: 'Invalid Typhoon decision' },
    { ...event, status: 502, error: 'Typhoon request failed', upstream_status: 429 },
    { ...event, status: 504, error: 'Typhoon decision timed out' },
  ]);
});

test('still sends the AI target while automatic refill is off, so the Gateway can refill if it is turned back on', async () => {
  const entries = [];
  const api = fixture(async () => completion('{"remind_in_minutes":25,"target_water_ml":150}'), {
    autoRefillEnabled: () => false,
    recordDecision: entry => entries.push(entry),
  });
  const result = await api(event, {});
  assert.equal(result.status, 200);
  assert.equal(result.body.remind_in_minutes, 25);
  assert.equal(result.body.target_water_ml, 150);
  assert.equal(entries[0].target_water_ml, 150);
  assert.equal(entries[0].auto_refill, false);
});

test('sends only the configured profile measurements to Typhoon and keeps them out of history', async () => {
  const profileUserId = '11111111-1111-4111-8111-111111111111';
  const entries = [];
  let calls = 0;
  const api = fixture(async (url, options) => {
    if (++calls === 1) {
      const profileUrl = new URL(url);
      assert.equal(profileUrl.pathname, '/rest/v1/kaew_body_measurements');
      assert.equal(profileUrl.searchParams.get('user_id'), `eq.${profileUserId}`);
      assert.equal(profileUrl.searchParams.get('select'), 'weight,height');
      return Response.json([{ weight: 65, height: 172.1 }]);
    }
    const input = JSON.parse(JSON.parse(options.body).messages.at(-1).content);
    assert.equal(input.body_weight_kg, 65);
    assert.equal(input.body_height_cm, 172.1);
    assert.equal(input.user_id, undefined);
    return completion('{"remind_in_minutes":25,"target_water_ml":150}');
  }, {
    profileUserId, supabaseUrl: 'https://test.supabase.co', supabaseKey: 'test-secret',
    recordDecision: entry => entries.push(entry),
  });
  const result = await api({ ...event, user_id: 'other-user', body_weight_kg: 90 }, {});
  assert.equal(result.status, 200);
  assert.equal(result.body.profile_used, true);
  assert.equal(calls, 2);
  assert.equal(entries[0].body_weight_kg, undefined);
  assert.equal(entries[0].body_height_cm, undefined);
});

test('skips AI when a required device profile is missing', async () => {
  const api = fixture(() => assert.fail('provider should not be called'));
  assert.equal((await api({ ...event, require_profile: true }, {})).status, 503);
});

test('counts a validated drink even when the AI is unavailable', async () => {
  const measured = [];
  const api = fixture(() => assert.fail('provider should not be called'), {
    token: '',
    dailyProgress: async (drink) => measured.push(drink),
  });
  assert.equal((await api(event, {})).status, 503);
  assert.equal((await api({ ...event, estimated_drunk_ml: -1 }, {})).status, 400);
  await api(event, { unauthorized: true });
  assert.equal(measured.length, 1);
  assert.deepEqual(measured[0], {
    eventId: event.eventId, estimated_drunk_ml: 90, timestamp: measured[0].timestamp,
  });
  assert.ok(Number.isFinite(Date.parse(measured[0].timestamp)));
});

test('forwards recorded daily progress to AI and never records a first placement as a drink', async () => {
  const api = fixture(async (_url, options) => {
    const { messages } = JSON.parse(options.body);
    const input = JSON.parse(messages[1].content);
    assert.equal(input.total_today_ml, 150);
    assert.equal(input.goal_today_ml, 1200);
    return completion('{"remind_in_minutes":20,"target_water_ml":150}');
  }, {
    dailyProgress: async (drink) => {
      assert.equal(drink, undefined);
      return { total_today_ml: 150, goal_today_ml: 1200 };
    },
  });
  assert.equal((await api({
    eventId: 'initial', first_placement: true, estimated_drunk_ml: 0,
    water_left_ml: 0, max_water_ml: 190,
  }, {})).status, 200);
});

test('keeps the reminder inside the range saved on the website and tells the Gateway its fallback', async () => {
  const api = (reply, range, [min, max] = [range?.reminder_min_minutes, range?.reminder_max_minutes]) => fixture(async (_url, options) => {
    const { messages } = JSON.parse(options.body);
    assert.ok(messages[0].content.includes(`remind_in_minutes (${min} to ${max})`));
    return completion(reply);
  }, { dailyProgress: async () => ({ total_today_ml: 0, goal_today_ml: null, ...range }) })(event, {});

  const wide = { reminder_min_minutes: 5, reminder_max_minutes: 180 };
  assert.deepEqual((await api('{"remind_in_minutes":150,"target_water_ml":150}', wide)).body,
    { eventId: event.eventId, remind_in_minutes: 150, target_water_ml: 150, fallback_minutes: 15 });

  const late = { reminder_min_minutes: 45, reminder_max_minutes: 60 };
  const early = await api('{"remind_in_minutes":20,"target_water_ml":150}', late);
  assert.equal(early.body.remind_in_minutes, 45);
  assert.equal(early.body.fallback_minutes, 15);
  assert.equal((await api('{"remind_in_minutes":200,"target_water_ml":150}', late)).body.remind_in_minutes, 60);

  // A failed decision still tells the Gateway the reminder to use offline.
  const one = { reminder_min_minutes: 1, reminder_max_minutes: 1 };
  const down = await fixture(async () => new Response(null, { status: 429 }), {
    dailyProgress: async () => ({ total_today_ml: 0, goal_today_ml: null, ...one }),
  })(event, {});
  assert.deepEqual([down.status, down.body.fallback_minutes], [502, 15]);

  // The fallback also stays fixed when there is no readable range.
  for (const broken of [undefined, { reminder_min_minutes: 90, reminder_max_minutes: 15 }]) {
    const { body } = await api('{"remind_in_minutes":100,"target_water_ml":150}', broken, [15, 90]);
    assert.equal(body.remind_in_minutes, 90);
    assert.equal(body.fallback_minutes, 15);
  }
});

test('keeps the AI water level inside the range saved on the website and the cup capacity', async () => {
  const decide = async (saved, chosen) => {
    let prompt;
    const api = fixture(async (_url, options) => {
      prompt = JSON.parse(options.body).messages[0].content;
      return completion(`{"remind_in_minutes":25,"target_water_ml":${chosen}}`);
    }, { dailyProgress: async () => ({ total_today_ml: 0, ...saved }) });
    const { body } = await api(event, {});
    return [prompt.match(/target_water_ml \((\d+ to \d+)\)/)[1], body.target_water_ml];
  };
  const saved = { target_min_ml: 100, target_max_ml: 180 };
  assert.deepEqual(await decide(saved, 40), ['100 to 180', 100]);
  assert.deepEqual(await decide(saved, 150), ['100 to 180', 150]);
  assert.deepEqual(await decide(saved, 240), ['100 to 180', 180]);
  assert.deepEqual(await decide({ target_min_ml: 300, target_max_ml: 400 }, 0), ['250 to 250', 250]);
  assert.deepEqual(await decide({}, 0), ['0 to 250', 0]);
});
