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
    select has_function_privilege('anon', 'public.kaew_hydration_daily(uuid,text,integer,timestamptz,integer,integer,integer,integer,integer)', 'execute') anon,
           has_function_privilege('authenticated', 'public.kaew_hydration_daily(uuid,text,integer,timestamptz,integer,integer,integer,integer,integer)', 'execute') authenticated,
           has_function_privilege('service_role', 'public.kaew_hydration_daily(uuid,text,integer,timestamptz,integer,integer,integer,integer,integer)', 'execute') service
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
      const {
        owner_id, drink_event_id, drink_ml, drink_received_at, new_goal_ml, new_reminder_min, new_reminder_max,
        new_target_min, new_target_max,
      } = JSON.parse(options.body);
      const { rows } = await db.transaction(async (transaction) => {
        await transaction.exec("set local role service_role; set local timezone = 'America/Los_Angeles';");
        return transaction.query(
          'select public.kaew_hydration_daily($1, $2, $3, $4, $5, $6, $7, $8, $9) as result',
          [owner_id, drink_event_id ?? null, drink_ml ?? null, drink_received_at ?? null, new_goal_ml ?? null,
            new_reminder_min ?? null, new_reminder_max ?? null,
            new_target_min ?? null, new_target_max ?? null],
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
  const post = (body, userId = owner) => api.handle({ method: 'POST', body }, {}, { userId });
  const save = (goal_today_ml, userId = owner) => post({ goal_today_ml }, userId);
  const { body: initial } = await get();
  assert.equal(initial.total_today_ml, 0);
  assert.equal(initial.goal_today_ml, null);
  assert.equal(initial.reminder_min_minutes, 15);
  assert.equal(initial.reminder_max_minutes, 90);
  const range = (reminder_min_minutes, reminder_max_minutes) => post({ reminder_min_minutes, reminder_max_minutes });
  for (const [min, max] of [[0, 90], [15, 181], [60, 30], [15, undefined], [15.5, 90], ['15', 90]]) {
    assert.equal((await range(min, max)).status, 400, `${min}-${max}`);
  }
  assert.equal((await post({})).status, 400);
  assert.deepEqual([initial.target_min_ml, initial.target_max_ml], [0, 5000]);
  const levels = (target_min_ml, target_max_ml) => post({ target_min_ml, target_max_ml });
  for (const [min, max] of [[-1, 200], [0, 0], [0, 5001], [200, 100], [100, undefined], [10.5, 200], ['100', 200]]) {
    assert.equal((await levels(min, max)).status, 400, `${min}-${max} ml`);
  }
  assert.equal((await levels(100, 200)).body.target_max_ml, 200);
  const savedRange = (await range(30, 30)).body;
  assert.deepEqual([savedRange.reminder_min_minutes, savedRange.reminder_max_minutes, savedRange.goal_today_ml], [30, 30, null]);
  assert.equal((await range(1, 180)).body.reminder_min_minutes, 1);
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
    status: 200, body: {
      date: initial.date, total_today_ml: 125, goal_today_ml: 1200, reminder_min_minutes: 1, reminder_max_minutes: 180,
      target_min_ml: 100, target_max_ml: 200,
    },
  });

  available = false;
  assert.equal((await get()).status, 503);
  assert.equal((await save(1300)).status, 503);
});
