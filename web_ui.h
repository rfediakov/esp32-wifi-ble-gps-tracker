#pragma once

#include <Arduino.h>

static const char WEB_UI[] PROGMEM = R"HTML(
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>ESP32 Field Logger</title>
  <style>
    :root {
      color-scheme: light;
      font-family: system-ui, -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
      color: #172033;
      background: #f2f5fa;
    }
    * { box-sizing: border-box; }
    body { margin: 0; }
    header {
      background: #162b49;
      color: white;
      padding: 18px max(20px, calc((100% - 1120px) / 2));
      display: flex;
      align-items: center;
      justify-content: space-between;
      gap: 16px;
    }
    header h1 { margin: 0; font-size: 1.25rem; }
    main { max-width: 1120px; margin: 22px auto; padding: 0 16px 32px; }
    .status { color: #d7e5f7; font-size: .9rem; }
    .cards { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 12px; }
    .card, section {
      background: white;
      border: 1px solid #dce3ed;
      border-radius: 12px;
      box-shadow: 0 2px 8px #1c31500a;
    }
    .card { padding: 16px; min-height: 105px; }
    .card h2 { margin: 0 0 8px; font-size: .85rem; color: #64748b; text-transform: uppercase; }
    .value { font-size: 1.05rem; font-weight: 650; overflow-wrap: anywhere; }
    .subtle { color: #64748b; font-size: .88rem; margin-top: 4px; }
    section { padding: 16px; margin-top: 14px; }
    section h2 { margin: 0 0 12px; font-size: 1.05rem; }
    .actions { display: flex; flex-wrap: wrap; gap: 9px; margin-top: 14px; }
    button {
      appearance: none; border: 0; border-radius: 8px; padding: 10px 14px;
      font: inherit; font-weight: 650; background: #24599a; color: white; cursor: pointer;
    }
    button.secondary { background: #e8edf5; color: #25364e; }
    button.danger { background: #a63b3b; }
    button:disabled { opacity: .55; cursor: wait; }
    #map {
      display: block; width: 100%; height: auto; min-height: 220px;
      background: #f8fafc; border: 1px solid #e1e7ef; border-radius: 8px;
    }
    .legend { color: #64748b; font-size: .85rem; margin: 8px 0 0; }
    .table-wrap { overflow-x: auto; }
    table { border-collapse: collapse; width: 100%; font-size: .9rem; }
    th, td { padding: 9px 8px; text-align: left; border-bottom: 1px solid #e8edf3; white-space: nowrap; }
    th { color: #64748b; font-size: .78rem; text-transform: uppercase; }
    .notice { color: #526078; font-size: .9rem; line-height: 1.5; }
    .error { color: #b42318; }
    @media (max-width: 700px) {
      .cards { grid-template-columns: 1fr; }
      header { align-items: flex-start; flex-direction: column; }
      .card { min-height: auto; }
    }
  </style>
</head>
<body>
  <header>
    <h1>ESP32 Field Logger</h1>
    <div id="connection" class="status">Connecting to logger…</div>
  </header>
  <main>
    <div class="cards">
      <article class="card">
        <h2>GPS</h2>
        <div id="gps" class="value">Waiting for data</div>
        <div id="gps-detail" class="subtle">A fix is needed for map points</div>
      </article>
      <article class="card">
        <h2>Passive scan</h2>
        <div id="scan" class="value">Stopped</div>
        <div id="counts" class="subtle">No observations yet</div>
      </article>
      <article class="card">
        <h2>Nearby devices</h2>
        <div id="authorized" class="value">All nearby</div>
        <div class="subtle">Every Wi-Fi access point and BLE advertiser</div>
      </article>
    </div>

    <section>
      <h2>Logger controls</h2>
      <div class="notice">The ESP32 scans passively and records every nearby Wi-Fi access point and BLE advertiser. It does not join networks or connect to BLE devices.</div>
      <div class="actions">
        <button id="toggle">Start scanning</button>
        <button id="json" class="secondary">Export JSON</button>
        <button id="csv" class="secondary">Export CSV</button>
        <button id="clear" class="danger">Clear saved data</button>
      </div>
      <div id="message" class="subtle" role="status">Records are saved in this browser using IndexedDB.</div>
    </section>

    <section>
      <h2>GPS observation plot</h2>
      <svg id="map" viewBox="0 0 900 360" role="img" aria-label="Offline plot of observations by GPS coordinates"></svg>
      <p class="legend">Offline coordinate plot (not a street map). Export data for use in a mapping application.</p>
    </section>

    <section>
      <h2>Recent observations</h2>
      <div class="table-wrap">
        <table>
          <thead><tr><th>Time</th><th>Source</th><th>Device</th><th>RSSI</th><th>Coordinates</th></tr></thead>
          <tbody id="rows"><tr><td colspan="5">No observations saved yet.</td></tr></tbody>
        </table>
      </div>
    </section>

    <section>
      <h2>Local storage and privacy</h2>
      <p class="notice">This logger Wi-Fi network is open: anyone nearby can connect, view observations, start/stop scans, or clear the device buffer. Use it only in a physically controlled place. The browser stores observations on this device only; browser data may be removed by browser settings. No cloud service or external map tiles are used. Each observation stores the advertised name and address. The same device is recorded at most once every 30 seconds.</p>
    </section>
  </main>
  <script>
    'use strict';
    const DB_NAME = 'esp32-field-logger';
    const STORE = 'observations';
    let db;
    let running = false;
    let pollTimer;

    function openDatabase() {
      return new Promise((resolve, reject) => {
        const request = indexedDB.open(DB_NAME, 1);
        request.onupgradeneeded = () => {
          const database = request.result;
          if (!database.objectStoreNames.contains(STORE)) {
            database.createObjectStore(STORE, { keyPath: 'key' });
          }
        };
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
      });
    }

    function saveBatch(sessionId, records) {
      return new Promise((resolve, reject) => {
        const tx = db.transaction(STORE, 'readwrite');
        const store = tx.objectStore(STORE);
        for (const record of records) {
          store.put({ ...record, sessionId, key: `${sessionId}:${record.id}` });
        }
        tx.oncomplete = resolve;
        tx.onerror = () => reject(tx.error);
        tx.onabort = () => reject(tx.error || new Error('Storage transaction aborted'));
      });
    }

    function loadAll() {
      return new Promise((resolve, reject) => {
        const request = db.transaction(STORE, 'readonly').objectStore(STORE).getAll();
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
      });
    }

    function deleteAll() {
      return new Promise((resolve, reject) => {
        const tx = db.transaction(STORE, 'readwrite');
        tx.objectStore(STORE).clear();
        tx.oncomplete = resolve;
        tx.onerror = () => reject(tx.error);
      });
    }

    function setText(id, text) {
      document.getElementById(id).textContent = text;
    }

    function showError(error) {
      setText('message', error.message || String(error));
      document.getElementById('message').classList.add('error');
    }

    function fmtCoord(lat, lon) {
      if (lat === null || lon === null || !Number.isFinite(lat) || !Number.isFinite(lon)) return 'No GPS fix';
      return `${Number(lat).toFixed(5)}, ${Number(lon).toFixed(5)}`;
    }

    function fmtTime(record) {
      if (record.utc) return record.utc;
      return `uptime ${(record.uptimeMs / 1000).toFixed(1)}s`;
    }

    async function render() {
      const records = (await loadAll()).sort((a, b) =>
        a.sessionId.localeCompare(b.sessionId) || a.id - b.id
      );
      renderRows(records.slice(-100).reverse());
      renderPlot(records.slice(-600));
      setText('counts', `${records.length} saved in this browser`);
    }

    function renderRows(records) {
      const body = document.getElementById('rows');
      body.replaceChildren();
      if (!records.length) {
        const row = body.insertRow();
        const cell = row.insertCell();
        cell.colSpan = 5;
        cell.textContent = 'No observations saved yet.';
        return;
      }
      for (const record of records) {
        const row = body.insertRow();
        for (const value of [
          fmtTime(record),
          record.source,
          record.label,
          `${record.rssi} dBm`,
          fmtCoord(record.latitude, record.longitude)
        ]) {
          row.insertCell().textContent = value;
        }
      }
    }

    function renderPlot(records) {
      const svg = document.getElementById('map');
      svg.replaceChildren();
      const ns = 'http://www.w3.org/2000/svg';
      const points = records.filter(r =>
        Number.isFinite(r.latitude) && Number.isFinite(r.longitude)
      );
      if (!points.length) {
        const text = document.createElementNS(ns, 'text');
        text.setAttribute('x', '450');
        text.setAttribute('y', '180');
        text.setAttribute('text-anchor', 'middle');
        text.setAttribute('fill', '#64748b');
        text.textContent = 'Waiting for observations with a fresh GPS fix';
        svg.append(text);
        return;
      }
      const lats = points.map(p => p.latitude);
      const lons = points.map(p => p.longitude);
      const minLat = Math.min(...lats), maxLat = Math.max(...lats);
      const minLon = Math.min(...lons), maxLon = Math.max(...lons);
      const latSpan = Math.max(maxLat - minLat, 0.0001);
      const lonSpan = Math.max(maxLon - minLon, 0.0001);
      for (const point of points) {
        const circle = document.createElementNS(ns, 'circle');
        const x = 35 + ((point.longitude - minLon) / lonSpan) * 830;
        const y = 25 + ((maxLat - point.latitude) / latSpan) * 310;
        circle.setAttribute('cx', String(x));
        circle.setAttribute('cy', String(y));
        circle.setAttribute('r', '6');
        circle.setAttribute('fill', point.source === 'wifi' ? '#2563eb' : '#16a36a');
        circle.setAttribute('stroke', '#fff');
        circle.setAttribute('stroke-width', '2');
        const title = document.createElementNS(ns, 'title');
        title.textContent = `${point.label} — ${fmtTime(point)} — ${fmtCoord(point.latitude, point.longitude)}`;
        circle.append(title);
        svg.append(circle);
      }
    }

    async function poll() {
      try {
        const response = await fetch('/api/state', { cache: 'no-store' });
        if (!response.ok) throw new Error(`Logger returned HTTP ${response.status}`);
        const state = await response.json();
        running = Boolean(state.running);
        setText('connection', `Connected · ${state.apName}`);
        setText('gps', state.gps.fix ? 'Fix available' : (state.gps.data ? 'Waiting for fix' : 'No GPS data'));
        setText('gps-detail', state.gps.fix
          ? `${fmtCoord(state.gps.latitude, state.gps.longitude)} · ${state.gps.satellites} satellites`
          : `${state.gps.satellites} satellites · ${state.gps.ageMs === null ? 'no valid fix yet' : `${state.gps.ageMs} ms since last fix`}`);
        setText('scan', running ? 'Scanning' : 'Stopped');
        document.getElementById('toggle').textContent = running ? 'Stop scanning' : 'Start scanning';
        await saveBatch(state.sessionId, state.records);
        await render();
        setText(
          'counts',
          `Wi-Fi ${state.wifiCount} · BLE ${state.bleCount} · ${state.records.length} in device buffer · ${state.droppedObservations} dropped`
        );
        setText(
          'message',
          `Connected. ${state.scanFailures} scan failures reported; observations are saved in this browser.`
        );
        document.getElementById('message').classList.remove('error');
      } catch (error) {
        setText('connection', 'Disconnected');
        setText('message', `${error.message}. Connect to the logger Wi-Fi and reload this page.`);
        document.getElementById('message').classList.add('error');
      }
    }

    async function download(format) {
      const records = await loadAll();
      if (format === 'json') {
        const blob = new Blob([JSON.stringify(records, null, 2)], { type: 'application/json' });
        saveBlob(blob, 'field-observations.json');
        return;
      }
      const fields = ['sessionId', 'id', 'utc', 'source', 'label', 'rssi', 'latitude', 'longitude'];
      const quote = value => {
        let text = value == null ? '' : String(value);
        if (/^[=+@-]/.test(text)) text = `'${text}`;
        return `"${text.replaceAll('"', '""')}"`;
      };
      const csv = [fields.map(quote).join(',')];
      for (const record of records) csv.push(fields.map(key => quote(record[key])).join(','));
      saveBlob(new Blob([csv.join('\r\n')], { type: 'text/csv' }), 'field-observations.csv');
    }

    function saveBlob(blob, filename) {
      const link = document.createElement('a');
      const url = URL.createObjectURL(blob);
      link.href = url;
      link.download = filename;
      link.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    }

    document.getElementById('toggle').addEventListener('click', async () => {
      try {
        const body = new URLSearchParams({ enabled: running ? '0' : '1' });
        const response = await fetch('/api/logging', { method: 'POST', body });
        if (!response.ok) {
          const result = await response.json();
          throw new Error(result.message || `Could not change scan state (HTTP ${response.status}).`);
        }
        await poll();
      } catch (error) {
        showError(error);
      }
    });
    document.getElementById('json').addEventListener('click', () => download('json').catch(showError));
    document.getElementById('csv').addEventListener('click', () => download('csv').catch(showError));
    document.getElementById('clear').addEventListener('click', async () => {
      if (!confirm('Delete observations from this browser and the logger’s temporary buffer?')) return;
      try {
        const response = await fetch('/api/clear', { method: 'POST' });
        if (!response.ok) throw new Error(`Logger returned HTTP ${response.status}`);
        await deleteAll();
        await render();
        setText('message', 'Saved observations and the logger buffer were cleared.');
      } catch (error) {
        showError(error);
      }
    });

    (async () => {
      try {
        db = await openDatabase();
        await poll();
        pollTimer = setInterval(poll, 1500);
      } catch (error) {
        setText('message', `Could not open browser storage: ${error.message}`);
        document.getElementById('message').classList.add('error');
      }
    })();
  </script>
</body>
</html>
)HTML";
