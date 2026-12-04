begin;

alter table kaew.sensor_totals add column revision bigint not null default 0;

-- Keep accepted IDs permanently so a delayed gateway retry cannot restore deleted rows.
create table kaew.sensor_reading_ids (
  id text primary key,
  sensor text not null,
  value double precision not null,
  unit text not null,
  measured_at timestamptz,
  check ((sensor, unit) in (('tds', 'ppm'), ('temperature', '°C'), ('water_level', ''), ('hx711', 'g')))
);
insert into kaew.sensor_reading_ids (id, sensor, value, unit, measured_at)
select id, sensor, value, unit, measured_at from kaew.sensor_readings;
alter table kaew.sensor_reading_ids enable row level security;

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
    'latest_by_sensor', (
      select coalesce(jsonb_agg(to_jsonb(reading)), '[]'::jsonb)
      from (values ('tds'), ('temperature'), ('water_level'), ('hx711')) as known(sensor)
      cross join lateral (
        select * from kaew.sensor_readings
        where sensor = known.sensor order by received_at desc, ordinal desc limit 1
      ) reading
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
    from jsonb_to_recordset(batch) as incoming(id text, sensor text, value double precision, unit text, measured_at timestamptz)
    join kaew.sensor_reading_ids as stored using (id)
    where (stored.sensor, stored.value, stored.unit, stored.measured_at)
      is distinct from (incoming.sensor, incoming.value, incoming.unit, incoming.measured_at)
  ) then
    raise exception 'sensor reading ID conflict' using errcode = '23505';
  end if;

  with new_ids as (
    insert into kaew.sensor_reading_ids (id, sensor, value, unit, measured_at)
    select incoming.id, incoming.sensor, incoming.value, incoming.unit, incoming.measured_at
    from rows from (
      jsonb_to_recordset(batch) as (id text, sensor text, value double precision, unit text, measured_at timestamptz)
    ) with ordinality as incoming
    order by incoming.ordinality
    on conflict (id) do nothing
    returning id
  )
  insert into kaew.sensor_readings (id, sensor, value, unit, measured_at, received_at)
  select incoming.id, incoming.sensor, incoming.value, incoming.unit, incoming.measured_at, render_received_at
  from rows from (
    jsonb_to_recordset(batch) as (id text, sensor text, value double precision, unit text, measured_at timestamptz)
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

create or replace function public.kaew_clear_sensor_data()
returns jsonb
language plpgsql
security definer
set search_path = ''
as $$
begin
  perform 1 from kaew.sensor_totals where singleton for update;
  delete from kaew.sensor_readings;
  update kaew.sensor_totals
  set reading_count = 0, revision = revision + 1
  where singleton;
  return public.kaew_sensor_snapshot(true);
end;
$$;

revoke all on kaew.sensor_reading_ids from public, anon, authenticated, service_role;
revoke execute on function public.kaew_clear_sensor_data() from public, anon, authenticated;
grant execute on function public.kaew_clear_sensor_data() to service_role;
notify pgrst, 'reload schema';
commit;
