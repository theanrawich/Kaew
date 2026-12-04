begin;

create or replace function public.kaew_store_sensor_batch(batch jsonb, render_received_at timestamptz)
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
  if added > 0 then
    update kaew.sensor_totals set reading_count = reading_count + added where singleton;
  end if;

  -- A replay may be the first response Render receives for a committed batch.
  return public.kaew_sensor_snapshot(false);
end;
$$;

commit;
