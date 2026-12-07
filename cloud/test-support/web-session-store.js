import assert from 'node:assert/strict';

export function stubWebSessionStore() {
  const sessions = new Map();
  let available = true;
  return {
    sessions,
    setAvailable(value) { available = value; },
    async request(url, { method, headers, body }) {
      url = new URL(url);
      if (!['/rest/v1/rpc/kaew_start_web_session', '/rest/v1/kaew_web_sessions'].includes(url.pathname)) return;
      assert.ok(new Headers(headers).get('apikey')?.startsWith('test-'));
      if (!available) return new Response(null, { status: 503 });
      if (url.pathname.endsWith('/kaew_start_web_session')) {
        assert.equal(method, 'POST');
        const { new_hash, owner_id, new_access_token, expiry, previous_hash } = JSON.parse(await body);
        assert.match(new_hash, /^[a-f0-9]{64}$/);
        sessions.delete(previous_hash);
        sessions.set(new_hash, { user_id: owner_id, access_token: new_access_token, expires_at: expiry });
        return new Response(null, { status: 204 });
      }
      const hash = url.searchParams.get('session_hash')?.slice(3);
      assert.match(hash, /^[a-f0-9]{64}$/);
      if (method === 'DELETE') {
        sessions.delete(hash);
        return new Response(null, { status: 204 });
      }
      assert.equal(method, 'GET');
      return Response.json(sessions.has(hash) ? [sessions.get(hash)] : []);
    },
    async respond(req, res) {
      const pending = req.method === 'POST' && req.url === '/rest/v1/rpc/kaew_start_web_session'
        ? new Response(req).text() : undefined;
      const response = await this.request('http://localhost' + req.url, {
        method: req.method, headers: req.headers, body: pending,
      });
      if (!response) return false;
      res.writeHead(response.status, Object.fromEntries(response.headers));
      res.end(await response.text());
      return true;
    },
  };
}
