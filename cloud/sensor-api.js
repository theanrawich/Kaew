const batchLimit = 64;
const sensorTypes = new Map([
  ['tds', { label: 'TDS', unit: 'ppm' }],
  ['temperature', { label: 'Temperature', unit: '°C' }],
  ['water_level', { label: 'Water Level', unit: '' }],
  ['hx711', { label: 'HX711', unit: 'g' }],
]);

function validTime(value) {
  if (typeof value !== 'string' || !/^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d{3})?Z$/.test(value)) return false;
  const milliseconds = Date.parse(value);
  return Number.isFinite(milliseconds) &&
    new Date(milliseconds).toISOString() === (value.length === 20 ? value.replace('Z', '.000Z') : value);
}

function readingForDashboard(row) {
  return {
    id: row.id,
    sensor: sensorTypes.get(row.sensor).label,
    value: row.value,
    unit: row.unit,
    measuredAt: row.measured_at ? new Date(row.measured_at).toISOString().replace('.000Z', 'Z') : null,
    timestamp: new Date(row.received_at).toISOString(),
  };
}

function dashboardSnapshot(snapshot) {
  const latestBySensor = Object.fromEntries(snapshot.latest_by_sensor.map((row) => [
    sensorTypes.get(row.sensor).label, readingForDashboard(row),
  ]));
  return {
    revision: Number(snapshot.revision ?? 0),
    latest: snapshot.latest ? readingForDashboard(snapshot.latest) : null,
    latestBySensor,
    count: snapshot.count,
  };
}

async function rpc(name, data) {
  const url = new URL('/rest/v1/rpc/' + name, process.env.SUPABASE_URL);
  const key = process.env.SUPABASE_SECRET_KEY;
  const loopback = url.protocol === 'http:' && ['localhost', '127.0.0.1', '[::1]'].includes(url.hostname);
  if (!key || (url.protocol !== 'https:' && !loopback)) throw new Error('Supabase configuration is incomplete');

  const headers = { apikey: key, 'Content-Type': 'application/json' };
  if (key.startsWith('eyJ')) headers.Authorization = 'Bearer ' + key; // Legacy service_role JWT.
  const response = await fetch(url, {
    method: 'POST',
    headers,
    body: JSON.stringify(data),
    redirect: 'error',
    signal: AbortSignal.timeout(8000),
  });
  if (response.status === 409) {
    const error = new Error('Conflicting sensor reading');
    error.status = 409;
    throw error;
  }
  if (!response.ok) throw new Error('Supabase request failed (' + response.status + ')');
  return response.json();
}

function parseHistoryQuery(params) {
  const sensor = params.get('sensor');
  const from = params.get('from');
  const to = params.get('to');
  const limit = params.get('limit') ?? '100';
  const cursor = params.get('cursor');
  if ((sensor !== null && !sensorTypes.has(sensor)) || (from !== null && !validTime(from)) ||
      (to !== null && !validTime(to)) || (from && to && Date.parse(from) >= Date.parse(to)) ||
      !/^(?:[1-9]\d?|100)$/.test(limit)) return null;
  let beforeTime = null;
  let beforeOrdinal = null;
  if (cursor !== null) {
    if (!/^[A-Za-z0-9_-]{1,120}$/.test(cursor)) return null;
    const decoded = Buffer.from(cursor, 'base64url').toString('utf8');
    const match = /^(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d{1,6})?(?:Z|\+00:00))\|([1-9]\d{0,15})$/.exec(decoded);
    if (!match || !Number.isFinite(Date.parse(match[1])) || !Number.isSafeInteger(Number(match[2]))) return null;
    [, beforeTime, beforeOrdinal] = match;
  }
  return {
    sensor_filter: sensor,
    from_time: from,
    to_time: to,
    before_time: beforeTime,
    before_ordinal: beforeOrdinal,
    page_size: Number(limit) + 1,
  };
}

export function createSensorApi({ send, readBody, authorizeDevice }) {
  const streams = new Set();
  let current = null;
  const unavailable = (res) => send(res, 503, { error: 'ฐานข้อมูลเซนเซอร์ยังไม่พร้อมใช้งาน' });
  const conflict = (res) => send(res, 409, { error: 'id นี้ถูกใช้กับข้อมูลเซนเซอร์อื่นแล้ว' });
  const event = () => 'data: ' + JSON.stringify(current) + '\n\n';

  function updateSnapshot(snapshot) {
    const incoming = dashboardSnapshot(snapshot);
    if (!current || incoming.revision > current.revision) current = incoming;
  }

  async function receive(req, res) {
    if (!authorizeDevice(req, res)) return;
    const receivedAt = new Date().toISOString();
    let body;
    try {
      body = JSON.parse((await readBody(req, 16 * 1024)).toString('utf8'));
    } catch (error) {
      return error instanceof RangeError
        ? send(res, 413, { error: 'คำขอยาวเกินไป' })
        : send(res, 400, { error: 'JSON ไม่ถูกต้อง' });
    }
    if (!Array.isArray(body?.readings) || body.readings.length === 0 || body.readings.length > batchLimit) {
      return send(res, 400, { error: 'readings ต้องมี 1 ถึง ' + batchLimit + ' รายการ' });
    }

    const pending = new Map();
    const acceptedIds = [];
    for (const reading of body.readings) {
      const { id, sensor, value, unit, measuredAt } = reading ?? {};
      const type = sensorTypes.get(sensor);
      if (typeof id !== 'string' || !/^[A-Za-z0-9_-]{1,64}$/.test(id) ||
          !type || unit !== type.unit || !Number.isFinite(value) || (measuredAt !== null && !validTime(measuredAt))) {
        return send(res, 400, { error: 'ข้อมูลใน readings ไม่ถูกต้อง' });
      }
      const measured = measuredAt === null ? null : new Date(measuredAt).toISOString();
      const previous = pending.get(id);
      if (previous && (previous.sensor !== sensor || previous.value !== value || previous.measured_at !== measured)) {
        return conflict(res);
      }
      if (!previous) pending.set(id, { id, sensor, unit, value, measured_at: measured });
      acceptedIds.push(id);
    }

    let snapshot;
    try {
      snapshot = await rpc('kaew_store_sensor_batch', { batch: [...pending.values()], render_received_at: receivedAt });
    } catch (error) {
      return error.status === 409 ? conflict(res) : unavailable(res);
    }
    if (snapshot) {
      updateSnapshot(snapshot);
      const message = event();
      for (const stream of streams) {
        if (!stream.write(message)) stream.destroy();
      }
    }
    return send(res, 201, { acceptedIds });
  }

  async function getSnapshot(res) {
    try {
      const snapshot = await rpc('kaew_sensor_snapshot', { include_history: true });
      return send(res, 200, { ...dashboardSnapshot(snapshot), history: snapshot.history.map(readingForDashboard) });
    } catch {
      return unavailable(res);
    }
  }

  async function getHistory(res, params) {
    const query = parseHistoryQuery(params);
    if (!query) return send(res, 400, { error: 'เซนเซอร์ ช่วงเวลา หรือหน้าที่เลือกไม่ถูกต้อง' });
    try {
      const rows = await rpc('kaew_sensor_history', query);
      const more = rows.length === query.page_size;
      if (more) rows.pop();
      const last = rows.at(-1);
      const nextCursor = more ? Buffer.from(last.sample_time + '|' + last.ordinal).toString('base64url') : null;
      return send(res, 200, { readings: rows.map(readingForDashboard), nextCursor });
    } catch {
      return unavailable(res);
    }
  }

  async function clear(req, res) {
    if (!authorizeDevice(req, res)) return;
    try {
      const snapshot = await rpc('kaew_clear_sensor_data', {});
      updateSnapshot(snapshot);
      const message = event();
      for (const stream of streams) stream.write(message);
      return send(res, 200, { cleared: true });
    } catch {
      return unavailable(res);
    }
  }

  async function openStream(res) {
    try {
      updateSnapshot(await rpc('kaew_sensor_snapshot', { include_history: false }));
    } catch {
      return unavailable(res);
    }
    if (res.destroyed || res.writableEnded) return;
    res.writeHead(200, {
      'Content-Type': 'text/event-stream',
      'Cache-Control': 'no-store, no-transform',
      'X-Accel-Buffering': 'no',
    });
    streams.add(res);
    const heartbeat = setInterval(() => {
      if (!res.write(': heartbeat\n\n')) res.destroy();
    }, 15000);
    res.on('close', () => {
      clearInterval(heartbeat);
      streams.delete(res);
    });
    res.write(event());
  }

  return { receive, getSnapshot, getHistory, clear, openStream };
}
