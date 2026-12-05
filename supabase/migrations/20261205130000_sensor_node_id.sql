begin;

-- Which device measured a reading: 0 is the gateway itself, 1..250 are sensor nodes.
-- Existing rows and gateways that do not send an ID are stored as 0.
alter table kaew.sensor_readings
  add column node_id smallint not null default 0 check (node_id between 0 and 250);
alter table kaew.sensor_reading_ids
  add column node_id smallint not null default 0 check (node_id between 0 and 250);

create index sensor_readings_latest_by_node on kaew.sensor_readings (node_id, sensor, received_at desc, ordinal desc);
create index sensor_readings_history_by_node on kaew.sensor_readings (node_id, sample_time desc, ordinal desc);

create or replace function public.kaew_sensor_snapshot(include_history boolean)
returns jsonb
language sql
stable
security definer
set search_path = ''
as $$
  select jsonb_build_object(
    'count', (select reading_count from kaew.sensor_totals where singleton),
    'revision', (select revision from kaew.sensor_totals where singleton),
    'latest', (
      select to_jsonb(reading) from kaew.sensor_readings reading
      order by received_at desc, ordinal desc limit 1
    ),
    -- The newest reading of every sensor on every node.
    'latest_by_sensor', (
      select coalesce(jsonb_agg(to_jsonb(reading)), '[]'::jsonb)
      from (
        select distinct on (node_id, sensor) *
        from kaew.sensor_readings
        order by node_id, sensor, received_at desc, ordinal desc
      ) reading
    ),
    'nodes', (
      select coalesce(jsonb_agg(node_id order by node_id), '[]'::jsonb)
      from (select distinct node_id from kaew.sensor_readings) seen
    ),
    'history', case when include_history then (
      select coalesce(jsonb_agg(to_jsonb(reading) order by received_at, ordinal), '[]'::jsonb)
      from (
        select * from kaew.sensor_readings
        order by received_at desc, ordinal desc limit 10000
      ) reading
    ) else '[]'::jsonb end
  );
$$;

create or replace function public.kaew_store_sensor_batch(batch jsonb, render_received_at timestamptz)
returns jsonb
language plpgsql
security definer
set search_path = ''
as $$
declare
  added bigint;
begin
  -- Serialize accepted IDs and revisions with clears and concurrent batches.
  perform 1 from kaew.sensor_totals where singleton for update;

  if exists (
    select 1
    from jsonb_to_recordset(batch) as incoming(id text, node_id smallint, sensor text, value double precision, unit text, measured_at timestamptz)
    join kaew.sensor_reading_ids as stored using (id)
    where (stored.node_id, stored.sensor, stored.value, stored.unit, stored.measured_at)
      is distinct from (coalesce(incoming.node_id, 0::smallint), incoming.sensor, incoming.value, incoming.unit, incoming.measured_at)
  ) then
    raise exception 'sensor reading ID conflict' using errcode = '23505';
  end if;

  with new_ids as (
    insert into kaew.sensor_reading_ids (id, node_id, sensor, value, unit, measured_at)
    select incoming.id, coalesce(incoming.node_id, 0::smallint), incoming.sensor, incoming.value, incoming.unit, incoming.measured_at
    from rows from (
      jsonb_to_recordset(batch) as (id text, node_id smallint, sensor text, value double precision, unit text, measured_at timestamptz)
    ) with ordinality as incoming
    order by incoming.ordinality
    on conflict (id) do nothing
    returning id
  )
  insert into kaew.sensor_readings (id, node_id, sensor, value, unit, measured_at, received_at)
  select incoming.id, coalesce(incoming.node_id, 0::smallint), incoming.sensor, incoming.value, incoming.unit, incoming.measured_at, render_received_at
  from rows from (
    jsonb_to_recordset(batch) as (id text, node_id smallint, sensor text, value double precision, unit text, measured_at timestamptz)
  ) with ordinality as incoming
  join new_ids using (id)
  order by incoming.ordinality;

  get diagnostics added = row_count;
  if added > 0 then
    update kaew.sensor_totals
    set reading_count = reading_count + added, revision = revision + 1
    where singleton;
  end if;

  -- A retry can be Render's first response for a batch that already committed.
  return public.kaew_sensor_snapshot(false);
end;
$$;

-- History gains an optional node filter, so the signature changes.
drop function public.kaew_sensor_history(text, timestamptz, timestamptz, timestamptz, bigint, integer);

create function public.kaew_sensor_history(
  sensor_filter text, from_time timestamptz, to_time timestamptz,
  before_time timestamptz, before_ordinal bigint, page_size integer,
  node_filter smallint default null
)
returns jsonb
language sql
stable
security definer
set search_path = ''
set timezone = 'UTC'
as $$
  select coalesce(jsonb_agg(to_jsonb(reading) order by sample_time desc, ordinal desc), '[]'::jsonb)
  from (
    select *
    from kaew.sensor_readings
    where (sensor_filter is null or sensor = sensor_filter)
      and (node_filter is null or node_id = node_filter)
      and (from_time is null or sample_time >= from_time)
      and (to_time is null or sample_time < to_time)
      and (before_time is null or (sample_time, ordinal) < (before_time, before_ordinal))
    order by sample_time desc, ordinal desc
    limit greatest(1, least(page_size, 101))
  ) reading;
$$;

revoke execute on function public.kaew_sensor_history(text, timestamptz, timestamptz, timestamptz, bigint, integer, smallint) from public, anon, authenticated;
grant execute on function public.kaew_sensor_history(text, timestamptz, timestamptz, timestamptz, bigint, integer, smallint) to service_role;

notify pgrst, 'reload schema';
commit;
