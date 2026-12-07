create table public.kaew_web_sessions (
  session_hash text primary key,
  user_id uuid not null references auth.users (id) on delete cascade,
  access_token text not null,
  expires_at timestamptz not null
);

create index kaew_web_sessions_expiry on public.kaew_web_sessions (expires_at);
alter table public.kaew_web_sessions enable row level security;
revoke all on public.kaew_web_sessions from public, anon, authenticated;
grant select, insert, delete on public.kaew_web_sessions to service_role;

create function public.kaew_start_web_session(
  new_hash text,
  owner_id uuid,
  new_access_token text,
  expiry timestamptz,
  previous_hash text
) returns void
language sql
security invoker
set search_path = ''
as $$
  delete from public.kaew_web_sessions where expires_at <= now();
  delete from public.kaew_web_sessions where session_hash = previous_hash;
  insert into public.kaew_web_sessions (session_hash, user_id, access_token, expires_at)
  values (new_hash, owner_id, new_access_token, expiry);
$$;

revoke all on function public.kaew_start_web_session(text, uuid, text, timestamptz, text)
  from public, anon, authenticated;
grant execute on function public.kaew_start_web_session(text, uuid, text, timestamptz, text)
  to service_role;
