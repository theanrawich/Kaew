import assert from 'node:assert/strict';
import { readFile, readdir } from 'node:fs/promises';
import test from 'node:test';
import { PGlite } from '@electric-sql/pglite';
import { createHydrationDaily } from './hydration-daily.js';

const owner = '11111111-1111-4111-8111-111111111111';
const other = '22222222-2222-4222-8222-222222222222';

test('daily hydration tracks only the paired account, with an idempotent Bangkok-day total', async (t) => {
  const db = new PGlite();
  t.after(() => db.close());
  await db.exec(`
    create role anon;
    create role authenticated;
    create role service_role bypassrls;
    create schema auth;
    create table auth.users (id uuid primary key);
    create function auth.uid() returns uuid language sql stable as $$ select null::uuid $$;
    create function auth.jwt() returns jsonb language sql stable as $$ select null::jsonb $$;
    insert into auth.users values ('${owner}'), ('${other}');
  `);
  const migrations = new URL('../supabase/migrations/', import.meta.url);
  for (const file of (await readdir(migrations)).filter(file => file.endsWith('.sql')).sort()) {
    await db.exec(await readFile(new URL(file, migrations), 'utf8'));
  }

  const { rows: [permissions] } = await db.query(`
    select has_function_privilege('anon', 'public.kaew_hydration_daily(uuid,text,integer,timestamptz,integer)', 'execute') anon,
           has_function_privilege('authenticated', 'public.kaew_hydration_daily(uuid,text,integer,timestamptz,integer)', 'execute') authenticated,
           has_function_privilege('service_role', 'public.kaew_hydration_daily(uuid,text,integer,timestamptz,integer)', 'execute') service
  `);
  assert.deepEqual(permissions, { anon: false, authenticated: false, service: true });

  let available = true;
  let loseNextWriteResponse = false;
  const createApi = () => createHydrationDaily({
    profileUserId: owner,
    supabaseUrl: 'https://test.supabase.co',
    supabaseKey: 'test-secret',
    readBody: async req => Buffer.from(JSON.stringify(req.body)),
    send: (_res, status, body) => ({ status, body }),
    request: async (url, options) => {
      assert.equal(url.pathname, '/rest/v1/rpc/kaew_hydration_daily');
      assert.equal(options.headers.apikey, 'test-secret');
      if (!available) return new Response(null, { status: 503 });
      const { owner_id, drink_event_id, drink_ml, drink_received_at, new_goal_ml } = JSON.parse(options.body);
      const { rows } = await db.transaction(async (transaction) => {
        await transaction.exec("set local role service_role; set local timezone = 'America/Los_Angeles';");
        return transaction.query(
          'select public.kaew_hydration_daily($1, $2, $3, $4, $5) as result',
          [owner_id, drink_event_id ?? null, drink_ml ?? null, drink_received_at ?? null, new_goal_ml ?? null],
        );
      });
      if (drink_event_id && loseNextWriteResponse) {
        loseNextWriteResponse = false;
        throw new TypeError('Connection lost after the database committed');
      }
      return Response.json(rows[0].result);
    },
  });
  const api = createApi();
  const get = (instance = api, userId = owner) => instance.handle({ method: 'GET' }, {}, { userId });
  const save = (goal_today_ml, userId = owner) =>
    api.handle({ method: 'POST', body: { goal_today_ml } }, {}, { userId });
  const { body: initial } = await get();
  assert.equal(initial.total_today_ml, 0);
  assert.equal(initial.goal_today_ml, null);
  assert.equal((await get(api, other)).status, 403);
  assert.equal((await save(1200, other)).status, 403);
  for (const invalid of [0, 50001, 1000.5, '1200', null]) {
    assert.equal((await save(invalid)).status, 400);
  }
  assert.equal((await save(1200)).body.goal_today_ml, 1200);

  const midnight = Date.parse(initial.date + 'T00:00:00+07:00');
  const before = new Date(midnight - 1).toISOString();
  const after = new Date(midnight).toISOString();
  const record = (eventId, estimated_drunk_ml, timestamp) =>
    api.readForDecision({ eventId, estimated_drunk_ml, timestamp });
  assert.equal((await record('yesterday', 40, before)).total_today_ml, 0);
  assert.equal((await record('yesterday', 40, after)).total_today_ml, 0);
  loseNextWriteResponse = true;
  assert.equal((await record('today', 90, after)).total_today_ml, 90);
  await Promise.all([record('next', 35, after), record('next', 35, after)]);
  await record('today', 150, after);
  assert.deepEqual(await get(createApi()), {
    status: 200, body: { date: initial.date, total_today_ml: 125, goal_today_ml: 1200 },
  });

  available = false;
  assert.equal((await get()).status, 503);
  assert.equal((await save(1300)).status, 503);
});
