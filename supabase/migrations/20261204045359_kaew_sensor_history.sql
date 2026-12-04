begin;

create schema if not exists kaew;
revoke all on schema kaew from public, anon, authenticated, service_role;

create table kaew.sensor_readings (
  id text primary key,
  ordinal bigint generated always as identity,
  sensor text not null,
  value double precision not null,
  unit text not null,
  measured_at timestamptz,
  received_at timestamptz not null default statement_timestamp(),
  sample_time timestamptz generated always as (coalesce(measured_at, received_at)) stored,
  check ((sensor, unit) in (('tds', 'ppm'), ('temperature', '°C'), ('water_level', ''), ('hx711', 'g')))
);

create index sensor_readings_received on kaew.sensor_readings (received_at desc, ordinal desc);
create index sensor_readings_latest on kaew.sensor_readings (sensor, received_at desc, ordinal desc);
create index sensor_readings_history on kaew.sensor_readings (sample_time desc, ordinal desc);

create table kaew.sensor_totals (
  singleton boolean primary key default true check (singleton),
  reading_count bigint not null default 0
);

insert into kaew.sensor_totals default values;
alter table kaew.sensor_readings enable row level security;
alter table kaew.sensor_totals enable row level security;

create function public.kaew_sensor_snapshot(include_history boolean)
returns jsonb
language sql
stable
security definer
set search_path = ''
as $$
  select jsonb_build_object(
    'count', (select reading_count from kaew.sensor_totals where singleton),
    'latest', (
      select to_jsonb(reading)
      from kaew.sensor_readings reading
      order by received_at desc, ordinal desc
      limit 1
    ),
    'latest_by_sensor', (
      select coalesce(jsonb_agg(to_jsonb(reading)), '[]'::jsonb)
      from (values ('tds'), ('temperature'), ('water_level'), ('hx711')) as known(sensor)
      cross join lateral (
        select *
        from kaew.sensor_readings
        where sensor = known.sensor
        order by received_at desc, ordinal desc
        limit 1
      ) reading
    ),
    'history', case when include_history then (
      select coalesce(jsonb_agg(to_jsonb(reading) order by received_at, ordinal), '[]'::jsonb)
      from (
        select *
        from kaew.sensor_readings
        order by received_at desc, ordinal desc
        limit 10000
      ) reading
    ) else '[]'::jsonb end
  );
$$;

create function public.kaew_store_sensor_batch(batch jsonb, render_received_at timestamptz)
returns jsonb
language plpgsql
security definer
set search_path = ''
as $$
declare
  added bigint;
begin
  -- Serialize batches so the ID check and insert stay atomic across requests.
  perform 1 from kaew.sensor_totals where singleton for update;

  if exists (
    select 1
    from jsonb_to_recordset(batch) as incoming(id text, sensor text, value double precision, unit text, measured_at timestamptz)
    join kaew.sensor_readings as stored using (id)
    where (stored.sensor, stored.value, stored.unit, stored.measured_at)
      is distinct from (incoming.sensor, incoming.value, incoming.unit, incoming.measured_at)
  ) then
    raise exception 'sensor reading ID conflict' using errcode = '23505';
  end if;

  insert into kaew.sensor_readings (id, sensor, value, unit, measured_at, received_at)
  select incoming.id, incoming.sensor, incoming.value, incoming.unit, incoming.measured_at, render_received_at
  from rows from (
    jsonb_to_recordset(batch) as (id text, sensor text, value double precision, unit text, measured_at timestamptz)
  ) with ordinality as incoming
  order by incoming.ordinality
  on conflict (id) do nothing;

  get diagnostics added = row_count;
  if added = 0 then
    return null;
  end if;

  update kaew.sensor_totals set reading_count = reading_count + added where singleton;
  return public.kaew_sensor_snapshot(false);
end;
$$;

create function public.kaew_sensor_history(
  sensor_filter text, from_time timestamptz, to_time timestamptz,
  before_time timestamptz, before_ordinal bigint, page_size integer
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
      and (from_time is null or sample_time >= from_time)
      and (to_time is null or sample_time < to_time)
      and (before_time is null or (sample_time, ordinal) < (before_time, before_ordinal))
    order by sample_time desc, ordinal desc
    limit greatest(1, least(page_size, 101))
  ) reading;
$$;

revoke execute on function public.kaew_store_sensor_batch(jsonb, timestamptz) from public, anon, authenticated;
revoke execute on function public.kaew_sensor_snapshot(boolean) from public, anon, authenticated;
revoke execute on function public.kaew_sensor_history(text, timestamptz, timestamptz, timestamptz, bigint, integer) from public, anon, authenticated;
grant execute on function public.kaew_store_sensor_batch(jsonb, timestamptz) to service_role;
grant execute on function public.kaew_sensor_snapshot(boolean) to service_role;
grant execute on function public.kaew_sensor_history(text, timestamptz, timestamptz, timestamptz, bigint, integer) to service_role;

notify pgrst, 'reload schema';
commit;
