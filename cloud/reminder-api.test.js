import assert from 'node:assert/strict';
import { Readable } from 'node:stream';
import test from 'node:test';
import { createReminderApi } from './reminder-api.js';

const eventId = 'aabbccddeeff-12345678901234567890';

function setup({
  token = '123:fake-token',
  chatId = '-100123',
  telegram = async () => Response.json({ ok: true }),
} = {}) {
  const calls = [];
  const receive = createReminderApi({
    token,
    chatId,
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
  assert.match(calls[0].body.text, /ดื่มน้ำ/);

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
  const { submit, calls } = setup({
    telegram: async () => Response.json({ ok: accepted }, { status: accepted ? 200 : 429 }),
  });
  assert.equal(await submit(), 502);
  accepted = true;
  assert.equal(await submit(), 204);
  assert.equal(await submit(), 204);
  assert.equal(calls.length, 2);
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
