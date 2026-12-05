import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { createServer } from 'node:http';
import test from 'node:test';

// Answers Typhoon ASR inside the server process so no real API is called.
const typhoonStub = 'data:text/javascript,' + encodeURIComponent(`
  const realFetch = globalThis.fetch;
  globalThis.fetch = (url, options) => String(url).startsWith('https://api.opentyphoon.ai/')
    ? Promise.resolve(Response.json({ text: 'สวัสดี' }))
    : realFetch(url, options);
`);

function gatewayWav() {
  const pcm = Buffer.alloc(3200);
  const header = Buffer.alloc(44);
  header.write('RIFF', 0); header.writeUInt32LE(36 + pcm.length, 4); header.write('WAVE', 8);
  header.write('fmt ', 12); header.writeUInt32LE(16, 16); header.writeUInt16LE(1, 20);
  header.writeUInt16LE(1, 22); header.writeUInt32LE(16000, 24); header.writeUInt32LE(32000, 28);
  header.writeUInt16LE(2, 32); header.writeUInt16LE(16, 34);
  header.write('data', 36); header.writeUInt32LE(pcm.length, 40);
  return Buffer.concat([header, pcm]);
}

test('voice page receives history and new transcripts over SSE', { timeout: 10000 }, async (t) => {
  const supabase = createServer((req, res) => {
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({
      expires_in: 3600,
      access_token: 'token-admin',
      user: { id: 'ad122c01-a5d3-46e0-95f9-c455b5234911', app_metadata: { kaew_web: true } },
    }));
  }).listen(0, '127.0.0.1');
  await once(supabase, 'listening');
  t.after(() => { supabase.closeAllConnections(); supabase.close(); });

  const server = spawn(process.execPath, ['--import', typhoonStub, 'cloud/server.js'], {
    env: {
      ...process.env,
      PORT: '0',
      RENDER_EXTERNAL_URL: 'https://kaew-cloud.onrender.com',
      SUPABASE_URL: 'http://127.0.0.1:' + supabase.address().port,
      SUPABASE_PUBLISHABLE_KEY: 'test-publishable-key',
      KAEW_DEVICE_TOKEN: 'test-gateway-token',
      TYPHOON_API_KEY: 'test-typhoon-key',
    },
  });
  const exited = once(server, 'exit');
  t.after(async () => { server.kill(); await exited; });
  const [output] = await Promise.race([
    once(server.stdout, 'data'),
    exited.then(([code]) => { throw new Error('Kaew server exited with ' + code); }),
  ]);
  const origin = 'http://127.0.0.1:' + /listening on (\d+)/.exec(output.toString())[1];

  const signedIn = await fetch(origin + '/login', {
    method: 'POST',
    redirect: 'manual',
    headers: { Origin: 'https://kaew-cloud.onrender.com' },
    body: new URLSearchParams({ username: 'admin', password: 'test-password', next: '/' }),
  });
  const cookie = signedIn.headers.get('set-cookie').split(';')[0];

  const stream = await fetch(origin + '/api/voice/events', { headers: { Cookie: cookie } });
  assert.equal(stream.status, 200);
  assert.match(stream.headers.get('content-type'), /^text\/event-stream/);
  const reader = stream.body.pipeThrough(new TextDecoderStream()).getReader();
  let buffered = '';
  const nextEvent = async () => {
    for (;;) {
      const end = buffered.indexOf('\n\n');
      if (end >= 0) {
        const block = buffered.slice(0, end);
        buffered = buffered.slice(end + 2);
        if (!block.startsWith(':')) return block;
        continue;
      }
      const { value, done } = await reader.read();
      assert.ok(!done, 'stream ended early');
      buffered += value;
    }
  };

  assert.equal(await nextEvent(), 'event: history\ndata: []');

  const posted = await fetch(origin + '/api/stt/typhoon', {
    method: 'POST',
    headers: { Authorization: 'Bearer test-gateway-token', 'Content-Type': 'audio/wav' },
    body: gatewayWav(),
  });
  assert.equal(posted.status, 201);
  const item = await posted.json();
  assert.equal(item.text, 'สวัสดี');
  assert.equal(await nextEvent(), 'data: ' + JSON.stringify(item));

  // Logging out closes the open stream.
  await fetch(origin + '/logout', {
    method: 'POST',
    redirect: 'manual',
    headers: { Cookie: cookie, Origin: 'https://kaew-cloud.onrender.com' },
  });
  for (;;) {
    const { done } = await reader.read();
    if (done) break;
  }
});
