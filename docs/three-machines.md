# 3 台の実機でつなぐ — P0「1 台で教えたことに、2 台が答える」

> **現在地（2026-12-27）**: 実機ではまだ通していません。通したのは、1 台の Linux の中で 3 つ動かす予行だけです（`tests/host/run_three_p0.py`）。
> 予行では、2 番を Windows 版の `p-kernel.exe` に替えても合格しました（2 回）。ただし Linux の上で Windows の真似をする wine での話で、本物の Windows で起動した記録はまだありません。

ROADMAP 1-9 の最初の段です。Linux の PC・Windows の PC・Android のスマホを、同じ家の Wi-Fi でつなぎます。
PC で言葉を 1 つ教えて、残りの 2 台が答えるかを見ます。スマホのアプリと Windows の exe が手元にあれば、30 分ほどの見込みです（予行からの見積もりで、実機では測っていません）。

## 合格の線（実機で測る前に決めた）

| | 見ること | 線 |
|---|---|---|
| V0 | どの台も落ちず、起動は 1 回 | ログに落ちた跡が無い |
| V1 | 互いに見える | 教える前に、PC 2 台の `nodes` でほかの 2 台が ALIVE・往復 50 ms 以下。最後も ALIVE |
| V2 | 教える前は知らない | 2 台とも、覚えた事実としては答えない |
| V3 | 教えたら答える | 2 台とも `yellow`、割合 75 % 以上、教えたのは 1 番だと言う |
| N | つながなければ答えない（陰性） | 中継を動かさずに同じことをすると、PC 2 台の `nodes` にほかの台が出ず、2 台は事実を持たない |

50 ms は、教えが届く範囲（region）の線です。Wi-Fi が混んで超えると、教えは届きません。
最後の `nodes` に往復の線が無いのは、覚えた直後の台は計算で忙しく、返事が遅れるからです（予行で 111 ms）。

## 用意

- **番号**: Linux の PC = `1`（教える役）、Windows = `2`、スマホ = `3`。同じ番号を 2 台に付けない。
- **Linux の PC**: `make -C boot/linux_x86_64` と `make -C relay`。Wi-Fi 側の IP を控える（例 `192.168.1.20`）。UDP と TCP の 7777 を、家の中からだけ通す。
- **Windows の PC**: Linux で `make -C boot/windows/x86_64`（`gcc-mingw-w64-x86-64` が要る）として、できた `p-kernel.exe` を写す。署名が無いので、Windows が止めることがある。止められたら画面の文を控えて、そこで終わる。**Windows の守りは切らない。**
- **スマホ**: arm64・Android 8 以上。[android.md](android.md) のとおりに作った APK を入れる。**充電したまま**、同じ Wi-Fi に置く。
- **鍵**: Linux の PC で `openssl rand -hex 32`。3 台で同じ 64 文字を使う。人に見せない。

## 1 回目: つながない（陰性、10 分）

中継を**動かさずに**、下の 2〜7 を行います。4 の `nodes` は PC の 2 台で必ず 1 回ずつ打ちます（ほかの台が出ないことが、つながっていない証拠です。打たないと判定は `RED`）。ログの名前は `n-1.log`・`n-2.log`・`n-3a.log`・`n-3b.log`。
終わったら 3 台とも止めます。スマホは「眠らせる」の後、アプリを強制終了します（ログを空にするため）。

## 2 回目: つなぐ（20 分）

**1. 中継を動かす**（Linux の PC、1 つ目の端末）

```sh
export PKERNEL_RELAY_KEY=<64 文字>
relay/relay -p 7777
```

**2. 3 台を起動する。** `three-a` は記録の置き場です。1 回目は `three-n` のように、毎回新しい名前にします。

Linux の PC（2 つ目の端末）:

```sh
export PKERNEL_NODE_ID=1 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR=$HOME/three-a
export PKERNEL_RELAY_HOST=192.168.1.20 PKERNEL_RELAY_PORT=7777 PKERNEL_RELAY_KEY=<64 文字>
boot/linux_x86_64/p-kernel 2>&1 | tee p0-1.log
```

Windows の PC（PowerShell。窓は横いっぱいに広げる）:

```powershell
chcp 65001
$env:PKERNEL_NODE_ID="2"; $env:PKERNEL_AUTONET="1"; $env:PKERNEL_PFS_DIR="$HOME\three-a"
$env:PKERNEL_RELAY_HOST="192.168.1.20"; $env:PKERNEL_RELAY_PORT="7777"; $env:PKERNEL_RELAY_KEY="<64 文字>"
.\p-kernel.exe
```

スマホ: 「アドバンスド」で、ノード ID `3`・リレーのホスト `192.168.1.20`・ポート `7777`・同じ鍵を入れて保存する。LAN メッシュは切っておく。

**3. 1 分待つ。**

**4. PC の 2 台で `nodes` と打つ。** ほかの 2 台が `ALIVE` で `rtt=` が 50 以下になるまで、何回か打つ。5 分たってもならなければ、そのままログを取って終わる。

**5. 教える前に聞く。** Windows で `mind ask sun`。スマホは「銀河を見る」から `sun` を聞く。でたらめな答えが出れば、それでよい（まだ知らない）。
**ここでスマホのログを 1 回写す**: 「アドバンスド」のログの「コピー」を自分あてに送り、`p0-3a.log` に保存する。アプリは新しい 64 KB しか覚えておらず、最後まで待つとこの問いが消えることがある。

**6. 教えて、眠らせて、もう一度聞く。**

- Linux の PC で `mind teach sun yellow`
- Windows で `mind wait 180`（覚え終わると `drained` と出る）。スマホは 3 分待つ
- Windows で `mind ask sun`、スマホでもう一度 `sun` を聞く
- PC の 2 台で `nodes`（必ず打つ。無いと「最後も見えていた」と言えないので `RED`）

**7. ログを集める。** Linux は `p0-1.log`。Windows は窓の中身を全部選んで写し、`p0-2.log` に保存する。スマホはもう一度「コピー」して、`p0-3b.log` に保存する。

## 判定

```sh
python3 tools/threenode/p0_check.py --key sun --val yellow --teacher 1 --alone 1=n-1.log 2=n-2.log 3=n-3a.log,n-3b.log
python3 tools/threenode/p0_check.py --key sun --val yellow --teacher 1 1=p0-1.log 2=p0-2.log 3=p0-3a.log,p0-3b.log
```

どちらも最後が `ALL PASS` なら P0 は合格です。`RED` のときは、直そうとせずにログを全部残してください。落ちた形も結果です。

## 分かっている限界

- Windows 版は、カーネルを呼ばずに回り続ける仕事に割り込めません。P0 の長さでは問題にならない見込みですが、確かめていません。
- スマホは、充電が外れて画面が消えると静かになります。
- 中継を 1 台の PC に置いています。中継を使わない「LAN メッシュ」の組は、この手順では見ていません。
- `mind ask` の「知らないときの答え」は 64 語のどれかです。たまたま `yellow` と言うこともあるので、判定は言葉ではなく「事実を持っているか」を見ます。
- 判定はログの中身しか見ません。その日のログか、3 台の実物のログかは、人が見ます（1 台の機械で 3 つ動かしたログも合格します）。つながない回で、2 回目の問いを教えた後に打ったかも分かりません。順番は手順のとおりに。
- 電源断・再起動・分断・時計のずれ・離脱・7 日の連続（P1〜P6）は、この後の段です。
