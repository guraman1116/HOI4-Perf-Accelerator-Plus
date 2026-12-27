- 修复列车炮分配给集团军后提示无法找到有效路径、停在原地的问题（#11，已包含在 v1.2.3 热修中）
- 修复贸易地图图标读取空资源列表时可能引发的崩溃（#8）
- 优化目标决议更新、军工组织和特殊项目的脚本查询，贸易资格缓存仅在单次国家扫描内复用
- 更新 engine_core 和 sig_engine，修复条件跳转重定位与签名覆盖配置校验。实机契约校验 `290/290` 零休眠，TNO 连续五年运行与自动存档通过

- Fixed railway guns getting stuck with “Unit cannot find a valid path to the target” after assignment to an army (#11, also included in the v1.2.3 hotfix)
- Fixed a possible crash when trade map icons read an empty resource list (#8)
- Optimized targeted decision updates and script lookups for military industrial organizations and special projects. Trade eligibility results are now reused only within a single country scan
- Updated engine_core and sig_engine to fix conditional branch relocation and signature override validation. Verified `290/290` contracts with none asleep and completed a five-year TNO run with all five annual autosaves
