# Kaew sensor storage and device authentication

Render accepts Gateway batches at the existing HTTPS endpoint, writes them to Supabase, and returns the original ordered reading IDs only after the database commits. The Sensor page shows live values and lets you browse stored readings by sensor and time.

## Set up Supabase

1. Create a Supabase project with **Enable Data API** and **Enable RLS on new tables automatically** selected. Clear **Grant API access to new tables automatically**.
2. Before deploying the cloud app, apply any pending migrations in order: [history](migrations/20261204045359_kaew_sensor_history.sql), [replay](migrations/20261204051506_return_snapshot_on_sensor_replay.sql), [clear](migrations/20261204070000_clear_sensor_data.sql), [clear revisions and replay protection](migrations/20261204090000_sensor_clear_replay_revision.sql), and [account measurements](migrations/20261205105430_kaew_body_measurements.sql). The cloud app uses the snapshot revision to keep live values consistent after a clear. The sensor tables live in a private schema, and only the service role can execute the sensor API functions. Weight and height are stored per Supabase Auth user. Row-level security limits access to the owner with website access.
3. Copy the Project URL and create a backend-only secret API key from the Supabase dashboard.

## Configure Render and the Gateway

| Render variable | Value |
| --- | --- |
| `SUPABASE_URL` | Supabase Project URL |
| `SUPABASE_SECRET_KEY` | Supabase secret API key |
| `SUPABASE_PUBLISHABLE_KEY` | Supabase publishable API key for website sign-in |
| `KAEW_DEVICE_TOKEN` | Newly generated, random shared Gateway token |
| `KAEW_GATEWAY_PROFILE_USER_ID` | Supabase Auth user UUID for the one account paired with this Gateway |

Apply the [Gateway profile read migration](migrations/20261206094308_gateway_profile_read.sql) before enabling personalized refills. Save weight and height in the paired account. On automatic refill requests, Render reads only those measurements for the configured account and sends them to Typhoon with the current cup readings. If the account measurements or AI decision are unavailable, updated firmware keeps the reminder derived from the website's range (20 minutes clamped into it, or 20 minutes until the cloud has answered once) and skips the automatic refill.

Apply the [daily hydration migration](migrations/20261206110658_kaew_hydration_daily.sql) before deploying the dashboard goal. Update the Gateway firmware so drink IDs remain unique after a reboot. Sign in as the account configured in `KAEW_GATEWAY_PROFILE_USER_ID` and set the goal in milliliters on Dashboard. The goal carries over each day. The total includes drink events saved after deployment, grouped by the server's receipt time in Asia/Bangkok. The Gateway reports drinks while it is connected and eligible to request a refill decision. If an event cannot reach Render or be written to Supabase, it may be absent from the total.

Apply the [water level range migration](migrations/20261207090000_kaew_refill_range.sql) before deploying the cloud change. The paired account can then set the lowest and highest water level, in milliliters, that the AI may choose for the cup. The cup capacity configured on the Gateway still applies, and the firmware's fallback refill does not use this range.

Copy [the firmware example](../firmware/include/gateway_wifi.example.h) to `firmware/include/gateway_wifi.h` and set the Wi-Fi details and the same `KAEW_DEVICE_TOKEN` as on Render. Store the Supabase secret only on Render. Never reuse a device token from Git history.

After applying the migration, coordinate the Render deployment and Gateway flash so the firmware and server use the same device token. Old firmware does not send the token with sensor uploads. The Gateway keeps retrying unacknowledged batches within the capacity of its Flash queue.

## Provision a website account

Create a user under **Authentication → Users** in the Supabase dashboard and select **Auto Confirm User**. Use `username@kaew-cloud.onrender.com` as the email and set the user's password in Supabase. Usernames use 1–32 lowercase ASCII letters, digits, underscores, or hyphens and start with a letter or digit. Kaew displays a username field and uses the prefix before `@` to sign in.

Grant website access using the Auth Admin API or SQL Editor. Replace the email with the account you created.

```sql
update auth.users
set raw_app_meta_data = coalesce(raw_app_meta_data, '{}'::jsonb) || '{"kaew_web": true}'::jsonb
where email = 'username@kaew-cloud.onrender.com'
  and email_confirmed_at is not null;
```

Apply the [web session migration](migrations/20261206153933_kaew_web_sessions.sql) before deploying the cloud change. Kaew stores web sessions in Supabase so they survive Render restarts for up to one hour or until logout. Users with sessions from the previous in-memory version sign in again after the first deployment. Removing a user's website access in Supabase blocks new sign-ins. Existing Kaew sessions expire within the hour.

## Verify the demo

- Run `npm ci` then `node --test cloud/sensor-batch.test.js` for the local API and PostgreSQL integration test.
- With production settings, check that the Dashboard receives new sensor values. Search for a known time range and verify that it still returns readings after a Render restart.
- Record a 24-hour test with the physical boards. Compare the readings and timestamps in the Dashboard against the database. In SQL Editor, check the reading count and storage used:

```sql
select count(*) from kaew.sensor_readings;
select pg_size_pretty(pg_total_relation_size('kaew.sensor_readings'));
```

- Verify that a missing or wrong device token is rejected and the authorized Gateway uploads over HTTPS.
