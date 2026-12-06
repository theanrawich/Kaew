// Whether the AI's hydration decisions may start a refill. Kept in memory on purpose:
// a server restart turns automatic refilling back on, so a test switch cannot get stuck off.
export function createAutoRefill({ readBody, send }) {
  let enabled = true;
  return {
    enabled: () => enabled,

    async handle(req, res) {
      if (req.method === 'POST') {
        let body;
        try {
          body = JSON.parse((await readBody(req, 64)).toString('utf8'));
        } catch (error) {
          return send(res, error instanceof RangeError ? 413 : 400, { error: 'อ่านการตั้งค่าไม่สำเร็จ' });
        }
        if (typeof body?.enabled !== 'boolean') {
          return send(res, 400, { error: 'enabled ต้องเป็น true หรือ false' });
        }
        enabled = body.enabled;
      }
      return send(res, 200, { enabled });
    },
  };
}
