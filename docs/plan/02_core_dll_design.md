# 02. コア DLL 詳細設計書（v1.0 — GPL-3.0 フォーク）

本設計書は `HOI4-Perf-Accelerator` (`v1.2.0`) のネイティブ C++20 コア（`version.dll` プロキシ + `hoi4_perf_accel.dll`）に対して、v1.0 で追加・改修する 5 つのサブシステムの実装仕様を定義します。

---

## 1. 管理型プロキシ制御（クリーン起動 & 外部設定ハンドオフ）

### 1.1 背景と Steam URI 経由起動の落とし穴
`steam://rungameid/394360` で起動した場合、既存の Steam クライアントプロセスが `hoi4.exe` を起動するため、**カスタムランチャーが設定したプロセス環境変数は `hoi4.exe` に継承されません**。
そのため、ランチャーとの連携は **環境変数（`%command%` ラッパー用）とハンドオフファイル（`steam://` 起動用）の二重フォールバック** を採用します。

### 1.2 制御仕様（`sdk/engine_core/src/loader/version_proxy.cpp` & `src/games/hoi4/plugin_main.cpp`）

1. **優先順位**
   1. プロセス環境変数：`HOI4_MP_MODE`, `HOI4_MP_CONFIG_PATH`, `HOI4_MP_LOG_DIR`
   2. ハンドオフファイル：`<HOI4_DIR>\plugins\launch_state.ini`（UTF-8 / Win32 INI形式）
   3. デフォルト：通常ロード（`mode = accel`、`<DLL_DIR>\hoi4_perf_accel.ini`）
2. **ハンドオフファイルスキーマ（`plugins/launch_state.ini`）**
   ```ini
   [launch]
   ; clean = プロキシが plugins/*.dll を一切ロードしない（野良MP・完全バニラ）
   ; accel = 通常どおりプラグインをロード
   mode = accel
   ; ランチャーが生成したプロファイル別INIの絶対パス（空なら既定INI）
   config_path = C:\Users\<user>\AppData\Local\Hoi4MpLauncher\profiles\active.ini
   ; ログ・テレメトリ出力先ディレクトリ（空なら plugins\）
   log_dir = C:\Users\<user>\AppData\Local\Hoi4MpLauncher\logs\latest
   ; ランチャーが書き込んだプリセット名（診断ログ記録用）
   profile_name = mp_low_spec_rescue
   ```
3. **`version_proxy.cpp` 側の動作**
   - `DllMain(DLL_PROCESS_ATTACH)` で `MatchTargetProcess(L"hoi4.exe", ...)` が一致した後、`LoadPluginsFromSubdir()` の直前に `mode` を評価。
   - `mode == "clean"` の場合、`plugins\*.dll` を **1つも `LoadLibrary` せず** 即リターン（システム `version.dll` の純粋な転送プロキシとしてのみ振る舞う）。
4. **`plugin_main.cpp` 側の動作**
   - `config_path` が指定され実在する場合は、既定の `hoi4_perf_accel.ini` ではなくそのパスから設定を読み込む。
   - `log_dir` が指定されている場合は、`hoi4_perf_accel.log`・ベンチCSV・MPテレメトリJSONLをすべてそのディレクトリへ出力する。

---

## 2. MP-Aware 適応フレームガバナー v2（相手側PC救済）

### 2.1 変更対象ファイル
- `src/games/hoi4/hoi4_frame_gov.h`
- `src/games/hoi4/hoi4_frame_gov.cpp`
- `src/games/hoi4/plugin_main.cpp`（新規INIキー読み込み）

### 2.2 既存基盤の活用
`sdk/clausewitz_kit/src/frame_governor_core.h` にはすでに IMC-PI + $P^2$ `p95` 推定器（`RecordFrameRenderUs`, `RecordSimTickUs`, `ComputeAdaptiveIntervalMs`, `SetControllerBounds`）が実装されています。v2 ではこれを HOI4 側へ正式接続し、**Speed 5 限定だった制約を Speed 1〜5 全域へ拡張**します。

### 2.3 新規 INI パラメータ（`[frame_governor]`）
```ini
[frame_governor]
; 既存キー（後方互換維持）
fg_speed5_decouple = 1
fg_speed5_render_ms = 16
fg_idle_grace_ms = 0
bg_render_interval_ms = 250
startup_skip_vsync = 1

; --- v1.0 新規追加（MP-Aware Frame Governor v2）---
; Speed 1〜5 すべてで省負荷FPS上限とLag-Behind Rescueを有効化 (1 = on, 0 = 従来Speed-5限定)
mp_all_speed_governor = 1

; 通常時（非入力時）の目標フレーム間隔 ms (16 = 60fps, 22 = 45fps, 33 = 30fps)
mp_target_render_ms = 22

; マウス・キーボード入力時の目標フレーム間隔 ms (16 = 60fps) と復帰維持時間 ms
mp_interactive_render_ms = 16
mp_input_hold_ms = 250

; Lag-Behind Rescue：シミュレーション占有率(Duty Cycle)上昇時の自動デグレード
mp_lag_rescue_enable = 1
; work_ms / period_ms がこの閾値(%)を超えたら描画間隔を段階的に引き伸ばす
mp_lag_rescue_duty_pct = 55
; 救済発動時の最大フレーム間隔 ms (50 = 20fps, 66 = 15fps)
mp_lag_rescue_max_render_ms = 66

; 3Dアニメーション (CEntityAnim::Update) の独立最小更新間隔 ms (0 = 描画と同期, 50 = 20fps, 100 = 10fps)
entity_anim_interval_ms = 50

; ポーズ中も省負荷上限を適用するか (0 = ポーズ中は無制限/通常60fps, 1 = 適用)
mp_govern_when_paused = 0
```

### 2.4 制御アルゴリズム詳細
1. **Tick 占有率（Duty Cycle）計測（`NotifyHourlyTick`）**
   - `work_ms = end_ms - start_ms`、`period_ms = start_ms - g_prev_tick_start_ms` から `duty_pct = clamp(work_ms / max(period_ms, 1.0) * 100.0, 0.0, 100.0)` を算出し、EWMA（$\alpha = 0.25$）で平滑化（`g_ema_duty_pct`）。
   - 同時に `g_gov.RecordSimTickUs(static_cast<uint64_t>(work_ms * 1000.0))` をフィード。
   - `DetourInGameIdlerRender` の前後で描画実時間 `render_us` を計測し、`g_gov.RecordFrameRenderUs(now_us, render_us)` をフィード。
2. **目標フレーム間隔 `effective_render_ms` の決定**
   - **ポーズ中**（`!g_gov.IsSimRecentlyActive(now_ms, 900.0)`）かつ `mp_govern_when_paused == 0` → スキップなし。
   - **MP転送中**（`IsMpTransferRecentlyActive()`）：ロビー画面は低FPS（例：`66 ms` = 15 FPS）に抑えつつ VSync 解除を維持し、メインループのチャンクポンプ回転数を最大化する（従来はロビー描画をフル回転させていた点を改善）。
   - **ユーザー入力中**（`HasPendingUserInputMessage()` または最終入力から `mp_input_hold_ms` 以内）：`effective_render_ms = mp_interactive_render_ms`（既定 16ms = 60fps）へ即復帰。
   - **通常進行中（Speed 1〜5）**：
     - 基本値 `base_ms = mp_target_render_ms`。
     - `mp_lag_rescue_enable == 1` かつ `g_ema_duty_pct >= mp_lag_rescue_duty_pct` のとき、超過度合いに応じて `base_ms` 〜 `mp_lag_rescue_max_render_ms` を `GovernorCore::ComputeAdaptiveIntervalMs`（$C^2$ Minimum-Jerk 平滑化）で連続補間し、カクつき（FPSクリフ）なく描画負荷を下げる。
3. **3Dアニメーションの独立間引き（`DetourEntityAnimUpdate`）**
   - 描画がスキップされないフレームであっても、`entity_anim_interval_ms > 0` かつ前回アニメ更新からの経過時間 `< entity_anim_interval_ms` の場合は `g_accum_anim_dt` に `dt` を蓄積してスキップ（上限 `0.25f` 秒でクランプ）。
4. **ロックステップ維持と VSync 制御**
   - `ScriptedWindowMgr` → `CGraphicalMap::Update` → `CEntityAnim::Update` → `CInGameIdler::Render` の 1:1 ロックステップ同期は現行設計を踏襲。
   - `DetourSwapChainPresent`：Lag-Behind Rescue 発動中または MP転送中は VSync を一時解除し、Present ブロックによるシミュレーション遅延を確実に排除する。

---

## 3. 混雑回線耐性 MP転送エンジン v2

実装リスクを抑えるため、**Phase 3a（既存フック完結・バニラ100%互換）** と **Phase 3b（受信側フック追加・透過 Zstd 圧縮）** の 2 段階で実装します。

### 3.1 Phase 3a：混雑回線向け輻輳・再送制御（`hoi4_mp_accel.h` / `hoi4_mp_accel.cpp`）

#### 新規 INI パラメータ（`[mp_transfer]`）
```ini
[mp_transfer]
mp_transfer_accel = 1
; 0 = standard (高速回線向け), 1 = congested_safe (混雑回線・Wi-Fi・上り細め向け)
mp_congestion_profile = 1

; congested_safe 推奨値: init=8, max=24, init_burst=4, min_window=4
mp_init_in_flight_chunks = 8
mp_max_in_flight_chunks = 24
mp_init_burst_chunks = 4
mp_min_in_flight_chunks = 4

mp_immediate_ack_refill = 1
mp_bbr_pacing = 1

; RTTインフレ検知（Delay-Based Backoff）
mp_rtt_backoff_enable = 1
; srtt > min_rtt * (ratio_pct / 100) + margin_ms で輻輳予兆と判定
mp_rtt_inflate_ratio_pct = 150
mp_rtt_inflate_margin_ms = 30

; チャンク別早期選択再送（全周10秒待ちを解消）
mp_per_chunk_rto_enable = 1
mp_per_chunk_rto_min_sec = 2.5
mp_per_chunk_rto_max_sec = 8.0
mp_retransmit_timeout_sec = 10
```

#### アルゴリズム変更点
1. **低バースト初期化**：`Slot::token_bucket` の初期値を `min(init_burst_chunks, init_window_)` に制限し、転送開始直後の 192 KB バーストを廃止。
2. **最小ウィンドウの引き下げ**：`mp_min_in_flight_chunks` を下限 `4`（64 KB）まで許容（バニラ下限 `8` を強制すると混雑回線で下げきれないため）。
3. **SRTT / RTTVAR 計測と Delay-Based Backoff**：
   - RFC 6298 準拠の軽量 `srtt` / `rttvar` をスロットごとに更新。
   - `srtt > min_rtt * (ratio / 100.0) + margin_sec` を連続 2 回観測した場合（ただし 1 RTT に最大 1 回）、パケットロス発生前に `target_window = max(min_window_, target_window * 3 / 4)` かつ `token_bucket *= 0.5`、`gain_cycle_idx = 1`（Drainフェーズ）へ移行。
4. **チャンク別早期選択再送（Per-Chunk Selective RTO）**：
   - 従来の 64 スロット固定リング `send_ts[64]` に加え、スロット単位で動的配列（`std::vector<double> chunk_sent_ts`、`std::vector<uint8_t> chunk_retransmit_cnt`、最大 `total_chunks` 要素、転送終了時解放）を保持。
   - 動的 RTO：`rto = clamp(srtt + max(4.0 * rttvar, 0.5), rto_min_sec, rto_max_sec)`（RTTサンプル未取得時は `3.5s`）。
   - `PumpPendingChunks` ごとに（高負荷防止のため 250ms 間隔で走査）、`acked_ptr[i] == 0 && chunk_sent_ts[i] > 0 && (now - chunk_sent_ts[i]) >= rto` かつ `chunk_retransmit_cnt[i] < 6` のチャンクを **1回あたり最大 4 チャンク** だけ `pending_stack` へ先優先再投入し、`chunk_sent_ts[i]` を更新（重複再送防止）。
   - 再送発動時は `target_window` を緩やかに減衰（`max(min_window_, target_window * 3 / 4)`）。

### 3.2 Phase 3b：透過 Zstd ペイロード圧縮（身内全員導入時 + バニラ自動フォールバック）

#### ライブラリ選定
- `zstd`（Meta / BSD-3 + GPLv2 デュアルライセンス、静的リンク `libzstd_static`）。`src/third_party/zstd/` に追加。

#### ワイヤーフォーマット（16 バイト固定ヘッダ）
既存の 16 KB チャンク分割機構の**上位（生ペイロード配列）**を包むため、Steam P2P チャンク形式や ACK プロトコルを一切壊しません。

```text
Offset  Size  Field
0x00    4B    Magic = "HPAZ" (0x48, 0x50, 0x41, 0x5A)
0x04    1B    Version = 1
0x05    1B    Flags (bit0 = zstd_frame)
0x06    2B    Reserved = 0
0x08    4B    OrigSize (uint32 LE, 未圧縮時バイト長)
0x0C    4B    OrigCrc32 (uint32 LE, zlib-ng crc32 による整合性検証)
0x10    ...   Zstd Compressed Frame
```

#### 送受信フロー
- **送信側（`DetourStartTransfer`）**：
  - INI `mp_zstd_payload = 1` かつ `orig_size >= 65536` のときのみ実行。
  - `ZSTD_compressCCtx`（レベル `mp_zstd_level = 3`〜`6`、必要に応じ `ZSTD_c_nbWorkers = 2〜4`）で圧縮。
  - `16 + compressed_size < orig_size * 0.95`（5%以上縮んだ場合のみ）のとき、一時 `CPdxArray<uint8_t>` を構築して `g_orig_start_transfer` へ渡す。それ以外は生データをそのまま渡す。
- **受信側（新規 0-RVA フック 1 本）**：
  - Milestone 3b 着手時に、`rva_mp_recv_chunk`（`CTransfer::ReceiveChunk`）の呼び出し元／同クラス vtable から受信完了時のデータ結合関数（`CReceiveFileTransfer` の完了コールバックまたはデータ取得関数）を 0-RVA 特定してフックする。
  - 受信完了バッファの先頭 4 バイトが `"HPAZ"` かつ `Version == 1`、`OrigSize <= 512 MB` なら `ZSTD_decompress` を実行し、`crc32` を照合して元のバッファを復元。
  - 先頭が `"HPAZ"` でなければ **バニラ生データとして素通し**（受信側は常時バニラ・Zstd 両対応）。
  - 万が一デコード・CRC検証に失敗した場合はエラーログを出して安全にフェイルクローズ。

---

## 4. ランタイム CPUID ディスパッチ AVX2 最適化

### 4.1 ビルド分離設計（非AVX2機での 100% 安全性）
- `CMakeLists.txt` 全体のベースライン（`/O2 /W4 /fp:precise`、AVX2なし）は維持する。
- 新規翻訳単位 `src/games/hoi4/hoi4_avx2_kernels.cpp`（および `hoi4_avx2_kernels.h`）のみに `set_source_files_properties(... PROPERTIES COMPILE_OPTIONS "/arch:AVX2")` を適用。
- `plugin_main.cpp` 初期化時に `eng::cpu::SupportsAvx2()`（`CPUID` AVX2 + OSXSAVE + `_xgetbv(0) & 0x6 == 0x6`）を検証し、関数ポインタディスパッチテーブルへ登録する。
- **アライメント規約**：AVX2 カーネル内でも `_mm256_loadu_si256` / `_mm256_loadu_ps`（unaligned load）のみを使用し、`tools/audit_simd_alignment.py` のチェック対象に準拠させる。

### 4.2 v1.0 優先ターゲット（バニラ + QoL Mod 大戦期ホットパス）
1. `MapGraph::FrustumCullRange`（4-wide SSE2 → **8-wide AVX2** フラスタムカリング）
2. `CModifier::GetValue` / 小規模 Modifier スキャン & Bitset / BitMatrix 走査（8-wide AVX2）
3. `crt_memcmp` / `CEquipmentStockpile::IsAllZero`（32B/iter AVX2）
4. `Supply` 配列クリア・コピーおよび `GetSupplyMotorizationFactor`（AVX2 8-wide 融合）

---

## 5. MP 診断テレメトリ（ランチャー連携契約）

### 5.1 出力ファイル
`<log_dir>\hoi4_mp_telemetry.jsonl`（1行1JSON、既存 `eng::log` の非同期バックグラウンドドレインスレッド経由で出力するためゲームスレッドのブロックはゼロ）。

### 5.2 出力スキーマ（5秒ごと + MP転送イベント時）
```json
{
  "ts_ms": 124500,
  "kind": "tick_window",
  "profile": "mp_low_spec_rescue",
  "avx2_active": true,
  "hours_in_window": 24,
  "work_ms_p50": 18.4,
  "work_ms_p95": 42.1,
  "work_ms_max": 68.0,
  "duty_pct_ema": 34.2,
  "render_ms_p50": 9.8,
  "fps_actual": 32.5,
  "render_skip_pct": 48.0,
  "anim_skip_pct": 66.7,
  "lag_rescue_active": false,
  "bg_throttled": false
}
```
```json
{
  "ts_ms": 128000,
  "kind": "mp_transfer",
  "event": "completed",
  "orig_bytes": 24117248,
  "wire_bytes": 13631488,
  "zstd_used": true,
  "duration_sec": 8.42,
  "min_rtt_ms": 28.5,
  "srtt_ms": 46.2,
  "max_window": 24,
  "rtt_backoffs": 3,
  "early_retransmits": 2,
  "backpressure_pauses": 0
}
```
- ランチャーはこの JSONL を集計し、**「CPU逼迫（`duty_pct_ema >= 60%` / `lag_rescue_active` 多発）」** と **「回線混雑（`rtt_backoffs` / `early_retransmits` / `srtt >> min_rtt`）」** を自動診断してユーザーへ提示する。
