# ElBola

Assistent de veu per a ESP32-S3 (board `jarvis-ball`, pantalla GC9A01, codec ES8311)
amb web embeguda, pipeline STT + LLM + TTS via endpoint OpenAI-compatible i
sistema MCP amb plugins.

## Estat (verificat en viu)

| Fase | Estat |
|---|---|
| 7 — BLE a la web | ✅ Escaneig (17-23 dispositius), connexió, descobriment GATT |
| 1 — Config / web | ✅ Hotspot + STA + mDNS, config NVS, endpoint per defecte |
| 2a — Xat + LLM + tools + TTS | ✅ Streaming SSE, sessions persistents, function-calling (dispositiu, BLE, fitxers, plugins), TTS WAV |
| 4 — Gestor de fitxers | ✅ CRUD, editor, vista prèvia, pujada, tools LLM |
| 5 — Servidor MCP | ✅ `POST /mcp` (initialize, tools/list, tools/call) |
| 6 — Plugins iframe | ✅ Descoberta per manifest, pestanyes iframe, pont postMessage |
| 8 — OTA GitHub | ✅ Comprovació de releases, `esp_https_ota` amb rollback |
| 2b — Àudio full-duplex (AEC, barge-in) | ⏸️ Pendent del pinout del board |
| 3 — Pantalla (cara, teleprompter) | ⏸️ Pendent del pinout del board |

## Endpoint per defecte

`https://serveria.smi2000.net:9090/` · model `qwen` · STT `whisper-1` (`ca`) ·
TTS veu catalana `omni-dona`. La clau API **no** es guarda al repo: introduïu-la
una vegada des de la web (Configuració) i es desa a NVS.

> **Nota TLS:** el terminador TLS de l'endpoint rebutja el ClientHello de
> mbedtls (peer close_notify). Per això hi ha un relé opcional
> (`tools/relay.py`, HTTP pla en LAN → HTTPS) i el dispositiu accepta
> endpoints `http://`. Amb el relé en marxa a `192.168.1.155:9091`, poseu
> `http://192.168.1.155:9091/` com a URL base.

## Compilar i flashejar

Requereix ESP-IDF v5.3.2 i Python 3.12:

```bat
build.bat
build.bat flash
```

Sense WiFi configurat, el dispositiu crea el hotspot `ElBola-XXXX`
(contrasenya `elbola123`, IP `192.168.4.1`). Amb WiFi configurat des de la web,
es connecta en mode STA i respon també a `http://elbola.local/`.

## API

- `GET /api/health`, `GET /api/device/info`, `GET /api/config`, `POST /api/config`
- `GET /api/ble/status|devices|services`, `POST /api/ble/scan|stop_scan|connect|disconnect`
- `GET|POST /api/sessions`, `GET|DELETE /api/sessions/*`, `POST /api/chat` (SSE)
- `POST /api/tts`, `POST /api/stt`, `GET /api/llm/health`, `GET /api/time`
- `GET /api/files`, `GET /api/files/raw`, `POST /api/files/write|mkdir|rename|delete|upload`
- `POST /mcp` (JSON-RPC), `GET /api/plugins`, `GET /plugins/<id>/<fitxer>`
- `GET /api/ota/status`, `POST /api/ota/update`
