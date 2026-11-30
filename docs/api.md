# The local API

Spatia can answer your own programs and devices on your computer or your home network: a script, a stream deck, a
Discord bot, a button box made with an ESP32. They can switch your avatar's emotions, toggles and choices, move its
sliders and puppets, set its own `params` (which its scripts read), read how it is set, and chat. Whatever they set
is what everyone in the world sees, as if you had set it from the menu.

It is **off** until you turn it on.

## Turning it on

**Settings > API**:

- **Turn on the local API.**
- **Who may call it**: *this computer only* (it listens on `127.0.0.1`), or *this computer and the local network*
  (it listens on every address of this computer, and answers only private ones: `10.x`, `172.16-31.x`, `192.168.x`,
  `169.254.x` and this computer. It never answers the internet, even where your router would let it through).
- **Port**: `27790` unless you change it.
- **Token**: made the first time you turn it on. **Every request needs it.** Copy it with **Copy it**. **A new token**
  makes another one, and the old one stops working at once.

The window shows the address it answers on. For the local network, use your computer's address on it (Linux:
`ip -4 addr`; Windows: `ipconfig`), for example `http://192.168.1.20:27790/api/v1`.

### Keeping it safe

- The token is a password: anyone on your network who has it can change your avatar and chat as you. Make a new one
  if it was ever shown somewhere.
- The token is also why a web page open in your browser can't use the API: it can send requests to your computer,
  but it doesn't know the token.
- "This computer only" is the safest. Choose the local network only for a device that needs it.
- It is plain HTTP (no TLS): on your own home network only, never over the internet (don't forward its port).

## Requests

`http://<address>:<port>/api/v1/...`. The token goes in a header:

```
Authorization: Bearer <token>
```

or, for a device that can only fetch a URL, in the query: `?token=<token>`.

What is sent can be a JSON body (`POST`, `Content-Type: application/json`) or the query string (`GET` or `POST`):
`{"name": "Happy", "on": true}` and `?name=Happy&on=true` are the same. Names are as the avatar's menu shows them
(the `avatar.json` names), with their case.

Every answer is JSON with `"ok": true` or `"ok": false` and an `"error"`:

| Status | Means |
|---|---|
| 200 | done |
| 400 | the request is wrong: a value missing or out of range |
| 401 | no token, or the wrong one |
| 403 | called from an address that isn't private |
| 404 | no such endpoint, or nothing of that name on the avatar |
| 409 | not now: no character is being played (on the characters' screen), or not in a world (chat) |
| 503 | the game didn't answer within 3 s (loading something huge) |

A request is answered between two frames (usually within 20 ms). Requests are at most 16 KB.

## Endpoints

### `GET /api/v1`

What the API is and its endpoints: `{"game": "Spatia", "version": "...", "api": 1, "endpoints": [...]}`.

### `GET /api/v1/status`

Where the player is:

```json
{"ok": true, "page": "world",
 "character": {"name": "Davy", "avatar": "fox.avatar", "uuid": "1697..."},
 "world": {"instance": "Davy's instance", "players": 3, "host": true, "joined": true}}
```

`page` is `characters`, `play` (the Play menu) or `world`. `character` is there once one is chosen; `world` while in one.

### `GET /api/v1/avatar`

Everything of the avatar's menu, as it is now:

```json
{"ok": true, "avatar": "fox.avatar",
 "toggles": [{"name": "Hat", "on": false, "emotion": false, "group": ""},
             {"name": "Blush", "on": true, "emotion": true, "group": ""}],
 "choices": [{"name": "Shirt design", "options": ["Plain", "..."], "value": 33, "chosen": "Stripes"}],
 "sliders": [{"name": "Hue", "value": 0.0}],
 "puppets": [{"name": "Ears", "x": 0.0, "y": 0.0, "right": "Bent right ear", "left": "Bent left ear", "up": "Straight", "down": "Bent ears"}],
 "params":  [{"name": "wave", "value": 0.0}]}
```

### `GET /api/v1/emotions`

The emotions alone (toggles with `"expression": true`): `{"ok": true, "emotions": [{"name": "Happy", "on": false, ...}]}`.

### `POST /api/v1/emotion`

`{"name": "Happy", "on": true}`: one emotion on or off. `on` may be `true` / `false`, `1` / `0`, `"on"` / `"off"`,
or `"toggle"` (left out: toggled). Answer: `{"ok": true, "name": "Happy", "on": true}`.

### `POST /api/v1/emotions/clear`

Every emotion off.

### `POST /api/v1/avatar/toggle`

`{"name": "Hat", "on": "toggle"}`: any toggle (emotions too), as `emotion`. A toggle in a group switches the others
of its group off, as in the menu.

### `POST /api/v1/avatar/choice`

`{"name": "Shirt design", "value": "Stripes"}`: an option, by its name or its number (from 0).
Answer: `{"ok": true, "name": "Shirt design", "value": 33, "chosen": "Stripes"}`.

### `POST /api/v1/avatar/slider`

`{"name": "Hue", "value": 0.5}`: 0 .. 1.

### `POST /api/v1/avatar/puppet`

`{"name": "Eyes", "x": 0.7, "y": 0}`: a puppet's pad, -1 .. 1 each way (x right, y up). Either may be left out (kept).

### `POST /api/v1/avatar/param`

`{"name": "wave", "value": 1}`: one of the avatar's own `params` (0 .. 1). See *Driving an avatar's scripts* below.

### `POST /api/v1/chat`

`{"text": "brb"}`: says it in the world's chat (1 .. 500 characters; in a world only).

## Examples

### curl

```sh
T=0123...cdef                     # your token (Settings > API > Copy it)
U=http://127.0.0.1:27790/api/v1

curl -H "Authorization: Bearer $T" $U/avatar
curl -H "Authorization: Bearer $T" -d '{"name":"Blush","on":true}' $U/emotion
curl "$U/emotion?name=Happy&on=toggle&token=$T"
curl -H "Authorization: Bearer $T" -d '{"name":"Shirt design","value":"Plain"}' $U/avatar/choice
curl -H "Authorization: Bearer $T" -d '{"name":"Ears","x":0,"y":-1}' $U/avatar/puppet
curl -H "Authorization: Bearer $T" -X POST $U/emotions/clear
```

### Python

```python
import requests

TOKEN = "0123...cdef"
API = "http://127.0.0.1:27790/api/v1"
H = {"Authorization": f"Bearer {TOKEN}"}

def emotion(name, on=True):
    r = requests.post(f"{API}/emotion", json={"name": name, "on": on}, headers=H, timeout=3)
    return r.json()

print(requests.get(f"{API}/emotions", headers=H).json())
emotion("Happy")
emotion("Blush", "toggle")
```

### An ESP32 with buttons

A box of buttons by your bed: each one switches an emotion. Turn on *this computer and the local network*, and put
your computer's address and the token in.

```cpp
// Arduino (ESP32): each button between its pin and GND switches an emotion on Spatia
#include <WiFi.h>
#include <HTTPClient.h>

const char* WIFI_NAME = "your-wifi";
const char* WIFI_PASS = "your-password";
const char* API   = "http://192.168.1.20:27790/api/v1";   // your computer's address, and the port
const char* TOKEN = "0123...cdef";                        // Settings > API

struct Button { int pin; const char* emotion; bool was; };
Button buttons[] = { {12, "Happy", true}, {13, "Blush", true}, {14, "Sleepy", true} };

void call(const String& path, const String& body) {
  HTTPClient http;
  http.begin(String(API) + path);
  http.addHeader("Authorization", String("Bearer ") + TOKEN);
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(body);
  Serial.printf("%s -> %d %s\n", path.c_str(), code, http.getString().c_str());
  http.end();
}

void setup() {
  Serial.begin(115200);
  for (auto& b : buttons) pinMode(b.pin, INPUT_PULLUP);
  WiFi.begin(WIFI_NAME, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) delay(250);
}

void loop() {
  for (auto& b : buttons) {
    bool up = digitalRead(b.pin);
    if (b.was && !up)   // pressed
      call("/emotion", String("{\"name\":\"") + b.emotion + "\",\"on\":\"toggle\"}");
    b.was = up;
  }
  delay(20);
}
```

A device that can only fetch a URL (a smart button, a bookmark) can use the GET form:
`http://192.168.1.20:27790/api/v1/emotion?name=Happy&on=toggle&token=0123...cdef`.

## Driving an avatar's scripts

An avatar's scripts run on every player's machine. They see its menu (`avatar.toggle`, `avatar.slider`,
`avatar.choice`) and its own `params`, which everyone has as its player sets them. So what the API sets, the scripts
react to everywhere.

`params` are values of the avatar's own, not shown in its menu. They work like VRChat's expression parameters:
`avatar.json`:

```json
"params": [ { "name": "wave", "default": 0 }, { "name": "heartRate", "default": 0 } ],
"scripts": [ "wave.js" ]
```

`wave.js`:

```js
// waves the right arm while "wave" is up; the ears perk with the heart rate
function update() {
  const w = avatar.param("wave");
  if (w > 0) avatar.turn("UpperArm.R", 0, 0, 1, w * Math.sin(avatar.time * 8) * 30);
  avatar.turn("Ear.L", 1, 0, 0, -avatar.param("heartRate") * 20);
  avatar.turn("Ear.R", 1, 0, 0, -avatar.param("heartRate") * 20);
}
```

Then your program sets them:

```sh
curl -H "Authorization: Bearer $T" -d '{"name":"wave","value":1}' $U/avatar/param
curl -H "Authorization: Bearer $T" -d '{"name":"heartRate","value":0.6}' $U/avatar/param   # (from a heart-rate strap)
```

An avatar has up to 32 `params`, each 0 .. 1 (sent as a byte: 256 steps). They are sent with its menu, when they
change: a value changing every frame is fine, but it is seen by the others a little later than by you.

## What the API can't do

- It acts only on **your** character's avatar, and only while one is being played.
- It can't move you, look about, pick things up or use other players' things.
- It can't change settings, host, join or leave.
- Its changes are the avatar's menu: an avatar the host shows as the default one (too big, its own avatars
  forbidden) has no menu to change.
