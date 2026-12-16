# 03. .NET 8 カスタムランチャー詳細設計書（v1.0）

身内メンバー（特に相手側PC）が **手動ファイル配置・INI編集・野良マルチ時の抜き差し** を一切意識せず、常に全員同一の安全な環境でマルチプレイを開始できる Windows 10/11 専用ランチャーの設計書です。

---

## 1. 技術スタックと配布形態

| 項目 | 選定 | 理由 |
|---|---|---|
| **フレームワーク** | **.NET 8 (`net8.0-windows`) + WPF** | ローカルに `.NET 8.0.301` 導入済み。Windows 10/11 ネイティブで安定性が高く、単一EXE公開が可能 |
| **MVVM / DI** | `CommunityToolkit.Mvvm` + `Microsoft.Extensions.DependencyInjection` | ボイラープレート削減・テスト容易性確保 |
| **テスト** | `xUnit` | Core ロジック（VDFパース、INI生成、SHA-256検証、`dlc_load.json` 同期、JSONL集計）をGUIなしで自動テスト |
| **配布形式** | **Self-Contained 単一EXE (`win-x64`)** または **Framework-Dependent 単一EXE** | 相手側PCに `.NET Desktop Runtime` 未導入でも動く Self-Contained 単一EXE を標準リリースとする（圧縮有効で約 25〜35 MB） |
| **配置場所** | リポジトリ内 `launcher/`（独立ソリューション） | コアDLL（GPL-3.0）とは別プロセス・別ソリューションとして明確に分離 |

---

## 2. ソリューション & ディレクトリ構成

```text
launcher/
├── Hoi4MpLauncher.sln
├── src/
│   ├── Hoi4MpLauncher.Core/             # UI非依存のビジネスロジック（単体テスト対象）
│   │   ├── Detection/
│   │   │   ├── SteamPathLocator.cs      # レジストリ + libraryfolders.vdf から HOI4 検出
│   │   │   └── HardwareInspector.cs     # CPUID(AVX2/コア構成)・RAM・GPU 診断 → 推奨プリセット判定
│   │   ├── Profiles/
│   │   │   ├── LaunchProfile.cs         # プロファイルモデル & 既定4プリセット定義
│   │   │   └── IniGenerator.cs          # hoi4_perf_accel.ini & launch_state.ini 生成
│   │   ├── Deployment/
│   │   │   ├── ProxyDeployer.cs         # version.dll / hoi4_perf_accel.dll の配置・SHA-256検証・復元
│   │   │   └── ReleaseUpdater.cs        # GitHub Releases / manifest.json からの自動更新
│   │   ├── Mods/
│   │   │   └── PlaysetSyncService.cs    # Documents\...\dlc_load.json 読込・共有コード化・適用
│   │   ├── Launch/
│   │   │   └── GameLaunchService.cs     # Steam URI 起動 & %command% ラッパー起動
│   │   └── Diagnostics/
│   │       ├── TelemetryAnalyzer.cs     # hoi4_mp_telemetry.jsonl 解析（CPU vs 回線診断）
│   │       └── LogBundleService.cs      # log / csv / jsonl / oos / crashes 一括ZIP化
│   └── Hoi4MpLauncher.App/              # WPF デスクトップUI
│       ├── App.xaml / MainWindow.xaml
│       ├── ViewModels/
│       └── Views/                       # Dashboard / Mods / Diagnostics / Settings
└── tests/
    └── Hoi4MpLauncher.Tests/            # xUnit テストプロジェクト
```

---

## 3. 起動フローと管理型プロキシ連携

### 3.1 通常起動（デフォルト：Steam URI 方式）
Steam の「起動オプション」編集すら不要な、身内メンバー向けの最簡単フローです。

```mermaid
sequenceDiagram
    participant U as ユーザー
    participant L as Hoi4MpLauncher (.NET)
    participant FS as HOI4_DIR/plugins/
    participant ST as Steam Client
    participant G as hoi4.exe + version.dll

    U->>L: プリセット選択 →「起動」クリック
    L->>L: 1. アップデート確認 & DLL SHA-256 検証
    L->>FS: 2. version.dll & hoi4_perf_accel.dll 同期（差分時のみ）
    L->>FS: 3. 選択プロファイルの INI 生成 & launch_state.ini 書込
    L->>ST: 4. steam://rungameid/394360 を実行
    ST->>G: 5. Steam P2P/SDR & オーバーレイ付きで hoi4.exe 起動
    G->>FS: 6. version.dll が launch_state.ini を読込
    alt mode == clean
        G-->>G: プラグイン未ロード（完全バニラ起動）
    else mode == accel
        G-->>G: config_path / log_dir を使って加速DLL初期化
    end
```

### 3.2 ラッパー起動（上級オプション：`--wrap %command%`）
Steam の起動オプションに `"C:\...\Hoi4MpLauncher.exe" --wrap %command%` を設定した場合：
- Steam の「プレイ」ボタンから直接ランチャー（またはサイレント起動）が呼ばれ、環境変数（`HOI4_MP_MODE`, `HOI4_MP_CONFIG_PATH`, `HOI4_MP_LOG_DIR`）を直接注入したうえで後続の `%command%` を実行します。

### 3.3 既存 `version.dll` との競合安全策
- ランチャーが初回配置時に `<HOI4_DIR>\version.dll` が既に存在し、既知のSHA-256（自社プロキシまたは現行公式プロキシ）と異なる場合は **無断上書きを禁止** し、警告ダイアログを出してユーザー確認を取ります。
- アンインストール／完全復元ボタンで `version.dll` と管理下ファイルをワンクリック削除可能。

---

## 4. 既定の 4 プリセット定義

ユーザーが迷わないよう、初回は目的別の 4 プリセットを用意します（詳細パラメータは上級者タブで個別オーバーライド可）。

| プリセットID | 表示名 | 対象 | 主な設定値 |
|---|---|---|---|
| `vanilla_clean` | **Vanilla Clean（野良MP・完全無効）** | 野良マルチ・切り分け | `launch_state.ini` に `mode = clean`（DLL一切未ロード） |
| `mp_standard` | **MP Standard（標準マルチ）** | 標準〜高スペックPC・安定回線 | `mp_all_speed_governor=1`, `mp_target_render_ms=16` (60fps), `mp_lag_rescue_enable=1` (`duty=60%`, `max=50ms`), `entity_anim_interval_ms=33`, `mp_congestion_profile=0` (`init=16`, `max=32`), `mp_zstd_payload=1` |
| `mp_low_spec_rescue` | **MP Low-Spec Rescue（相手側PC救済）** | ノートPC・ミドル以下・Lag-Behind対策 | `mp_all_speed_governor=1`, `mp_target_render_ms=33` (30fps), `mp_interactive_render_ms=16`, `mp_lag_rescue_enable=1` (`duty=45%`, `max=66ms`), `entity_anim_interval_ms=80` (~12fps), `mp_congestion_profile=1`, `mp_zstd_payload=1` |
| `mp_congested_net` | **MP Congested Net（混雑回線・安定重視）** | マンション共有・Wi-Fi・高ジッター回線 | 描画設定は Standard 相当、`mp_congestion_profile=1` (`init=8`, `max=20`, `init_burst=4`, `min=4`), `mp_rtt_backoff_enable=1` (`140% + 25ms`), `mp_per_chunk_rto_enable=1` (`2.5s`), `mp_zstd_payload=1` (`level=5`) |

> [!NOTE]
> `mp_zstd_payload` はダッシュボード上に独立トグル（**「身内Zstd圧縮（未導入者がいる場合はOFF）」**）を置き、バニラ未導入メンバーが1人混ざる日でも1クリックでバニラ互換へ戻せるようにします。

---

## 5. ハードウェア自動診断（`HardwareInspector.cs`）

初回起動時に以下を自動取得し、画面表示＋推奨プリセットを自動ハイライトします：
- **CPU**：`System.Runtime.Intrinsics.X86.Avx2.IsSupported`、論理／物理コア数、P/Eハイブリッド構成判定（`GetSystemCpuSetInformation` P/Invoke）
- **RAM**：総物理メモリ量（`GlobalMemoryStatusEx`）
- **GPU**：Win32_VideoController 名・VRAM（内蔵GPU判定の参考）
- **推奨ロジック例**：
  - 論理コア数 ≤ 8、または RAM ≤ 8 GB、または内蔵GPUのみ → `MP Low-Spec Rescue` を推奨
  - それ以外 → `MP Standard` を推奨（AVX2未対応時は情報バッジ表示のみ、DLL側が自動でSSE2フォールバック）

---

## 6. 自動アップデート & マニフェスト仕様

### `manifest.json`（GitHub Releases の最新リリースアセットとして配信）
```json
{
  "schema_version": 1,
  "release_tag": "v1.0.0",
  "published_at": "2026-12-20T12:00:00Z",
  "min_hoi4_version": "1.20.1",
  "files": {
    "version_proxy_dll": {
      "url": "https://github.com/<owner>/<repo>/releases/download/v1.0.0/version.dll",
      "sha256": "<64-hex>"
    },
    "core_plugin_dll": {
      "url": "https://github.com/<owner>/<repo>/releases/download/v1.0.0/hoi4_perf_accel.dll",
      "sha256": "<64-hex>"
    },
    "launcher_exe": {
      "url": "https://github.com/<owner>/<repo>/releases/download/v1.0.0/Hoi4MpLauncher.exe",
      "sha256": "<64-hex>"
    }
  },
  "notes": "Initial v1.0 release"
}
```
- ダウンロード時は必ず一時ファイルへ保存 → SHA-256 検証 → アトミック置換。
- ランチャー画面ヘッダに **「コアバージョン + 短縮ハッシュ（先頭8文字）」** を常時表示し、Discord等で「全員同じハッシュか」を2秒で確認できる設計にする。

---

## 7. Mod プレイセット同期（`PlaysetSyncService.cs`）

バニラ + QoL Mod のマルチで頻発する「1人だけModが足りない・ロード順が違う」を解消します。
- 対象ファイル：`%USERPROFILE%\Documents\Paradox Interactive\Hearts of Iron IV\dlc_load.json`
- **エクスポート**：`enabled_mods` 配列＋各 `.mod` ファイルの `name` / `remote_file_id`（Steam Workshop ID）を抽出し、短い共有JSON（またはBase64共有コード）を生成。
- **インポート & 検証**：
  - 相手側が共有コードを貼り付けると、ローカルの `workshop\content\394360\<id>` に全Modが存在するか自動チェック。
  - 未購読Modがあれば Steam Workshop ページ（`steam://url/CommunityFilePage/<id>`）を開くボタンを一覧表示。
  - 全Modが揃っていれば既存 `dlc_load.json` を `.bak` バックアップしたうえで適用。

---

## 8. 診断ビューア & ログ収集（`TelemetryAnalyzer.cs` / `LogBundleService.cs`）

- ゲーム終了後（またはプレイ中のリアルタイム更新）に `hoi4_mp_telemetry.jsonl` を読み込み、直近セッションの以下をサマリ表示：
  - **CPU健全性**：Tick `work_ms` (p50 / p95 / max)、Duty Cycle、Lag-Behind Rescue 発動回数
  - **回線健全性**：転送時 `min_rtt` / `srtt`、RTTバックオフ回数、早期再送回数、Zstd削減率（例：`24.1 MB → 13.6 MB (-43.5%)`）
  - **自動一言判定**：例 `CPU余裕あり・回線混雑を検知 → MP Congested Net プリセットを推奨`
- **「診断ログをZIPで保存」ボタン**：以下を1つのZIPにまとめてエクスプローラーで開く：
  - `hoi4_perf_accel.log` / `hoi4_mp_telemetry.jsonl` / `hoi4_perf_accel_summary.txt` / `hoi4_perf_accel_days.csv`
  - 使用中 `active.ini`（個人情報を含まない形式）
  - 直近の `%USERPROFILE%\Documents\Paradox Interactive\Hearts of Iron IV\oos\` および `crashes\`（最新3件まで）
