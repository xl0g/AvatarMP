# Live console

Testing a hypothesis on the running game without a build or a relaunch (`code/client/src/core/live_console.{h,cpp}`).

Command files dropped in `AvatarMP/console/in/*.cmd` are picked up every 100 ms, run in order, and logged to `AvatarMP/console.log`. `tools/live/console.sh` sends them and prints the output:

```sh
tools/live/console.sh help
tools/live/console.sh chars 's block c0 11'
tools/live/console.sh < test.txt          # one command per line
```

- A line starting with `s ` runs on the game's server thread, after its tick. Use it for anything that touches server agents (`me`, `cN`): writing blocks, calling server functions.
- Every other line runs on the client main thread.
- One queue keeps the order across both threads.
- `wait <ms>` pauses the queue.
- `clear` empties it.

## Names

| name | value |
|---|---|
| `base` | afop.exe image base |
| `local` | our client agent (chain from 0x149ADB058) |
| `wo` | the server world owner (last tick) |
| `me` | our agent on the game's server, `[[[wo+0x60]+0x10]+0xA0]` |
| `cN` / `rN` / `pN` | remote character N: server agent / replica on this client / player id |

Expressions:
- `+ - *` on hex (`0x..`) and decimal numbers;
- `[x]` is the qword at x;
- `(x)` groups;
- `0x14xxxxxxx` literals are Ghidra addresses, rebased to where the game is loaded;
- `let name expr` names a value.

## Commands

- `p`: print a value.
- `r`, `rq`, `ri`, `rf`, `rb`: read memory.
- `w`, `wq`, `wi`, `wf`: write memory.
- `call` / `callf <fn> args`: call a game function and print rax / xmm0.
  - Up to 8 arguments: an expression, `f:1.5` or `d:1.5`.
  - Every argument goes as a variadic double, so the callee finds it in the integer and the xmm register of its position, and on the stack past the fourth.
  - Exceptions are caught.
- `blocks <agent>`: list the agent's state blocks.
- `block <agent> <id>`: show one block's fields.
- `blockw <agent> <id> <field#> <byte offset> <hex>`: write one field, then set the dirty byte and call MarkDirty 0x14090A9B0 on its node, as the game's writers do.
- `cfg <agent>`: NPC config name.
- `chars`: remote characters.
- `trace <set> [filter…]` / `untrace`: the call tracer.
- `loop <n> <ms> <cmd>`: repeat a command.
- `run <name>`: run `AvatarMP/console/<name>.txt`.
- `echo`.

## Example: does the server rider stay seated if…

```
chars
s block c0 11
s blockw c0 11 <field> 0 01000000
wait 2000
s block c0 11
```
