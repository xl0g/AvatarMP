# Beta: publishing builds to testers

![launcher](launcher.png) ![connecting](launcher_connecting.png)

The launcher is a server browser, as FiveM's: "Connect" on a server starts the game through Ubisoft
Connect, and the mod joins that server by itself (the launcher writes `AvatarMP/connect.txt`: host,
port, nickname; the mod reads it once at start). The window shows the launch, then "Playing", and
comes back when the game closes. It needs the Microsoft Edge WebView2 Runtime (in Windows 10/11; on
Linux/Proton testers would need it in the prefix). The page is `code/launcher/ui/index.html`, built
into the exe; opened in a browser it shows sample data (`#launching` for the launch screen).

Testers run `AvatarMPLauncher.exe`. It downloads what changed since their last run from Cloudflare R2,
puts it in their game folder (found through Ubisoft Connect, or asked once), writes the server to
connect to, then starts the game through Ubisoft Connect. The AvatarMP server runs on this PC and is
reached through a playit.gg UDP tunnel, so the home IP is never handed out.

## One-time setup

### 1. Cloudflare R2 (the files)
1. Cloudflare dashboard → R2 → create a bucket, e.g. `avatarmp-beta`.
2. Bucket → Settings → Public access → enable the **R2.dev subdomain** (or attach a custom domain).
   Note the public URL, e.g. `https://pub-xxxx.r2.dev`.
3. R2 → Manage API tokens → create a token with **Object Read & Write** on that bucket. Note the
   Access Key ID, the Secret Access Key and the account's S3 endpoint
   (`https://<account id>.r2.cloudflarestorage.com`).
4. `sudo pacman -S rclone`, then `rclone config` → new remote `r2`, type `s3`, provider
   `Cloudflare`, the key, the secret and the endpoint.

### 2. playit.gg (the game server, UDP)
Cloudflare's free tunnel carries web traffic only, not the game's UDP.
1. Install the playit agent (https://playit.gg/download, Linux build), run `playit`, sign in through
   the link it prints.
2. Add a tunnel: type **UDP**, local port **27015**. Note the public address, e.g.
   `abc-def.gl.at.ply.gg:12345`.
3. Keep `playit` running while the server runs.

### 3. Environment (e.g. in ~/.bashrc)
```bash
export AVATARMP_R2_REMOTE=r2:avatarmp-beta
export AVATARMP_UPDATE_URL=https://pub-xxxx.r2.dev
export AVATARMP_PUBLIC_SERVER="abc-def.gl.at.ply.gg 12345"
```

### 4. The update signing key
Launchers install nothing from a `manifest.txt` that does not carry a valid `manifest.sig`: an ECDSA
P-256 / SHA-256 signature (DER, as `openssl dgst -sign` writes it) by the update key, whose public half
is compiled in (`code/launcher/src/update_key.h`). The manifest's `serial` line (the publish time) may
never go back: a launcher refuses a build older than the last one it took (`manifest_serial` in its
`launcher.ini`). This holds over plain HTTP too (the LAN host has no certificate); an `https://` update
URL is checked by WinHTTP as usual.

The private key lives outside the repository, by default `~/.config/avatarmp/update_signing.pem`
(`AVATARMP_SIGNING_KEY` to use another path). `scripts/publish_beta.sh` signs with it and stops when it
is missing or is not the key in `update_key.h`. Keep a copy offline: without it, no published launcher
accepts another update. To make a key (first setup only, or to replace a lost or leaked one):
```bash
mkdir -p ~/.config/avatarmp && chmod 700 ~/.config/avatarmp
(umask 077; openssl ecparam -name prime256v1 -genkey -noout -out ~/.config/avatarmp/update_signing.pem)
# the 64 bytes X||Y to paste into code/launcher/src/update_key.h:
openssl ec -in ~/.config/avatarmp/update_signing.pem -pubout -outform DER | tail -c 64 | od -An -v -tx1
```
A new key needs a new launcher in the testers' hands: launchers built with the old key refuse
manifests signed with the new one (hand out `AvatarMPLauncher.exe` again).

### 5. Crash reports
Reports are opt-in: the launcher's Settings has "Crash reports" (off by default; "Send logs" sends
once, on demand). They go to one URL built into the launcher, never to a server of the list:
`AVATARMP_REPORT_URL` when publishing (e.g. `https://reports.example/avatarmp/report`, written to
`code/launcher/report_url.txt`), else, for an `http://` update URL, the game API on port 27015 of the
update host. User paths are replaced before sending (`C:\Users\<name>` by `%USERPROFILE%`,
`/home/<name>` by `~`, the Windows user name by `<user>`). The server keeps at most 3 reports per IP
per 10 minutes and 60 an hour in all (`features/api`); behind a TCP tunnel every report comes from the
tunnel's address, so that budget is shared. The default nickname is `Player####` (random, kept).

### 6. The server list
Edit `scripts/servers.txt` (one server per line: `host|port|api|name|description|tags`). For live
players and ping, add a playit.gg **TCP** tunnel to the server's HTTP API, served on the game port **27015** over TCP since Framework 44, and put its
address in the `api` field; the server answers `GET /avatarmp` (players, names, max).

## Publishing a build
```bash
scripts/publish_beta.sh            # builds client, proxy, launcher, then uploads
scripts/publish_beta.sh --no-build # uploads the current build
```
Only files whose content changed are uploaded (each is stored under its SHA-256). Testers get the new
build the next time they start the launcher. The first install is about 500 MB (mostly the CEF
browser the Framework UI uses); later updates are usually just `AvatarMPClient.dll`.

The manifest is signed with the update key (section 4) and uploaded after its `manifest.sig`.
Launchers released before signing (2026-12-10) do not check it; they update to the signing launcher on
their next start, which checks from then on.

Before publishing, edit `scripts/beta_notes.txt`: its lines are the launcher's "What's new".

Hand testers `https://pub-xxxx.r2.dev/AvatarMPLauncher.exe` **once**. Each run, the launcher compares
itself with the published one and replaces itself when it differs (renames itself to `.old`, puts the
new one in place, restarts; the `.old` is removed on the next start), so a new launcher never has to be
sent again. It keeps a `launcher.ini` beside itself (`url=` the update server, `game=` the game folder,
also set with its "Game folder..." link) and writes `launcher.log` (what it did, for support).

Testing without a window: `AvatarMPLauncher.exe --update-only` (exit 0 ready, 3 launcher replaced: run
again, 1 failed). `--snapshot file.bmp` draws the window with sample content.

## Notes
- Testers on Linux (Proton) also need the DLL overrides `scripts/deploy_game.sh --registry` sets
  (dinput8, d3dcompiler_47 and the C++ runtime native first; without d3dcompiler_47 the F6 panel crashes the game); Windows needs nothing.
- Multiplayer sessions never write the tester's save (`session_guard.cpp`).
- Releasing AvatarMP requires MafiaHub's written permission (Framework licence, clause 5).
