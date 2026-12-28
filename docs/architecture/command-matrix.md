# コマンド × プラットフォーム（自動生成。手で直さない）

`python3 tools/cmdmatrix/gen.py` が各シェルのソースを静的に読んで書く。
CI は `--check` で、この表と生成し直した結果が食い違えば赤にする。
設計と限界: `docs/architecture/20-architecture/command-parity.md`（inbox #4 段階0）。
✓ = 振り分けがある / — = 無い / 不可 = `tools/cmdmatrix/exceptions.txt` に理由（振り分けがあっても「できない」と答えるだけのものを含む）

| 対象 | 読んだソース | コマンド数（✓ の数） |
|---|---|---|
| x86 bare | `arch/x86/shell.c` | 61 |
| AArch64 bare | `arch/aarch64/usermain.c` | 7 |
| Linux x86_64 | `arch/linux/x86_64/usermain.c` | 59 |
| Linux aarch64 | `arch/linux/aarch64/usermain.c` | 60 |
| Android | `arch/linux/aarch64/usermain.c`（= Linux aarch64 の usermain.c） | 60 |
| Windows x86_64 | `arch/linux/x86_64/usermain.c`（= Linux x86_64 の usermain.c） | 58 |

| コマンド | x86 bare | AArch64 bare | Linux x86_64 | Linux aarch64 | Android | Windows x86_64 |
|---|---|---|---|---|---|---|
| `ai` | — | ✓ | ✓ | ✓ | ✓ | ✓ |
| `aistat` | ✓ | — | — | — | — | — |
| `ark` | 不可: 方舟の暗号の部品は getrandom が要り、v1 の置き場は hosted（ark-entry.md 3b） | 不可: 方舟の暗号の部品は getrandom が要り、v1 の置き場は hosted（ark-entry.md 3b） | ✓ | ✓ | ✓ | 不可: 方舟の暗号の部品は getrandom が要る。振り分けは usermain.c を共有するのであるが「not on Windows」と答えるだけ（ark-entry.md 3b） |
| `arp` | ✓ | ✓ | — | — | — | — |
| `autopromote` | — | — | ✓ | ✓ | ✓ | ✓ |
| `autoxport` | — | — | ✓ | ✓ | ✓ | ✓ |
| `baby` | — | — | ✓ | ✓ | ✓ | ✓ |
| `body` | — | — | ✓ | ✓ | ✓ | ✓ |
| `breathe` | — | — | ✓ | ✓ | ✓ | ✓ |
| `capacity` | — | — | ✓ | ✓ | ✓ | ✓ |
| `cat` | ✓ | — | — | — | — | — |
| `chat` | ✓ | — | — | — | — | — |
| `chatstat` | ✓ | — | — | — | — | — |
| `clear` | ✓ | — | — | — | — | — |
| `compat` | — | — | ✓ | ✓ | ✓ | ✓ |
| `cp` | ✓ | — | — | — | — | — |
| `cradle` | — | — | ✓ | ✓ | ✓ | ✓ |
| `degrade` | ✓ | — | — | — | — | — |
| `dist` | — | — | ✓ | ✓ | ✓ | ✓ |
| `dkva` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `dmn` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `dns` | ✓ | — | — | — | — | — |
| `dproc` | ✓ | — | — | — | — | — |
| `drpc` | — | — | ✓ | ✓ | ✓ | ✓ |
| `dsem` | ✓ | — | — | — | — | — |
| `dtask` | ✓ | — | — | — | — | — |
| `dtr` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `edf` | ✓ | — | — | — | — | — |
| `evolve` | ✓ | — | — | — | — | — |
| `exec` | ✓ | — | — | — | — | — |
| `exit` | — | — | ✓ | ✓ | ✓ | ✓ |
| `fed` | — | — | ✓ | ✓ | ✓ | ✓ |
| `fpu` | ✓ | — | — | — | — | — |
| `ga` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `genome` | — | — | ✓ | ✓ | ✓ | ✓ |
| `guard` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `handoff` | — | — | ✓ | ✓ | ✓ | ✓ |
| `heal` | ✓ | — | — | — | — | — |
| `heartbeat` | — | — | ✓ | ✓ | ✓ | ✓ |
| `help` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `hrw` | — | — | ✓ | ✓ | ✓ | ✓ |
| `http` | ✓ | — | — | — | — | — |
| `infer` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `intero` | — | — | ✓ | ✓ | ✓ | ✓ |
| `join` | — | — | ✓ | ✓ | ✓ | ✓ |
| `kdds` | — | — | ✓ | ✓ | ✓ | ✓ |
| `kdemo` | — | — | ✓ | ✓ | ✓ | ✓ |
| `kill` | ✓ | — | — | — | — | — |
| `kload` | ✓ | — | — | — | — | — |
| `kpush` | ✓ | — | — | — | — | — |
| `leave` | — | — | ✓ | ✓ | ✓ | ✓ |
| `llm` | — | — | ✓ | ✓ | ✓ | ✓ |
| `ls` | ✓ | — | — | — | — | — |
| `map` | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `mem` | ✓ | — | — | — | — | — |
| `memstat` | ✓ | — | — | — | — | — |
| `mesh` | ✓ | — | — | — | — | — |
| `mind` | — | — | ✓ | ✓ | ✓ | ✓ |
| `mkdir` | ✓ | — | — | — | — | — |
| `moe` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `mount` | ✓ | — | — | — | — | — |
| `mv` | ✓ | — | — | — | — | — |
| `net` | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `nodes` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `organ` | — | — | ✓ | ✓ | ✓ | ✓ |
| `perm` | — | — | ✓ | ✓ | ✓ | ✓ |
| `persist` | ✓ | — | — | — | — | — |
| `pfs` | — | — | ✓ | ✓ | ✓ | ✓ |
| `ping` | ✓ | — | — | — | — | — |
| `place` | — | — | ✓ | ✓ | ✓ | ✓ |
| `protect` | — | — | ✓ | ✓ | ✓ | ✓ |
| `ps` | ✓ | — | — | — | — | — |
| `r3` | — | — | ✓ | ✓ | ✓ | ✓ |
| `raft` | ✓ | ✓ | — | — | — | — |
| `reflex` | — | — | ✓ | ✓ | ✓ | ✓ |
| `region` | — | — | ✓ | ✓ | ✓ | ✓ |
| `replica` | ✓ | — | — | — | — | — |
| `rgnpub` | — | — | ✓ | ✓ | ✓ | ✓ |
| `ring3` | ✓ | — | — | — | — | — |
| `rm` | ✓ | — | — | — | — | — |
| `rx` | — | ✓ | ✓ | ✓ | ✓ | ✓ |
| `seed` | — | — | ✓ | ✓ | ✓ | ✓ |
| `self` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `selfc` | — | — | ✓ | ✓ | ✓ | ✓ |
| `sensor` | ✓ | — | — | — | — | — |
| `sfs` | ✓ | — | — | — | — | — |
| `sign` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `snf` | — | — | ✓ | ✓ | ✓ | ✓ |
| `spawn` | ✓ | — | — | — | — | — |
| `spawn-stat` | ✓ | — | — | — | — | — |
| `ss6live` | — | — | ✓ | ✓ | ✓ | ✓ |
| `status` | ✓ | — | — | — | — | — |
| `stop` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `student` | — | — | ✓ | ✓ | ✓ | ✓ |
| `survival` | — | — | ✓ | ✓ | ✓ | ✓ |
| `swimtest` | — | — | ✓ | ✓ | ✓ | ✓ |
| `tcbchurn` | — | — | — | ✓ | ✓ | — |
| `tkconf` | — | — | ✓ | ✓ | ✓ | ✓ |
| `topic` | ✓ | — | — | — | — | — |
| `udp` | ✓ | — | — | — | — | — |
| `umount` | ✓ | — | — | — | — | — |
| `ver` | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `vital` | ✓ | — | — | — | — | — |
| `world` | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `write` | ✓ | — | — | — | — | — |
