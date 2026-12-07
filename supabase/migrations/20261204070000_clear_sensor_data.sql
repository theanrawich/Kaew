begin;
create function public.kaew_clear_sensor_data()
returns jsonb
language plpgsql
security definer
set search_path = ''
as $$
begin
  perform 1 from kaew.sensor_totals where singleton for update;
  delete from kaew.sensor_readings;
  update kaew.sensor_totals set reading_count = 0 where singleton;
  return public.kaew_sensor_snapshot(true);
end;
$$;
revoke execute on function public.kaew_clear_sensor_data() from public, anon, authenticated;
grant execute on function public.kaew_clear_sensor_data() to service_role;
notify pgrst, 'reload schema';
commit;
