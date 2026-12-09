# 任务流工作流与智能体编排引擎（已迁至 `csilk-dev/csilk-ai`）

> [!NOTE]
> **Workflow**、**AI 驱动**、**Vector 向量数据库**、**Raft 共识** 与 **MCP** 扩展包已从 `csilk` 主仓库拆分并迁移至独立伴生仓库 [**csilk-dev/csilk-ai**](https://github.com/csilk-dev/csilk-ai)。

最新文档与源码请查阅 `csilk-ai`：
- [工作流设计文档（中文）](https://github.com/csilk-dev/csilk-ai/blob/master/docs/zh-CN/workflow.md)
- [Workflow Design (English)](https://github.com/csilk-dev/csilk-ai/blob/master/docs/en/workflow.md)
- 源码包位置：`csilk-ai/packages/workflow/`
- 自 `csilk-ai v2.1.0+` 起，`csilk_workflow` 拆分为 `csilk_workflow::core`、`csilk_workflow::agent` 与 `csilk_workflow::grid` 子目标（保留伞形目标 `csilk_workflow::workflow`），并通过 `CSILK_WORKFLOW_UI_AUTO_REGISTER` CMake 选项控制 `/workflow/ui` 隐式路由注册。
