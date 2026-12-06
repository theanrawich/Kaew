const retentionMs = 5 * 60_000;
const maxEvents = 256;
// The gateway names the alert; old firmware sends no kind and means the drink reminder.
const alertTexts = {
  drink: 'Kaew ⏰ ถึงเวลาดื่มน้ำแล้ว ยกแก้วขึ้นเพื่อหยุดเสียงเตือน',
  'tank-empty': 'Kaew 🚱 น้ำในแท้งก์หมดแล้ว ปั๊มถูกล็อกไว้จนกว่าจะเติมน้ำ',
  'low-flow': 'Kaew ⚠️ ปั๊มทำงานแต่น้ำในแก้วแทบไม่เพิ่ม หยุดเติมแล้ว ตรวจน้ำในแท้งก์และสายยาง',
};

// `announce(kind)` runs once per new event id (gateway retries do not repeat it), e.g. to speak the alert.
export function createReminderApi({ token, chatId, send, readBody, authorizeDevice, request = fetch, announce = () => {} }) {
  const events = new Map();

  async function sendTelegram(text) {
    try {
      const response = await request(`https://api.telegram.org/bot${token}/sendMessage`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ chat_id: chatId, text }),
        redirect: 'error',
        signal: AbortSignal.timeout(8000),
      });
      const result = await response.json();
      if (response.ok && result.ok === true) return true;
      console.warn('Telegram reminder rejected (HTTP %d)', response.status);
    } catch {
      // The URL contains the bot token, so only log a fixed message.
      console.warn('Telegram reminder request failed');
    }
    return false;
  }

  return async function receive(req, res) {
    if (!authorizeDevice(req, res)) return;
    if (!/^\d+:[\w-]+$/.test(token) || !chatId) return send(res, 503, { error: 'Telegram ยังไม่ได้ตั้งค่า' });

    let eventId;
    let kind;
    try {
      const raw = await readBody(req, 1024);
      ({ eventId, kind = 'drink' } = JSON.parse(raw.toString('utf8')) ?? {});
    } catch (error) {
      return send(res, error instanceof RangeError ? 413 : 400, { error: 'ข้อมูลแจ้งเตือนไม่ถูกต้อง' });
    }
    if (typeof eventId !== 'string' || !/^[0-9a-f]{12}-[1-9][0-9]{0,19}$/.test(eventId)) {
      return send(res, 400, { error: 'รหัสแจ้งเตือนไม่ถูกต้อง' });
    }
    if (!Object.hasOwn(alertTexts, kind)) return send(res, 400, { error: 'ประเภทแจ้งเตือนไม่ถูกต้อง' });

    const now = Date.now();
    for (const [id, event] of events) {
      if (event.expiresAt <= now) events.delete(id);
    }

    let event = events.get(eventId);
    if (!event) {
      if (events.size >= maxEvents) return send(res, 503, { error: 'คิวแจ้งเตือนเต็ม' });
      event = { kind, delivery: null, expiresAt: Infinity };
      Promise.resolve().then(() => announce(kind)).catch(() => console.warn('Spoken alert failed'));
      events.set(eventId, event);
    }
    if (!event.delivery) {
      event.expiresAt = Infinity;
      event.delivery = sendTelegram(alertTexts[event.kind]).then((delivered) => {
        event.expiresAt = Date.now() + retentionMs;
        if (!delivered) event.delivery = null;
        return delivered;
      });
    }

    if (await event.delivery) {
      res.writeHead(204);
      return res.end();
    }
    return send(res, 502, { error: 'ส่ง Telegram ไม่สำเร็จ' });
  };
}
