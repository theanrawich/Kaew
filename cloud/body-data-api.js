function validMeasurement(value) {
  return typeof value === 'number' && value >= 0.1 && value <= 999.9 && Number.isInteger(value * 10);
}

export function createBodyDataApi({ send, readBody }) {
  return async function bodyDataApi(req, res, session) {
    const saving = req.method === 'POST';
    let data;
    if (saving) {
      try {
        data = JSON.parse((await readBody(req, 1024)).toString('utf8'));
      } catch (error) {
        return send(res, error instanceof RangeError ? 413 : 400, { error: 'ข้อมูลที่ส่งมาไม่ถูกต้อง' });
      }
      if (!validMeasurement(data?.weight) || !validMeasurement(data?.height)) {
        return send(res, 400, { error: 'กรุณากรอกน้ำหนักและส่วนสูงตั้งแต่ 0.1 ถึง 999.9 ทศนิยมไม่เกินหนึ่งตำแหน่ง' });
      }
    }

    try {
      const url = new URL('/rest/v1/kaew_body_measurements', process.env.SUPABASE_URL);
      const key = process.env.SUPABASE_PUBLISHABLE_KEY;
      const loopback = url.protocol === 'http:' && ['localhost', '127.0.0.1', '[::1]'].includes(url.hostname);
      if (!key || !session.userId || !session.accessToken || (url.protocol !== 'https:' && !loopback)) {
        throw new Error('Supabase body data configuration is incomplete');
      }
      const headers = { apikey: key, Authorization: 'Bearer ' + session.accessToken };
      if (saving) {
        url.searchParams.set('on_conflict', 'user_id');
        headers['Content-Type'] = 'application/json';
        headers.Prefer = 'resolution=merge-duplicates,return=minimal';
      } else {
        url.searchParams.set('select', 'weight,height');
        url.searchParams.set('user_id', 'eq.' + session.userId);
      }
      const response = await fetch(url, {
        method: req.method,
        headers,
        body: saving ? JSON.stringify({ user_id: session.userId, weight: data.weight, height: data.height }) : undefined,
        redirect: 'error',
        signal: AbortSignal.timeout(8000),
      });
      if (response.status === 401) return send(res, 401, { error: 'กรุณาเข้าสู่ระบบอีกครั้ง' });
      if (!response.ok) throw new Error('Supabase body data request failed');
      if (saving) {
        res.writeHead(204);
        return res.end();
      }
      const [measurement = null] = await response.json();
      return send(res, 200, measurement);
    } catch {
      return send(res, 503, { error: 'ฐานข้อมูลน้ำหนักและส่วนสูงยังไม่พร้อมใช้งาน' });
    }
  };
}
