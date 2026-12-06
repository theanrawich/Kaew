begin;

create table kaew.hydration_drinks (
  user_id uuid not null references auth.users(id) on delete cascade,
  event_id text not null check (event_id ~ '^[a-zA-Z0-9-]{1,48}$'),
  consumed_ml integer not null check (consumed_ml between 1 and 5000),
  received_at timestamptz not null,
  drink_day date generated always as ((received_at at time zone 'Asia/Bangkok')::date) stored,
  primary key (user_id, event_id)
);

create index hydration_drinks_day on kaew.hydration_drinks (user_id, drink_day);

create table kaew.hydration_goals (
  user_id uuid primary key references auth.users(id) on delete cascade,
  goal_ml integer not null check (goal_ml between 1 and 50000)
);

alter table kaew.hydration_drinks enable row level security;
alter table kaew.hydration_goals enable row level security;
grant usage on schema kaew to service_role;
grant select, insert on kaew.hydration_drinks to service_role;
grant select, insert, update on kaew.hydration_goals to service_role;

create function public.kaew_hydration_daily(
  owner_id uuid,
  drink_event_id text default null,
  drink_ml integer default null,
  drink_received_at timestamptz default null,
  new_goal_ml integer default null
)
returns jsonb
language plpgsql
security invoker
set search_path = ''
as $$
declare
  today date := (statement_timestamp() at time zone 'Asia/Bangkok')::date;
begin
  if drink_event_id is not null then
    insert into kaew.hydration_drinks (user_id, event_id, consumed_ml, received_at)
    values (owner_id, drink_event_id, drink_ml, drink_received_at)
    on conflict (user_id, event_id) do nothing;
  end if;

  if new_goal_ml is not null then
    insert into kaew.hydration_goals (user_id, goal_ml)
    values (owner_id, new_goal_ml)
    on conflict (user_id) do update set goal_ml = excluded.goal_ml;
  end if;

  return jsonb_build_object(
    'date', today,
    'total_today_ml', (
      select coalesce(sum(consumed_ml), 0)
      from kaew.hydration_drinks where user_id = owner_id and drink_day = today
    ),
    'goal_today_ml', (select goal_ml from kaew.hydration_goals where user_id = owner_id)
  );
end;
$$;

revoke all on function public.kaew_hydration_daily(uuid, text, integer, timestamptz, integer)
  from public, anon, authenticated;
grant execute on function public.kaew_hydration_daily(uuid, text, integer, timestamptz, integer)
  to service_role;

commit;
