# AvatarMP

A multiplayer mod for Avatar: Frontiers of Pandora, built on the MafiaHub Framework (MafiaNet networking, JavaScript resources), with the same client and server model as MafiaMP.

Early work: see [docs/STATUS.md](docs/STATUS.md) for what exists, what the game puts in the way and the next steps.

## Layout

- `code/client` – `AvatarMPClient.dll`, loaded into the game; starts the Framework client on the game's D3D12 swap chain
- `code/proxy` – `dinput8.dll`, placed next to `afop.exe`, that loads the client
- `code/server` – `AvatarMPServer`, the Framework server (Windows and Linux)
- `code/shared` – what the client and the server share (version, RPC identifiers)
- `resources` – JavaScript resources run by the server and its clients

## Building (Linux host)

```sh
./scripts/build_linux_server.sh                                  # builds/linux/bin/AvatarMPServer
./scripts/build_windows_container.sh image                       # once: the MSVC/Wine builder image
./scripts/build_windows_container.sh AvatarMPClient Release      # builds/build-prod-64/bin
./scripts/build_windows_container.sh AvatarMPProxy Release
```

The Windows builds expect `_external/msvc-wine` and a Framework checkout in `_external/framework`, as in MafiaMP.

## Running

1. Run the server: `./scripts/run_server.sh`.
2. Copy `dinput8.dll` next to `afop.exe`, and put the contents of `builds/build-prod-64/bin` in an `AvatarMP` folder beside it, or write the folder's path in `avatarmp_path.txt` next to `dinput8.dll`.
3. Start the game. The client log is written to `AvatarMP/logs`.

## Licence

The MafiaHub Framework's licence permits its use only with MafiaHub's written permission (see [docs/STATUS.md](docs/STATUS.md#licence)).
