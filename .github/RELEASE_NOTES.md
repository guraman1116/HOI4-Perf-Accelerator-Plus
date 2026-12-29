- 修复补给寻路（`SupplyDijkstra`）同分平局顺序偏差问题（#13）：切回与原版一致的二叉堆序并保留原版同分挑选逻辑，消除潜在路径错配与联机失步隐患
- 修复原版脚本窗口销毁子控件时的悬垂指针崩溃（`CScriptedWindow::RemoveWindow` UAF，#9）
- 重新启用并加固战区敌对区重建合并（`theatre_bundle`）：严格限定在 4 处纯割地作用域与和约结算内合并延迟重建，零额外开销且不影响每小时/每日模拟状态
- 同步四大核心 SDK（`sig_engine` / `algo_core` / `engine_core` / `clausewitz_kit`），实机契约校验 `293/293` 零休眠

- Fixed `SupplyDijkstra` tie-breaking mismatch (#13): restored exact vanilla binary-heap and equal-score selection order to eliminate supply-route divergence and multiplayer OOS risk
- Guarded a vanilla use-after-free crash in `CScriptedWindow::RemoveWindow` when scripted UI windows destroy child controls (#9)
- Re-enabled and hardened lossless theatre `EnemiesRebuildDirty` coalescing (`theatre_bundle`) under a strict 4-scope province-transfer + peace-treaty whitelist, avoiding hourly/daily simulation interference
- Synced all 4 core SDKs (`sig_engine`, `algo_core`, `engine_core`, `clausewitz_kit`); verified `293/293` contracts with none asleep
