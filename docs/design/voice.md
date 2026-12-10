# Proximity voice chat

Players hear each other by distance, panned by where they stand relative to the camera. Built
2026-12-10 on the Framework's voice (`voice/`, Framework 44): **not yet run in game** (see "Not
tested yet").

## Who does what

| Part | Where | What |
|---|---|---|
| Relay and routing | Framework (`Voice::VoiceServer`, always on) | Forwards Opus frames (40 kbit/s, 20 ms) from a talker to the players within their range, by each player's avatar position and virtual world. The server never decodes. |
| Rules | `code/server/src/features/voice/voice_module.cpp` | Applies server.json "mod" (below): the ranges to the relay; with `voice: false`, mutes every player on the relay. Logs talking edges (debug). |
| Capture, playback, mixer | Framework (`Voice::VoiceClient`, always on) | Microphone and speakers through miniaudio (WASAPI on Windows, so winepulse under Proton), Opus, jitter buffer, distance fade and constant-power panning, 6 audible talkers at once (nearest first). Remote players' positions come from their replicated avatars (`PlayerEntity::position`). |
| Listener, key, settings, UI | `code/client/src/features/voice/voice_service.cpp` | Every frame: the listener (the game camera's position and axes from `Game::CameraMatrices`, our character's position for the distance), the push-to-talk key, the server's rules, the player's settings (`AvatarMP/voice.json`), F8's Voice tab, the speaker icons. |

The listener: `CameraMatrices` gives the world-to-view matrix (row vectors, docs/re/camera.md); its
inverse's rows are the camera's right, up, forward and position (y up, D3D view space). `right` is
published explicitly, so the mixer does not depend on the world's handedness. Distance is measured
from our character (`attenuationPosition`), not the third-person camera a few metres behind it.

## Server: server.json "mod"

| Field | Default | Sent to clients | Meaning |
|---|---|---|---|
| `voice` | `true` | yes | Voice chat on. Off: the clients close their voice session, and the relay mutes every player in case one does not. |
| `voice_mode` | `"any"` | yes | `any` (the player chooses), `push_to_talk` (a held key only), `voice_activity` (open mic only). Enforced by the client (the server cannot tell the two apart). |
| `voice_range` | `30` | yes | Metres a normal voice carries; it fades to silence there. |
| `voice_whisper_range` | `5` | no (the Framework sends the ranges itself) | Metres a whisper carries (at most `voice_range`). |
| `voice_shout_range` | `60` | no | Metres a shout carries (at least `voice_range`, at most the players' streaming range, 400). |

The server log says `Voice: on (whisper 5 m, normal 30 m, shout 60 m, mode any)` at start. Scripts
have the Framework's `Voice` global (mute, deafen, per-player range and tier) and the
`playerVoiceStart` / `playerVoiceStop` / `playerVoiceTierChange` events.

## Client

- **Push-to-talk: N** by default (held; 150 ms release tail). Rebind in F8 > Voice ("Push-to-talk
  key: ... (change)", then press a key or mouse button 3-5; Esc cancels). AvatarMP itself uses F5-F8,
  F10, T, Enter and W/E/R in the world editor; N is not one of the game's default bindings we know
  of (if it is on your layout, rebind). The key is ignored while a text field (chat, menus) has the
  keyboard and while the game window is not in front.
- **Voice activity**: the microphone opens when its level passes the threshold (F8 > Voice, a yellow
  line on the mic level bar) and stays open 300 ms after it falls back.
- F8 > **Voice** tab: voice on/off, mode, key, release delay, input device, mic level (live: green
  while the voice goes out), voice activity threshold, noise suppression (RNNoise), voice volume
  (0-2), how far our voice carries (whisper / normal / shout). Saved in `AvatarMP/voice.json`.
- Nothing goes out while our character is not in the world (menus, loading).
- **Indicators**: a speaker icon left of a player's name while we hear them (more waves: louder tier),
  and ours at the bottom left while we talk (and shortly after a tier change).
- The client scripts get `voiceStart` / `voiceStop` for the local player (Framework events), and the
  Framework's client `Voice` global.
- Output is the system's default playback device (the Framework has no output device choice).

## Proton / Wine: the microphone

Under Proton the game's WASAPI goes to Wine's `winepulse.drv`, which talks to PulseAudio, or to
PipeWire through `pipewire-pulse` (the usual case on current distributions). Nothing to install.

- **Which microphone**: "System default" in F8 > Voice follows the PulseAudio/PipeWire default
  source. Set it with your desktop's sound settings, `pavucontrol` (Input Devices, the green tick), or
  `pactl set-default-source <name>` (`pactl list short sources` lists them). Or pick a device in the
  F8 list: the names are the sources' descriptions. Do not pick a "Monitor of ..." source (that is
  what the speakers play).
- The list fills when it is opened; a microphone plugged in later shows the next time.
- **No level on the bar**: check the source is not muted and that the game's stream appears under
  `pavucontrol` > Recording while connected (the microphone opens with the voice session, so only
  online). Flatpak Steam needs the PulseAudio socket (granted by default).
- Logs: `trace.log` has `voice: ...` lines (settings, server rules, mode, key, talking edges); the
  Framework logs "Voice client unavailable" if its voice client did not start.

## Testing with two players

1. Server: defaults are fine (`voice` on, range 30 m). Start it, check the `Voice: on ...` log line.
2. Two clients (two PCs: never two game instances on one licence), both in the world and within 30 m.
3. Each opens F8 > Voice: speak, the mic level bar moves; hold N, it turns green.
4. Holding N on A: B hears A, and sees the speaker icon left of A's name; A sees its own icon bottom
   left. Walk apart: A fades out and is silent past 30 m. Turn the camera: A pans left/right.
5. Set `voice_mode` to `voice_activity` on the server and reconnect: the F8 mode is locked to it.
   Set `voice` to `false`: F8 says the server has no voice chat, and nothing is heard.

## Not tested yet

Everything above is built (client and server compile) but has not been run in game: the panning
direction (a sign error would swap left and right), the distance fade with the camera and character
positions, the microphone through Wine, and that N is free in the game.
