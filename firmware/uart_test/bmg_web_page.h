#pragma once

constexpr char kBmgWebPage[] = R"BMG(<!doctype html>
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Податчик BMG</title>
<style>
  :root { color-scheme: dark; background: #111619; color: #eef3f2; font: 16px/1.5 system-ui, sans-serif; }
  body { margin: 0; }
  main { width: min(45rem, calc(100% - 2rem)); margin: 2.75rem auto; }
  header { display: flex; align-items: baseline; justify-content: space-between; gap: 1rem; flex-wrap: wrap; margin-bottom: 1.25rem; }
  h1 { font-size: clamp(1.7rem, 6vw, 2.6rem); margin: 0; line-height: 1.12; }
  h2 { font-size: 1.08rem; margin: 0 0 .8rem; }
  section { background: #1b2225; border: 1px solid #354044; border-radius: .75rem; padding: 1.15rem; margin-bottom: .85rem; }
  dl { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); margin: 0; gap: .55rem .75rem; }
  dl div { border-top: 1px solid #354044; padding: .5rem 0; }
  dt, #message { color: #b7c7c9; font-size: .9rem; }
  dd { margin: 0; font-size: 1.1rem; font-weight: 600; overflow-wrap: anywhere; }
  #connection { color: #b7c7c9; font-size: .9rem; }
  #connection[data-online="true"] { color: #8be4bb; }
  label { display: inline-flex; gap: .6rem; align-items: center; cursor: pointer; }
  input[type=checkbox] { inline-size: 1.1rem; block-size: 1.1rem; accent-color: #8be4bb; }
  input[type=number] { inline-size: 5.4rem; padding: .4rem .55rem; color: inherit; background: #111619;
    border: 1px solid #6d8589; border-radius: .4rem; font: inherit; }
  button { border: 0; border-radius: .45rem; padding: .55rem .9rem; background: #8be4bb; color: #101a15; font: inherit; font-weight: 700; cursor: pointer; }
  button:disabled { background: #354044; color: #b7c7c9; cursor: default; }
  form { display: flex; align-items: center; flex-wrap: wrap; gap: .8rem 1.15rem; }
  form + form { border-top: 1px solid #354044; margin-top: .8rem; padding-top: .8rem; }
  .setting-note { flex-basis: 100%; color: #b7c7c9; }
  #mode-control { margin-bottom: .8rem; padding-bottom: .8rem; border-bottom: 1px solid #354044; }
  #build_version { font-family: ui-monospace, monospace; font-size: 1rem; }
  #filament-reset { margin-top: .6rem; }
  #filament-reset:not(:disabled) { background: #354044; color: #eef3f2; }
  #message { margin: .6rem 0 0; min-height: 1.35rem; }
</style>
</head>
<body>
<main>
  <header><h1>Податчик BMG</h1><span id="connection" role="status">Подключение…</span></header>
  <section aria-labelledby="status-title">
    <h2 id="status-title">Состояние</h2>
    <dl>
      <div><dt>Режим</dt><dd id="mode">—</dd></div>
      <div><dt>Мотор</dt><dd id="motion">—</dd></div>
      <div><dt>OUT A</dt><dd id="out_a">—</dd></div>
      <div><dt>OUT B</dt><dd id="out_b">—</dd></div>
      <div><dt>Автоподача</dt><dd id="auto_status">—</dd></div>
      <div><dt>Датчик автоподачи</dt><dd id="feed_hall">—</dd></div>
      <div><dt>Связь с TMC2209</dt><dd id="driver_link">—</dd></div>
      <div><dt>Время работы</dt><dd id="uptime">—</dd></div>
      <div><dt>Филамент с учётом выгрузки</dt><dd id="filament">—</dd></div>
      <div><dt>Сборка</dt><dd id="build_version">—</dd></div>
    </dl>
  </section>
  <section aria-labelledby="settings-title">
    <h2 id="settings-title">Настройки</h2>
    <div id="mode-control" role="group" aria-label="Режим податчика">
      <button id="set-auto" type="button" aria-pressed="false" disabled>Авто</button>
      <button id="set-manual" type="button" aria-pressed="false" disabled>Ручной</button>
    </div>
    <form id="settings">
      <label><input id="inverted" type="checkbox" disabled> Инверсия ручных кнопок</label>
      <button id="save" disabled>Сохранить</button>
    </form>
    <form id="hall-settings">
      <label><input id="hall-inverted" type="checkbox" aria-describedby="hall-trigger-note" disabled> Инверсия датчиков натяжения</label>
      <button id="save-hall" disabled>Сохранить выбор датчика</button>
      <small id="hall-trigger-note" class="setting-note">Без инверсии OUT B запрашивает подачу, OUT A останавливает. Инверсия меняет их роли. Для пуска требуется устойчивый запрос 50 мс.</small>
    </form>
    <form id="auto-ready-settings">
      <label><input id="auto-ready-at-stop" type="checkbox" disabled> Готовность AUTO у датчика остановки</label>
      <button id="save-auto-ready" disabled>Сохранить</button>
    </form>
    <form id="auto-neutral-settings">
      <label><input id="auto-start-in-neutral" type="checkbox" disabled> Начинать подачу в нейтрали после выхода от датчика остановки</label>
      <button id="save-auto-neutral" disabled>Сохранить</button>
    </form>
    <form id="speed-settings">
      <label>Скорость AUTO <input id="speed" type="number" inputmode="decimal" step="0.01" required disabled> мм/с</label>
      <button id="save-speed" disabled>Сохранить скорость AUTO</button>
    </form>
    <form id="manual-speed-settings">
      <label>Скорость вручную в обе стороны <input id="manual-speed" type="number" inputmode="decimal" step="0.01" required disabled> мм/с</label>
      <button id="save-manual-speed" disabled>Сохранить ручную скорость</button>
    </form>
    <button id="filament-reset" type="button" disabled>Обнулить счётчик филамента</button>
    <p id="message" role="status"></p>
  </section>
</main>
<script>
  const get = (id) => document.getElementById(id);
  const connection = get('connection');
  const switchControls = [
    { field: 'direction', key: 'direction_inverted', form: get('settings'),
      input: get('inverted'), save: get('save'), dirty: false },
    { field: 'hall-inversion', key: 'hall_inputs_inverted', form: get('hall-settings'),
      input: get('hall-inverted'), save: get('save-hall'), dirty: false },
    { field: 'auto-ready-at-stop', key: 'auto_ready_at_stop', form: get('auto-ready-settings'),
      input: get('auto-ready-at-stop'), save: get('save-auto-ready'), dirty: false },
    { field: 'auto-start-in-neutral', key: 'auto_start_in_neutral', form: get('auto-neutral-settings'),
      input: get('auto-start-in-neutral'), save: get('save-auto-neutral'), dirty: false }
  ];
  const speedControls = [
    { field: 'feed-speed', key: 'feed_hz', maxKey: 'max_feed_hz', form: get('speed-settings'),
      input: get('speed'), save: get('save-speed'), dirty: false },
    { field: 'manual-speed', key: 'manual_feed_hz', maxKey: 'max_manual_feed_hz', form: get('manual-speed-settings'),
      input: get('manual-speed'), save: get('save-manual-speed'), dirty: false }
  ];
  const setAuto = get('set-auto');
  const setManual = get('set-manual');
  const filamentReset = get('filament-reset');
  const message = get('message');
  const modes = { AUTO: 'Автоматический', MANUAL: 'Ручной' };
  const motions = { stopped: 'Остановлен', feed: 'Подача', retract: 'Выгрузка', diagnostic: 'Диагностика' };
  const autoStatuses = {
    manual: 'Выключена', waiting_for_neutral: 'Ждёт исходного положения', ready: 'Готова',
    feeding: 'Подаёт', waiting_for_release: 'Ждёт отпускания датчика', unavailable: 'Не готова'
  };
  const driverLinks = {
    unknown: 'Проверяется', connected: 'На связи', no_reply: 'Нет ответа', unexpected_version: 'Другая версия'
  };
  const fields = ['mode', 'motion', 'out_a', 'out_b', 'auto_status', 'feed_hall',
    'driver_link', 'uptime', 'filament', 'build_version'];
  const millimeters = new Intl.NumberFormat('ru-RU', { maximumFractionDigits: 1 });
  let current;
  let sending = false;
  let pending;
  let result = '';

  function updateControls() {
    const available = !!current && !current.setting_pending && !sending && !pending;
    const editable = available && current.direction_editable;
    const modeEditable = available && current.mode_editable;
    const isAuto = current?.mode === 'AUTO';
    const isManual = current?.mode === 'MANUAL';
    setAuto.setAttribute('aria-pressed', String(isAuto));
    setManual.setAttribute('aria-pressed', String(isManual));
    setAuto.disabled = !modeEditable || isAuto;
    setManual.disabled = !modeEditable || isManual;
    for (const control of switchControls) {
      control.input.disabled = !editable;
      control.save.disabled = !editable || !control.dirty;
    }
    for (const control of speedControls) {
      control.input.disabled = !editable;
      control.save.disabled = !editable || !control.dirty || !control.input.validity.valid;
    }
    filamentReset.disabled = !editable;
    const locked = current && !current.mode_editable;
    message.textContent = sending || pending ? 'Применение…' : result ||
      (locked ? 'Изменения доступны при остановленном моторе и отпущенных кнопках.' : '');
  }

  function formatUptime(ms) {
    const seconds = Math.floor(ms / 1000);
    const clock = [Math.floor(seconds / 3600) % 24, Math.floor(seconds / 60) % 60, seconds % 60]
      .map((part) => String(part).padStart(2, '0')).join(':');
    const days = Math.floor(seconds / 86400);
    return days ? days + ' д ' + clock : clock;
  }

  function showSettings() {
    for (const control of switchControls) {
      if (!control.dirty) control.input.checked = current[control.key];
    }
    for (const control of speedControls) {
      control.input.min = (current.min_feed_hz / current.steps_per_mm).toFixed(2);
      control.input.max = (current[control.maxKey] / current.steps_per_mm).toFixed(2);
      if (!control.dirty) control.input.value = (current[control.key] / current.steps_per_mm).toFixed(2);
    }
  }

  function completeSave(text) {
    result = text;
    const control = [...switchControls, ...speedControls].find((item) => item.field === pending.field);
    if (control) control.dirty = false;
    pending = undefined;
  }

  async function refresh() {
    try {
      const response = await fetch('/api/status', { signal: AbortSignal.timeout(3500), cache: 'no-store' });
      if (!response.ok) throw new Error();
      current = await response.json();
      connection.textContent = 'На связи';
      connection.dataset.online = 'true';
      get('mode').textContent = modes[current.mode];
      get('motion').textContent = motions[current.motion];
      get('out_a').textContent = current.out_a;
      get('out_b').textContent = current.out_b;
      get('auto_status').textContent = autoStatuses[current.auto_status];
      get('feed_hall').textContent = current.feed_hall;
      get('driver_link').textContent = driverLinks[current.driver_link];
      get('uptime').textContent = formatUptime(current.uptime_ms);
      get('filament').textContent = millimeters.format(current.filament_mm) + ' мм';
      get('build_version').textContent = current.build_version;
      if (pending && current.setting_id >= pending.id) {
        const appliedMessages = {
          mode: 'Режим переключён.',
          'filament-reset': 'Счётчик обнулён.'
        };
        completeSave(current.setting_id === pending.id && current.setting_saved
          ? appliedMessages[pending.field] || 'Настройка сохранена.' : 'Изменение не подтверждено.');
      }
      showSettings();
    } catch {
      current = undefined;
      connection.textContent = 'Нет связи';
      connection.dataset.online = 'false';
      for (const field of fields) get(field).textContent = '—';
    }
    if (pending && Date.now() > pending.deadline) {
      completeSave('Изменение не подтверждено.');
      if (current) showSettings();
    }
    updateControls();
    setTimeout(refresh, 500);
  }

  async function submitSetting(field, body) {
    sending = true;
    result = '';
    updateControls();
    try {
      const response = await fetch('/api/settings/' + field, {
        method: 'POST', signal: AbortSignal.timeout(3500),
        headers: { 'X-BMG-Settings': '1' }, body
      });
      if (!response.ok) {
        result = response.status === 409 ? 'Мотор или настройки заняты. Повтори после остановки.' : 'Не удалось применить изменение.';
      } else {
        const accepted = await response.json();
        pending = { id: accepted.setting_id, deadline: Date.now() + 5000, field };
      }
    } catch {
      result = 'Изменение не подтверждено.';
    } finally {
      sending = false;
      updateControls();
    }
  }
  setAuto.addEventListener('click', () => {
    if (!setAuto.disabled) submitSetting('mode', '1');
  });
  setManual.addEventListener('click', () => {
    if (!setManual.disabled) submitSetting('mode', '0');
  });
  filamentReset.addEventListener('click', () => {
    if (!filamentReset.disabled && window.confirm('Обнулить накопленную длину филамента?')) {
      submitSetting('filament-reset', '1');
    }
  });
  for (const control of switchControls) {
    control.input.addEventListener('change', () => {
      control.dirty = control.input.checked !== current[control.key];
      result = '';
      updateControls();
    });
    control.form.addEventListener('submit', (event) => {
      event.preventDefault();
      if (!control.save.disabled) submitSetting(control.field, control.input.checked ? '1' : '0');
    });
  }
  for (const control of speedControls) {
    control.input.addEventListener('input', () => {
      const savedSpeed = (current[control.key] / current.steps_per_mm).toFixed(2);
      control.dirty = Number(control.input.value) !== Number(savedSpeed);
      result = '';
      updateControls();
    });
    control.form.addEventListener('submit', (event) => {
      event.preventDefault();
      if (!control.save.disabled) {
        const frequency = Math.round(Number(control.input.value) * current.steps_per_mm);
        submitSetting(control.field, String(frequency));
      }
    });
  }
  refresh();
</script>
</body>
</html>)BMG";
