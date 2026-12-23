# 生成するデスクトップ（設計 12-23、#56・#58・#59）

## 1. 今あるもの
- 画面は hosted の galaxy（会話は galaxy.c:1321）。道具を出す道は無い
- 外の口 CONSULT（frontier.c、付き人 mouthd）は**もうある**。だが偽の mouthd で測ると返事が 50 ms 遅いだけで「口なし」。同意は取り消せず、前置きに事実を足す口（:150）があり、ページに入口が無い
- ベア x86 は 32 bit・文字だけ。AArch64 は virt と RPi3

## 2. web-os.md §3.4 の書き直し（案）
> R0〜R2 は自前の脳と人が書いた型。R3 は**持ち主がつなぐ外の頭脳**でもよい。心ではなく道具で、名札付き、既定は切。脳が育てば自前に。

## 3. 形
外の頭脳にコードは書かせず、**宣言の tool-spec**（部品・状態・四則の式、4 KB まで）だけ受け、人が書いた描き手が描く。ページとベアで同じ spec。群れへは配らない。

## 4. R0 第 1 切れ（次の作る回、feat/tool-r0）
- `arch/common/tool_pick.c`（hosted、両 Makefile と CMake）: 道具の語（電卓・メモ・タイマーと英語）と時間だけの文か、頼む語（開いて・出して・ほしい・open）もある文で当てる。「3分」→ sec（1〜86400）。**表引きで、脳が選んだとは書かない**
- galaxy.c の chat の頭で呼び、当たれば `{"type":"tool","kind":"timer","sec":180}` と done
- ページ: dispatch に tool。`sandbox="allow-scripts"` の iframe（CSP `default-src 'none'`＋inline）に型 3 つ。保存しない
- `tests/web/run_tool_dom.sh`（本物の台＋Chromium）: T1「電卓開いて」で 7×8=56／T2「3分のタイマー」180／T3 メモが打て、閉じて消える／T4「電卓って何？」は出ない／T5 枠から親と通信に届かない
- 今は T1〜T3 赤。陰性: 秒を固定→T2、頼む語を見ない→T4、sandbox と CSP を外す→T5

## 5. 外の口
- 送るのは固定の指示文と、その場で打った文だけ。**会話・記録・事実・名前・鍵は送らない**（前置きは使わない）
- 既定は切。画面でつなぎ・切り、つなぐ間は印。再起動・`stop` でも切れる。perm の表に足す。鍵と上限額は mouthd に翔太が入れる。台は待たず 60 秒で諦める
- 試験（偽の mouthd）: X1 5 秒後の良い spec が描ける／X2 届くのは指示文＋打った文だけ／X3 つなぐ前・切った後は 0 バイト／X4 知らない部品・大きすぎは出ない／X5 黙る相手でも galaxy.json が 1 秒以内。陰性: 前置き→X2、切っても送る→X3、検査を外す→X4、その場で待つ→X5

## 6. 自前の画面
QEMU の画面を決めた絵と比べる。陰性は描かない・入力を捨てる版。
1. ピクセル・日本語フォント・コンソール: virt の ramfb → RPi3 の framebuffer
2. 入力: virtio → xHCI＋HID。**RPi3 の USB は DWC2**（FreeBSD dwc_otg、BSD）
3. PC: **64 bit のベアを新しく**（土台は hosted の x86_64）。OVMF＋GOP で USB 起動 → NVMe・AHCI・マスストレージ・CDC・virtio-net
4. デスクトップ: 同じ spec を C で描く
5. virtio-gpu → Intel → V3D・AMD、Wi-Fi は iwx。**virtio 以外は実機だけ**

仕様の原文を引く。借りるのは BSD・ISC・MIT だけ（THIRD_PARTY_NOTICES に）、GPL は写さない。非公開は「不可」と表に。未確認: フォントと iwx の firmware のライセンス。

## 7. カーネル（#6）
依存の地図（表に無い直呼びで赤）→ 約束のヘッダ → Linux の裏 → 自前。物差しは tkconf。

## 8. ROADMAP の案
**軌道 D**: D1 R0・D2 spec・D3 外の口・D4〜D8 は §6・D9 カーネル。配分は「並行」の枠。翔太に聞く: どの PC を「決めた 1 台」に。
