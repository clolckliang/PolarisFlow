# 文档索引

PolarisFlow 的文档按用途分组。状态以 [路线图](roadmap.md) 和 [v0.4.0 发行说明](release-v0.4.0.md) 为准；历史实验记录保留原文，不回写成当前结论。

## 入门与使用

- [PotPlayer / FRC 快速上手](frc-quickstart.md)：安装、选择滤镜、环境变量、验证与回滚；
- [v0.4.0 发行说明](release-v0.4.0.md)：包内容、安装方式、校验值、已知限制；
- [OSD 接口、浮层与诊断记录](osd.md)：快照/浮层/诊断页的现状与待补项；
- [诊断窗口使用](osd-diagnostics-ui.md)：`--diag-window`、JSON/CSV 导出、回放回归；
- [发布检查清单](release-checklist.md)：发布前需要确认的工程项。

## 路线与任务

- [端到端路线图](roadmap.md)：M2–M8、验收条件与当前状态；
- [开发任务与接口清单](deepseek-tasks.md)：按编号的完成/暂停/待做事项；
- [v0.4 开发计划（历史归档）](plan-v0.4.md)：当时的性能基线与方案取舍；
- [M2 后续与 AV/OSD/CP 记录](m2-followups.md)：按时间保留的实测与交接记录。

## 设计与实现

- [算法与工程取舍](design.md)；
- [Windows 环境基线](environment.md)；
- [MPC-VR 只读适配器](mpcvr.md)（旧路径，保留诊断用途）；
- [M5 画质实验笔记](mvu-notes.md)；
- [M6 神经融合决策包](m6-neural-rfc.md)。

## 控制、OSD 与面板（v0.4.0 实现记录）

- [CP-01 配置服务](cp-01-control.md)：能力表、修订号、预览事务、热应用、持久化、设备丢失回退；
- [CP-02 属性页](cp-02-page.md)：分页、A/B/生效值、锁定、GPU 延迟保存；
- [CP-03 独立面板](cp-03-panel.md)：实例握手、命名管道通道、断连撤销、诊断/算法/预设；
- [OSD 性能与算法页](osd.md)：`IFrcPerf`/`IFrcAlgo` 与未支持字段；
- [AV 同步测量方法](av-sync-method.md)：探针、阈值穿越、PresentMon 边界。

## 验证与结果

- [画质与实播验证记录](validation.md)：PSNR、遮挡、层级搜索、PotPlayer 实播；
- [v0.3 离线结果](results-v03.txt)：历史基线输出；
- [同步验收记录](m2-followups.md)：拖动矩阵、AV-05 待补项。

## 参考与样稿

- [NOTICE：许可与第三方声明](../NOTICE.md)、[MPC-VR GPL-3.0 全文](../third_party/mpc-vr-GPL-3.0.md)；
- [第三方依赖与许可](third-party.md)；
- [PotPlayer OSD 交互样稿](potplayer-osd.html)（浏览器打开，读数为模拟值）；
- [Preview 请求示例](preview-request.example.json)（协议样例，不能作为播放器配置加载）。

## 文档约定

1. **当前状态**放在路线图、发行说明和本索引；历史记录只追加、不改写当时结论。
2. 文件路径、环境变量与命令必须可直接复制执行；不可执行的示例要明确标注。
3. 不记录个人路径、片名或影音内容；诊断导出同样遵守。
4. 状态变化时同步更新 `roadmap.md` 的状态列与 `deepseek-tasks.md` 的勾选项。
