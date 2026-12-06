begin;

-- The website may now ask for reminders as often as every minute.
alter table kaew.reminder_ranges
  drop constraint reminder_ranges_min_minutes_check,
  drop constraint reminder_ranges_max_minutes_check,
  add constraint reminder_ranges_min_minutes_check check (min_minutes between 1 and 180),
  add constraint reminder_ranges_max_minutes_check check (max_minutes between 1 and 180);

commit;
