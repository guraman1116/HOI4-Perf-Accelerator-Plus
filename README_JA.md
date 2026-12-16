# HOI4-Perf-Accelerator-Plus（日本語ガイド）

[English (README.md)](README.md) | **日本語** | [简体中文 (README_CN.md)](README_CN.md)

[![Latest Release](https://img.shields.io/github/v/release/guraman1116/HOI4-Perf-Accelerator-Plus?label=Release&color=brightgreen)](https://github.com/guraman1116/HOI4-Perf-Accelerator-Plus/releases/latest)
[![Build & Test](https://github.com/guraman1116/HOI4-Perf-Accelerator-Plus/actions/workflows/build.yml/badge.svg)](https://github.com/guraman1116/HOI4-Perf-Accelerator-Plus/actions/workflows/build.yml)

[nsYW/HOI4-Perf-Accelerator](https://github.com/nsYW/HOI4-Perf-Accelerator) をベースに、**身内マルチプレイの快適化・省手間化・Lag-Behind 救済**を目的とした拡張フォークです。
元プロジェクトの **100% 0-RVA・100% Bit-Exact（チェックサム完全一致）** の最適化をすべて維持したまま、専用ランチャー・安全切替プロキシ・追加最適化を統合しています。

---

## フォークで追加された機能（"+Plus"）

1. **専用 MP ランチャー (`Hoi4MpLauncher.exe`, .NET 8 WPF 自己完結 EXE)**
   - .NET ランタイムの事前導入不要（単一 EXE）
   - Steam / HOI4 フォルダの自動検出、PC スペック診断と推奨プリセット提案
   - Mod プレイセット共有コードのエクスポート／インポート・不足 Mod 検出
   - GitHub Releases からの自動アップデート（`manifest.json` + SHA-256 検証）
   - プレイ後のテレメトリ自動分析＆診断ログ ZIP ワンクリック出力
2. **管理型プロキシ (`version.dll`) & Vanilla Clean モード**
   - 野良マルチやバニラ起動時に DLL を一切ロードしない **Vanilla Clean** モードを搭載
   - 既存の管理外 `version.dll` がある場合は無断上書きせず警告・保護
3. **Frame Governor v2（Lag-Behind 救済 & 入力 0ms 復帰）**
   - Speed 4 上限制御、マルチロビー 15 FPS 省電力制御、クライアントの遅延（Lag-Behind）検知時の $C^2$ 動的描画負荷低減
4. **実行時 AVX2 Bit-Exact カーネル（7 種）**
   - 起動時の CPUID 判定で AVX2 対応 CPU のみ高速パスへ切替（非対応 CPU は自動で SSE2 フォールバック、Win7 SP1 IAT クリーン維持）
5. **MP 転送 v2 + 身内向け透過 Zstd 圧縮（HPAZ）**
   - 低バースト・RFC 6298 SRTT/RTTVAR・遅延ベースバックオフ・チャンク単位早期再送によるマルチセーブ転送の安定化
   - ランチャーの **「身内 Zstd 圧縮」トグル ON** 時はセーブ転送ペイロードを Zstd で透過圧縮（**OFF 時は 100% バニラ互換**）

---

## インストールと使い方（フレンド向け）

### 1. ダウンロード＆展開
1. [GitHub Releases (最新)](https://github.com/guraman1116/HOI4-Perf-Accelerator-Plus/releases/latest) から **`Hoi4MpLauncher-vX.Y.Z-win-x64.zip`** をダウンロードします。
2. 任意のフォルダに**すべて展開**してください（ZIP の中から直接起動しないでください）。
   ```text
   Hoi4MpLauncher/
   ├── Hoi4MpLauncher.exe
   ├── README.txt
   ├── LICENSE
   └── core/
       ├── version.dll
       └── hoi4_perf_accel.dll
   ```

### 2. 起動とプリセット選択
1. `Hoi4MpLauncher.exe` を起動します。
2. HOI4 フォルダが自動検出され、PC スペックに応じた推奨プリセットが表示されます（検出されない場合は **Settings** タブから `hoi4.exe` のあるフォルダを指定してください）。
3. プリセットを選び **「HOI4 を起動」** を押すと、DLL の配置・設定生成を行ってから Steam 経由で起動します。

| プリセット | 向いている環境・用途 |
|---|---|
| **MP Standard** | 標準〜高スペック PC・安定回線向け |
| **MP Low-Spec Rescue** | ノート PC・ミドル以下・Lag-Behind 対策 |
| **MP Congested Net** | マンション共有回線・Wi-Fi・高ジッター回線向け |
| **Vanilla Clean** | 野良マルチ・完全バニラ起動（DLL を一切ロードしません） |

### 3. 「身内 Zstd 圧縮」トグルの注意点
- **参加者全員がこのランチャー／DLL を使っている場合**: **ON** のままで OK です（セーブ転送量を大幅に削減します）。
- **未導入のバニラプレイヤーが 1 人でも参加する日**: 起動前に **OFF** に切り替えてください（100% バニラ互換モードになります）。

### 4. バージョン確認と自動アップデート
- ランチャー上部ヘッダに表示される **`Core vX.Y.Z | #XXXXXXXX`** の 8 桁ハッシュが参加者全員で一致していれば同じビルドです。
- 新しいリリースが出たら、**Settings** タブ → **「更新を確認して適用」** を押すだけで GitHub Releases から最新 DLL をダウンロード＆SHA-256 検証して更新できます。

### 5. トラブル時のログ提出 & アンインストール
- **ログ提出**: **Diagnostics** タブ → **「診断ログを ZIP で保存」** から、テレメトリ・ログ・設定をまとめた ZIP を出力できます。
- **完全アンインストール**: **Settings** タブ → **「クリーンアンインストール」** を押すと、管理下の `version.dll` / `plugins\hoi4_perf_accel.dll` / `launch_state.ini` のみを安全に削除してバニラ状態へ戻せます。

---

## ソースからのビルド

必要環境：Windows x64 / Visual Studio 2019・2022・2026 (MSVC x64) / CMake / Ninja / .NET 8 SDK / Python 3 (`pefile`, `capstone`)

### C++ コア DLL (`version.dll` / `hoi4_perf_accel.dll`)
```bat
git clone --recursive https://github.com/guraman1116/HOI4-Perf-Accelerator-Plus.git
cd HOI4-Perf-Accelerator-Plus
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
src\build\test_hoi4_offline.exe "C:\Path\To\Hearts of Iron IV\hoi4.exe"
```

### ランチャー (`Hoi4MpLauncher.exe`)
```powershell
dotnet test launcher\Hoi4MpLauncher.sln -c Release
powershell -ExecutionPolicy Bypass -File launcher\publish.ps1 -BundleCoreDlls
```

---

## ライセンス・謝辞

- 本リポジトリは [nsYW/HOI4-Perf-Accelerator](https://github.com/nsYW/HOI4-Perf-Accelerator) のフォークです。
- 本リポジトリ内の HOI4 薄いレイヤーおよびランチャーのソースコードは [MIT License](LICENSE) です。4 つのコア SDK サブモジュール（`algo_core`, `sig_engine`, `engine_core`, `clausewitz_kit`）は **GPL-3.0** のため、リンクされた配布バイナリには **GPL-3.0** が適用されます。
- 同梱サードパーティライブラリ：
  - [Microsoft mimalloc v2.1.9](src/third_party/mimalloc/LICENSE) (MIT License)
  - [zlib-ng v2.2.4](src/third_party/zlib-ng/LICENSE.md) (zlib License)
  - [libdeflate v1.23](src/third_party/libdeflate/COPYING) (MIT License)
  - [Facebook Zstandard v1.5.7](src/third_party/zstd/LICENSE) (BSD-3-Clause / GPL-2.0 dual-licensed)
