# 01. プロジェクトスコープ & リサーチ結果（v1.0 確定版）

## 1. 背景と目的

本プロジェクトは `HOI4-Perf-Accelerator` (`v1.2.0`) をベースに、**身内マルチプレイ（バニラ + QoL Mod）における「相手側クライアントのパフォーマンス救済」と「混雑回線での安定性向上」**に特化して拡張するフォーク＆カスタムランチャー計画です。

### 確定した前提条件
| 項目 | 決定事項 |
|---|---|
| **主用途** | **身内マルチプレイ中心**（ロックステップ同期で全体速度を律速する**相手側クライアントPCの負荷軽減**、および**混雑回線・高ジッター環境での安定化**を最優先） |
| **ゲーム挙動** | **100% Bit-Exact（挙動不変）を厳守**。挙動変更（Tick間引き・AI休眠等）は初回スコープから完全除外し、[`04_phase2_backlog.md`](04_phase2_backlog.md) に記録して後から再開可能とする |
| **ターゲットMod** | **バニラ + QoL Mod** |
| **動作環境** | **Windows 10 / 11 (x64)**。メンバーは大半が AVX2 対応想定だが、未対応CPUでもクラッシュしない安全フォールバックを必須とする |
| **ランチャー技術** | **.NET 8 (`net8.0-windows` / WPF 単一EXE配布)** |
| **ライセンス方針** | コアDLLは4つのコアSDKが GPL-3.0 のため **GPL-3.0 フォーク**（ソース公開前提）。カスタムランチャーは別プロセスの独立プロジェクトとして分離 |

---

## 2. 現行 `HOI4-Perf-Accelerator` コード調査から判明したギャップ

現行プロジェクトはすでに 298 フック（0-RVA動的解決）によりシングルプレイ・Speed 5・重量級Mod（TNO/MD/BICE）で 1.5×〜2.1× を達成していますが、**身内マルチプレイ＆混雑回線**の観点では以下の明確なギャップが存在します。

### 2.1 相手側PC負荷：Frame Governor がマルチの標準速度（Speed 3〜4）で効かない
- `src/games/hoi4/hoi4_frame_gov.cpp` の Speed-5 判定：
  ```cpp
  const bool fast_now = (g_ema_period_ms < 170.0) || (work_ms >= 45.0 && gap_ms <= 35.0);
  ```
- マルチプレイの主戦場である **Speed 3〜4**（Speed 4 は約 200 ms/hour 上限）では `g_speed5_active` がほぼ `false` となり、描画・`CGraphicalMap::Update`・`CEntityAnim::Update`・`ScriptedWindowMgr` の間引きおよび VSync 解除が発動しません。
- 発動しても `fg_speed5_render_ms = 16`（60 FPS）固定であり、相手側がノートPC／ミドル環境の場合、メインスレッドとGPUを描画が圧迫してシミュレーション処理が遅れ **「Player lagging behind」** を誘発します。
- 一方で、`sdk/clausewitz_kit/src/frame_governor_core.h` にはすでに IMC-PI + $P^2$ `p95` の閉ループ制御（`ComputeAdaptiveIntervalMs`, `RecordFrameRenderUs`, `RecordSimTickUs`）が実装済みであり、これを HOI4 側へ接続・拡張することで安全に救済機構を構築できます。

### 2.2 混雑回線：MP転送の初期バースト過多・RTT膨張未検知・スタール回復遅延
- `src/games/hoi4/hoi4_mp_accel.cpp` の現行パラメータと構造：
  - **初期バースト過多**：`init_in_flight_chunks = 32`（512 KB）、初回トークンバケット `12`（192 KB 即時送出）。細い上り回線・マンション共有・Wi-Fi混雑帯では初回バーストだけでルータ／Steam SDRキューが溢れ、RTTスパイク・パケットロス・切断の原因になります。
  - **RTT膨張（バッファブロート）未検知**：`OnBackpressure` はローカル `CSteamNetwork::SendPacket == 0` 時にのみ発動し、RTT急増を検知して先手でウィンドウを絞る制御がありません。
  - **スタール再送の遅さ**：`CheckStallRetransmit` は `pending_count <= 0`（全チャンク1周送出後）かつ `10秒` 無応答になるまで発火しません。
  - **転送ペイロードがバニラ `zlib` 固定**：バニラ互換維持のため圧縮形式に手を入れていません。混雑回線ではウィンドウ拡大よりも **総転送バイト数そのものを減らす（Zstd高圧縮）** 方が遥かに効果的です。

### 2.3 CPU拡張命令と配布運用
- **Baseline SSE2 / Win7 縛り**：`CMakeLists.txt` で `/arch:AVX2` が禁止されており、現代の Win10/11 CPU の AVX2/BMI2 性能が未使用です。
- **手動ZIP展開の運用事故**：`<HOI4_DIR>` に `version.dll` を手動配置する現行方式は、身内メンバー間の更新漏れ・INI設定ズレ・野良マルチ時の抜き忘れを招きます。

---

## 3. 初回完成範囲（v1.0 Scope）

v1.0 は **100% Bit-Exact（挙動不変）** の枠内で、以下 4 本柱を完成範囲とします。

### Pillar 1：相手側PC救済（MP-Aware 適応フレームガバナー v2）
- Speed 1〜5 全域で機能するプロファイル別 FPS 上限（入力時は `0 ms` 即時復帰）
- `work_ms` とTick間隔の占有率に基づく **Lag-Behind Rescue（シミュレーション優先の自動デグレード）**
- `CEntityAnim::Update`（3Dアニメ）のメイン描画からの独立間引き
- Alt-Tab / バックグラウンド時の切断防止（Win11 EcoQoS 抑止＋安全な裏画面描画間隔）

### Pillar 2：混雑回線耐性 MP転送エンジン v2 & MP診断テレメトリ
- **Phase A（既存フック完結）**：混雑回線向け低バースト・スロースタート、RTTインフレ検知（Delay-Based Backoff）、チャンク別早期選択再送
- **Phase B（受信完了フック追加）**：身内全員導入時の **透過 Zstd 並列高圧縮（マジックヘッダ `HPAZ`）**＋バニラ互換自動フォールバック
- **MP診断テレメトリ**：CPU由来（`work_ms` / スキップ率）か回線由来（RTT / ジッター / 再送 / バックプレッシャー）かを判別できる構造化ログ出力

### Pillar 3：ランタイム CPUID ディスパッチ AVX2 最適化
- ベースラインSSE2を維持し、実行時 `CPUID` 判定（AVX2/FMA/BMI2）により非対応CPUでもクラッシュしない安全な高速化
- バニラ + QoL Mod の大戦期に効くホットパス（描画カリング、Modifier/Bitset走査、ハッシュ/memcmp、補給・経路探索ホットループ）を優先対象

### Pillar 4：.NET 8 身内配布用カスタムランチャー（管理型プロキシDLL方式）
- **管理型 `version.dll` プロキシ**：環境変数（`HOI4_MP_MODE` 等）により、ランチャーから `Vanilla Clean`（完全無効）⇔ `MP高速化` を1クリック切替（AV誤検知の多い `CreateRemoteThread` 系インジェクションは不採用）
- **Steam完全連携**：Steam P2P/SDR・フレンド招待・オーバーレイを壊さない起動方式（`steam://rungameid/394360` 連携 ＋ `%command%` ラッパー両対応）
- **自動更新＆整合性検証**：GitHub Releases から最新DLL・プリセットを自動取得し、SHA-256一致確認
- **ハードウェア自動診断**：CPU（AVX2 / P・Eコア）、RAM、GPU を自動検出して最適プリセットを推奨
- **Modプレイセット同期**：`dlc_load.json` のエクスポート／インポートによる QoL Mod 構成の一致保証
- **ログ一括パック**：診断ログ・ベンチCSV・`oos/`・`crashes/` を1ボタンでZIP化

---

## 4. Non-Goals（v1.0 の明確な対象外）

- ゲームロジック・AI思考・Tick頻度・Defines・Modスクリプトの内容改変（→ `04_phase2_backlog.md`）
- Hotjoin / Resync 差分セーブ転送（→ `04_phase2_backlog.md` Phase 2A）
- Linux / macOS / Steam Deck (Proton) サポート（v1.0 は Windows 10/11 x64 専念）
- `CreateRemoteThread` / 手動マッピング等のファイルレスDLLインジェクション
- 起動時テキストパーサーの AST バイナリキャッシュ

---

## 5. v1.0 完了の定義（Definition of Done）

1. **同期・互換性ゲート**
   - `test_hoi4_offline.exe` および PE Import / SIMD Alignment 監査がすべて PASS。
   - バニラ + QoL Mod での2人以上マルチプレイ（1936〜1942年）で **OOS 0回・クラッシュ 0回**。
   - `Vanilla Clean` モードで起動した際、プラグインが一切ロードされず野良マルチのチェックサムと完全一致すること。
2. **相手側PC救済ゲート**
   - 低スペック向けプリセット（`MP Low-Spec Rescue`）使用時、Speed 4 プレイ中の描画占有時間および Lag-Behind 発生頻度がベースライン比で有意に改善し、かつカメラ操作時の体感遅延がないこと。
3. **混雑回線耐性ゲート**
   - Windows ネットワークエミュレータ（`clumsy` 等）による **帯域制限・パケットロス（2〜5%）・高ジッター（+80ms）** 模擬環境下で、セーブ転送がスタール切断なく完了し、Zstd有効時に転送バイト数と完了時間が有意に短縮されること。
4. **身内配布体験ゲート**
   - 相手側メンバーが .NET ランチャーを起動し、自動セットアップ→Mod同期→プリセット選択→Steam起動までを手動ファイルコピーなしで完結できること。
