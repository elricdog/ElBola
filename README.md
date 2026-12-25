# ElBola

Assistent de veu per a ESP32-S3 (board `jarvis-ball` / Spotpear ESP32-S3 1.28 BOX,
pantalla GC9A01, codec ES8311) amb web embeguda, pipeline STT + LLM + TTS via
endpoint OpenAI-compatible i sistema MCP amb plugins.

## Estat (verificat en viu)

| Fase | Estat |
|---|---|
| 1 — Config / web | ✅ Hotspot + STA + mDNS, config NVS, endpoint per defecte |
| 2a — Xat + LLM + tools + TTS | ✅ Streaming SSE, sessions persistents, function-calling, TTS WAV |
| 2b — Àudio full-duplex | ✅ ES8311 + I2S 24 kHz estèreo (mic + referència DAC), AEC adaptatiu NLMS de 256 taps, `voice/speak` i `voice/listen` (gravació → STT → xat → TTS), guarda d'eco per energia + barge-in |
| 3 — Pantalla | ✅ GC9A01 240×240 + LVGL: cara reactiva, rellotge (SNTP), bateria, WiFi, teleprompter |
| Tàctil | ✅ CST816D (I2C1): toc curt = torn de veu (sessió «veu»). Chip_id 0x00 en repòs; taps pendents de prova física |
| 4 — Gestor de fitxers | ✅ CRUD, editor, vista prèvia, pujada, tools LLM |
| 5 — Servidor MCP | ✅ `POST /mcp` (initialize, tools/list, tools/call) |
| 6 — Plugins iframe | ✅ Descoberta per manifest, pestanyes iframe, pont postMessage |
| 8 — OTA GitHub | ✅ Comprovació de releases, `esp_https_ota` amb rollback |
| SD (TF) | ⏳ Codi llest (SDMMC 1-bit, fallback SPIFFS), pins del BOX per confirmar amb l'esquema |

## Endpoint per defecte

`https://serveria.smi2000.net:9090/` · model `qwen` · STT `whisper-1` (`ca`) ·
TTS veu catalana `omni-dona`. La clau API **no** es guarda al repo: introduïu-la
una vegada des de la web (Configuració) i es desa a NVS.

> **Nota TLS:** el dispositiu es connecta directament per HTTPS (sense relé
> ni PC). El terminador de l'endpoint només accepta TLS 1.2 i envia la
> cadena completa (~4,7 KB), així que el firmware força TLS 1.2, usa un
> buffer de registre de 8192 bytes i alloca mbedtls a PSRAM
> (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`). La cadena de confiança
> (`main/server_ca.pem`) inclou full + ZeroSSL + Sectigo R46 + arrel
> pública USERTrust.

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
- `GET|POST /api/sessions`, `GET|DELETE /api/sessions/*`, `POST /api/chat` (SSE)
- `POST /api/tts`, `POST /api/stt`, `GET /api/llm/health`, `GET /api/time`
- `POST /api/voice/speak`, `POST /api/voice/listen`, `GET /api/audio/status`
- `GET /api/files`, `GET /api/files/raw`, `POST /api/files/write|mkdir|rename|delete|upload`
- `POST /mcp` (JSON-RPC), `GET /api/plugins`, `GET /plugins/<id>/<fitxer>`
- `GET /api/ota/status`, `POST /api/ota/update`
- `GET /api/sd/status` (TF card; quan està muntada, fitxers i plugins van a `/sdcard`). Probe SDMMC en tasca de fons: candidats segurs {17,21,18}, {38,39,40}, {39,40,41} i permutacions — la targeta no respon a cap (els pins 27–36 pengen el driver i 22–25 no existeixen al QFN56). Pendent: esquema/pins reals de la ranura TF del BOX (possiblement mode SPI).
- `GET /api/touch/status` (tàctil CST816D: ready + taps)

## Notes de hardware

- Pins del board: `main/board_config.h` (Spotpear ESP32-S3 1.28 BOX).
- L'ordre d'inicialització importa (RAM interna ~190 KB): àudio →
  pantalla → WiFi → web → SD. La tasca httpd usa stack intern (l'accés a
  flash afirma amb stacks a PSRAM) i la config es serveix des d'una cache RAM.
- TF: pins actuals CLK=17, CMD=21, D0=18 (de la guia DualEye); el BOX pot
  usar altres pins — pendent de confirmar amb l'esquema.
