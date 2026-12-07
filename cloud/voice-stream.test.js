import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { createServer } from 'node:http';
import test from 'node:test';
import { stubWebSessionStore } from './test-support/web-session-store.js';

// Replies from Typhoon inside the server process so no real API is called.
const typhoonStub = 'data:text/javascript,' + encodeURIComponent(`
  import { EdgeTTS } from ${JSON.stringify(import.meta.resolve('node-edge-tts'))};
  const synthesized = [];
  EdgeTTS.prototype.streamAudio = async function* (text) {
    synthesized.push(text);
    const frame = Buffer.alloc(144, 0x55);
    Buffer.from('fff364c40000000348000000004c414d45555555554c414d45342e30', 'hex').copy(frame);
    const frameCount = text.startsWith('เปิด') ? 20 : 10;
    yield Buffer.concat(Array(frameCount).fill(frame));
  };
  const clips = [
    ['สวัสดี', 'NONE'],
    ['แก้วเติมน้ำเติมแก้ว', 'FULL_REFILL'],
    ['แก้วอย่าเติมน้ำให้เต็มแก้ว', 'NONE'],
    ['ช่วยบอกแก้วเติมน้ำเติมแก้ว', 'NONE'],
    ['แก้ว เติมน้ำให้เต็มแก้ว!', 'FULL_REFILL'],
    ['แก้ว เติมน้ำเต็มแก้ว', 'FULL_REFILL'],
    ['แก้ว เติมน้ำเต็มแก้ว', 'NONE'],
    ['แก้ว เติมน้ำเต็มแก้ว', 'provider error'],
    ['แก้ว เติมน้ำเต็มแก้ว', 'FULL_REFILL?'],
    ['แก้ว วันนี้วันอะไร', 'NONE'],
    ['แก้ว', 'NONE'],
    ['ปิดการเติมน้ำอัตโนมัติ', 'DISABLE_AUTO_REFILL'],
    ['แก้ว อย่าปิดการเติมน้ำอัตโนมัติ', 'NONE'],
    ['แก้ว ปิดการเติมน้ำอัตโนมัติได้ไหม', 'NONE'],
    ['แก้ว ปิดการเติมน้ำอัตโนมัติ', 'DISABLE_AUTO_REFILL?'],
    ['แก้ว ปิดการเติมน้ำอัตโนมัติ', 'DISABLE_AUTO_REFILL'],
    ['แก้วปิดระบบเติมน้ำอัตโนมัติ', 'DISABLE_AUTO_REFILL'],
    ['เปิดการเติมน้ำอัตโนมัติ', 'ENABLE_AUTO_REFILL'],
    ['แก้ว อย่าเปิดการเติมน้ำอัตโนมัติ', 'NONE'],
    ['แก้ว เติมน้ำให้เต็มแก้ว!', 'FULL_REFILL'],
    ['แก้ว เปิดการเติมน้ำอัตโนมัติ', 'ENABLE_AUTO_REFILL'],
  ];
  const forwarded = [];
  process.on('message', () => process.send({ forwarded, synthesized }));
  let clip;
  const realFetch = globalThis.fetch;
  globalThis.fetch = async (url, options) => {
    if (String(url).endsWith('/audio/transcriptions')) {
      clip = clips.shift();
      return Response.json({ text: clip[0] });
    }
    if (String(url).endsWith('/chat/completions')) {
      const { messages } = JSON.parse(options.body);
      forwarded.push(messages.at(-1).content);
      if (clip[1] === null || clip[1] === 'provider error') return new Response(null, { status: 503 });
      return Response.json({ choices: [{ message: { content: clip[1] } }] });
    }
    return realFetch(url, options);
  };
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

test('STT handles refill and automatic refill commands after the wake word', { timeout: 10000 }, async (t) => {
  const webSessions = stubWebSessionStore();
  const supabase = createServer(async (req, res) => {
    if (await webSessions.respond(req, res)) return;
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
    stdio: ['ignore', 'pipe', 'inherit', 'ipc'],
    env: {
      ...process.env,
      PORT: '0',
      RENDER_EXTERNAL_URL: 'https://kaew-cloud.onrender.com',
      SUPABASE_URL: 'http://127.0.0.1:' + supabase.address().port,
      SUPABASE_PUBLISHABLE_KEY: 'test-publishable-key',
      SUPABASE_SECRET_KEY: 'test-secret-key',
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

  const deviceAuth = { Authorization: 'Bearer test-gateway-token' };
  const postClip = () => fetch(origin + '/api/stt/typhoon', {
    method: 'POST',
    headers: { ...deviceAuth, 'Content-Type': 'audio/wav' },
    body: gatewayWav(),
  });
  const readAutoRefill = async () => {
    const response = await fetch(origin + '/api/hydration/auto-refill', { headers: { Cookie: cookie } });
    assert.equal(response.status, 200);
    return (await response.json()).enabled;
  };

  const voiceCases = [
    ['สวัสดี', undefined],
    ['แก้วเติมน้ำเติมแก้ว', 'full_refill'],
    ['แก้วอย่าเติมน้ำให้เต็มแก้ว', undefined],
    ['ช่วยบอกแก้วเติมน้ำเติมแก้ว', undefined],
    ['แก้ว เติมน้ำให้เต็มแก้ว!', 'full_refill'],
    ['แก้ว เติมน้ำเต็มแก้ว', 'full_refill'],
    ['แก้ว เติมน้ำเต็มแก้ว', undefined],
    ['แก้ว เติมน้ำเต็มแก้ว', undefined],
    ['แก้ว เติมน้ำเต็มแก้ว', undefined],
    ['แก้ว วันนี้วันอะไร', undefined],
    ['แก้ว', undefined],
    ['ปิดการเติมน้ำอัตโนมัติ', undefined],
    ['แก้ว อย่าปิดการเติมน้ำอัตโนมัติ', undefined],
    ['แก้ว ปิดการเติมน้ำอัตโนมัติได้ไหม', undefined],
    ['แก้ว ปิดการเติมน้ำอัตโนมัติ', undefined],
    ['แก้ว ปิดการเติมน้ำอัตโนมัติ', 'disable_auto_refill'],
    ['แก้วปิดระบบเติมน้ำอัตโนมัติ', 'disable_auto_refill'],
    ['เปิดการเติมน้ำอัตโนมัติ', undefined],
    ['แก้ว อย่าเปิดการเติมน้ำอัตโนมัติ', undefined],
    ['แก้ว เติมน้ำให้เต็มแก้ว!', 'full_refill'],
    ['แก้ว เปิดการเติมน้ำอัตโนมัติ', 'enable_auto_refill'],
  ];
  const expectReply = async (enabled) => {
    const signal = AbortSignal.timeout(1500);
    let audio;
    do {
      audio = await fetch(origin + '/api/tts/next', { headers: deviceAuth, signal });
      if (audio.status === 204) await new Promise(resolve => setTimeout(resolve, 25));
    } while (audio.status === 204);
    assert.equal(audio.status, 200);
    const wav = Buffer.from(await audio.arrayBuffer());
    assert.equal(wav.toString('ascii', 0, 4), 'RIFF');
    assert.equal(wav.readUInt32LE(40), enabled ? 15360 : 7680);
    const ack = await fetch(origin + '/api/tts/ack', {
      method: 'POST', headers: deviceAuth, body: audio.headers.get('x-tts-job-id'),
    });
    assert.equal(ack.status, 204);
  };
  let autoRefillEnabled = true;
  for (const [text, command] of voiceCases) {
    const reply = await postClip();
    assert.equal(reply.status, 201);
    const transcript = await reply.json();
    assert.equal(transcript.text, text);
    assert.equal(transcript.command, command, text);
    if (command === 'disable_auto_refill' || command === 'enable_auto_refill') {
      const previouslyEnabled = autoRefillEnabled;
      autoRefillEnabled = command === 'enable_auto_refill';
      if (previouslyEnabled !== autoRefillEnabled) {
        const since = previouslyEnabled ? 'idle' : 'idle~off';
        const gatewayState = await fetch(origin + '/api/actuator/next?since=' + since, {
          headers: deviceAuth, signal: AbortSignal.timeout(2000),
        });
        assert.equal(gatewayState.status, 204);
        assert.equal(gatewayState.headers.get('x-kaew-auto-refill'), autoRefillEnabled ? '1' : '0');
      }
      await expectReply(autoRefillEnabled);
    } else {
      const audio = await fetch(origin + '/api/tts/next', { headers: deviceAuth });
      assert.equal(audio.status, 204, text);
    }
    assert.equal(await readAutoRefill(), autoRefillEnabled, text);
    assert.deepEqual(JSON.parse((await nextEvent()).slice('data: '.length)), {
      text, timestamp: transcript.timestamp,
    });
  }
  const details = once(server, 'message');
  server.send('details');
  const [{ forwarded, synthesized }] = await details;
  assert.deepEqual(forwarded, voiceCases.map(([text]) => text).filter((text) => text.startsWith('แก้ว')));
  assert.deepEqual(synthesized, ['ปิดการเติมน้ำอัตโนมัติแล้ว', 'เปิดการเติมน้ำอัตโนมัติแล้ว']);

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
