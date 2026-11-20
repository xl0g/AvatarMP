# AFOP model and animation viewer

A local viewer for Avatar: Frontiers of Pandora models and animations exported with
[Hunter](https://dtzxporter.com/tools/hunter) (dtzxporter, v2.2.9) in the Cast format.

Local use only. Exported assets stay in `_external/` (never committed) and must not be
redistributed. Hunter only reads the installed game; the game folder is never modified.

## Run

```sh
tools/viewer/run_viewer.sh                 # server + its own Chromium app window
tools/viewer/run_viewer.sh --no-window     # server only, open http://127.0.0.1:8765/
```

The server (`server.py`, Python stdlib, 127.0.0.1 only) serves `web/` and every `.cast` file under
`_external/viewer-out/` (override with `VIEWER_ASSETS=`, port with `VIEWER_PORT=`).

- Models are grouped (Player, NPCs & characters, Creatures & mounts, Gear & outfits) with a search
  box; click a group header to fold it. Lists are virtualised, so tens of thousands of files are fine.
- Click a model to show it. Ctrl+click adds more models to the scene: body + head + gear pieces.
  Bones of added models that also exist in the first model follow it, so heads and gear stay attached.
- The animation list then shows only animations compatible with the selected model set, sorted by
  match score (shown as a percentage), with its own search box and a "show all" toggle.
  Score = max(share of the animation's nodes found in the models, share of the model bones driven
  by the animation when at least 20 match). The second term covers mount clips (`dir_*`, `ban_*`),
  which carry the mount rig plus a rider rig. Threshold 60%. Animations with fewer than 8 matching
  bones (prop clips) only count through the second term.
- The server keeps a bone-name index of every `.cast` file in `_external/viewer-out/index.json`
  (bone names for models, curve node names for animations, interned and deduplicated). It is
  updated incrementally (mtime/size) at start-up, on Rescan and at most every 30 s while the list is
  refreshed; about 500 files/s.
- Play/Pause (Space), timeline scrub, ←/→ step one frame, speed, loop, F frames the model.
- Toggles: skeleton, wireframe, grid, mesh, In place (drops horizontal root motion), Bind pose.
- URL parameters for direct links: `?model=<path>&model=<path>&anim=<path>&t=<frame>&skel=1&inplace=0&dir=x,y,z`
  (paths relative to `viewer-out`, e.g. `models/blue/baked/characterart/player/body/male/p_body_01_m/p_body_01_m.cast`).

## Cast loader (`web/cast.js`)

Implements the [Cast spec](https://github.com/dtzxporter/cast): node tree + typed properties.

- Models: skeleton (local position/rotation/scale, parent index), meshes (positions, normals, UV0,
  faces, weights). Up to 8–12 influences per vertex are reduced to the 4 strongest (three.js limit)
  and renormalised. Linear skinning is used even when the file asks for dual-quaternion.
  Hunter exports are Z-up in centimetres; the viewer converts to Y-up metres.
- Animations: `rq` (slerp), `tx/ty/tz`, `sx/sy/sz` (linear), modes `absolute`, `relative`, and
  `additive` (treated as relative), `CurveModeOverride` on a bone and its descendants.
- Mount clips (`dir_*`, `ban_*`) contain two rigs whose bone names overlap (the mount and a Na'vi
  rig: both have `C_pelvis`, `C_spine_01`, ...). For duplicated curves the loader keeps the one whose
  first key is closest to the model's rest pose. Without this, the direhorse collapses.
- Materials: flat colour per material. Hunter did not write texture files for these models, so
  nothing is textured yet (the loader will pick up `File` nodes if a later export has them).

three.js r169 is vendored in `web/vendor/three` (MIT, see its LICENSE).

## Exporting more assets with Hunter

Hunter lives in `_external/hunter/app/hunter.exe` with its own Wine prefix `_external/hunter/prefix`
(native Wayland driver, Liberation fonts copied in so the UI has text). Settings
(`prefix/drive_c/users/$USER/AppData/Roaming/DTZxPorter/GameTools/config/hunter.dat`): export
directory `Z:\home\x0g\Documents\AvatarMP\_external\viewer-out`, models Cast only, animations Cast,
sounds not loaded. Hunter has no command line; it is a GUI.

Manual click list:

1. `tools/viewer/hunter/hunterctl.sh start` (or run `wine hunter.exe` in that prefix yourself under
   `systemd-run --user --scope -p MemoryMax=8G`).
2. Load File → pick `<AFOP>/rogue/sdf/pc/data/sdf.sdftoc`. About 30 s, ~266,000 assets, ~2 GB RAM.
3. Type in the search box (substring match on the full path). Useful terms:
   - `male/p_body_01_m/p_body_01_m`, `female/p_body_01_f/p_body_01_f` (bodies, 420–424 bones)
   - `male/p_head_01_m/p_head_01_m` (heads, 899 bones, start at `C_spine_03`)
   - `g_rnf_torso_base_02_m`, `g_rnf_waist_base_02_m`, `g_rnf_arm_base_02_m` (gear, `_f` = female)
   - `wildlife/direhorse/wildlife_direhorse` → pick the Model row `wildlife_direhorse` (159 bones).
     `wildlife_direhorse_01` has only 3 bones (static).
   - `wl_banshee_01` (ikran, 472 bones), `g_m_banshee_harness_01` (ikran gear)
   - Animations are flat names under `blue/baked/snowdrop/animation/`:
     `tpp_st_idle_01`, `tpp_st_walk_fw0_01`, `tpp_st_run_fw0_01`, `tpp_st_sprint_fw0_01` (player
     locomotion), `tpp_mt_dir_*` / `tpp_mt_ban_*` (rider on direhorse / ikran), `dir_*` (direhorse:
     `dir_canter_fw_01`, `dir_gallop_fw_01`), `ban_*` (ikran: `ban_fly_glide_01`, `ban_fly_slow_01`,
     `ban_fly_hover_01`), `nvi_*` (NPC Na'vi).
4. Click a row (Shift+click for a range), then Export Selected. Files land in
   `viewer-out/models/...` and `viewer-out/animations/...`; press Rescan in the viewer.

A full list of asset names (no types) is in `_external/hunter/assetlist.txt`
(`hunterctl.sh dumplist <file>` regenerates it: select all rows, Ctrl+C, read the Wine clipboard).

### Scripted export (`hunter/hunterctl.sh`)

`hunterctl.sh` drives the GUI without touching the real mouse: it puts Hunter on a headless
Hyprland output and injects input through `winput.exe` (built from `hunter/winput.c` with
`zig cc -target x86_64-windows-gnu`), which uses `SendInput` inside the Wine prefix.

```sh
H=tools/viewer/hunter/hunterctl.sh
$H start; sleep 10; $H load; sleep 40
$H export "animation/tpp_st_idle_01"          # first result row
$H export "wildlife/direhorse/wildlife_direhorse" 7   # row 7 of the results
$H shot check                                 # screenshot of the headless output
$H stop
```

Row numbers depend on the search results, so check with `shot` first. Coordinates assume the
1900x1036 window placed by `start`.

### Bulk export (`hunter/batch_export.py`)

Exports every character, creature, mount, NPC and gear model (`characterart/`, `dlc_shared/gear|character/`,
`dlc_shared_year2/art/character/`, ~1,400) and every animation (`*/baked/snowdrop/animation/`,
~22,800). Hunter must run with only Load Models + Load Animations ticked (no images/materials/sounds),
then `_external/hunter/assetlist_models_anims.txt` holds the names (`hunterctl.sh dumplist`).

```sh
python3 tools/viewer/hunter/batch_export.py --plan     # batches (search substrings) and counts
setsid -f python3 tools/viewer/hunter/batch_export.py  # resumable; log in _external/viewer-out/export.log
```

Batches already on disk are skipped, so re-running resumes. It stops when free disk drops under
40 GiB or `viewer-out` exceeds 55 GiB (`--min-free-gb`, `--max-gb`). Names that never appeared are
written to `viewer-out/export_missing.txt`. Measured sizes: gameplay clips ~1.5 MB, cutscene clips
~3–5 MB, so the full set is about 45 GB.

Typing note: `winput utype` sends key-down-only Unicode events; sending down+up makes Hunter type
every character twice.

## Limits

- No textures (flat colours). Linear instead of dual-quaternion skinning, 4 influences per vertex.
- Rider clips (`tpp_mt_*`) play on the Na'vi in place; there is no "rider on mount" attachment yet.
- Additive curve mode is approximated as relative.
- The duplicate-curve choice for mount clips is a heuristic (closest to rest pose).
