/* ElBola web — català. */
const $ = (sel) => document.querySelector(sel);
const $$ = (sel) => [...document.querySelectorAll(sel)];

function showPage(name) {
  $$('.page').forEach(p => p.classList.toggle('active', p.id === 'page-' + name));
  $$('nav button').forEach(b => b.classList.toggle('active', b.dataset.page === name));
  if (name === 'dashboard') refreshDashboard();
  if (name === 'config') loadConfig();
  if (name === 'chat') loadSessions();
  if (name === 'files') loadFiles('/');
  if (name === 'plugins') loadPlugins();
  if (name === 'logs') startLogs(); else stopLogs();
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
  const fmt = (b) => b >= 1024 * 1024 ? `${(b / 1048576).toFixed(1)} MB` : `${Math.round(b / 1024)} KB`;
  try {
    const d = await api('/api/device/info');
    const disk = d.disk_total ? `${fmt(d.disk_free)} lliures / ${fmt(d.disk_total)} (${d.disk_name === 'sd' ? 'SD' : 'webdata'})` : '—';
    $('#deviceCards').innerHTML =
      card('IP', d.wifi_ip) +
      card('MAC', d.mac) +
      card('WiFi', d.wifi_connected ? `Connectat a ${d.wifi_ssid || '—'} (${d.wifi_rssi} dBm)` : 'Hotspot') +
      card('Sessions', d.sessions ?? '—') +
      card('Disc', disk) +
      card('RAM interna', `${fmt(d.ram_total - d.ram_free)} ocupats / ${fmt(d.ram_total)}`) +
      card('PSRAM', `${fmt(d.psram_bytes - d.psram_free)} ocupats / ${fmt(d.psram_bytes)}`) +
      card('Heap lliure', fmt(d.free_heap)) +
      card('Uptime', `${d.uptime_s}s`) + card('Firmware', d.firmware);
    $('#sideStatus').textContent = `En línia · ${d.wifi_ip} · ${d.mac}`;
  } catch (e) {
    $('#deviceCards').innerHTML = card('Estat', 'Sense resposta del dispositiu');
  }
}

async function loadConfig() {
  try {
    const c = await api('/api/config');
    $('#cfgEndpoint').value = c.endpoint_url || '';
    $('#cfgLlmModel').value = c.llm_model || '';
    $('#cfgSttModel').value = c.stt_model || '';
    $('#cfgSttLang').value = c.stt_language || 'ca';
    $('#cfgTtsVoice').value = c.tts_voice || '';
    $('#cfgTtsSteps').value = c.tts_num_step || 8;
    $('#cfgGreetBoot').checked = !!c.boot_greeting;
    $('#cfgDebugMyVoice').checked = !!c.debug_my_voice;
    botName = c.bot_name || 'ElBola';
    $('#cfgBotName').value = c.bot_name || '';
    $('#cfgSysCtx').value = c.system_context || '';
    $('#cfgTz').value = c.tz || 'CET-1CEST,M3.5.0/2,M10.5.0/3';
    applyBotName();
  } catch (e) { $('#configMsg').textContent = 'No s\'ha pogut carregar la configuració.'; }
}

let botName = 'ElBola';
function applyBotName() {
  const btn = $('#btnVoiceListen');
  if (btn) btn.textContent = `🎤 Parlar amb ${botName} (micròfon del dispositiu)`;
}

$('#btnSaveConfig').addEventListener('click', async () => {
  const body = {
    endpoint_url: $('#cfgEndpoint').value,
    llm_model: $('#cfgLlmModel').value,
    stt_model: $('#cfgSttModel').value,
    stt_language: $('#cfgSttLang').value,
    tts_voice: $('#cfgTtsVoice').value,
    tts_num_step: parseInt($('#cfgTtsSteps').value, 10) || 8,
    boot_greeting: $('#cfgGreetBoot').checked,
    debug_my_voice: $('#cfgDebugMyVoice').checked,
    bot_name: $('#cfgBotName').value.trim() || 'ElBola',
    system_context: $('#cfgSysCtx').value,
    tz: $('#cfgTz').value.trim() || 'CET-1CEST,M3.5.0/2,M10.5.0/3',
  };
  if ($('#cfgApiKey').value) body.api_key = $('#cfgApiKey').value;
  try {
    await api('/api/config', { method: 'POST', body: JSON.stringify(body) });
    botName = body.bot_name || 'ElBola';
    applyBotName();
    $('#configMsg').textContent = 'Configuració desada.';
    $('#cfgApiKey').value = '';
  } catch (e) { $('#configMsg').textContent = 'Error en desar: ' + e.message; }
});

/* ---------- Debug ---------- */
$('#btnLastTTS').addEventListener('click', async () => {
  $('#debugMsg').textContent = 'Sintetitzant l\'última resposta…';
  try {
    await api('/api/debug/tts_last', { method: 'POST' });
    $('#debugMsg').textContent = 'Reproduint per l\'altaveu del dispositiu.';
  } catch (e) {
    $('#debugMsg').textContent = 'Error: ' + e.message + (String(e.message).includes('400') ? ' (fes primer una prova de veu)' : '');
  }
});

/* ---------- WiFi (múltiples xarxes, auto-connexió) ---------- */
async function loadWifiNetworks() {
  try {
    const nets = await api('/api/wifi/networks');
    const ul = $('#wifiSavedList');
    ul.innerHTML = '';
    if (!nets.length) ul.innerHTML = '<li class="muted">Cap xarxa guardada.</li>';
    for (const n of nets) {
      const li = document.createElement('li');
      li.textContent = n.ssid + ' ';
      const del = document.createElement('button');
      del.textContent = 'Esborra';
      del.addEventListener('click', async () => {
        try { await api('/api/wifi/networks/delete', { method: 'POST', body: JSON.stringify({ ssid: n.ssid }) }); loadWifiNetworks(); }
        catch (e) { $('#wifiMsg').textContent = 'Error: ' + e.message; }
      });
      li.appendChild(del);
      ul.appendChild(li);
    }
  } catch (e) { $('#wifiMsg').textContent = 'No s\'han pogut carregar les xarxes.'; }
}
$('#wifiSelect').addEventListener('change', () => {
  if ($('#wifiSelect').value) $('#wifiSsid').value = $('#wifiSelect').value;
});
$('#btnWifiScan').addEventListener('click', async () => {
  $('#wifiMsg').textContent = 'Escanejant…';
  try {
    const aps = await api('/api/wifi/scan');
    const sel = $('#wifiSelect');
    sel.innerHTML = '<option value="">— Tria una xarxa —</option>';
    const seen = new Set();
    for (const ap of aps.filter(a => a.ssid).sort((a, b) => b.rssi - a.rssi)) {
      if (seen.has(ap.ssid)) continue;
      seen.add(ap.ssid);
      const opt = document.createElement('option');
      opt.value = ap.ssid;
      opt.textContent = `${ap.ssid} (${ap.rssi} dBm, ${ap.auth})`;
      sel.appendChild(opt);
    }
    $('#wifiMsg').textContent = aps.length ? `${seen.size} xarxes trobades.` : 'Cap xarxa trobada.';
  } catch (e) { $('#wifiMsg').textContent = 'Error escanejant: ' + e.message; }
});
$('#btnWifiAdd').addEventListener('click', async () => {
  const ssid = $('#wifiSsid').value.trim();
  if (!ssid) { $('#wifiMsg').textContent = 'Falta l\'SSID.'; return; }
  try {
    await api('/api/wifi/networks', { method: 'POST', body: JSON.stringify({ ssid, pass: $('#wifiPass').value }) });
    $('#wifiMsg').textContent = `Xarxa «${ssid}» desada. Connectant…`;
    $('#wifiPass').value = '';
    loadWifiNetworks();
  } catch (e) { $('#wifiMsg').textContent = 'Error: ' + e.message; }
});
loadWifiNetworks();

/* ---------- XAT (Fase 2a) ---------- */
let currentSessionId = null;
let lastAssistantText = '';

function renderMessage(role, content, source) {
  const div = document.createElement('div');
  div.className = 'msg ' + role;
  div.innerHTML = `<div class="who">${role === 'user' ? 'Tu' : botName}${source ? ' · ' + source : ''}</div>`;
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
      li.innerHTML = `<div class="sess-row"><span>${s.title}<small>${s.message_count} missatges · ${new Date(s.updated * 1000).toLocaleString('ca-ES')}</small></span>` +
        `<span class="sess-actions"><button title="Renombrar" data-act="rename">✎</button><button title="Esborrar" data-act="del">🗑</button></span></div>`;
      li.addEventListener('click', (ev) => {
        const act = ev.target.closest('button')?.dataset.act;
        if (act === 'rename') {
          const t = prompt('Títol de la sessió:', s.title);
          if (t !== null && t.trim()) api('/api/sessions/update', { method: 'POST', body: JSON.stringify({ id: s.id, title: t.trim() }) }).then(loadSessions).catch(e => alert('Error: ' + e.message));
          return;
        }
        if (act === 'del') {
          if (!confirm(`Esborrar la sessió «${s.title}»?`)) return;
          api('/api/sessions/' + s.id, { method: 'DELETE' }).then(() => { if (currentSessionId === s.id) currentSessionId = null; loadSessions(); }).catch(e => alert('Error: ' + e.message));
          return;
        }
        openSession(s.id);
      });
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
    lastAssistantText = ''; /* no leftover from the previous session */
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
  lastAssistantText = ''; /* fresh reply buffer for this send */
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

/* Help panel: explains every control of the Chat page. */
$('#btnChatHelp').addEventListener('click', () => {
  const p = $('#chatHelp');
  p.hidden = !p.hidden;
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
loadConfig(); /* carrega bot_name/system_context des de l'inici */

/* ---------- LOGS (ring RAM del dispositiu) ---------- */
let logTimer = null;
let logRawCache = '';

function logEscape(s) {
  return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}

/* Colour by level prefix: E red, W amber, I default, D/V grey. */
function logColorize(text) {
  return text.split('\n').map(line => {
    const c = line.charAt(0);
    let cls = '';
    if (c === 'E') cls = 'lv-e';
    else if (c === 'W') cls = 'lv-w';
    else if (c === 'D' || c === 'V') cls = 'lv-d';
    return cls ? '<span class="' + cls + '">' + logEscape(line) + '</span>' : logEscape(line);
  }).join('\n');
}

async function loadLogs() {
  try {
    const res = await fetch('/api/logs?raw=1&tail=250');
    if (!res.ok) throw new Error('HTTP ' + res.status);
    logRawCache = await res.text();
    const view = document.getElementById('logView');
    view.innerHTML = logColorize(logRawCache) || '<span class="muted">Sense logs encara.</span>';
    view.scrollTop = view.scrollHeight;
  } catch (e) { /* keep last content */ }
}

function startLogs() {
  loadLogs();
  stopLogs();
  logTimer = setInterval(() => { if (document.getElementById('logAuto').checked) loadLogs(); }, 2000);
}
function stopLogs() { if (logTimer) { clearInterval(logTimer); logTimer = null; } }

document.getElementById('btnLogCopy').addEventListener('click', async () => {
  try { await navigator.clipboard.writeText(logRawCache); } catch (e) { alert('No s\'ha pogut copiar: ' + e.message); }
});
document.getElementById('btnLogDownload').addEventListener('click', () => {
  const blob = new Blob([logRawCache], { type: 'text/plain' });
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'elbola.log';
  a.click();
  URL.revokeObjectURL(a.href);
});
document.getElementById('btnLogClear').addEventListener('click', async () => {
  if (!confirm('Buidar el registre de logs?')) return;
  try { await api('/api/logs/clear', { method: 'POST' }); loadLogs(); } catch (e) { alert('Error: ' + e.message); }
});
