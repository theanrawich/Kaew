export function createHydrationDaily({ profileUserId, supabaseUrl, supabaseKey, readBody, send, request = fetch }) {
  const pairedUser = /^[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}$/i.test(profileUserId ?? '')
    ? profileUserId.toLowerCase()
    : null;

  async function progress(data, timeout = 5000) {
    const url = new URL('/rest/v1/rpc/kaew_hydration_daily', supabaseUrl);
    const loopback = url.protocol === 'http:' && ['localhost', '127.0.0.1', '[::1]'].includes(url.hostname);
    if (!supabaseKey || (url.protocol !== 'https:' && !loopback)) throw new Error('Supabase configuration is incomplete');

    const headers = { apikey: supabaseKey, 'Content-Type': 'application/json' };
    if (supabaseKey.startsWith('eyJ')) headers.Authorization = 'Bearer ' + supabaseKey;
    const response = await request(url, {
      method: 'POST',
      headers,
      redirect: 'error',
      signal: AbortSignal.timeout(timeout),
      body: JSON.stringify({ owner_id: pairedUser, ...data }),
    });
    if (!response.ok) throw new Error('Daily hydration storage unavailable');
    return response.json();
  }

  return {
    async readForDecision(drink) {
      if (!pairedUser) return;
      try {
        if (!drink) return await progress(undefined, 2000);
        const data = {
          drink_event_id: drink.eventId,
          drink_ml: drink.estimated_drunk_ml,
          drink_received_at: drink.timestamp,
        };
        // A lost response can follow a committed write. Retrying the same ID is safe.
        return await progress(data, 1000).catch(() => progress(data, 1000));
      } catch {
        console.warn('Daily hydration storage unavailable during Gateway request');
      }
    },

    async handle(req, res, session) {
      if (!pairedUser || session.userId?.toLowerCase() !== pairedUser) {
        return send(res, 403, { error: 'เป้าดื่มน้ำเปิดให้ใช้ในบัญชีที่จับคู่กับแก้ว Kaew' });
      }

      let goal;
      if (req.method === 'POST') {
        try {
          goal = JSON.parse((await readBody(req, 256)).toString('utf8'))?.goal_today_ml;
        } catch (error) {
          return send(res, error instanceof RangeError ? 413 : 400, { error: 'อ่านเป้าดื่มน้ำไม่สำเร็จ' });
        }
        if (!Number.isInteger(goal) || goal < 1 || goal > 50000) {
          return send(res, 400, { error: 'กรอกเป้าดื่มน้ำเป็นจำนวนเต็มระหว่าง 1 ถึง 50,000 มล.' });
        }
      }
      try {
        return send(res, 200, await progress({ new_goal_ml: goal }));
      } catch {
        return send(res, 503, { error: 'ฐานข้อมูลเป้าดื่มน้ำยังไม่พร้อมใช้งาน' });
      }
    },
  };
}
