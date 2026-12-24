# ElBola

Assistent de veu per a ESP32-S3 (board `jarvis-ball`, pantalla GC9A01, codec ES8311)
amb web embeguda, pipeline STT + LLM + TTS via endpoint OpenAI-compatible i
sistema MCP amb plugins.

## Estat

- **Punt 7 (BLE a la web)** — implementat: escaneig BLE, connexió, descobriment
  GATT i configuració des de la web. L'ESP32-S3 només té Bluetooth LE: no hi ha
  Bluetooth Classic (A2DP/HFP); LE Audio queda pendent de validació.
- Fases següents: 1 (config/web), 2 (conversa full-duplex AEC + barge-in),
  3 (cara/teleprompter), 4 (xat + gestor de fitxers), 5 (MCP), 6 (plugins),
  8 (OTA des de GitHub Releases).

## Endpoint per defecte

`https://serveria.smi2000.net:9090/` · model `qwen` · STT `whisper-1` (`ca`) ·
TTS veu catalana `omni-dona`. La clau API **no** es guarda al repo: introduïu-la
una vegada des de la web (Configuració) i es desa a NVS.

## Compilar i flashejar

Requereix ESP-IDF v5.3.2 i Python 3.12:

```bat
C:\esp\v5.3.2\export.bat
cd C:\Work\IA\ElBola
idf.py set-target esp32s3
idf.py build
idf.py -p COM4 flash monitor
```

Sense WiFi configurat, el dispositiu crea el hotspot `ElBola-XXXX`
(contrasenya `elbola123`, IP `192.168.4.1`). Amb WiFi configurat des de la web,
es connecta en mode STA i respon també a `http://elbola.local/`.

## API BLE

- `GET /api/ble/status` — estat, adreça pròpia, connexió, suport LE/Classic
- `GET /api/ble/devices` — dispositius escanejats
- `POST /api/ble/scan` `{duration_ms}` / `POST /api/ble/stop_scan`
- `POST /api/ble/connect` `{address}` / `POST /api/ble/disconnect`
- `GET /api/ble/services` — serveis i característiques GATT del dispositiu connectat
- `GET|POST /api/config` — WiFi, endpoint i configuració BLE
