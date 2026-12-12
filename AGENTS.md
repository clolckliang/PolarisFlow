# PolarisFlow 开发入口

本文件适用于整个仓库。开始任务时，先读 [agent.md](agent.md) 中的工程约束和验证表，再查看与本次改动相关的源码。详细约定统一维护在该文件中。

- RX 590 8GB 是首要目标。保留无需 Vulkan SDK 的 CPU 构建。
- Windows 命令见 [README.md](README.md)，画质对照和实机记录见 [docs/validation.md](docs/validation.md)。
- 交付时区分本地验证、软件 Vulkan 和真实显卡数据。说明未执行的测试及原因。
