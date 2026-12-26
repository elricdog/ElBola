# ElBola

Assistent de veu autònom per a **ESP32-S3** (board `jarvis-ball`, equivalent al
Spotpear ESP32-S3 1.28 BOX): pantalla rodona GC9A01 240×240, codec ES8311,
tàctil CST816D i botó BOOT. Inclou web embeguda, pipeline **STT + LLM + TTS**
contra un endpoint OpenAI-compatible, sessions compartides entre web i veu,
sistema **MCP + plugins** i actualitzacions **OTA** des de GitHub Releases.

El dispositiu es connecta **directament per HTTPS** a l'endpoint: no cal PC,
ni relé, ni cap servei intermedi.

## Funcions (verificades en viu)

| Mòdul | Estat |
|---|---|
| Web embeguda | ✅ Hotspot + STA + mDNS (`elbola.local`), tauler, xat, fitxers, plugins i configuració |
| WiFi múltiple | ✅ Fins a 4 xarxes guardades a NVS, escaneig proper, auto-connexió a la més forta visible, combobox a la web (funciona des del hotspot i des de WiFi) |
| Xat + LLM | ✅ Streaming SSE, sessions persistents, function-calling (estat del dispositiu, fitxers, plugins); panell **Ajuda** desplegable que explica cada control i apartat de la pàgina |
| Veu (full-duplex) | ✅ ES8311 + I2S 24 kHz mono: gravació → STT → xat → TTS, VAD amb parada per silenci, barge-in per energia, AEC adaptable amb interruptor (`/api/audio/aec`) |
| Veu des del maquinari | ✅ Botó BOOT i tàctil CST816D: toc curt = torn de veu, segon toc = atura, mentre parla = atura la reproducció |
| Pantalla | ✅ Cara pixel-robot reactiva (ulls, pupil·les, boca), rellotge + data (SNTP), widget WiFi (barres + dBm) i widget bateria (barres, colors, càrrega) |
| Micro-expressions Idle | ✅ Pampallada simple/doble, guiñada, entremig, mirada i somriure breu amb temps aleatoris |
| LED d'estat | ✅ LED GPIO48 amb patrons PWM per estat: respiració (idle), pols ràpid (escoltant), radar (pensant), brillantor variable (parlant) |
| Configuració al dispositiu | ✅ Toc al widget de bateria o pulsació llarga de BOOT: Aparença (pixel / ull HAL / emoticones), Background (llis / pluja / neu / focs), Info WiFi, Info Dispositiu; preferències a NVS |
| Teleprompter | ✅ Text reconegut i parlat a la pantalla |
| Bateria | ✅ ADC amb mitjana de 16 mostres + EMA + calibració eFuse + corba Li-ion (estable, sense oscil·lacions) |
| Gestor de fitxers | ✅ CRUD, editor, vista prèvia, pujada, tools LLM (spi `webdata`) |
| Servidor MCP | ✅ `POST /mcp` (initialize, tools/list, tools/call) |
| Plugins iframe | ✅ Descoberta per manifest, pestanyes iframe, pont postMessage ↔ MCP |
| OTA GitHub | ✅ Comprovació de releases, `esp_https_ota` amb rollback; workflow de build + release a `.github/workflows/build.yml` |
| Logs via web | ✅ Anell de 256 línies a PSRAM hookat a `esp_log`; pàgina **Logs** amb colors per nivell, auto-refresc, copiar al porta-retalls i descarregar `.log` (`/api/logs`, `/api/logs/raw`, `/api/logs/clear`) |
| SD (TF) | ⏳ Codi llest (SDMMC 1-bit, fallback SPIFFS); els pins reals de la ranura del BOX estan pendents de l'esquema |

## Endpoint per defecte

`https://serveria.smi2000.net:9090/` (**sense `/v1`**: el client afegeix
`/v1/chat/completions`, `/v1/audio/speech`, `/v1/audio/transcriptions`).
Model `qwen`, STT `whisper-1` (`language=ca`), TTS veu catalana `omni-dona`.
La clau API **no** es guarda al repo: s'introdueix una vegada des de la web
(Configuració) i es desa a NVS.

> **Nota TLS:** el terminador de l'endpoint només accepta **TLS 1.2** i envia
> la cadena completa (~4,7 KB). El firmware força TLS 1.2, usa un buffer de
> registre de **8192 bytes** (4096 és massa petit; 16384 no cap a la heap
> interna) i alloca mbedtls a **PSRAM** (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`).
> La cadena de confiança (`main/server_ca.pem`) inclou full + ZeroSSL +
> Sectigo R46 + arrel pública USERTrust (sense l'arrel, la verificació falla).

## Compilar i flashejar

Requereix **ESP-IDF v5.3.2** i **Python 3.12** (la 3.15 trenca la instal·lació;
`build.bat` ja fixa el PATH):

```bat
build.bat          :: compilació
build.bat flash    :: compila i flasheja (COM4)
build.bat monitor  :: monitor sèrie
build.bat all      :: build + flash + monitor
```

Sense WiFi configurat, el dispositiu crea el hotspot `ElBola-XXXX`
(contrasenya `elbola123`, IP `192.168.4.1`). Amb xarxes guardades, es
connecta en mode STA i respon a `http://elbola.local/`.

## API

- `GET /api/health`, `GET /api/device/info`, `GET /api/state`
- `GET /api/config`, `POST /api/config`
- `GET /api/wifi/scan`, `GET|POST /api/wifi/networks`, `POST /api/wifi/networks/delete`
- `GET|POST /api/sessions`, `GET|DELETE /api/sessions/*`, `POST /api/chat` (SSE)
- `POST /api/tts`, `POST /api/stt`, `GET /api/llm/health`, `GET /api/time`
- `POST /api/voice/speak`, `POST /api/voice/speak_async`, `POST /api/voice/listen`
- `GET /api/audio/status`, `POST /api/audio/aec`
- `GET /api/display/screenshot` (BMP), `GET /api/touch/status`, `POST /api/touch/tap`
- `GET /api/files`, `GET /api/files/raw`, `POST /api/files/write|mkdir|rename|delete|upload`
- `POST /mcp` (JSON-RPC), `GET /api/plugins`, `GET /plugins/<id>/<fitxer>`
- `GET /api/ota/status`, `POST /api/ota/update`
- `GET /api/sd/status` (TF card; quan està muntada, fitxers i plugins van a `/sdcard`)

## Notes de hardware

- Pins del board: `main/board_config.h` (Spotpear ESP32-S3 1.28 BOX).
- L'ordre d'inicialització importa (RAM interna ~190 KB): àudio → pantalla →
  WiFi → web. La tasca httpd usa stack intern (l'accés a flash afirma amb
  stacks a PSRAM) i la config es serveix des d'una cache RAM.
- Mbedtls alloca a PSRAM; els buffers LVGL de la pantalla van a memòria
  interna (DMA).
- TF: els pins provats no responen; el BOX pot usar altres pins o mode SPI —
  pendent de confirmar amb l'esquema. El probe no ha de tocar GPIO38 (RST de
  la pantalla) ni GPIO41 (càrrega de la bateria).
- Bluetooth LE no està implementat en aquesta versió: l'ESP32-S3 no té
  Bluetooth Classic (auriculars A2DP/HFP requereixen mòdul extern) i LE Audio
  no està suportat a ESP-IDF 5.3/NimBLE.

## Repo i OTA

`https://github.com/elricdog/ElBola` · releases amb `elbola.bin`,
`version.json` (SHA-256) i `elbola.bin.sha256`.

Per publicar una versió nova: puja el tag (`git tag v0.3.0 && git push origin
v0.3.0`) — el workflow `.github/workflows/build.yml` compila el firmware i
publica la release amb l'asset `elbola.bin`. El dispositiu consulta
`/api/ota/status` (GitHub latest) i, si hi ha versió nova, s'actualitza amb
`esp_https_ota` (rollback automàtic si falla).
