import { defaultReminderRange, reminderMinutes } from './hydration-daily.js';

const endpoint = 'https://api.opentyphoon.ai/v1/chat/completions';
const model = 'typhoon-v2.5-30b-a3b-instruct';

function integerBetween(value, min, max) {
  return Number.isInteger(value) && value >= min && value <= max;
}

const clamp = (value, min, max) => Math.min(max, Math.max(min, value));

function savedReminderRange(progress) {
  const min = progress?.reminder_min_minutes;
  const max = progress?.reminder_max_minutes;
  return reminderMinutes(min) && reminderMinutes(max) && min <= max ? { min, max } : null;
}

export function createHydrationApi({
  token, profileUserId, supabaseUrl, supabaseKey, authorizeDevice, readBody, send,
  request = fetch, recordDecision, dailyProgress, autoRefillEnabled = () => true,
}) {
  async function loadProfile() {
    if (!supabaseKey || !/^[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}$/i.test(profileUserId ?? '')) return null;
    const url = new URL('/rest/v1/kaew_body_measurements', supabaseUrl);
    const loopback = url.protocol === 'http:' && ['localhost', '127.0.0.1', '[::1]'].includes(url.hostname);
    if (url.protocol !== 'https:' && !loopback) return null;
    url.searchParams.set('user_id', 'eq.' + profileUserId);
    url.searchParams.set('select', 'weight,height');
    const headers = { apikey: supabaseKey };
    if (supabaseKey.startsWith('eyJ')) headers.Authorization = 'Bearer ' + supabaseKey;
    const response = await request(url, { headers, redirect: 'error', signal: AbortSignal.timeout(2500) });
    if (!response.ok) return null;
    const [profile] = await response.json();
    if (!profile || ![profile.weight, profile.height].every(value =>
      typeof value === 'number' && value >= 0.1 && value <= 999.9)) return null;
    return { body_weight_kg: profile.weight, body_height_cm: profile.height };
  }

  return async function hydrationDecision(req, res) {
    if (!authorizeDevice(req, res)) return;
    const timestamp = new Date().toISOString();

    let event;
    try {
      event = JSON.parse((await readBody(req, 1024)).toString('utf8'));
    } catch (error) {
      return send(res, error instanceof RangeError ? 413 : 400, { error: 'Invalid hydration request' });
    }

    const {
      eventId, estimated_drunk_ml, water_left_ml, max_water_ml,
      first_placement, no_drink, minutes_since_previous_drink, local_time, total_today_ml, goal_today_ml,
    } = event ?? {};
    if (typeof eventId !== 'string' || !/^[a-zA-Z0-9-]{1,48}$/.test(eventId) ||
        !integerBetween(max_water_ml, 1, 5000) ||
        (no_drink !== undefined && (no_drink !== true || first_placement !== undefined)) ||
        (no_drink === true
          ? estimated_drunk_ml !== 0
          : first_placement === undefined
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
      first_placement, no_drink, estimated_drunk_ml, water_left_ml, max_water_ml, minutes_since_previous_drink,
      local_time, total_today_ml, goal_today_ml,
    };
    const startedAt = performance.now();
    const record = (status, outcome) => recordDecision?.({
      eventId, timestamp, ...input, status, duration_ms: Math.round(performance.now() - startedAt), ...outcome,
    });
    // The Gateway keeps this as its offline reminder, so even a failed decision carries it.
    let fallback = {};
    const fail = (status, error, outcome = {}) => {
      record(status, { error, ...outcome });
      return send(res, status, { error, ...fallback });
    };

    const requiresProfile = profileUserId || event.require_profile === true;
    const [profile, progress] = await Promise.all([
      token && requiresProfile ? loadProfile().catch(() => null) : null,
      dailyProgress?.(first_placement || no_drink ? undefined : { eventId, estimated_drunk_ml, timestamp }),
    ]);
    const savedRange = savedReminderRange(progress);
    if (savedRange) fallback = { fallback_minutes: clamp(20, savedRange.min, savedRange.max) };
    if (!token) return fail(503, 'Typhoon is not configured');
    if (requiresProfile && !profile) return fail(503, 'Gateway profile is unavailable');
    const guidance = progress ? {
      total_today_ml: progress.total_today_ml,
      goal_today_ml: progress.goal_today_ml ?? undefined,
    } : {};
    const range = savedRange ?? defaultReminderRange;
    const profileInstructions = profile
      ? ' Use the body weight and height as context for an ordinary serving and reminder within the device limits. Do not infer medical needs or prescribe daily fluid intake.'
      : '';

    try {
      const response = await request(endpoint, {
        method: 'POST',
        headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' },
        // Leave room in the Gateway's 30 s window for profile lookup and the response.
        signal: AbortSignal.timeout(profile ? 25000 : 27000),
        body: JSON.stringify({
          model,
          temperature: 0.1,
          max_tokens: 80,
          messages: [
            { role: 'system', content: 'Recommend the next reminder and how much water should be in the cup. Return a JSON object with exactly two integer fields: remind_in_minutes (' + range.min + ' to ' + range.max + ') and target_water_ml (0 to max_water_ml). The target is the desired total in the cup after any refill. When first_placement is true, choose a modest initial serving using the water already in the cup; estimated_drunk_ml is zero because no drink has been measured yet. When no_drink is true, the cup was lifted and put back without a measurable drink, so nothing was drunk since the reminder; do not count it as a drink, keep the target close to the water already in the cup, and prefer a shorter reminder. Otherwise use a modest serving similar to the most recent drink when the context gives no reason for a larger one. If the cup already holds enough for another drink, keep the target close to the current amount. Treat max_water_ml as a headroom limit. If the current amount is already above it, use max_water_ml as the target so the device adds zero water. Use available time and daily progress to adjust the reminder. Output JSON only.' + profileInstructions },
            { role: 'user', content: JSON.stringify({ ...input, ...guidance, ...profile }) },
          ],
        }),
      });
      if (!response.ok) return fail(502, 'Typhoon request failed', { upstream_status: response.status });
      const reply = await response.json();
      const content = reply?.choices?.[0]?.message?.content;
      const value = typeof content === 'string' ? JSON.parse(content) : null;
      if (!value || Object.keys(value).length !== 2 ||
          !Number.isInteger(value.remind_in_minutes) ||
          !integerBetween(value.target_water_ml, 0, max_water_ml)) {
        return fail(502, 'Invalid Typhoon decision');
      }
      // The user's range is a hard limit; keep the AI's refill target even if its timing drifts outside it.
      // The Gateway schedules the refill and runs it only if automatic refill is on when it is due,
      // so the target is sent even while the switch is off.
      const decision = {
        remind_in_minutes: clamp(value.remind_in_minutes, range.min, range.max),
        target_water_ml: value.target_water_ml,
      };
      record(200, { ...decision, auto_refill: autoRefillEnabled() });
      return send(res, 200, {
        eventId, ...decision,
        // Only a range read from storage updates the Gateway's offline fallback.
        ...fallback,
        ...(profile && { profile_used: true }),
      });
    } catch (error) {
      const status = error?.name === 'TimeoutError' ? 504 : 502;
      const reason = error instanceof SyntaxError ? 'Invalid Typhoon decision'
        : status === 504 ? 'Typhoon decision timed out' : 'Typhoon decision unavailable';
      record(status, { error: reason });
      return send(res, status, { error: 'Typhoon decision unavailable', ...fallback });
    }
  };
}
