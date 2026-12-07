create table public.kaew_body_measurements (
  user_id uuid primary key references auth.users (id) on delete cascade,
  weight numeric not null check (weight between 0.1 and 999.9 and weight = trunc(weight, 1)),
  height numeric not null check (height between 0.1 and 999.9 and height = trunc(height, 1))
);

alter table public.kaew_body_measurements enable row level security;
revoke all on table public.kaew_body_measurements from public, anon, authenticated;
grant select, insert, update on table public.kaew_body_measurements to authenticated;

create policy own_kaew_body_measurements on public.kaew_body_measurements
  for all to authenticated
  using (
    user_id = (select auth.uid())
    and ((select auth.jwt()) -> 'app_metadata' -> 'kaew_web') = 'true'::jsonb
  )
  with check (
    user_id = (select auth.uid())
    and ((select auth.jwt()) -> 'app_metadata' -> 'kaew_web') = 'true'::jsonb
  );
