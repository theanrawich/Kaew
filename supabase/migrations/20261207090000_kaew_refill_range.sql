begin;

-- The website sets the lowest and highest water level the AI may choose for the cup.
create table kaew.refill_ranges (
  user_id uuid primary key references auth.users(id) on delete cascade,
  min_ml integer not null check (min_ml between 0 and 5000),
  max_ml integer not null check (max_ml between 1 and 5000),
  check (min_ml <= max_ml)
);

alter table kaew.refill_ranges enable row level security;
grant select, insert, update on kaew.refill_ranges to service_role;

drop function public.kaew_hydration_daily(uuid, text, integer, timestamptz, integer, integer, integer);

create function public.kaew_hydration_daily(
  owner_id uuid,
  drink_event_id text default null,
  drink_ml integer default null,
  drink_received_at timestamptz default null,
  new_goal_ml integer default null,
  new_reminder_min integer default null,
  new_reminder_max integer default null,
  new_target_min integer default null,
  new_target_max integer default null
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

  if new_reminder_min is not null or new_reminder_max is not null then
    insert into kaew.reminder_ranges (user_id, min_minutes, max_minutes)
    values (owner_id, new_reminder_min, new_reminder_max)
    on conflict (user_id) do update
      set min_minutes = excluded.min_minutes, max_minutes = excluded.max_minutes;
  end if;

  if new_target_min is not null or new_target_max is not null then
    insert into kaew.refill_ranges (user_id, min_ml, max_ml)
    values (owner_id, new_target_min, new_target_max)
    on conflict (user_id) do update set min_ml = excluded.min_ml, max_ml = excluded.max_ml;
  end if;

  return jsonb_build_object(
    'date', today,
    'total_today_ml', (
      select coalesce(sum(consumed_ml), 0)
      from kaew.hydration_drinks where user_id = owner_id and drink_day = today
    ),
    'goal_today_ml', (select goal_ml from kaew.hydration_goals where user_id = owner_id),
    'reminder_min_minutes', coalesce((select min_minutes from kaew.reminder_ranges where user_id = owner_id), 15),
    'reminder_max_minutes', coalesce((select max_minutes from kaew.reminder_ranges where user_id = owner_id), 90),
    'target_min_ml', coalesce((select min_ml from kaew.refill_ranges where user_id = owner_id), 0),
    'target_max_ml', coalesce((select max_ml from kaew.refill_ranges where user_id = owner_id), 5000)
  );
end;
$$;

revoke all on function public.kaew_hydration_daily(uuid, text, integer, timestamptz, integer, integer, integer, integer, integer)
  from public, anon, authenticated;
grant execute on function public.kaew_hydration_daily(uuid, text, integer, timestamptz, integer, integer, integer, integer, integer)
  to service_role;

commit;
