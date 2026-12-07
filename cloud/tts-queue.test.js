import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { createServer } from 'node:net';
import test from 'node:test';

test('TTS rejects oversized WAVs and retains jobs until acknowledged', { timeout: 10000 }, async (t) => {
  const listener = createServer().listen(0, '127.0.0.1');
  await once(listener, 'listening');
  const { port } = listener.address();
  await new Promise((resolve) => listener.close(resolve));

  // Replace only the external TTS provider. The server still decodes real MP3 frames.
  const source = `
    import { EdgeTTS } from ${JSON.stringify(import.meta.resolve('node-edge-tts'))};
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
    EdgeTTS.prototype.streamAudio = async function* (text) {
      const frame = Buffer.alloc(144, 0x55);
      Buffer.from('fff364c40000000348000000004c414d45555555554c414d45342e30', 'hex').copy(frame);
      yield Buffer.concat(Array(text === 'long clip' ? 5625 : 10).fill(frame));
    };
  `;
  const preload = 'data:text/javascript;base64,' + Buffer.from(source).toString('base64');
  const server = spawn(process.execPath, ['--import', preload, 'cloud/server.js'], {
    env: {
      ...process.env, PORT: String(port), KAEW_DEVICE_TOKEN: 'test-tts-token',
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
    exited.then(([code]) => { throw new Error('TTS server exited with ' + code); }),
  ]);

  const origin = 'http://127.0.0.1:' + port;
  const endpoint = origin + '/api/tts';
  const login = await fetch(origin + '/login', {
    method: 'POST', redirect: 'manual', headers: { Origin: origin },
    body: new URLSearchParams({ username: 'admin', password: 'test-password' }),
  });
  assert.equal(login.status, 303);
  const cookie = login.headers.get('set-cookie').split(';')[0];
  const authorization = { Authorization: 'Bearer test-tts-token' };
  const enqueue = (text) => fetch(endpoint, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', Origin: origin, Cookie: cookie },
    body: JSON.stringify({ text }),
  });
  const next = () => fetch(endpoint + '/next', { headers: authorization });
  const ack = (id, headers = authorization) => fetch(endpoint + '/ack', {
    method: 'POST', headers, body: id,
  });

  await t.test('serves Wi-Fi connection audio to the Gateway without enqueuing it', async () => {
    const startup = endpoint + '/wifi-connected';
    assert.equal((await fetch(startup)).status, 401);
    const response = await fetch(startup, { headers: authorization });
    assert.equal(response.status, 200);
    assert.equal(response.headers.get('content-type'), 'audio/wav');
    const wav = Buffer.from(await response.arrayBuffer());
    assert.equal(wav.toString('ascii', 0, 4), 'RIFF');
    assert.equal(wav.readUInt32LE(24), 16000);
    const retry = await fetch(startup, { headers: authorization });
    assert.deepEqual(Buffer.from(await retry.arrayBuffer()), wav);
    assert.equal((await next()).status, 204);
  });

  await t.test('rejects a WAV that cannot fit in the gateway', async () => {
    const response = await enqueue('long clip');
    assert.equal(response.status, 422, await response.text());
    assert.equal((await next()).status, 204);
  });

  await t.test('retries an unacknowledged clip and ignores duplicate ACKs', async () => {
    const response = await enqueue('short clip');
    assert.equal(response.status, 202);
    const { id } = await response.json();
    const first = await next();
    assert.equal(first.status, 200);
    assert.equal(first.headers.get('x-tts-job-id'), id);
    const bytes = await first.arrayBuffer();

    const retry = await next();
    assert.equal(retry.status, 200);
    assert.equal(retry.headers.get('x-tts-job-id'), id);
    assert.deepEqual(await retry.arrayBuffer(), bytes);

    assert.equal((await ack(id, {})).status, 401);
    assert.equal((await ack(id)).status, 204);
    assert.equal((await next()).status, 204);

    const following = await enqueue('second short clip');
    assert.equal(following.status, 202);
    const { id: followingId } = await following.json();
    assert.equal((await ack(id)).status, 204);
    const queued = await next();
    assert.equal(queued.headers.get('x-tts-job-id'), followingId);
    await queued.arrayBuffer();
  });
});
