// Whether the Gateway may run the AI's scheduled refill. Kept in memory on purpose:
// a server restart turns automatic refilling back on, so a test switch cannot get stuck off.
// The Gateway checks the switch when the refill is due, so turning it back on still refills
// the current reminder; onChange pushes the new value to the Gateway.
export function createAutoRefill({ readBody, send, onChange = () => {} }) {
  let enabled = true;

  function setEnabled(value) {
    if (enabled === value) return;
    enabled = value;
    onChange(enabled);
  }

  return {
    enabled: () => enabled,
    setEnabled,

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
        setEnabled(body.enabled);
      }
      return send(res, 200, { enabled });
    },
  };
}
