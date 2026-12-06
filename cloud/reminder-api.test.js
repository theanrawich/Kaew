import assert from 'node:assert/strict';
import { Readable } from 'node:stream';
import test from 'node:test';
import { createReminderApi } from './reminder-api.js';

const eventId = 'aabbccddeeff-12345678901234567890';

function setup({
  token = '123:fake-token',
  chatId = '-100123',
  telegram = async () => Response.json({ ok: true }),
  announce,
} = {}) {
  const calls = [];
  const receive = createReminderApi({
    token,
    chatId,
    announce,
    send: (res, status, body) => Object.assign(res, { status, body }),
    authorizeDevice: (req, res) => req.headers.authorization === 'Bearer test-device' ||
      (Object.assign(res, { status: 401 }), false),
    readBody: async (req, limit) => {
      const body = await req.toArray();
      if (body[0].length > limit) throw new RangeError('BODY_TOO_LARGE');
      return Buffer.concat(body);
    },
    request: async (url, options) => {
      calls.push({ url, method: options.method, body: JSON.parse(options.body) });
      return telegram();
    },
  });

  async function submit(body = JSON.stringify({ eventId }), authorization = 'Bearer test-device') {
    const req = Readable.from([Buffer.from(body)]);
    req.headers = { authorization };
    const res = { writeHead(status) { this.status = status; }, end() {} };
    await receive(req, res);
    return res.status;
  }

  return { submit, calls };
}

test('sends one Thai Telegram notification for concurrent and repeated deliveries of the same alarm', async () => {
  const { submit, calls } = setup();
  assert.deepEqual(await Promise.all([submit(), submit()]), [204, 204]);
  assert.equal(await submit(), 204);
  assert.equal(calls.length, 1);
  assert.equal(calls[0].url, 'https://api.telegram.org/bot123:fake-token/sendMessage');
  assert.equal(calls[0].method, 'POST');
  assert.equal(calls[0].body.chat_id, '-100123');
  assert.equal(calls[0].body.text, 'Kaew ⏰ ถึงเวลาดื่มน้ำแล้ว');

  assert.equal(await submit(JSON.stringify({ eventId: 'aabbccddeeff-2' })), 204);
  assert.equal(calls.length, 2);
});

test('blocks unauthenticated, malformed, oversized and unconfigured requests before sending', async () => {
  const { submit, calls } = setup();
  assert.equal(await submit(undefined, 'Bearer wrong'), 401);
  assert.equal(await submit('{}'), 400);
  assert.equal(await submit('{'), 400);
  assert.equal(await submit('x'.repeat(2048)), 413);
  assert.deepEqual(calls, []);

  const unconfigured = setup({ chatId: '' });
  assert.equal(await unconfigured.submit(), 503);
  assert.deepEqual(unconfigured.calls, []);
});

test('allows a retry when Telegram explicitly rejects the notification', async () => {
  let accepted = false;
  const announcements = [];
  const { submit, calls } = setup({
    telegram: async () => Response.json({ ok: accepted }, { status: accepted ? 200 : 429 }),
    announce: (kind) => { announcements.push(kind); },
  });
  const body = JSON.stringify({ eventId, kind: 'tank-empty' });
  assert.equal(await submit(body), 502);
  accepted = true;
  assert.deepEqual(await Promise.all([submit(body), submit(body)]), [204, 204]);
  assert.equal(calls.length, 2);
  assert.deepEqual(announcements, ['tank-empty']);
});

test('sends the tank-empty and low-flow texts the gateway names and rejects unknown kinds', async () => {
  const { submit, calls } = setup();
  assert.equal(await submit(JSON.stringify({ eventId: 'aabbccddeeff-3', kind: 'tank-empty' })), 204);
  assert.equal(await submit(JSON.stringify({ eventId: 'aabbccddeeff-4', kind: 'low-flow' })), 204);
  assert.equal(await submit(JSON.stringify({ eventId: 'aabbccddeeff-5', kind: 'toString' })), 400);
  assert.equal(await submit(JSON.stringify({ eventId: 'aabbccddeeff-6', kind: 7 })), 400);
  assert.equal(calls.length, 2);
  assert.match(calls[0].body.text, /แท้งก์หมด/);
  assert.match(calls[1].body.text, /ปั๊ม/);
});

test('announces each new alert once, even when the gateway retries', async () => {
  const kinds = [];
  const { submit } = setup({ announce: (kind) => { kinds.push(kind); } });
  const body = JSON.stringify({ eventId: 'aabbccddeeff-7', kind: 'tank-empty' });
  assert.equal(await submit(body), 204);
  assert.equal(await submit(body), 204);
  assert.deepEqual(kinds, ['tank-empty']);
  const drink = JSON.stringify({ eventId: 'aabbccddeeff-8', kind: 'drink' });
  assert.deepEqual(await Promise.all([submit(drink), submit(drink)]), [204, 204]);
  assert.deepEqual(kinds, ['tank-empty', 'drink']);
});

test('a failing announcement does not fail the alert', async () => {
  const { submit } = setup({ announce: () => { throw new Error('tts down'); } });
  assert.equal(await submit(), 204);
});
