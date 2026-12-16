# HOI4 身内マルチプレイ特化アップグレード計画（`docs/plan/`）

`HOI4-Perf-Accelerator` (`v1.2.0`) をベースにした **身内マルチプレイ特化フォーク（コアDLL）＋ .NET 8 カスタムランチャー** のリサーチ・設計・実装移行ドキュメント群です。

---

## ドキュメント一覧

| ファイル | 内容 |
|---|---|
| [`01_project_scope.md`](01_project_scope.md) | 確定要件、現行コード調査で見つかったMP・混雑回線の弱点、**v1.0 完成範囲（4本柱 & Non-Goals）**、完了の定義（DoD） |
| [`02_core_dll_design.md`](02_core_dll_design.md) | コアDLL（GPL-3.0フォーク）詳細設計：管理型プロキシ制御、MP-Aware Frame Governor v2、混雑回線耐性MP転送（Phase 3a + Zstd 3b）、ランタイムAVX2、テレメトリJSONL契約 |
| [`03_launcher_dotnet_design.md`](03_launcher_dotnet_design.md) | **.NET 8 (WPF) カスタムランチャー** 詳細設計：ソリューション構成、Steam連携起動フロー、4プリセット、ハードウェア自動診断、`manifest.json` 自動更新、`dlc_load.json` Mod同期、ログZIP収集 |
| [`04_phase2_backlog.md`](04_phase2_backlog.md) | **将来再開用バックログ**：初回スコープから除外した挙動改変（Tier 2：決定論的Tick間引き・小国AI休眠・VFSパッチ・近似）と高度施策（Hotjoin差分Zstdパッチ・D3D11戦術モード・戦闘/前線リバース）＋再開時の必須安全ゲート |
| [`05_implementation_roadmap.md`](05_implementation_roadmap.md) | 開発環境前提、Milestone 0〜3 の実装チェックリスト、変更対象ファイル一覧、`clumsy` による混雑回線テスト手順 |

---

## 全体アーキテクチャ概要

1. **コアDLL（GPL-3.0 フォーク）**
   - 既存 `src/games/hoi4/` + 4コアSDK の上に、**100% Bit-Exact（挙動不変）** のまま以下を強化：
     - **相手側PC救済**：Speed 1〜5 全域対応フレームガバナー ＋ Lag-Behind Rescue ＋ 3Dアニメ独立間引き
     - **混雑回線耐性**：低バースト・RTTインフレ検知・早期選択再送 ＋ 透過Zstd圧縮（バニラ自動フォールバック）
     - **ランタイムAVX2**：`hoi4_avx2_kernels.cpp` へ分離し実行時 `CPUID` で安全切替
2. **.NET 8 カスタムランチャー（`launcher/` 独立ソリューション）**
   - `version.dll` プロキシ＋ `launch_state.ini` / 環境変数連携により、**AV誤検知を避けつつ Steam P2P/SDR・オーバーレイを完全維持**。
   - ワンクリックで `Vanilla Clean`（野良MP用完全無効）⇔ 身内向け各プリセットを切替、自動更新・Modプレイセット同期・CPU/回線ボトルネック診断を一元化。

---

## 実装開始の第一歩

[`05_implementation_roadmap.md`](05_implementation_roadmap.md) の **Milestone 0** から着手します：
1. 現行のローカルビルド（`src\build.bat`）とオフラインテスト（`test_hoi4_offline.exe`）の疎通確認
2. 管理型プロキシの `mode=clean` / `launch_state.ini` 対応（`version_proxy.cpp` + `plugin_main.cpp`）
3. `launcher/Hoi4MpLauncher.sln` の初期生成（Milestone 1 開始）
