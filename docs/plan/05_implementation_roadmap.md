# 05. 実装移行ロードマップ & 検証ガイド

本ドキュメントは設計フェーズから実装フェーズへ迷わず移行するための **マイルストーン別タスクリスト・変更ファイル一覧・検証ゲート** です。

---

## 0. 開発環境前提（ローカル確認済み）

| ツール | 確認状況 / 要件 |
|---|---|
| **.NET SDK** | `.NET 8.0.301` インストール済み（`dotnet --list-sdks` で確認済み） |
| **CMake** | `CMake 4.4.3` インストール済み |
| **C++ コンパイラ** | Visual Studio 2019 / 2022 / 2026 C++ Build Tools (MSVC x64) — `src\build.bat` が自動検出 |
| **Python 3** | 静的監査スクリプト用（`tools/audit_pe_imports.py`, `tools/audit_simd_alignment.py`） |
| **ネットワーク模擬（推奨）** | [clumsy](https://jagt.github.io/clumsy/)（Windows WinDivert ベースで遅延・ジッター・パケットロス・帯域制限を再現） |

---

## Milestone 0：フォーク基盤整備 & ビルド確認

### タスク
- [x] **M0-1**：作業用ブランチ（またはフォーク先リモート）を切り、現行状態のままビルド・オフラインテストが通ることを確認
  ```bat
  cd src
  build.bat
  build\test_hoi4_offline.exe "C:\Program Files (x86)\Steam\steamapps\common\Hearts of Iron IV\hoi4.exe"
  python ..\tools\audit_pe_imports.py build\hoi4_perf_accel.dll
  python ..\tools\audit_simd_alignment.py build\hoi4_perf_accel.dll
  ```
- [x] **M0-2**：管理型プロキシの環境変数＋`launch_state.ini` 読込対応
  - 変更対象：
    - `sdk/engine_core/src/loader/version_proxy.cpp`（`mode=clean` 時に `LoadPluginsFromSubdir` をバイパス）
    - `src/games/hoi4/plugin_main.cpp`（`HOI4_MP_CONFIG_PATH` / `HOI4_MP_LOG_DIR` / `launch_state.ini` 解決）
- [x] **M0-3**：`mode=clean` で起動した際にプラグインが一切ロードされずログも出ないことを実機確認

### 完了ゲート
- 既存オフラインテスト・PE Import監査・SIMD Alignment監査が 100% PASS。
- `mode=clean` 起動でバニラチェックサムと完全一致。

---

## Milestone 1：.NET 8 カスタムランチャー MVP

### タスク
- [x] **M1-1**：`launcher/Hoi4MpLauncher.sln` スキャフォールド生成
  - `Hoi4MpLauncher.Core` (`net8.0-windows` クラスライブラリ)
  - `Hoi4MpLauncher.App` (`net8.0-windows` WPF アプリ)
  - `Hoi4MpLauncher.Tests` (`net8.0-windows` xUnit)
- [x] **M1-2**：Core 機能実装 & 単体テスト
  - `SteamPathLocator`（レジストリ + `libraryfolders.vdf` 解析）
  - `HardwareInspector`（AVX2 / コア構成 / RAM / GPU 検出 + 推奨プリセット判定）
  - `IniGenerator`（4プリセット + 個別Zstdトグル → `active.ini` & `launch_state.ini` 出力）
  - `ProxyDeployer`（SHA-256 検証・未知の `version.dll` 保護・クリーンアンインストール）
  - `PlaysetSyncService`（`dlc_load.json` エクスポート／インポート・未購読Mod検出）
  - `GameLaunchService`（`steam://rungameid/394360` 起動 + `--wrap %command%` ラッパー両対応）
- [x] **M1-3**：WPF UI 実装（Dashboard / Mods / Diagnostics / Settings）
- [x] **M1-4**：GitHub Releases `manifest.json` による自動更新 & `LogBundleService`（ZIP収集）
- [x] **M1-5**：単一EXE公開スクリプト（`dotnet publish -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:EnableCompressionInSingleFile=true`）

### 完了ゲート
- `dotnet test launcher\Hoi4MpLauncher.sln` 全パス。
- ランチャーから `Vanilla Clean` / `MP Standard` を切替起動し、ログ出力と動作切替を実機確認。

---

## Milestone 2：相手側PC救済（Frame Governor v2 + ランタイム AVX2）

### タスク
- [x] **M2-1**：`hoi4_frame_gov.h` / `hoi4_frame_gov.cpp` 拡張
  - `FrameGovConfig` へ v2 パラメータ追加（`mp_all_speed_governor`, `mp_target_render_ms`, `mp_lag_rescue_*`, `entity_anim_interval_ms` 等）
  - `GovernorCore::RecordFrameRenderUs` / `RecordSimTickUs` / `ComputeAdaptiveIntervalMs` を接続
  - Speed 1〜5 全域制御 + Lag-Behind Rescue + 3Dアニメ独立間引き + MP転送中ロビー低FPS化
- [x] **M2-2**：`src/tests/test_hoi4_offline.cpp` へ Frame Governor v2 単体テスト追加（Speed 4 / 入力即復帰 / Duty超過時の連続デグレード検証）
- [x] **M2-3**：`hoi4_avx2_kernels.h` / `hoi4_avx2_kernels.cpp` 新設（ファイル単位 `/arch:AVX2` + ランタイム `CPUID` ディスパッチ）
  - `FrustumCullRange`, `CModifier` / Bitset走査, `memcmp`, `GetSupplyMotorizationFactor` を優先移植
  - 全カーネルで unaligned load (`_mm256_loadu_*`) を徹底し、SSE2結果との 100% Bit-Exact 一致テストを `test_hoi4_offline.cpp` に追加
- [x] **M2-4**：MP診断テレメトリ（`hoi4_mp_telemetry.jsonl`）の `tick_window` 出力実装＋ランチャー側 `TelemetryAnalyzer` 接続

### 完了ゲート
- `test_hoi4_offline.exe`（SSE2 vs AVX2 Bit-Exactテスト含む）＋ `audit_simd_alignment.py` PASS。
- バニラ Speed 4 実測で `MP Low-Spec Rescue` プリセット時に描画時間削減＆操作応答遅延ゼロを確認。

---

## Milestone 3：混雑回線耐性 MP転送エンジン v2（Phase 3a → 3b）

### Phase 3a：輻輳制御 & 早期選択再送（既存フック完結・100% バニラ互換）
- [x] **M3a-1**：`TransferWindowController`（`hoi4_mp_accel.h` / `hoi4_mp_accel.cpp`）の拡張
  - 低バースト初期化 (`init_burst_chunks`)、最小ウィンドウ `4` 対応
  - RFC 6298 ベース SRTT / RTTVAR 計測 + Delay-Based Backoff（RTTインフレ検知）
  - チャンク別送信時刻管理 + 早期選択再送（1ポンプ最大4チャンク・クールダウン付き）
- [x] **M3a-2**：`test_hoi4_offline.cpp` へ混雑回線シミュレーション単体テスト追加（パケロス・RTT急増・スタール回復）
- [x] **M3a-3**：`hoi4_mp_telemetry.jsonl` の `mp_transfer` イベント出力追加

### Phase 3b：透過 Zstd ペイロード圧縮（身内全員導入時 + バニラ自動フォールバック）
- [x] **M3b-1**：`src/third_party/zstd/` 追加＆ `CMakeLists.txt` へ `libzstd_static` 静的リンク追加
- [x] **M3b-2**：受信側完了ハンドラの 0-RVA シグネチャ特定（`hoi4_sigs.h` / `hoi4_sigs.cpp`）と Body Contract 登録
- [x] **M3b-3**：`HPAZ` 16バイトヘッダ + Zstd 圧縮（送信 `DetourStartTransfer`）& 透過展開（受信完了フック、非`HPAZ`はバニラ素通し）
- [x] **M3b-4**：往復圧縮/展開・破損CRC検知・バニラ素通しのオフラインテスト追加

### 混雑回線 検証手順（`clumsy` 推奨シナリオ）
| シナリオ | 模擬条件 | 合格基準 |
|---|---|---|
| **通常回線** | 制限なし | バニラ互換・Zstd両モードで正常転送、Zstd時にデータ量30%以上削減 |
| **混雑Wi-Fi / マンション回線** | `Lag=60ms`, `Jitter=40ms`, `Drop=2%`, `Throttle=500KB/s` | `MP Congested Net` でスタール切断0回、バニラおよび現行v1.2.0デフォルトより安定・高速に完了 |
| **極悪回線** | `Lag=120ms`, `Drop=5%`, `Out-of-order=2%` | 早期選択再送が機能し、10秒フリーズなく転送完了 |
| **混在テスト** | ホストのみ導入（Zstd OFF）／クライアント未導入 | バニラ未導入クライアントと正常にセーブ転送＆ゲーム開始・OOS 0回 |

---

## 統合リリース検証（v1.0 リリース前チェック）

- [ ] バニラ + QoL Mod の身内2人以上マルチ（1936〜1942年）で **OOS 0回・クラッシュ 0回**
- [ ] ランチャーの `manifest.json` を用いた自動アップデート往復確認
- [ ] ランチャーの Mod プレイセット共有コードで別PCへ `dlc_load.json` を同期できることを確認
- [ ] GPL-3.0 準拠確認（コアフォークのソースコード公開・ライセンス表記確認）
