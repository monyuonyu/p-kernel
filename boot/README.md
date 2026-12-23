# ブートコード

このディレクトリには、p-kernel の起動処理に関連するコードが含まれています。
各サブディレクトリは特定のハードウェアプラットフォーム向けの
ブートローダーと初期化コードを提供します。

## サブディレクトリ

| ディレクトリ | 対象プラットフォーム | 状態 |
|------------|-----------------|------|
| `x86/`          | ベアメタル x86 (QEMU)        | ✅ **完全動作** — T-Kernel + TCP/IP スタック統合ビルド |
| `aarch64/`      | ベアメタル AArch64 (QEMU virt / RPi3) | ✅ 動作 — シェルまで起動（RPi3 は QEMU raspi3b での確認。実機は μT-Kernel 3.0 への移行後は未確認） |
| `linux/`        | Linux プロセス (aarch64 ホスト) | ✅ 動作 — p-kernel を Linux プロセスとして実行 |
| `linux_x86_64/` | Linux プロセス (x86_64 ホスト)  | ✅ 動作 — 同上（x86_64 ホスト） |

## x86 ブート（主力）

`boot/x86/Makefile` が全ソース（boot + arch/x86 + kernel/common + lib）を
統合してシングルバイナリ `bootloader.bin` をビルドします。

```
Multiboot エントリ (start.S)
  → 32→64 ビットロングモード移行
  → IDT・PIC・タイマー初期化
  → T-Kernel 起動 (tkstart.c)
  → usermain() — シェル・NIC・ネットスタック起動
```

詳細は [`x86/README.md`](x86/README.md) を参照してください。
