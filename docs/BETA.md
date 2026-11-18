# Beta: publishing builds to testers

![launcher](launcher.png)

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

## Publishing a build
```bash
scripts/publish_beta.sh            # builds client, proxy, launcher, then uploads
scripts/publish_beta.sh --no-build # uploads the current build
```
Only files whose content changed are uploaded (each is stored under its SHA-256). Testers get the new
build the next time they start the launcher. The first install is about 500 MB (mostly the CEF
browser the Framework UI uses); later updates are usually just `AvatarMPClient.dll`.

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
  (dinput8 and the C++ runtime native first); Windows needs nothing.
- Multiplayer sessions never write the tester's save (`session_guard.cpp`).
- Releasing AvatarMP requires MafiaHub's written permission (Framework licence, clause 5).
