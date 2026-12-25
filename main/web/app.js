/* ElBola web — català. Punt 7: Bluetooth BLE. */
const $ = (sel) => document.querySelector(sel);
const $$ = (sel) => [...document.querySelectorAll(sel)];

function showPage(name) {
  $$('.page').forEach(p => p.classList.toggle('active', p.id === 'page-' + name));
  $$('nav button').forEach(b => b.classList.toggle('active', b.dataset.page === name));
  if (name === 'bluetooth') refreshBle();
  if (name === 'dashboard') refreshDashboard();
  if (name === 'config') loadConfig();
  if (name === 'chat') loadSessions();
  if (name === 'files') loadFiles('/');
  if (name === 'plugins') loadPlugins();
}
$$('nav button').forEach(b => b.addEventListener('click', () => showPage(b.dataset.page)));

async function api(path, options = {}) {
  const res = await fetch(path, {
    headers: { 'Content-Type': 'application/json', ...(options.headers || {}) },
    ...options,
  });
  if (!res.ok) throw new Error(`${path} -> ${res.status}`);
  return res.json();
}

function card(label, value) {
  return `<div class="card"><div class="label">${label}</div><div class="value">${value}</div></div>`;
}

async function refreshDashboard() {
  try {
    const d = await api('/api/device/info');
    $('#deviceCards').innerHTML =
      card('IP', d.wifi_ip) + card('WiFi', d.wifi_connected ? `Connectat (${d.wifi_rssi} dBm)` : 'Hotspot') +
      card('Heap lliure', `${Math.round(d.free_heap / 1024)} KB`) +
      card('PSRAM', `${Math.round(d.psram_bytes / 1024 / 1024)} MB`) +
      card('Uptime', `${d.uptime_s}s`) + card('Firmware', d.firmware);
    $('#sideStatus').textContent = `En línia · ${d.wifi_ip} · ${d.mac}`;
  } catch (e) {
    $('#deviceCards').innerHTML = card('Estat', 'Sense resposta del dispositiu');
  }
}

async function refreshBle() {
  try {
    const s = await api('/api/ble/status');
    $('#bleCards').innerHTML =
      card('Estat', s.state) + card('Activat', s.enabled ? 'Sí' : 'No') +
      card('Adreça pròpia', s.own_address) + card('Publicitat', s.advertising ? 'Activa' : 'Inactiva') +
      card('Connectat', s.connected ? s.connected_address : '—') +
      card('Dispositius', s.device_count);
    $('#leAudioNote').textContent = s.le_audio_supported ? 'suportat' : (s.le_audio_note || 'pendent');
    const connected = $('#connectedPanel');
    if (s.connected) {
      connected.hidden = false;
      $('#connectedInfo').textContent = `${s.connected_name || '(sense nom)'} · ${s.connected_address}`;
      loadServices();
    } else {
      connected.hidden = true;
    }
    $('#btnScan').disabled = s.state === 'scanning';
    $('#btnStopScan').disabled = s.state !== 'scanning';
    $('#bleStateLine').textContent =
      s.state === 'scanning' ? 'Escanejant dispositius BLE…' :
      s.state === 'connecting' ? 'Connectant…' :
      s.state === 'connected' ? 'Connectat.' : 'Prem «Escanejar» per cercar dispositius BLE.';
    if (s.state !== 'scanning') loadDevices();
  } catch (e) {
    $('#bleCards').innerHTML = card('Estat', 'BLE no disponible');
  }
}

async function loadDevices() {
  try {
    const { devices } = await api('/api/ble/devices');
    const tbody = $('#bleTable tbody');
    tbody.innerHTML = '';
    devices.forEach(d => {
      const tr = document.createElement('tr');
      tr.innerHTML = `<td>${d.name || '(sense nom)'}</td><td>${d.address}</td><td>${d.rssi} dBm</td><td>${d.connectable ? 'Sí' : 'No'}</td>`;
      const td = document.createElement('td');
      const btn = document.createElement('button');
      btn.textContent = 'Connectar';
      btn.disabled = !d.connectable;
      btn.addEventListener('click', () => connectDevice(d.address));
      td.appendChild(btn);
      tr.appendChild(td);
      tbody.appendChild(tr);
    });
    $('#bleTable').hidden = devices.length === 0;
    $('#bleEmpty').hidden = devices.length > 0;
  } catch (e) { /* la llista es reintenta al següent refresc */ }
}

async function loadServices() {
  try {
    const { services } = await api('/api/ble/services');
    const el = $('#servicesList');
    if (!services.length) { el.textContent = 'Sense serveis descoberts encara.'; return; }
    el.innerHTML = services.map(s => `
      <div class="svc"><code>${s.uuid}</code> <span class="muted">(hdl ${s.start_hdl}–${s.end_hdl})</span>
        ${s.characteristics.map(c => `<div class="chr">↳ <code>${c.uuid}</code> · val_handle ${c.val_handle} · props ${c.props}</div>`).join('')}
      </div>`).join('');
  } catch (e) { $('#servicesList').textContent = 'No s\'han pogut carregar els serveis.'; }
}

async function connectDevice(address) {
  try {
    await api('/api/ble/connect', { method: 'POST', body: JSON.stringify({ address }) });
    $('#bleStateLine').textContent = `Connectant a ${address}…`;
    setTimeout(refreshBle, 1500);
  } catch (e) { alert('No s\'ha pogut iniciar la connexió: ' + e.message); }
}

$('#btnScan').addEventListener('click', async () => {
  const duration = parseInt($('#scanDuration').value, 10) || 10000;
  try {
    await api('/api/ble/scan', { method: 'POST', body: JSON.stringify({ duration_ms: duration }) });
    $('#bleStateLine').textContent = 'Escanejant dispositius BLE…';
    $('#btnScan').disabled = true; $('#btnStopScan').disabled = false;
    setTimeout(() => { refreshBle(); loadDevices(); }, duration + 400);
  } catch (e) { alert('Escaneig fallit: ' + e.message); }
});

$('#btnStopScan').addEventListener('click', async () => {
  try { await api('/api/ble/stop_scan', { method: 'POST' }); } catch (e) {}
  refreshBle();
});

$('#btnDisconnect').addEventListener('click', async () => {
  try { await api('/api/ble/disconnect', { method: 'POST' }); } catch (e) {}
  refreshBle();
});

async function loadConfig() {
  try {
    const c = await api('/api/config');
    $('#cfgWifiSsid').value = c.wifi_ssid || '';
    $('#cfgEndpoint').value = c.endpoint_url || '';
    $('#cfgLlmModel').value = c.llm_model || '';
    $('#cfgSttModel').value = c.stt_model || '';
    $('#cfgSttLang').value = c.stt_language || 'ca';
    $('#cfgTtsVoice').value = c.tts_voice || '';
    $('#cfgBleEnabled').checked = !!c.ble_enabled;
    $('#cfgBleAdvertise').checked = !!c.ble_advertise;
    $('#cfgScanDuration').value = c.ble_scan_duration_ms || 10000;
  } catch (e) { $('#configMsg').textContent = 'No s\'ha pogut carregar la configuració.'; }
}

$('#btnSaveBle').addEventListener('click', async () => {
  try {
    await api('/api/config', { method: 'POST', body: JSON.stringify({
      ble_enabled: $('#cfgBleEnabled').checked,
      ble_advertise: $('#cfgBleAdvertise').checked,
      ble_scan_duration_ms: parseInt($('#cfgScanDuration').value, 10) || 10000,
    })});
    $('#bleSaveMsg').textContent = 'Configuració Bluetooth desada.';
    refreshBle();
  } catch (e) { $('#bleSaveMsg').textContent = 'Error en desar: ' + e.message; }
});

$('#btnSaveConfig').addEventListener('click', async () => {
  const body = {
    wifi_ssid: $('#cfgWifiSsid').value,
    wifi_pass: $('#cfgWifiPass').value,
    endpoint_url: $('#cfgEndpoint').value,
    llm_model: $('#cfgLlmModel').value,
    stt_model: $('#cfgSttModel').value,
    stt_language: $('#cfgSttLang').value,
    tts_voice: $('#cfgTtsVoice').value,
  };
  if ($('#cfgApiKey').value) body.api_key = $('#cfgApiKey').value;
  try {
    await api('/api/config', { method: 'POST', body: JSON.stringify(body) });
    $('#configMsg').textContent = 'Configuració desada. Reinicia el dispositiu per aplicar el canvi de WiFi.';
    $('#cfgApiKey').value = '';
  } catch (e) { $('#configMsg').textContent = 'Error en desar: ' + e.message; }
});

/* ---------- XAT (Fase 2a) ---------- */
let currentSessionId = null;
let lastAssistantText = '';

function renderMessage(role, content, source) {
  const div = document.createElement('div');
  div.className = 'msg ' + role;
  div.innerHTML = `<div class="who">${role === 'user' ? 'Tu' : 'ElBola'}${source ? ' · ' + source : ''}</div>`;
  div.appendChild(document.createTextNode(content));
  $('#chatMessages').appendChild(div);
  $('#chatMessages').scrollTop = $('#chatMessages').scrollHeight;
  return div;
}

async function loadSessions() {
  try {
    const sessions = await api('/api/sessions');
    const ul = $('#sessionList');
    ul.innerHTML = '';
    if (!sessions.length) ul.innerHTML = '<li class="muted">Sense sessions encara.</li>';
    sessions.forEach(s => {
      const li = document.createElement('li');
      if (s.id === currentSessionId) li.className = 'active';
      li.innerHTML = `${s.title}<small>${s.message_count} missatges · ${new Date(s.updated * 1000).toLocaleString('ca-ES')}</small>`;
      li.addEventListener('click', () => openSession(s.id));
      ul.appendChild(li);
    });
  } catch (e) { /* sense resposta */ }
}

async function openSession(id) {
  currentSessionId = id;
  $('#chatMessages').innerHTML = '';
  try {
    const s = await api('/api/sessions/' + id);
    s.messages.forEach(m => {
      if (m.role === 'user' || m.role === 'assistant') {
        renderMessage(m.role, m.content, m.source);
        if (m.role === 'assistant') lastAssistantText = m.content;
      }
    });
  } catch (e) { $('#chatMessages').innerHTML = '<p class="muted">No s\'ha pogut carregar la sessió.</p>'; }
  loadSessions();
}

$('#btnNewSession').addEventListener('click', async () => {
  try {
    const s = await api('/api/sessions', { method: 'POST' });
    currentSessionId = s.id;
    $('#chatMessages').innerHTML = '';
    loadSessions();
  } catch (e) { alert('No s\'ha pogut crear la sessió: ' + e.message); }
});

$('#chatForm').addEventListener('submit', async (ev) => {
  ev.preventDefault();
  const text = $('#chatInput').value.trim();
  if (!text) return;
  $('#chatInput').value = '';
  renderMessage('user', text, 'web');
  const assistantEl = renderMessage('assistant', '', 'web');
  $('#chatStatus').textContent = 'Pensant…';
  try {
    const res = await fetch('/api/chat', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ session_id: currentSessionId, message: text }),
    });
    if (!res.ok || !res.body) throw new Error('HTTP ' + res.status);
    const reader = res.body.getReader();
    const decoder = new TextDecoder();
    let buffer = '';
    while (true) {
      const { done, value } = await reader.read();
      if (done) break;
      buffer += decoder.decode(value, { stream: true });
      const parts = buffer.split('\n\n');
      buffer = parts.pop();
      for (const part of parts) {
        const line = part.trim();
        if (!line.startsWith('data:')) continue;
        try {
          const ev2 = JSON.parse(line.slice(5).trim());
          if (ev2.type === 'token') {
            assistantEl.lastChild.textContent += ev2.text;
            lastAssistantText += ev2.text;
            $('#chatMessages').scrollTop = $('#chatMessages').scrollHeight;
          } else if (ev2.type === 'session') {
            currentSessionId = ev2.session_id;
          } else if (ev2.type === 'error') {
            assistantEl.lastChild.textContent = '⚠ ' + ev2.message;
          }
        } catch (e) { /* chunk parcial */ }
      }
    }
    $('#chatStatus').textContent = '';
    loadSessions();
  } catch (e) {
    assistantEl.lastChild.textContent = '⚠ Error: ' + e.message;
    $('#chatStatus').textContent = '';
  }
});

$('#btnSpeakLast').addEventListener('click', async () => {
  if (!lastAssistantText) { alert('Encara no hi ha cap resposta per llegir.'); return; }
  try {
    const res = await fetch('/api/tts', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ text: lastAssistantText }),
    });
    if (!res.ok) throw new Error('HTTP ' + res.status);
    const blob = await res.blob();
    const audio = new Audio(URL.createObjectURL(blob));
    audio.play();
  } catch (e) { alert('TTS fallit: ' + e.message); }
});

$('#btnVoiceListen').addEventListener('click', async () => {
  $('#chatStatus').textContent = '🎤 Gravant… parla ara (fins a 6 s)';
  try {
    const r = await api('/api/voice/listen', { method: 'POST', body: JSON.stringify({ session_id: currentSessionId, duration_ms: 6000 }) });
    if (r.transcript) renderMessage('user', r.transcript, 'veu');
    if (r.reply) { renderMessage('assistant', r.reply, 'veu'); lastAssistantText = r.reply; }
    if (r.session_id) currentSessionId = r.session_id;
    $('#chatStatus').textContent = '✓ Torn de veu completat';
    loadSessions();
  } catch (e) { $('#chatStatus').textContent = '⚠ Veu fallida: ' + e.message; }
});

$('#btnVoiceSpeakLast').addEventListener('click', async () => {
  if (!lastAssistantText) { alert('Encara no hi ha cap resposta per llegir.'); return; }
  try {
    await api('/api/voice/speak', { method: 'POST', body: JSON.stringify({ text: lastAssistantText }) });
    $('#chatStatus').textContent = '✓ Reproduït per l\'altaveu del dispositiu';
  } catch (e) { $('#chatStatus').textContent = '⚠ Error d\'altaveu: ' + e.message; }
});

$('#btnCheckEndpoint').addEventListener('click', async () => {
  try {
    const r = await api('/api/llm/health');
    $('#chatStatus').textContent = r.endpoint === 'up' ? '✓ Endpoint en línia' : '✗ Endpoint no respon';
  } catch (e) { $('#chatStatus').textContent = '✗ Error comprovant l\'endpoint'; }
});

/* ---------- FITXERS (Fase 4) ---------- */
let currentFilesPath = '/';
let editingPath = null;

async function loadFiles(path) {
  currentFilesPath = path;
  $('#filesPath').textContent = path;
  try {
    const data = await api('/api/files?path=' + encodeURIComponent(path));
    const tbody = $('#filesTable tbody');
    tbody.innerHTML = '';
    data.entries.forEach(e => {
      const tr = document.createElement('tr');
      const full = (path === '/' ? '' : path) + '/' + e.name;
      tr.innerHTML = `<td>${e.is_dir ? '📁' : '📄'} ${e.name}</td><td>${e.is_dir ? '—' : e.size + ' B'}</td>`;
      const td = document.createElement('td');
      if (e.is_dir) {
        const open = document.createElement('button');
        open.textContent = 'Obrir';
        open.addEventListener('click', () => loadFiles(full));
        td.appendChild(open);
      } else {
        const view = document.createElement('button');
        view.textContent = 'Veure';
        view.addEventListener('click', () => previewFile(full));
        const edit = document.createElement('button');
        edit.textContent = 'Editar';
        edit.addEventListener('click', () => editFile(full));
        const dl = document.createElement('button');
        dl.textContent = 'Descarregar';
        dl.addEventListener('click', () => { window.open('/api/files/raw?path=' + encodeURIComponent(full), '_blank'); });
        td.append(view, edit, dl);
      }
      const ren = document.createElement('button');
      ren.textContent = 'Renombrar';
      ren.addEventListener('click', async () => {
        const to = prompt('Nou nom (ruta completa):', full);
        if (!to || to === full) return;
        try { await api('/api/files/rename', { method: 'POST', body: JSON.stringify({ from: full, to }) }); loadFiles(currentFilesPath); }
        catch (err) { alert('Error: ' + err.message); }
      });
      const del = document.createElement('button');
      del.textContent = 'Esborrar';
      del.addEventListener('click', async () => {
        if (!confirm('Esborrar ' + full + '?')) return;
        try { await api('/api/files/delete', { method: 'POST', body: JSON.stringify({ path: full }) }); loadFiles(currentFilesPath); }
        catch (err) { alert('Error: ' + err.message); }
      });
      td.append(ren, del);
      tr.appendChild(td);
      tbody.appendChild(tr);
    });
  } catch (e) { $('#filesTable tbody').innerHTML = '<tr><td colspan="3" class="muted">No s\'ha pogut llistar.</td></tr>'; }
}

$('#btnFilesUp').addEventListener('click', () => {
  const parts = currentFilesPath.split('/').filter(Boolean);
  parts.pop();
  loadFiles('/' + parts.join('/'));
});

$('#btnNewFolder').addEventListener('click', async () => {
  const name = prompt('Nom de la nova carpeta:', 'nova-carpeta');
  if (!name) return;
  const path = (currentFilesPath === '/' ? '' : currentFilesPath) + '/' + name;
  try { await api('/api/files/mkdir', { method: 'POST', body: JSON.stringify({ path }) }); loadFiles(currentFilesPath); }
  catch (e) { alert('Error: ' + e.message); }
});

$('#btnNewFile').addEventListener('click', async () => {
  const name = prompt('Nom del nou fitxer:', 'nou-fitxer.txt');
  if (!name) return;
  const path = (currentFilesPath === '/' ? '' : currentFilesPath) + '/' + name;
  try {
    await api('/api/files/write', { method: 'POST', body: JSON.stringify({ path, content: '' }) });
    loadFiles(currentFilesPath);
    editFile(path);
  } catch (e) { alert('Error: ' + e.message); }
});

$('#fileUpload').addEventListener('change', async (ev) => {
  const file = ev.target.files[0];
  if (!file) return;
  const form = new FormData();
  form.append('file', file);
  try {
    const res = await fetch('/api/files/upload', { method: 'POST', body: form });
    if (!res.ok) throw new Error('HTTP ' + res.status);
    loadFiles('/');
  } catch (e) { alert('Pujada fallida: ' + e.message); }
  ev.target.value = '';
});

async function editFile(path) {
  try {
    const res = await fetch('/api/files/raw?path=' + encodeURIComponent(path));
    if (!res.ok) throw new Error('HTTP ' + res.status);
    editingPath = path;
    $('#editorTitle').textContent = 'Editor: ' + path;
    $('#fileEditor').value = await res.text();
    $('#fileEditorPanel').hidden = false;
    $('#filePreviewPanel').hidden = true;
  } catch (e) { alert('No s\'ha pogut obrir per editar: ' + e.message); }
}

$('#btnSaveFile').addEventListener('click', async () => {
  if (!editingPath) return;
  try {
    await api('/api/files/write', { method: 'POST', body: JSON.stringify({ path: editingPath, content: $('#fileEditor').value }) });
    $('#fileEditorPanel').hidden = true;
    loadFiles(currentFilesPath);
  } catch (e) { alert('Error en desar: ' + e.message); }
});

async function previewFile(path) {
  $('#previewTitle').textContent = 'Vista prèvia: ' + path;
  $('#filePreviewPanel').hidden = false;
  $('#fileEditorPanel').hidden = true;
  const el = $('#filePreview');
  const url = '/api/files/raw?path=' + encodeURIComponent(path);
  if (/\.(html?)$/i.test(path)) {
    el.innerHTML = `<iframe sandbox="allow-scripts" src="${url}"></iframe>`;
  } else if (/\.(png|jpe?g|gif|svg)$/i.test(path)) {
    el.innerHTML = `<img src="${url}" alt="${path}">`;
  } else if (/\.(wav|mp3)$/i.test(path)) {
    el.innerHTML = `<audio controls src="${url}"></audio>`;
  } else {
    try {
      const res = await fetch(url);
      el.innerHTML = '<pre></pre>';
      el.querySelector('pre').textContent = await res.text();
    } catch (e) { el.textContent = 'No s\'ha pogut carregar la vista prèvia.'; }
  }
}

$('#btnClosePreview').addEventListener('click', () => { $('#filePreviewPanel').hidden = true; });

/* ---------- PLUGINS (Fase 6) ---------- */
let currentPlugin = null;
const pluginToolHandlers = new Map(); // pluginId -> Map(toolName -> {resolve, reject})

async function loadPlugins() {
  try {
    const plugins = await api('/api/plugins');
    const tabs = $('#pluginTabs');
    tabs.innerHTML = '';
    if (!plugins.length) {
      tabs.innerHTML = '<span class="muted">Sense plugins. Crea-ne un des de la web (xat) o puja-ne un a /plugins/&lt;id&gt;/.</span>';
      $('#pluginFrame').hidden = true;
      return;
    }
    plugins.forEach(p => {
      const btn = document.createElement('button');
      btn.textContent = p.name + ' ' + p.version;
      btn.className = p.id === currentPlugin ? 'active' : '';
      btn.addEventListener('click', () => openPlugin(p));
      tabs.appendChild(btn);
    });
    if (currentPlugin) {
      const p = plugins.find(x => x.id === currentPlugin);
      if (p) openPlugin(p, true);
    }
  } catch (e) { $('#pluginTabs').innerHTML = '<span class="muted">No s\'han pogut carregar els plugins.</span>'; }
}

function openPlugin(p, keepFrame) {
  currentPlugin = p.id;
  $$('#pluginTabs button').forEach(b => b.classList.toggle('active', b.textContent.startsWith(p.name)));
  const frame = $('#pluginFrame');
  frame.hidden = false;
  if (!keepFrame || frame.dataset.plugin !== p.id) {
    frame.dataset.plugin = p.id;
    frame.src = '/plugins/' + encodeURIComponent(p.id) + '/' + (p.entry || 'index.html');
  }
  const toolsEl = $('#pluginTools');
  if (p.tools && p.tools.length) {
    toolsEl.innerHTML = '';
    p.tools.forEach(t => {
      const div = document.createElement('div');
      div.className = 'plugin-tool';
      div.innerHTML = `<span><strong>${t.name}</strong> — ${t.description || ''}</span>`;
      const btn = document.createElement('button');
      btn.textContent = 'Provar';
      btn.addEventListener('click', () => invokePluginTool(p.id, t.name, {}));
      div.appendChild(btn);
      toolsEl.appendChild(div);
    });
  } else {
    toolsEl.textContent = 'Aquest plugin no declara eines.';
  }
}

function invokePluginTool(pluginId, tool, args) {
  return new Promise((resolve, reject) => {
    const id = 'req-' + Date.now() + '-' + Math.random().toString(36).slice(2, 7);
    if (!pluginToolHandlers.has(pluginId)) pluginToolHandlers.set(pluginId, new Map());
    pluginToolHandlers.get(pluginId).set(id, { resolve, reject });
    $('#pluginFrame').contentWindow.postMessage({ type: 'elbola:invoke', id, tool, args }, '*');
    setTimeout(() => {
      if (pluginToolHandlers.get(pluginId)?.has(id)) {
        pluginToolHandlers.get(pluginId).delete(id);
        reject(new Error('Temps d\'espera esgotat'));
      }
    }, 10000);
  });
}

/* Pont MCP: els plugins criden eines del dispositiu via postMessage. */
window.addEventListener('message', async (ev) => {
  const msg = ev.data;
  if (!msg || typeof msg !== 'object') return;
  if (msg.type === 'elbola:register') {
    console.log('[ElBola] Plugin registrat:', msg.pluginId, msg.tools);
    return;
  }
  if (msg.type === 'elbola:call') {
    try {
      const res = await api('/mcp', {
        method: 'POST',
        body: JSON.stringify({
          jsonrpc: '2.0', id: msg.id, method: 'tools/call',
          params: { name: msg.tool, arguments: msg.args || {} },
        }),
      });
      const text = res?.result?.content?.[0]?.text || '';
      ev.source.postMessage({ type: 'elbola:result', id: msg.id, ok: true, result: text }, '*');
    } catch (e) {
      ev.source.postMessage({ type: 'elbola:result', id: msg.id, ok: false, error: e.message }, '*');
    }
    return;
  }
  if (msg.type === 'elbola:invoke_result') {
    const handlers = pluginToolHandlers.get(msg.pluginId);
    const h = handlers?.get(msg.id);
    if (h) { handlers.delete(msg.id); msg.ok ? h.resolve(msg.result) : h.reject(new Error(msg.error || 'Error de plugin')); }
  }
});

$('#btnRefreshPlugins').addEventListener('click', loadPlugins);

let pendingOtaUrl = null;
$('#btnCheckOta').addEventListener('click', async () => {
  $('#otaStatus').textContent = 'Consultant GitHub…';
  try {
    const s = await api('/api/ota/status');
    $('#otaStatus').textContent = `Actual: ${s.current} · Última: ${s.latest || 'desconeguda'}` + (s.update_available ? ' — hi ha actualització!' : ' — ja tens la darrera versió.');
    pendingOtaUrl = s.update_available ? s.download_url : null;
    $('#btnDoOta').hidden = !pendingOtaUrl;
  } catch (e) { $('#otaStatus').textContent = 'Error consultant: ' + e.message; }
});
$('#btnDoOta').addEventListener('click', async () => {
  if (!pendingOtaUrl || !confirm('Actualitzar el firmware ara? El dispositiu es reiniciarà.')) return;
  try {
    await api('/api/ota/update', { method: 'POST', body: JSON.stringify({ url: pendingOtaUrl }) });
    $('#otaStatus').textContent = 'Descarregant i instal·lant… el dispositiu es reiniciarà.';
    $('#btnDoOta').hidden = true;
  } catch (e) { $('#otaStatus').textContent = 'Error: ' + e.message; }
});

refreshDashboard();
setInterval(() => { if ($('#page-bluetooth').classList.contains('active')) refreshBle(); }, 5000);
