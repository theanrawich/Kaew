const $ = (id) => document.getElementById(id);
const themeToggle = $('theme-toggle');
const savedTheme = localStorage.getItem('kaew-theme');
if (savedTheme !== 'light') document.body.classList.add('theme-dark');
function updateThemeToggle() {
  const dark = document.body.classList.contains('theme-dark');
  themeToggle.textContent = dark ? '☀' : '☾';
  themeToggle.setAttribute('aria-label', dark ? 'เปลี่ยนเป็นธีมสว่าง' : 'เปลี่ยนเป็นธีมมืด');
}
updateThemeToggle();
themeToggle.addEventListener('click', () => {
  const dark = document.body.classList.toggle('theme-dark');
  localStorage.setItem('kaew-theme', dark ? 'dark' : 'light');
  updateThemeToggle();
});
const bodyDataForm = $('body-data-form');
const bodyDataStatus = $('body-data-status');
const bodyDataSessionExpired = 'เซสชันหมดอายุ เปิดหน้าเข้าสู่ระบบในแท็บใหม่ แล้วกลับมาที่หน้านี้';
let bodyDataLoaded = false;
let bodyDataBusy = false;

function setBodyDataBusy(busy) {
  bodyDataBusy = busy;
  for (const control of bodyDataForm.elements) control.disabled = busy;
}

function setBodyDataStatus(message, state = '') {
  bodyDataStatus.textContent = message;
  bodyDataStatus.dataset.state = state;
}

async function loadBodyData() {
  setBodyDataBusy(true);
  setBodyDataStatus('กำลังโหลดข้อมูล…');
  try {
    const response = await fetch('/api/body-data');
    if (response.status === 401) throw new Error(bodyDataSessionExpired);
    if (!response.ok) throw new Error((await response.json()).error);
    const measurement = await response.json();
    bodyDataForm.elements.weight.value = measurement?.weight ?? '';
    bodyDataForm.elements.height.value = measurement?.height ?? '';
    bodyDataLoaded = true;
    setBodyDataStatus('');
  } catch (error) {
    setBodyDataStatus(error instanceof TypeError ? 'โหลดข้อมูลไม่ได้ กรุณาลองใหม่' : error.message, 'error');
  } finally {
    setBodyDataBusy(false);
  }
}

bodyDataForm.addEventListener('submit', async (event) => {
  event.preventDefault();
  if (bodyDataBusy) return;
  const bodyData = {
    weight: bodyDataForm.elements.weight.valueAsNumber,
    height: bodyDataForm.elements.height.valueAsNumber,
  };
  setBodyDataBusy(true);
  setBodyDataStatus('กำลังบันทึก…');
  try {
    const response = await fetch('/api/body-data', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(bodyData),
    });
    if (response.status === 401) throw new Error(bodyDataSessionExpired + ' เพื่อกดบันทึกอีกครั้ง');
    if (!response.ok) throw new Error((await response.json()).error);
    bodyDataLoaded = true;
    setBodyDataStatus('บันทึกข้อมูลแล้ว', 'success');
  } catch (error) {
    setBodyDataStatus(error instanceof TypeError ? 'บันทึกข้อมูลไม่ได้ กรุณาลองใหม่' : error.message, 'error');
  } finally {
    setBodyDataBusy(false);
  }
});
const formatTime = (value) => new Date(value).toLocaleString('th-TH', { dateStyle: 'medium', timeStyle: 'medium' });
function renderTranscripts(items = []) {
  $('voice-count').textContent = String(items.length);
  if (items.length === 0) {
    const empty = document.createElement('div');
    empty.className = 'voice-empty';
    const icon = document.createElement('span'); icon.className = 'empty-wave'; icon.textContent = '〰';
    const title = document.createElement('b'); title.textContent = 'ยังไม่มีข้อความถอดเสียง';
    const hint = document.createElement('span'); hint.textContent = 'เมื่อ Gateway ส่งเสียงมา ข้อความจะแสดงที่นี่';
    empty.append(icon, title, hint);
    $('transcript-list').replaceChildren(empty);
    return;
  }
  const cards = items.map((item) => {
    const card = document.createElement('article');
    card.className = 'transcript-card';
    const message = document.createElement('p');
    message.className = 'transcript-text';
    message.textContent = item.text;
    const meta = document.createElement('div');
    meta.className = 'transcript-meta';
    const mark = document.createElement('span');
    mark.className = 'transcript-mark';
    mark.textContent = '◖';
    const label = document.createElement('span');
    label.textContent = formatTime(item.timestamp);
    meta.append(mark, label);
    card.append(message, meta);
    return card;
  });
  $('transcript-list').replaceChildren(...cards);
}
let voiceHistory = [];
let voiceEvents = null;
function showTranscripts() {
  renderTranscripts(voiceHistory);
  $('voice-status').querySelector('span').textContent = voiceHistory.length ? 'รับข้อความจาก Gateway แล้ว' : 'รอรับเสียงจาก Gateway';
}
// The server pushes the full history on (re)connect, then each new transcript.
function syncVoicePolling(active) {
  if (active && voiceEvents === null) {
    voiceEvents = new EventSource('/api/voice/events');
    voiceEvents.addEventListener('history', ({ data }) => {
      voiceHistory = JSON.parse(data);
      showTranscripts();
    });
    voiceEvents.onmessage = ({ data }) => {
      voiceHistory = [JSON.parse(data), ...voiceHistory].slice(0, 50);
      showTranscripts();
    };
    voiceEvents.onerror = () => { $('voice-status').querySelector('span').textContent = 'กำลังเชื่อมต่อใหม่'; };
  } else if (!active && voiceEvents !== null) {
    voiceEvents.close();
    voiceEvents = null;
  }
}

const ttsText = $('tts-text');
const ttsVolume = $('tts-volume');
function updateTtsVolumeLabel() {
  const value = ttsVolume.value + '%';
  $('tts-volume-value').value = value;
  ttsVolume.setAttribute('aria-valuetext', value);
}
ttsVolume.addEventListener('input', updateTtsVolumeLabel);
updateTtsVolumeLabel();
ttsText.addEventListener('input', () => { $('tts-char-count').textContent = String(ttsText.value.length); });
$('tts-form').addEventListener('submit', async (event) => {
  event.preventDefault();
  const text = ttsText.value.trim();
  if (!text) return;
  const button = $('tts-submit');
  const status = $('tts-status');
  button.disabled = true;
  button.textContent = 'กำลังสร้างเสียง…';
  status.textContent = 'กำลังแปลงข้อความด้วย Edge TTS';
  status.classList.remove('tts-error', 'tts-success');
  try {
    const response = await fetch('/api/tts', {
      method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ text, voice: $('tts-voice').value, volume: ttsVolume.valueAsNumber }),
    });
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || 'สร้างเสียงไม่สำเร็จ');
    status.textContent = 'สร้างเสียงแล้ว · รอ Gateway ดึงไปเล่น';
    status.classList.add('tts-success');
    ttsText.value = '';
    $('tts-char-count').textContent = '0';
  } catch (error) {
    status.textContent = error.message || 'เชื่อมต่อเซิร์ฟเวอร์ไม่ได้';
    status.classList.add('tts-error');
  } finally {
    button.disabled = false;
    button.innerHTML = 'สร้างเสียงและส่งเข้าคิว <span>→</span>';
  }
});
function drawRows(target, rows, columns) {
  if (!rows.length) { target.innerHTML = `<tr><td colspan="${columns}" class="empty">ยังไม่มีข้อมูลจากเซนเซอร์</td></tr>`; return; }
  target.innerHTML = rows.map((r, i) => `<tr>${columns === 4 ? `<td>${r.sensor}</td><td><b>${Number(r.value).toLocaleString()}</b></td><td>${r.unit}</td><td>${formatTime(r.timestamp)}</td>` : `<td>${rows.length - i}</td><td>${r.sensor}</td><td><b>${Number(r.value).toLocaleString()}</b></td><td>${r.unit}</td><td>${formatTime(r.timestamp)}</td>`}</tr>`).join('');
}
function showWeight(id, value, unit) {
  const label = document.createElement('small');
  label.textContent = unit;
  $(id).replaceChildren(`${value} `, label);
}

const sensorCards = {
  hx711: { value: 'hx711-value', name: 'hx711-name', time: 'hx711-time', unit: 'g', match: /hx711|weight|load.?cell/i },
  tds: { value: 'tds-value', name: 'tds-name', time: 'tds-time', unit: 'ppm', match: /tds/i },
  temp: { value: 'temp-value', name: 'temp-name', time: 'temp-time', unit: '°C', match: /temp|thermo/i },
  water: { value: 'water-value', name: 'water-name', time: 'water-time', match: /water.?level|water|level|float.?switch/i },
};

function identifySensor(reading) {
  const name = String(reading.sensor || '').trim();
  const unit = String(reading.unit || '').trim().toLowerCase();
  for (const [key, card] of Object.entries(sensorCards)) {
    if (card.match.test(name) || (key === 'tds' && unit === 'ppm') || (key === 'temp' && ['°c', 'c', '℃'].includes(unit))) return key;
  }
  return null;
}

// Dashboard "at a glance" cards: plain-language summaries for non-technical users.
function setGlance(key, value, note) {
  const valueEl = $(`dash-${key}`);
  if (valueEl.textContent !== value) valueEl.textContent = value;
  $(`dash-${key}-note`).textContent = note;
}
const waterQuality = (ppm) => ppm <= 300 ? 'ดีมาก' : ppm <= 600 ? 'ดี' : ppm <= 900 ? 'พอใช้' : 'ควรเปลี่ยนน้ำ';
const waterFeel = (c) => c < 15 ? 'เย็นจัด' : c < 25 ? 'เย็นสบาย' : c < 35 ? 'อุณหภูมิห้อง' : 'อุ่น';

function updateSensorCard(key, reading) {
  const card = sensorCards[key];
  const measuredTime = reading.measuredAt ? `วัดเมื่อ ${formatTime(reading.measuredAt)}` : 'ไม่ทราบเวลาที่วัด';
  $(card.time).textContent = measuredTime;
  if (key === 'water') {
    const value = reading.value;
    const hasWater = value === true || value === 1 || /^(1|true|yes|มีน้ำ|น้ำมี|wet|water)$/i.test(String(value).trim());
    const noWater = value === false || value === 0 || /^(0|false|no|ไม่มีน้ำ|แห้ง|dry|empty)$/i.test(String(value).trim());
    const display = $(card.value);
    display.textContent = hasWater ? 'มีน้ำ' : noWater ? 'ไม่มีน้ำ' : 'ไม่ทราบสถานะ';
    display.classList.toggle('has-water', hasWater);
    display.classList.toggle('no-water', noWater);
    display.classList.toggle('unknown', !hasWater && !noWater);
    $(card.name).textContent = reading.sensor || 'Water Level';
    setGlance('water', hasWater ? 'มีน้ำ' : noWater ? 'น้ำหมด' : 'ไม่ทราบ', hasWater ? 'พร้อมเติมน้ำให้แก้ว' : noWater ? 'เติมน้ำในถังได้เลย' : measuredTime);
    return;
  }
  const unit = reading.unit || card.unit;
  showWeight(card.value, Number(reading.value).toLocaleString(), unit);
  $(card.name).textContent = reading.sensor || key.toUpperCase();
  const number = Number(reading.value);
  if (key === 'tds' && Number.isFinite(number)) setGlance('quality', waterQuality(number), measuredTime);
  if (key === 'temp' && Number.isFinite(number)) setGlance('temp', `${Math.round(number)}°C`, waterFeel(number));
}

const nodeName = (id) => (Number(id) === 0 ? 'Gateway' : `Node ${id}`);
const nodeOfflineAfterMs = 2 * 60 * 1000;
const deviceStatus = $('device-status');
const deviceBadge = $('device-badge');
const deviceBadgeLabel = deviceBadge.querySelector('span');
let nodeLastReceived = [];
let nodeStatusTimer;
let hasCurrentSensorSnapshot = false;

function setDeviceBadge(label, online = false) {
  deviceBadge.classList.toggle('is-online', online);
  if (deviceBadgeLabel.textContent !== label) deviceBadgeLabel.textContent = label;
}

function renderNodeStatus() {
  clearTimeout(nodeStatusTimer);
  const now = Date.now();
  let nextChange = Infinity;
  let onlineCount = 0;
  const statuses = nodeLastReceived.map(([id, receivedAt]) => {
    const offlineAt = receivedAt + nodeOfflineAfterMs;
    const online = now <= offlineAt;
    if (online) {
      onlineCount += 1;
      nextChange = Math.min(nextChange, offlineAt + 1);
    }
    return `${nodeName(id)} · ${online ? 'Online' : 'Offline'}`;
  });
  if (hasCurrentSensorSnapshot) {
    if (onlineCount) setDeviceBadge(`อุปกรณ์ Online ${onlineCount}/${statuses.length}`, true);
    else setDeviceBadge(statuses.length ? 'อุปกรณ์ Offline' : 'ยังไม่มีอุปกรณ์');
  }
  if (hasCurrentSensorSnapshot) {
    setGlance('online', onlineCount ? 'เชื่อมต่ออยู่' : statuses.length ? 'ออฟไลน์' : 'ยังไม่เชื่อมต่อ',
      onlineCount ? 'แก้วส่งข้อมูลตามปกติ' : statuses.length ? 'แก้วไม่ได้ส่งข้อมูลมาสักพัก' : 'ยังไม่เคยได้รับข้อมูลจากแก้ว');
  }
  if (!statuses.length) statuses.push('ยังไม่มีอุปกรณ์ส่งข้อมูล');
  if (statuses.join('\n') !== [...deviceStatus.children].map((row) => row.textContent).join('\n')) {
    deviceStatus.replaceChildren(...statuses.map((status) => {
      const row = document.createElement('div');
      row.textContent = status;
      return row;
    }));
  }
  if (Number.isFinite(nextChange)) {
    nodeStatusTimer = setTimeout(renderNodeStatus, nextChange - now);
  }
}

document.addEventListener('visibilitychange', () => {
  if (!document.hidden && nodeLastReceived.length) renderNodeStatus();
});

// Keep the history filter's device list in step with the nodes the cloud has heard from.
function updateNodeOptions(nodes) {
  const select = historyForm.elements.node;
  const known = new Set([...select.options].map((option) => option.value));
  for (const id of nodes) {
    if (known.has(String(id))) continue;
    select.add(new Option(nodeName(id), String(id)));
  }
  const options = [...select.options].slice(1).sort((a, b) => Number(a.value) - Number(b.value));
  for (const option of options) select.add(option);
}

function render({ latest, latestBySensor = {}, latestByNode = {}, nodes, count }) {
  const nodeIds = nodes ?? (latest ? [latest.nodeId ?? 0] : []);
  nodeLastReceived = nodeIds.map((id) => {
    const readings = Object.values(latestByNode[id] ?? {});
    if (latest && (latest.nodeId ?? 0) === id) readings.push(latest);
    const receivedAt = Math.max(...readings.map((reading) => Date.parse(reading.timestamp)).filter(Number.isFinite));
    return [id, receivedAt];
  });
  renderNodeStatus();
  if (nodes) updateNodeOptions(nodes);
  if (!latest && count === 0) {
    for (const key of ['water', 'quality', 'temp']) setGlance(key, 'รอข้อมูล', 'ยังไม่ได้รับข้อมูล');
    const labels = { hx711: 'HX711', tds: 'TDS', temp: 'Temp', water: 'Water Level' };
    for (const [key, card] of Object.entries(sensorCards)) {
      $(card.name).textContent = 'รอข้อมูลจาก ' + labels[key];
      $(card.time).textContent = 'ยังไม่ได้รับข้อมูล';
      if (key === 'water') {
        $(card.value).textContent = 'รอข้อมูล';
        $(card.value).classList.remove('has-water', 'no-water');
        $(card.value).classList.add('unknown');
      } else showWeight(card.value, '—', card.unit);
    }
  }
  for (const reading of [...Object.values(latestBySensor), latest].filter(Boolean)) {
    const key = identifySensor(reading);
    if (key) updateSensorCard(key, reading);
  }
}
const sensorEvents = new EventSource('/api/sensors/events');
sensorEvents.onmessage = ({ data }) => {
  const snapshot = JSON.parse(data);
  hasCurrentSensorSnapshot = true;
  render(snapshot);
};
sensorEvents.onopen = () => { $('sensor-status').textContent = 'เชื่อมต่อกับ Cloud แล้ว'; };
sensorEvents.onerror = () => {
  hasCurrentSensorSnapshot = false;
  setDeviceBadge('กำลังเชื่อมต่อใหม่');
  $('sensor-status').textContent = 'กำลังเชื่อมต่อใหม่';
};
const historyForm = $('sensor-history-form');
const historyRows = $('sensor-history-rows');
const historyStatus = $('sensor-history-status');
const historyMore = $('sensor-history-more');
const historyDateFormat = new Intl.DateTimeFormat('th-TH', { dateStyle: 'short', timeStyle: 'medium' });
let historyQuery;
let historyCursor;
let historyRequest;
let historyEpoch = 0;
let historyOpened = false;

function localDateTime(date) {
  const local = new Date(date.getTime() - date.getTimezoneOffset() * 60000);
  return local.toISOString().slice(0, 19);
}

async function loadSensorHistory(cursor) {
  historyRequest?.abort();
  const request = new AbortController();
  historyRequest = request;
  const requestEpoch = historyEpoch;
  const query = new URLSearchParams(historyQuery);
  if (cursor) query.set('cursor', cursor);
  historyMore.disabled = true;
  historyStatus.textContent = 'กำลังโหลดประวัติ…';
  try {
    const response = await fetch('/api/sensors/history?' + query, { signal: request.signal });
    if (!response.ok) throw new Error('History request failed');
    const { readings, nextCursor } = await response.json();
    if (request.signal.aborted || requestEpoch !== historyEpoch) return;
    if (!cursor) historyRows.replaceChildren();
    for (const reading of readings) {
      const row = historyRows.insertRow();
      row.insertCell().textContent = historyDateFormat.format(new Date(reading.measuredAt ?? reading.timestamp));
      row.insertCell().textContent = nodeName(reading.nodeId ?? 0);
      row.insertCell().textContent = reading.sensor;
      row.insertCell().textContent = Number(reading.value).toLocaleString();
      row.insertCell().textContent = reading.unit || '—';
    }
    historyCursor = nextCursor;
    historyMore.hidden = !nextCursor;
    historyStatus.textContent = historyRows.rows.length
      ? 'แสดง ' + historyRows.rows.length.toLocaleString() + ' รายการ'
      : 'ไม่มีข้อมูลในช่วงเวลาที่เลือก';
  } catch {
    if (!request.signal.aborted && requestEpoch === historyEpoch) historyStatus.textContent = 'โหลดประวัติไม่ได้ กรุณาลองใหม่';
  } finally {
    if (!request.signal.aborted && requestEpoch === historyEpoch) historyMore.disabled = false;
  }
}

function searchSensorHistory() {
  const selected = new FormData(historyForm);
  const from = new Date(selected.get('from'));
  const to = new Date(selected.get('to'));
  if (!Number.isFinite(from.getTime()) || !Number.isFinite(to.getTime()) || from >= to) {
    historyStatus.textContent = 'เลือกเวลาสิ้นสุดให้หลังเวลาเริ่มต้น';
    return;
  }
  historyQuery = new URLSearchParams({ from: from.toISOString(), to: to.toISOString() });
  if (selected.get('sensor')) historyQuery.set('sensor', selected.get('sensor'));
  if (selected.get('node')) historyQuery.set('node', selected.get('node'));
  historyMore.hidden = true;
  historyRows.replaceChildren();
  historyCursor = null;
  void loadSensorHistory();
}

historyForm.addEventListener('submit', (event) => {
  event.preventDefault();
  searchSensorHistory();
});
historyMore.addEventListener('click', () => void loadSensorHistory(historyCursor));

const managementDialog = $('data-management-dialog');
const managementToken = $('management-token');
const managementStatus = $('management-status');
const cancelManagement = $('cancel-data-management');
const confirmManagement = $('confirm-data-management');

$('open-data-management').addEventListener('click', () => {
  managementStatus.textContent = '';
  delete managementStatus.dataset.state;
  managementDialog.showModal();
});
cancelManagement.addEventListener('click', () => managementDialog.close());
managementDialog.addEventListener('close', () => { managementToken.value = ''; });
managementDialog.addEventListener('cancel', (event) => {
  if (confirmManagement.disabled) event.preventDefault();
});

$('data-management-form').addEventListener('submit', async (event) => {
  event.preventDefault();
  if (confirmManagement.disabled) return;
  confirmManagement.disabled = true;
  cancelManagement.disabled = true;
  managementToken.readOnly = true;
  delete managementStatus.dataset.state;
  managementStatus.textContent = 'กำลังล้างข้อมูล…';
  try {
    const response = await fetch('/api/sensors/clear', {
      method: 'POST',
      headers: { Authorization: 'Bearer ' + managementToken.value },
    });
    if (!response.ok) {
      throw new Error(response.status === 401
        ? 'Kaew Device Token ไม่ถูกต้อง'
        : 'ล้างข้อมูลไม่สำเร็จ กรุณาลองใหม่');
    }
    historyEpoch += 1;
    historyRequest?.abort();
    historyRequest = null;
    historyCursor = null;
    historyMore.hidden = true;
    historyMore.disabled = false;
    historyRows.replaceChildren();
    historyStatus.textContent = 'ล้างข้อมูล Sensor แล้ว';
    managementStatus.dataset.state = 'success';
    managementStatus.textContent = 'ล้างข้อมูลเรียบร้อยแล้ว';
    managementToken.value = '';
  } catch (error) {
    managementStatus.dataset.state = 'error';
    managementStatus.textContent = error instanceof TypeError
      ? 'เชื่อมต่อเซิร์ฟเวอร์ไม่ได้ กรุณาลองใหม่'
      : error.message;
  } finally {
    confirmManagement.disabled = false;
    cancelManagement.disabled = false;
    managementToken.readOnly = false;
  }
});

function openSensorHistory() {
  if (historyOpened) return;
  historyOpened = true;
  const now = Date.now();
  historyForm.elements.from.value = localDateTime(new Date(now - 3600000));
  historyForm.elements.to.value = localDateTime(new Date(now + 1000));
  searchSensorHistory();
}

const hydrationLogStatus = $('hydration-log-status');
const hydrationLogRows = $('hydration-log-rows');
const hydrationErrors = {
  'Typhoon is not configured': 'Cloud ยังไม่ได้ตั้งค่า Typhoon',
  'Invalid Typhoon decision': 'คำตอบ Typhoon ไม่ถูกต้อง',
  'Typhoon request failed': 'Typhoon ตอบกลับด้วยข้อผิดพลาด',
  'Typhoon decision timed out': 'รอคำตอบ Typhoon เกินกำหนด',
  'Typhoon decision unavailable': 'Cloud ติดต่อ Typhoon ไม่สำเร็จ',
};
let hydrationLogLoading = false;

async function loadHydrationLog() {
  if (hydrationLogLoading) return;
  hydrationLogLoading = true;
  try {
    const response = await fetch('/api/hydration/history', { signal: AbortSignal.timeout(5000) });
    if (!response.ok) throw new Error('Hydration log unavailable');
    const entries = await response.json();
    const rows = entries.map((entry) => {
      const row = document.createElement('tr');
      const round = entry.eventId ? formatTime(entry.timestamp) + '\n' + entry.eventId : formatTime(entry.timestamp);
      const input = entry.eventId ? [
        entry.first_placement ? 'วางแก้วครั้งแรก' : entry.no_drink ? 'ยกแก้วแต่ไม่ได้ดื่ม' : `ดื่ม ~${entry.estimated_drunk_ml} มล.`,
        `เหลือ ${entry.water_left_ml} มล. · เพดาน ${entry.max_water_ml} มล.`,
        entry.minutes_since_previous_drink == null ? null : `ดื่มครั้งก่อน ${entry.minutes_since_previous_drink} นาทีที่แล้ว`,
        entry.local_time ? `เวลาอุปกรณ์ ${entry.local_time}` : null,
        entry.total_today_ml == null ? null : `ดื่มวันนี้ ${entry.total_today_ml} มล.`,
        entry.goal_today_ml == null ? null : `เป้าวันนี้ ${entry.goal_today_ml} มล.`,
      ].filter(Boolean).join('\n') : '—';
      const result = entry.status === 200
        ? `เป้า ${entry.target_water_ml} มล.\nเตือนอีก ${entry.remind_in_minutes} นาที`
        : `${hydrationErrors[entry.error] || 'ประมวลผลไม่สำเร็จ'}\nHTTP ${entry.upstream_status ?? entry.status}`;
      const duration = entry.duration_ms == null ? '—' : `${entry.duration_ms.toLocaleString('th-TH')} ms`;
      for (const value of [round, input, result, duration]) row.insertCell().textContent = value;
      return row;
    });
    hydrationLogRows.replaceChildren(...rows);
    hydrationLogStatus.textContent = rows.length ? '' : 'ยังไม่มีคำขอเติมน้ำในรอบการทำงานนี้';
  } catch {
    hydrationLogStatus.textContent = 'โหลด Typhoon Log ไม่สำเร็จ กำลังลองใหม่';
  } finally {
    hydrationLogLoading = false;
  }
}

const hydrationDailyCard = $('hydration-daily');
const hydrationDailyForm = $('hydration-daily-form');
const hydrationDailyGoal = $('hydration-daily-goal');
const hydrationDailySummary = $('hydration-daily-summary');
const hydrationDailyProgress = $('hydration-daily-progress');
const hydrationDailySaveStatus = $('hydration-daily-save-status');
const reminderMin = $('reminder-min');
const reminderMax = $('reminder-max');
const targetMin = $('target-min');
const targetMax = $('target-max');
const hydrationDailyInputs = [hydrationDailyGoal, reminderMin, reminderMax, targetMin, targetMax];
const hydrationDailySubmit = hydrationDailyForm.querySelector('button');
let hydrationDailyLoad;
let hydrationDailySaving = false;

function renderHydrationDaily({
  total_today_ml: total, goal_today_ml: goal, reminder_min_minutes: min = 15, reminder_max_minutes: max = 90,
  target_min_ml: low = 0, target_max_ml: high = 5000,
}, saved = false) {
  const ml = (value) => value.toLocaleString('th-TH') + ' มล.';
  const summary = goal == null
    ? `ดื่มแล้วประมาณ ${ml(total)} · ตั้งเป้าเพื่อดูความคืบหน้า`
    : `ดื่มแล้วประมาณ ${ml(total)} จาก ${ml(goal)} · ${total >= goal ? 'ถึงเป้าแล้ว' : `เหลือ ${ml(goal - total)}`}`;
  if (hydrationDailySummary.textContent !== summary) hydrationDailySummary.textContent = summary;
  hydrationDailyProgress.hidden = goal == null;
  if (goal != null) {
    hydrationDailyProgress.max = goal;
    hydrationDailyProgress.value = Math.min(total, goal);
  }
  // Polling refreshes saved values without discarding what the user is typing.
  [[hydrationDailyGoal, goal], [reminderMin, min], [reminderMax, max], [targetMin, low], [targetMax, high]].forEach(([input, value]) => {
    const draft = input.value;
    const hasDraft = draft !== input.defaultValue;
    input.defaultValue = value ?? '';
    input.value = hasDraft && !saved ? draft : input.defaultValue;
  });
  hydrationDailyForm.hidden = false;
}

async function loadHydrationDaily() {
  if (hydrationDailyCard.hidden || hydrationDailyLoad || hydrationDailySaving) return;
  hydrationDailyLoad = new AbortController();
  const { signal } = hydrationDailyLoad;
  const timeout = setTimeout(() => hydrationDailyLoad.abort(new DOMException('Request timed out', 'TimeoutError')), 6500);
  try {
    const response = await fetch('/api/hydration/daily', { signal });
    if (signal.aborted) return;
    if (response.status === 403) {
      hydrationDailyCard.hidden = true;
      $('goal-settings').hidden = true;
      return;
    }
    if (!response.ok) throw new Error('Daily hydration unavailable');
    const progress = await response.json();
    if (!signal.aborted) renderHydrationDaily(progress);
  } catch {
    if (signal.reason?.name !== 'AbortError') {
      hydrationDailySummary.textContent = 'โหลดความคืบหน้าไม่สำเร็จ';
      hydrationDailyProgress.hidden = true;
    }
  } finally {
    clearTimeout(timeout);
    hydrationDailyLoad = undefined;
  }
}

hydrationDailyForm.addEventListener('submit', async (event) => {
  event.preventDefault();
  if (hydrationDailySaving) return;
  hydrationDailySaving = true;
  hydrationDailyLoad?.abort();
  if (reminderMin.valueAsNumber > reminderMax.valueAsNumber) {
    hydrationDailySaveStatus.textContent = 'เวลาเตือนเร็วสุดต้องไม่เกินเวลาเตือนช้าสุด';
    hydrationDailySaving = false;
    return;
  }
  if (targetMin.valueAsNumber > targetMax.valueAsNumber) {
    hydrationDailySaveStatus.textContent = 'น้ำในแก้วต่ำสุดต้องไม่เกินสูงสุด';
    hydrationDailySaving = false;
    return;
  }
  hydrationDailyInputs.forEach(input => { input.readOnly = true; });
  hydrationDailySubmit.disabled = true;
  hydrationDailySaveStatus.textContent = 'กำลังบันทึก…';
  try {
    const response = await fetch('/api/hydration/daily', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({
        goal_today_ml: hydrationDailyGoal.value === '' ? undefined : hydrationDailyGoal.valueAsNumber,
        reminder_min_minutes: reminderMin.valueAsNumber,
        reminder_max_minutes: reminderMax.valueAsNumber,
        target_min_ml: targetMin.valueAsNumber,
        target_max_ml: targetMax.valueAsNumber,
      }),
      signal: AbortSignal.timeout(6500),
    });
    if (!response.ok) {
      const details = await response.json().catch(() => null);
      hydrationDailySaveStatus.textContent = details?.error || 'บันทึกไม่สำเร็จ';
      return;
    }
    renderHydrationDaily(await response.json(), true);
    hydrationDailySaveStatus.textContent = 'บันทึกแล้ว';
  } catch {
    hydrationDailySaveStatus.textContent = 'บันทึกไม่สำเร็จ';
  } finally {
    hydrationDailyInputs.forEach(input => { input.readOnly = false; });
    hydrationDailySubmit.disabled = false;
    hydrationDailySaving = false;
  }
});

const autoRefillToggle = $('auto-refill-toggle');
const autoRefillStatus = $('auto-refill-status');
let autoRefillEnabled;

function renderAutoRefill(enabled) {
  autoRefillEnabled = enabled;
  autoRefillToggle.setAttribute('aria-checked', String(enabled));
  autoRefillToggle.disabled = false;
  autoRefillStatus.textContent = enabled ? 'เปิดอยู่ · Kaew จะเติมน้ำให้เองเมื่อถึงเวลา' : 'ปิดอยู่ · Kaew จะเตือนให้ดื่ม แต่ไม่เติมน้ำให้เอง';
}

async function loadAutoRefill() {
  try {
    const response = await fetch('/api/hydration/auto-refill', { signal: AbortSignal.timeout(5000) });
    if (!response.ok) throw new Error('Auto refill unavailable');
    renderAutoRefill((await response.json()).enabled);
  } catch {
    autoRefillStatus.textContent = 'โหลดสถานะการเติมน้ำอัตโนมัติไม่สำเร็จ';
  }
}

autoRefillToggle.addEventListener('click', async () => {
  autoRefillToggle.disabled = true;
  autoRefillStatus.textContent = 'กำลังบันทึก…';
  try {
    const response = await fetch('/api/hydration/auto-refill', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ enabled: !autoRefillEnabled }),
      signal: AbortSignal.timeout(5000),
    });
    if (!response.ok) throw new Error('Save failed');
    renderAutoRefill((await response.json()).enabled);
  } catch {
    renderAutoRefill(autoRefillEnabled);
    autoRefillStatus.textContent = 'บันทึกไม่สำเร็จ';
  }
});

let currentView = 'dashboard';
setInterval(() => {
  if (currentView === 'actuator' && !document.hidden) loadHydrationLog();
}, 5000);
setInterval(() => {
  if (currentView === 'dashboard' && !document.hidden) loadHydrationDaily();
}, 15000);
function navigate(view) {
  const nextView = ['dashboard', 'sensor', 'voice', 'tts', 'management', 'actuator', 'body-data'].includes(view) ? view : 'dashboard';
  if (currentView === 'actuator' && nextView !== 'actuator') releaseWater();
  currentView = nextView;
  for (const page of ['dashboard', 'sensor', 'voice', 'tts', 'management', 'actuator', 'body-data']) $(`${page}-view`).classList.toggle('hidden', nextView !== page);
  $('crumb').textContent = document.querySelector(`.nav-link[data-view="${nextView}"] .nav-text-long`)?.textContent || 'Dashboard';
  document.querySelectorAll('.nav-link').forEach((link) => link.classList.toggle('active', link.dataset.view === nextView));
  syncVoicePolling(nextView === 'voice');
  if (nextView === 'dashboard' || nextView === 'body-data') loadHydrationDaily();
  if (nextView === 'body-data') loadAutoRefill();
  if (nextView === 'sensor') openSensorHistory();
  if (nextView === 'actuator') loadHydrationLog();
  if (nextView === 'body-data' && !bodyDataLoaded && !bodyDataBusy) loadBodyData();
}
const actuatorClientIdKey = 'kaew-actuator-control-id';
const actuatorSequenceKey = 'kaew-actuator-command-sequence';
const actuatorStatus = $('actuator-status');
const waterOpenButton = $('water-open');
const waterPulseButton = $('water-pulse');
let actuatorHoldActive = false;
let actuatorPointerId = null;
let actuatorEpoch = 0;
let actuatorRunId;
let actuatorRenewTimer;
const actuatorRenewIntervalMs = 600;

function createActuatorClientId() {
  return globalThis.crypto?.randomUUID?.() || `tab-${Date.now().toString(36)}-${Math.random().toString(36).slice(2)}`;
}

function loadActuatorControlSession() {
  try {
    const clientId = sessionStorage.getItem(actuatorClientIdKey);
    const savedSequence = sessionStorage.getItem(actuatorSequenceKey);
    const sequence = Number(savedSequence);
    if (clientId && savedSequence !== null && Number.isSafeInteger(sequence) && sequence >= 0) return { clientId, sequence };
    const newClientId = createActuatorClientId();
    sessionStorage.setItem(actuatorClientIdKey, newClientId);
    sessionStorage.setItem(actuatorSequenceKey, '0');
    return { clientId: newClientId, sequence: 0 };
  } catch {
    return { clientId: createActuatorClientId(), sequence: 0 };
  }
}

const actuatorControlSession = loadActuatorControlSession();
const actuatorClientId = actuatorControlSession.clientId;
let actuatorCommandSequence = actuatorControlSession.sequence;

function setActuatorStatus(message, state = 'idle') {
  actuatorStatus.textContent = message;
  actuatorStatus.dataset.state = state;
}

function sendActuatorCommand(command, { runId, keepalive = false } = {}) {
  const sequence = actuatorCommandSequence + 1;
  try { sessionStorage.setItem(actuatorSequenceKey, String(sequence)); }
  catch { return Promise.reject(new Error('บันทึกลำดับคำสั่งใน session ไม่สำเร็จ')); }
  actuatorCommandSequence = sequence;
  return fetch('/api/actuator/commands', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ command, clientId: actuatorClientId, sequence, runId }),
    keepalive,
  }).then(async (response) => {
    let result = {};
    try { result = await response.json(); } catch {}
    if (response.status !== 202) {
      throw new Error(result.error || `ส่งคำสั่งไม่สำเร็จ (HTTP ${response.status})`);
    }
    return result;
  });
}

function startWaterHold(event) {
  if (actuatorHoldActive || waterOpenButton.disabled) return;
  if (event?.type === 'pointerdown') {
    if (event.pointerType === 'mouse' && event.button !== 0) return;
    event.preventDefault();
    actuatorPointerId = event.pointerId;
    try { waterOpenButton.setPointerCapture(event.pointerId); } catch {}
  }
  actuatorHoldActive = true;
  waterPulseButton.disabled = true;
  const epoch = ++actuatorEpoch;
  waterOpenButton.setAttribute('aria-pressed', 'true');
  setActuatorStatus('กำลังส่งคำสั่งเปิด…', 'pending');
  sendActuatorCommand('open').then(({ id }) => {
    if (epoch !== actuatorEpoch) return;
    actuatorRunId = id;
    return renewWaterHold(epoch);
  }).catch((error) => failWaterHold(epoch, error));
}

async function renewWaterHold(epoch) {
  if (epoch !== actuatorEpoch) return;
  const startedAt = performance.now();
  const { delivered } = await sendActuatorCommand('renew', { runId: actuatorRunId });
  if (epoch !== actuatorEpoch) return;
  if (delivered) setActuatorStatus('อุปกรณ์รับคำสั่งแล้ว · น้ำกำลังไหล (สูงสุด 15 วินาที)', 'queued');
  else setActuatorStatus('ส่งคำขอเปิดแล้ว · รออุปกรณ์รับคำสั่ง…', 'pending');
  actuatorRenewTimer = setTimeout(() => {
    renewWaterHold(epoch).catch((error) => failWaterHold(epoch, error));
  }, Math.max(0, actuatorRenewIntervalMs - (performance.now() - startedAt)));
}

function endWaterHold() {
  actuatorHoldActive = false;
  waterPulseButton.disabled = false;
  actuatorPointerId = null;
  clearTimeout(actuatorRenewTimer);
  actuatorEpoch += 1;
  waterOpenButton.setAttribute('aria-pressed', 'false');
  const runId = actuatorRunId;
  actuatorRunId = undefined;
  return runId;
}

function failWaterHold(epoch, error) {
  if (epoch !== actuatorEpoch) return;
  const runId = endWaterHold();
  const detail = error instanceof TypeError ? 'เชื่อมต่อเซิร์ฟเวอร์ไม่ได้' : error.message;
  setActuatorStatus(detail, 'error');
  sendActuatorCommand('close', { runId, keepalive: true }).catch(() => undefined);
}

function releaseWater() {
  if (!actuatorHoldActive) return;
  const runId = endWaterHold();
  const epoch = actuatorEpoch;
  setActuatorStatus('กำลังส่งคำสั่งปิด…', 'pending');
  sendActuatorCommand('close', { runId, keepalive: true }).then(() => {
    if (epoch === actuatorEpoch) setActuatorStatus('ส่งคำขอปิดแล้ว', 'queued');
  }).catch((error) => {
    if (epoch === actuatorEpoch) {
      const detail = error instanceof TypeError ? 'เชื่อมต่อเซิร์ฟเวอร์ไม่ได้' : error.message;
      setActuatorStatus(`${detail} · คำสั่งเปิดจะหมดอายุอัตโนมัติ`, 'error');
    }
  });
}

waterPulseButton.addEventListener('click', async () => {
  if (actuatorHoldActive || waterPulseButton.disabled) return;
  waterPulseButton.disabled = true;
  waterOpenButton.disabled = true;
  setActuatorStatus('กำลังส่งคำสั่งเปิด 1 วิ…', 'pending');
  try {
    await sendActuatorCommand('pulse');
    setActuatorStatus('ส่งคำสั่งเปิด 1 วิแล้ว', 'queued');
    await new Promise((resolve) => setTimeout(resolve, 1000));
  } catch (error) {
    const detail = error instanceof TypeError ? 'เชื่อมต่อเซิร์ฟเวอร์ไม่ได้' : error.message;
    setActuatorStatus(detail, 'error');
  } finally {
    waterPulseButton.disabled = false;
    waterOpenButton.disabled = false;
  }
});
waterOpenButton.addEventListener('pointerdown', startWaterHold);
waterOpenButton.addEventListener('pointerup', (event) => {
  if (actuatorPointerId === null || event.pointerId === actuatorPointerId) releaseWater();
});
waterOpenButton.addEventListener('pointercancel', () => releaseWater());
waterOpenButton.addEventListener('lostpointercapture', () => releaseWater());
waterOpenButton.addEventListener('keydown', (event) => {
  if ((event.key === ' ' || event.key === 'Enter') && !event.repeat) {
    event.preventDefault();
    startWaterHold();
  }
});
waterOpenButton.addEventListener('keyup', (event) => {
  if (event.key === ' ' || event.key === 'Enter') releaseWater();
});
waterOpenButton.addEventListener('blur', () => releaseWater());
window.addEventListener('blur', () => releaseWater());
window.addEventListener('pagehide', releaseWater);
document.addEventListener('visibilitychange', () => {
  if (document.hidden) releaseWater();
  else if (currentView === 'dashboard') loadHydrationDaily();
});
document.querySelectorAll('[data-view]').forEach((link) => link.addEventListener('click', (event) => { event.preventDefault(); navigate(link.dataset.view); history.replaceState(null, '', link.dataset.view === 'voice' ? '/voice' : link.dataset.view === 'tts' ? '/tts' : `/#${link.dataset.view}`); }));
document.querySelectorAll('[data-go]').forEach((button) => button.addEventListener('click', () => { navigate(button.dataset.go); history.replaceState(null, '', `/#${button.dataset.go}`); }));
navigate(location.pathname === '/voice' ? 'voice' : location.pathname === '/tts' ? 'tts' : location.hash.slice(1));
window.addEventListener('popstate', () => navigate(location.pathname === '/voice' ? 'voice' : location.pathname === '/tts' ? 'tts' : location.hash.slice(1)));
