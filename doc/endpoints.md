# API Endpoints Reference

This document describes the REST API endpoints available in Divinus' web server.

## General Response Format

All APIs return responses in JSON format with appropriate HTTP status codes.

## Authentication

If authentication is enabled, all requests must include a basic authentication header:

```
Authorization: Basic [ENCODED_CREDENTIALS]
```

where \[ENCODED_CREDENTIALS\] is a string representing a Base64-encoded string formatted this way: `username:password`. For example, if your username was "admin", and your password "secret", the header's value would be encoded from "admin:secret" to "YWRtaW46c2VjcmV0".

## Endpoints

### System Management

#### `/api/settings`

Available when `GET /api/status` advertises `video_settings: true` (Hi3519DV500).
`GET` returns the active encoder and orientation settings. The response also
indicates whether they match the last saved configuration, whether the
configuration is on a RAM filesystem and whether writes are enabled.

```json
{"bitrate":20000,"gop":60,"mirror":false,"flip":false,"saved":true,"volatile":true,"writable":true,"error":""}
```

Send all five fields in a single `POST` to the same URL with HTTP Basic
authentication, `X-Divinus: 1` and `Content-Type: application/x-www-form-urlencoded`.
Local authentication bypass must be disabled.

```text
action=save&bitrate=20000&gop=60&mirror=false&flip=false
```

Use `action=apply` for a temporary change or `action=save` to apply and
atomically replace the active YAML. The bitrate accepts 32–100000 kbps
and the GOP accepts 1–65536 frames, subject to driver support. In QP
mode send the unchanged bitrate. Both flags
accept `true` or `false`. A successful request returns the current values.
Invalid forms return 400, missing credentials 401, and disallowed writes
403. Driver and file errors return 500 with an error message. Generic
query-string writes and commands on this backend return 501.

#### Hi3519DV500 startup and system controls

These endpoints use the same authentication and POST header as
`/api/settings`. A GET reads state. A successful Save updates the YAML.
Use `pending` to distinguish a saved startup profile from the active
stream reported by `/api/mp4`, `/api/jpeg` and `/api/mjpeg`.

| Path | POST fields |
|---|---|
| `/api/profile` | `action=save`, `sensor_mode`, `sensor_rate`, `codec`, `profile`, `mode`, `width`, `height`, `fps`, `snapshot`, `jw`, `jh`, `jq`, `preview`, `mw`, `mh`, `mfps`, `mmode`, `mrate`, `mq`, `audio`, `rate`, `gain`, `bitrate` |
| `/api/services` | `action=save`, `rtsp`, `port`, `audio_codec`, `onvif`, `mdns`, `rtsp_user`, `rtsp_pass`, `onvif_user`, `onvif_pass` |
| `/api/restart` | `action=restart` reloads the process outside a recording session and disconnects all viewers |
| `/api/time` | `action=apply&ts=...` sets Unix seconds, or `action=save&fmt=...` applies and persists a URL-encoded strftime format |

The profile reports `active_sensor_mode` and `sensor_fps` for the running
pipeline. The saved pair is `sensor_mode` (linear, bin, crop, hdr12, hdr16
or dol2) and `sensor_rate` (1–60 fps for bin and crop, 1–30 for linear and
Clear HDR, fixed at 30 for dol2). The main stream's `fps` must not exceed
`sensor_rate`. MJPEG `mfps` remains capped at 30. Older clients
may omit both fields to preserve the saved pair. Send both to change it.
During restart, retry GET after HTTP 503 until startup completes. Check
`recovery` on the confirmed profile. An empty string means no recovery.
After a failed trial, `object` identifies a missing sensor library or
symbol, `pipeline` an SDK initialization failure, `frames` a failure to
deliver two initial frames and `config` a configuration parse error.
The value clears on the next successful Media Save or normal restart.
An active recording blocks POST `/api/restart` with HTTP 400 and also
blocks a SIGHUP reload.

Send complete forms. The j and m prefixes select JPEG and MJPEG dimensions
and quality. `preview` enables MJPEG, `mrate` is its bitrate, and the final
three fields control the sample rate, gain and MP3 bitrate of the audio
input. Use `true` or `false` for enable flags. Consult [the board guide](hi3519dv500.md)
for values and hardware requirements. To preserve an existing service
account send `-` for both login fields. New usernames accept 1–31 ASCII
letters, digits, dot, underscore or hyphen. The same alphabet applies to
passwords of 12–32 characters for RTSP and 12–31 for ONVIF.

#### `/api/cmd`

Calls various integrated commands.

| Method | Parameters | Description                     |
|--------|------------|---------------------------------|
| GET    | `save`     | Saves the current configuration |
| GET    | `restart`  | Restarts the streaming service  |

**Response**
```json
{
  "code": 0  // 0 = success, !0 = error code
}
```

#### `/api/isp`

Configures ISP (image signal processor) parameters.

| Method | Parameters   | Description                |
|--------|--------------|----------------------------|
| GET    | `mirror`     | Enable/disable mirroring   |
| GET    | `flip`       | Enable/disable flipping    |
| GET    | `antiflicker`| Antiflicker in Hz (-1=off) |

**Response**
```json
{
  "mirror": false,
  "flip": false,
  "antiflicker": 60
}
```

#### `/api/status`

Gets live system status information. The `temp` string contains the SoC
temperature in degrees Celsius or `N/A` when no reading is available.

| Method | Parameters | Description                |
|--------|------------|----------------------------|
| GET    | none       | Returns system information |

**Response**
```json
{
  "chip": "GK7205V300",
  "loadavg": [0.05, 0.07, 0.06],
  "memory": "62/121MB",
  "temp": "42.0°C",
  "sensor": "imx335",
  "uptime": "7 days, 14:08:57"
}
```

#### `/api/time`

Configures or reads the real-time clock.

| Method | Parameters | Description                                |
|--------|------------|--------------------------------------------|
| GET    | `fmt`      | Time display format (used by dynamic OSDs) |
| GET    | `ts`       | Unix timestamp to set (assuming local TZ)  |

**Response**
```json
{
  "fmt": "%Y-%m-%d %H:%M:%S",
  "ts": 1716633815
}
```

### Video Configuration

#### `/api/jpeg`

Configures JPEG capture parameters.

| Method | Parameters | Description             |
|--------|------------|-------------------------|
| GET    | `width`    | Image width (px)        |
| GET    | `height`   | Image height (px)       |
| GET    | `qfactor`  | Quality factor (1-100%) |

**Response**
```json
{
  "enable": true,
  "width": 1920,
  "height": 1080,
  "qfactor": 80
}
```

#### `/api/mjpeg`

Configures the MJPEG stream.

| Method | Parameters | Description                     |
|--------|------------|---------------------------------|
| GET    | `enable`   | Enable/disable MJPEG stream     |
| GET    | `width`    | Video width (px)                |
| GET    | `height`   | Video height (px)               |
| GET    | `fps`      | Frames per second               |
| GET    | `mode`     | Compression mode (CBR, VBR, QP) |

**Response**
```json
{
  "enable": true,
  "width": 640,
  "height": 480,
  "fps": 15,
  "mode": "CBR",
  "bitrate": 1000000
}
```

#### `/api/mp4`

Configures the H.26x MP4 stream.

| Method | Parameters | Description                                |
|--------|------------|--------------------------------------------|
| GET    | `enable`   | Enable/disable MP4 stream                  |
| GET    | `width`    | Video width (px)                           |
| GET    | `height`   | Video height (px)                          |
| GET    | `fps`      | Frames per second                          |
| GET    | `bitrate`  | Bits per second                            |
| GET    | `h265`     | Use H.265 instead of H.264                 |
| GET    | `mode`     | Compression mode (CBR, VBR, QP, ABR, AVBR) |
| GET    | `profile`  | Profile (BP/BASELINE, MP/MAIN, HP/HIGH)    |

**Response**
```json
{
  "enable": true,
  "width": 1280,
  "height": 720,
  "fps": 30,
  "h265": false,
  "mode": "VBR",
  "profile": "MP",
  "bitrate": 2000000
}
```

### Audio Configuration

#### `/api/audio`

Configures the audio parameters.

| Method | Parameters | Description                   |
|--------|------------|-------------------------------|
| GET    | `enable`   | Enable/disable audio          |
| GET    | `bitrate`  | Bits per second               |
| GET    | `gain`     | Audio gain (dB amplification) |
| GET    | `srate`    | Sample rate in Hz             |

**Response**
```json
{
  "enable": true,
  "bitrate": 32000,
  "gain": 50,
  "srate": 16000
}
```

### Night Mode

#### `/api/night`

On [SIP-K585K5](hi3519dv500.md#ir-cut-and-night-mode), GET returns the
policy, active filter command (`ircut: true` means inserted), `grayscale`,
`gain_milli`, pending seconds, pulse counts and driver fault status.
With night mode enabled in YAML, send a complete URL-encoded POST using
the [same headers as video settings](#apisettings).

```text
action=apply&mode=auto&filter=follow&day_gain=4&night_gain=16&day_delay=20&night_delay=10
```

Use `apply` or `save`, `day` / `night` / `auto`, and `follow` / `in` / `out`.
Gain thresholds must satisfy 1 ≤ day < night ≤ 256, delays are 1–600
seconds. HTTP 409 means that a second pulse was requested within one
second of the last one. Wait one second before trying again.

Other platforms use the following query parameters.

| Method | Parameters     | Description               |
|--------|----------------|---------------------------|
| GET    | `enable`       | Enable/disable night mode |
| GET    | `manual`       | Manual or automatic mode  |
| GET    | `grayscale`    | Switch to grayscale       |
| GET    | `ircut`        | Control IR-Cut filter     |
| GET    | `ircut_pin1`   | GPIO pin 1 for IR-Cut     |
| GET    | `ircut_pin2`   | GPIO pin 2 for IR-Cut     |
| GET    | `irled`        | Control IR LEDs           |
| GET    | `irled_pin`    | GPIO pin for IR LEDs      |
| GET    | `irsense_pin`  | GPIO pin for IR sensor    |
| GET    | `adc_device`   | ADC device                |
| GET    | `adc_threshold`| Activation threshold      |

**Response**
```json
{
  "active": true,
  "manual": false,
  "grayscale": true,
  "ircut": true,
  "ircut_pin1": 17,
  "ircut_pin2": 18,
  "irled": true,
  "irled_pin": 20,
  "irsense_pin": 21,
  "adc_device": "/dev/adc",
  "adc_threshold": 800
}
```

### On-Screen Display (OSD)

#### `/api/osd/{id}`

With `osd_slots` in the status response, slot numbers start at zero.
On Hi3519DV500 send a complete URL-encoded POST with the same headers as
`/api/settings`. The following example changes a single text overlay.

```text
action=apply&text=Camera+1&font=UbuntuMono-Regular&posx=16&posy=16&size=32&opal=255&color=%23ffffff&outl=%23000000&thick=0
```

Set `text=` to clear the label. Use `action=save` to persist one slot.
Text is limited to 79 UTF-8 bytes. Double quotes, semicolons, number signs,
control characters and trailing spaces are disallowed in labels. Use an
installed font basename without the .ttf extension. Both colors are #RRGGBB,
quantized to five bits per component. File paths and uploads are unavailable
through this form.

The generic backends use the following interface.

Configures text or image overlays by their ID (0-9 at the moment).

| Method | Parameters | Description                                        |
|--------|------------|----------------------------------------------------|
| GET    | `text`     | Text to display (special specifiers supported)     |
| GET    | `img`      | Local image path to display (`text` must be empty) |
| GET    | `font`     | Font name to be used                               |
| GET    | `size`     | Font size (decimal in pt)                          |
| GET    | `color`    | Font color (hex format, RGB555 format)             |
| GET    | `opal`     | Opacity level (0-255)                              |
| GET    | `pos`      | Position on main stream \[x,y\]                    |
| GET    | `posx`     | X coordinate (write-only)                          |
| GET    | `posy`     | Y coordinate (write-only)                          |
| GET    | `outl`     | Outline color (hex format, RGB555 format)          |
| GET    | `thick`    | Outline thickness (0 to disable)                   |
| POST   | `file`     | Bitmap or PNG image to upload (replaces text)      |

**Response**
```json
{
  "id": 0,
  "color": "#ffff",
  "opal": 255,
  "pos": [16, 64],
  "font": "UbuntuMono-Regular",
  "size": 15.0,
  "text": "Backyard (%T)",
  "outl": "#8000",
  "thick": 0.0
}
```

### Recordings

#### `/api/record`

Manages video recording operations.

| Method | Parameters         | Description                                        |
|--------|--------------------|----------------------------------------------------|
| GET    | `continuous`       | Adjusts the operation mode to be uninterruptible   |
| GET    | `path`             | Specifies the location of the resulting files      |
| GET    | `filename`         | Sets the base output name (extension needed)       |
| GET    | `segment_duration` | Sets the maximum segment duration (seconds)        |
| GET    | `segment_size`     | Sets the maximum segment size (bytes)              |
| GET    | `start`            | Starts a new recording session                     |
| GET    | `stop`             | Stops the current recording session                |

**Response**
```json
{
  "recording": true,
  "start_time": "2025-05-08T14:30:00Z",
  "continuous": true,
  "path": "/mnt/sdcard/recordings",
  "filename": "Entrance.mp4",
  "segment_duration": 0,
  "segment_size": 10485760
}
```


## Content Streaming

### `/image.jpg`

With JPEG enabled, each GET captures a fresh image. Omitted parameters
use the configured dimensions and quality. The response includes
`Cache-Control: no-store`.

| Method | Parameters    | Description          |
|--------|---------------|----------------------|
| GET    | `width`       | Snapshot width (px)  |
| GET    | `height`      | Snapshot height (px) |
| GET    | `qfactor`     | Quality factor       |
| GET    | `color2gray`  | Convert to grayscale |

On [Hi3519DV500](hi3519dv500.md#jpeg-snapshots), width and height must be
positive and fit within the 3840 × 2160 source. Quality ranges from 1 to 99.
`gray=1` is an alias for `color2gray=1`. The server returns 400 for dimensions
or quality outside those limits, 401 for a missing login when authentication
is enabled, and 503 if capture or encoding fails.

**Response**: JPEG file

### `/mjpeg`

Continuous MJPEG stream. `/mjpg` is an alias for `/mjpeg`. Each part
has a JPEG content type and an explicit byte count. Close the connection
to stop receiving frames.

**Response**: multipart/x-mixed-replace stream

### `/api/webrtc`

Available when `GET /api/status` advertises `webrtc: true`. Use same-origin
authenticated POST with `X-Divinus: 1` and a plain text body under 4096 bytes.
The [built-in Live page](hi3519dv500.md#webrtc-preview) prefers 4K if both
the camera and the browser support it. Clients select a codec per offer.

1. Send `offer` for the H.264 preview. If status includes `webrtc_4k: true`,
   send `offer-4k` to receive the 3840 × 2160 H.265 main stream instead.
   Store the opaque `X-Divinus-Session` response header and set the response
   body as the remote SDP offer. It contains a single send-only video track
   and a local UDP candidate. The server allows two sessions in total
   and expires incomplete handshakes after about 12 seconds.
2. Create and apply a local answer. POST the original receive-only SDP
   from `createAnswer()` before adding candidates. Include
   `X-Divinus-Session` on this and subsequent requests. ICE discovers the
   browser address from its connectivity checks. When available, the
   `X-Divinus-RTP-Time` response header samples the camera PTS clock in
   this track's 90 kHz timestamp space, modulo 2³².
3. Close the peer and POST `stop` to free the session promptly. To retry
   an unsuccessful 4K startup in H.264, request a fresh `offer` without
   the previous session header.

Successful requests return 200. Malformed payloads return 400, invalid or
expired sessions 404, and capacity or offer failures 503. Do not log SDP or
session headers. See [the preview settings](hi3519dv500.md#webrtc-preview).

### `/live.m3u8`

Available when `GET /api/status` advertises `hls: true`. Returns a live
HLS media playlist for a separate H.264 preview. Resolve the initialization
segment `/hls/init.mp4` and numbered `/hls/<sequence>.m4s` fragments from
the playlist. All three resources require the same access as the Live page.
A fragment outside the retention window returns 404. The first playlist
request waits for a complete GOP and returns 503 on encoder failure.

### `/video.mp4`

Continuous MP4 video stream.

**Response**: Segmented MP4 video stream

### `/video.264` or `/video.265`

Raw H.264/H.265 stream.

**Response**: Binary data stream

### `/audio.mp3`

Continuous MP3 audio stream.

**Response**: MP3 audio stream

### `/audio.pcm`

Raw PCM audio stream.

**Response**: Uncompressed PCM audio stream

## Special Commands

### `/exit`

Gracefully stops the server.

| Method | Parameters | Description      |
|--------|------------|------------------|
| GET    | none       | Stops the server |

**Response**: Message "Closing..."

### `/`, `/index.htm` or `/index.html`

WebUI homepage.

**Response**: HTML SPA with embedded resources
