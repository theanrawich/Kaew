// Bounds the website may set for the AI's next-reminder choice. The Gateway enforces the same.
export const reminderLimits = { min: 1, max: 180 };
export const defaultReminderRange = { min: 15, max: 90 };

export function reminderMinutes(value) {
  return Number.isInteger(value) && value >= reminderLimits.min && value <= reminderLimits.max;
}

// Bounds for the water level in the cup that the AI may choose. The cup's capacity still applies on top.
export const targetLimitMl = 5000;

export function targetRange(min, max) {
  return Number.isInteger(min) && Number.isInteger(max) && min >= 0 && max >= 1 && max <= targetLimitMl && min <= max;
}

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

      const update = {};
      if (req.method === 'POST') {
        let body;
        try {
          body = JSON.parse((await readBody(req, 256)).toString('utf8'));
        } catch (error) {
          return send(res, error instanceof RangeError ? 413 : 400, { error: 'อ่านการตั้งค่าไม่สำเร็จ' });
        }
        const {
          goal_today_ml: goal, reminder_min_minutes: min, reminder_max_minutes: max,
          target_min_ml: targetMin, target_max_ml: targetMax,
        } = body ?? {};
        const hasTarget = targetMin !== undefined || targetMax !== undefined;
        const hasRange = min !== undefined || max !== undefined;
        if (goal === undefined && !hasRange && !hasTarget) {
          return send(res, 400, { error: 'ไม่มีค่าที่จะบันทึก' });
        }
        if (goal !== undefined && (!Number.isInteger(goal) || goal < 1 || goal > 50000)) {
          return send(res, 400, { error: 'กรอกเป้าดื่มน้ำเป็นจำนวนเต็มระหว่าง 1 ถึง 50,000 มล.' });
        }
        if (hasRange && !(reminderMinutes(min) && reminderMinutes(max) && min <= max)) {
          return send(res, 400, {
            error: `กรอกเวลาเตือนเป็นนาทีเต็มระหว่าง ${reminderLimits.min} ถึง ${reminderLimits.max} และเร็วสุดต้องไม่เกินช้าสุด`,
          });
        }
        if (hasTarget && !targetRange(targetMin, targetMax)) {
          return send(res, 400, {
            error: `กรอกระดับน้ำเป็น มล. เต็มระหว่าง 0 ถึง ${targetLimitMl} ค่าสูงสุดอย่างน้อย 1 และต่ำสุดต้องไม่เกินสูงสุด`,
          });
        }
        if (goal !== undefined) update.new_goal_ml = goal;
        if (hasTarget) Object.assign(update, { new_target_min: targetMin, new_target_max: targetMax });
        if (hasRange) Object.assign(update, { new_reminder_min: min, new_reminder_max: max });
      }
      try {
        return send(res, 200, await progress(req.method === 'POST' ? update : undefined));
      } catch {
        return send(res, 503, { error: 'ฐานข้อมูลเป้าดื่มน้ำยังไม่พร้อมใช้งาน' });
      }
    },
  };
}
