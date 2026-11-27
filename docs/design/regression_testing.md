# Regression testing

Status: written 2026-11-25. The comparison and a whole `git bisect run` were tried with stand-ins for the game, the server and the builds; not yet run against the game.

`scripts/test_session.sh` drives one game session through its phases and sums the observer-side checks (`core/checks.h`, `AvatarMP/checks.log`) per phase. A FAIL alone says little: some checks fail a little on good builds too. What catches a regression (remote characters standing idle while they slide, say) is a comparison with a session of a known-good commit, the **baseline**.

## What a session writes

`builds/test-sessions/<stamp>/`:

- `summary.txt`: the commit tested (`git rev-parse --short HEAD`, `-dirty` when the tree has changes), the table, the calibration lines, then the REGRESSIONS section.
- `summary.json`: `commit`, `phases` (phase → check → `pass`, `fail`, `worst`), `exceptions` (phase → count), `regressions` (one line each), `baseline` (its commit and path).
- `checks.log`, `phases.tsv`, `calltrace.log`: this session's part of the game's files.

## Regressions

Against the baseline (`--baseline DIR|FILE`, by default `tests/baseline/summary.json`), for the phases both sessions ran:

| Regression | Rule |
|---|---|
| A check broke | it passed in the baseline (no failure), it fails now |
| A check got much worse | its failures reach both twice and 10 more than the baseline's |
| A check stopped running | it ran in the baseline, it did not now (the feature is off, or the game crashed) |
| New exceptions | more than 2 above the baseline's in a phase |

Some checks guard bugs already fixed and **must pass whatever the baseline says** (`MUST_PASS` in `test_session.sh`): a failure, or no line of them in their phase, is a regression even without a baseline. Phase `walk` replays a real walk (`tests/recordings/walk.rec`) beside us: `replica.walk` (the replica's on-foot block follows the character's, within 2 m), `replica.place` and `replica.shown`. Remote players slid in idle for days because no phase walked (docs/re/native/replication.md 6.4). Every fixed bug gets such a phase and must-pass check in the same commit as its fix.

The phases replay their recordings **where they were made** and take us beside them (`tp`, `play_at` in `test_session.sh`): a replay moved beside us (`rec play ... here`) keeps its old heights, the ground under the mount no longer fits, and the game's ground alignment tilted the mount nose down, which looked like a riding sync bug (2026-11-27). The start points of `tests/recordings/*.rec` are at the top of the phases; a new recording needs its own.

The thresholds are at the top of the comparison in `test_session.sh`. The script exits 1 on regressions, 0 otherwise (also without a baseline), 2 when something is not set up (server, game folder, baseline, an unknown phase), 3 when the game did not reach the world within `--timeout`, and 4 when the commit cannot run the test: a phase the baseline has checks for ran none, or the server refused a test command (an older commit without checks.log, a recording or the test endpoint).

## Saving a baseline

On a commit known to be good, with its client deployed and its server running:

```sh
git checkout <good commit>
scripts/test_session.sh --save-baseline             # all phases; start the game when it waits
git add tests/baseline/summary.json                 # commit it on the branch you work on
```

`--save-baseline` copies the session's `summary.json` to `tests/baseline/`, with its commit inside. It holds only the phases that session ran: save it from a session of every phase you will compare. Take it from a clean tree (the commit then has no `-dirty`). Run a good commit twice to see how much the counts move between sessions before trusting the thresholds.

## Bisecting

`scripts/bisect_step.sh [phase...]` is one `git bisect run` step: it builds the client in the container (`build_windows_container.sh AvatarMPClient`, then `AvatarMPProxy`), deploys it (`deploy_game.sh`), rebuilds and restarts the server when `code/server`, `code/shared`, `resources` or the CMake files changed since it last built it, starts the game, runs `test_session.sh` on the phases against the baseline, and closes the game. Its exit codes:

| Code | Meaning |
|---|---|
| 0 | good: no regression |
| 1 | bad: regressions |
| 125 | skip: the client or server did not build, the deploy failed, the server did not answer, the game did not reach the world within `AVATARMP_WORLD_TIMEOUT` (300 s), the commit cannot run the test (session exit 4), the session broke |
| 128 | stop the bisect: no baseline, an unknown phase, a build configuration other than Release, Ubisoft Connect is not running, the game could not be started |

Older commits have neither these scripts nor the baseline, so copy them out of the checkouts the bisect makes first. Then bisect from that copy:

```sh
scripts/bisect_step.sh --prepare     # copies bisect_step.sh, test_session.sh, the baseline to .git/avatarmp-bisect/
git bisect start BAD GOOD
git bisect run .git/avatarmp-bisect/bisect_step.sh spawn ride
git bisect reset
```

When every commit in the range already has these scripts and a baseline, `git bisect run scripts/bisect_step.sh spawn ride` works too. The copy is still better, as it keeps the test the same at every step.

Each step takes about 5 minutes: an incremental client build, the game's start up to the world (1 to 2 minutes), and the phases (`spawn` 23 s, `ride` 57 s, all phases about 4 minutes). Pick the phases of the check that regressed. A range of 30 commits needs about 5 steps.

Before starting:

- Ubisoft Connect running from Heroic. The game is started as `scripts/launch_second_instance.sh` does, in Ubisoft Connect's prefix with Heroic's Proton environment, or with `AVATARMP_START_GAME` (a command run with `bash -c`).
- The game joins the local server by itself (`AvatarMP/connect.txt`, or the last server it joined).
- The DLL overrides already set (`deploy_game.sh --registry` once).
- No game of your own running: the step closes any `afop.exe`, since the core (`AvatarMPClient.dll`) is only read at the game's start. It also stops a running `AvatarMPServer` when it has to rebuild it.

Environment: `AVATARMP_GAME_DIR`, `AVATARMP_PREFIX`, `AVATARMP_PROTON` (as `deploy_game.sh`), `AVATARMP_API`, `AVATARMP_BASELINE`, `AVATARMP_BUILD_CONFIG` (Release), `AVATARMP_WORLD_TIMEOUT`, `AVATARMP_START_GAME`. Each step logs to `builds/bisect/<commit>-<stamp>/`: `build.log`, `deploy.log`, `server_build.log`, `server.log`, `game.log`, and the session in `session/`.

A game that crashes during the session stops its checks, so the step counts it bad (checks that stopped running). If crashes are flaky in the range, look at the step's `session/summary.txt` before trusting a bad.
