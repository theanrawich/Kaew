# Kaew sensor storage and device authentication

Render accepts Gateway batches at the existing HTTPS endpoint, writes them to Supabase, and returns the original ordered reading IDs only after the database commits. The Sensor page shows live values and lets you browse stored readings by sensor and time.

## Set up Supabase

1. Create a Supabase project with **Enable Data API** and **Enable RLS on new tables automatically** selected. Clear **Grant API access to new tables automatically**.
2. Before deploying the cloud app, apply any pending migrations in order: [history](migrations/20261204045359_kaew_sensor_history.sql), [replay](migrations/20261204051506_return_snapshot_on_sensor_replay.sql), [clear](migrations/20261204070000_clear_sensor_data.sql), and [clear revisions and replay protection](migrations/20261204090000_sensor_clear_replay_revision.sql). The cloud app uses the snapshot revision to keep live values consistent after a clear. The tables live in a private schema, and only the service role can execute the sensor API functions.
3. Copy the Project URL and create a backend-only secret API key from the Supabase dashboard.

## Configure Render and the Gateway

| Render variable | Value |
| --- | --- |
| `SUPABASE_URL` | Supabase Project URL |
| `SUPABASE_SECRET_KEY` | Supabase secret API key |
| `KAEW_DEVICE_TOKEN` | Newly generated, random shared Gateway token |

Copy [the firmware example](../firmware/include/gateway_wifi.example.h) to `firmware/include/gateway_wifi.h` and set the Wi-Fi details and the same `KAEW_DEVICE_TOKEN` as on Render. Store the Supabase secret only on Render. Never reuse a device token from Git history.

After applying the migration, coordinate the Render deployment and Gateway flash so the firmware and server use the same device token. Old firmware does not send the token with sensor uploads. The Gateway keeps retrying unacknowledged batches within the capacity of its Flash queue.

## Verify the demo

- Run `npm ci` then `node --test cloud/sensor-batch.test.js` for the local API and PostgreSQL integration test.
- With production settings, check that the Dashboard receives new sensor values. Search for a known time range and verify that it still returns readings after a Render restart.
- Record a 24-hour test with the physical boards. Compare the readings and timestamps in the Dashboard against the database. In SQL Editor, check the reading count and storage used:

```sql
select count(*) from kaew.sensor_readings;
select pg_size_pretty(pg_total_relation_size('kaew.sensor_readings'));
```

- Verify that a missing or wrong device token is rejected and the authorized Gateway uploads over HTTPS.
