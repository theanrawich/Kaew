const endpoint = 'https://api.opentyphoon.ai/v1/chat/completions';
const model = 'typhoon-v2.5-30b-a3b-instruct';

function integerBetween(value, min, max) {
  return Number.isInteger(value) && value >= min && value <= max;
}

export function createHydrationApi({ token, authorizeDevice, readBody, send, request = fetch, recordDecision }) {
  return async function hydrationDecision(req, res) {
    if (!authorizeDevice(req, res)) return;
    if (!token) {
      const error = 'Typhoon is not configured';
      recordDecision?.({ timestamp: new Date().toISOString(), status: 503, error });
      return send(res, 503, { error });
    }

    let event;
    try {
      event = JSON.parse((await readBody(req, 1024)).toString('utf8'));
    } catch (error) {
      return send(res, error instanceof RangeError ? 413 : 400, { error: 'Invalid hydration request' });
    }

    const {
      eventId, estimated_drunk_ml, water_left_ml, max_water_ml,
      first_placement, minutes_since_previous_drink, local_time, total_today_ml, goal_today_ml,
    } = event ?? {};
    if (typeof eventId !== 'string' || !/^[a-zA-Z0-9-]{1,48}$/.test(eventId) ||
        !integerBetween(max_water_ml, 1, 5000) ||
        (first_placement === undefined
          ? !integerBetween(estimated_drunk_ml, 1, 5000)
          : first_placement !== true || estimated_drunk_ml !== 0 || minutes_since_previous_drink !== undefined) ||
        !integerBetween(water_left_ml, 0, 5000) ||
        (minutes_since_previous_drink !== undefined && !integerBetween(minutes_since_previous_drink, 0, 10080)) ||
        (local_time !== undefined && (typeof local_time !== 'string' || !/^(?:[01]\d|2[0-3]):[0-5]\d$/.test(local_time))) ||
        (total_today_ml !== undefined && !integerBetween(total_today_ml, 0, 50000)) ||
        (goal_today_ml !== undefined && !integerBetween(goal_today_ml, 1, 50000))) {
      return send(res, 400, { error: 'Invalid hydration data' });
    }

    const input = {
      first_placement, estimated_drunk_ml, water_left_ml, max_water_ml, minutes_since_previous_drink,
      local_time, total_today_ml, goal_today_ml,
    };
    const timestamp = new Date().toISOString();
    const startedAt = performance.now();
    const record = (status, outcome) => recordDecision?.({
      eventId, timestamp, ...input, status, duration_ms: Math.round(performance.now() - startedAt), ...outcome,
    });
    const fail = (status, error, outcome = {}) => {
      record(status, { error, ...outcome });
      return send(res, status, { error });
    };

    try {
      const response = await request(endpoint, {
        method: 'POST',
        headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' },
        signal: AbortSignal.timeout(12000),
        body: JSON.stringify({
          model,
          temperature: 0.1,
          max_tokens: 80,
          messages: [
            { role: 'system', content: 'Recommend the next reminder and how much water should be in the cup. Return a JSON object with exactly two integer fields: remind_in_minutes (15 to 90) and target_water_ml (0 to max_water_ml). The target is the desired total in the cup after any refill. When first_placement is true, choose a modest initial serving using the water already in the cup; estimated_drunk_ml is zero because no drink has been measured yet. Otherwise use a modest serving similar to the most recent drink when the context gives no reason for a larger one. If the cup already holds enough for another drink, keep the target close to the current amount. Treat max_water_ml as a headroom limit. If the current amount is already above it, use max_water_ml as the target so the device adds zero water. Use available time and daily progress to adjust the reminder. Output JSON only.' },
            { role: 'user', content: JSON.stringify(input) },
          ],
        }),
      });
      if (!response.ok) return fail(502, 'Typhoon request failed', { upstream_status: response.status });
      const reply = await response.json();
      const content = reply?.choices?.[0]?.message?.content;
      const value = typeof content === 'string' ? JSON.parse(content) : null;
      if (!value || Object.keys(value).length !== 2 ||
          !integerBetween(value.remind_in_minutes, 15, 90) ||
          !integerBetween(value.target_water_ml, 0, max_water_ml)) {
        return fail(502, 'Invalid Typhoon decision');
      }
      const decision = { remind_in_minutes: value.remind_in_minutes, target_water_ml: value.target_water_ml };
      record(200, decision);
      return send(res, 200, { eventId, ...decision });
    } catch (error) {
      const status = error?.name === 'TimeoutError' ? 504 : 502;
      const reason = error instanceof SyntaxError ? 'Invalid Typhoon decision'
        : status === 504 ? 'Typhoon decision timed out' : 'Typhoon decision unavailable';
      record(status, { error: reason });
      return send(res, status, { error: 'Typhoon decision unavailable' });
    }
  };
}
