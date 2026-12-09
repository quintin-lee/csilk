# Workflow & Agent Orchestration Engine (Moved to `csilk-dev/csilk-ai`)

> [!NOTE]
> The **Workflow**, **AI Drivers**, **Vector DB**, **Raft**, and **MCP** packages have been extracted out of the core `csilk` repository into [**csilk-dev/csilk-ai**](https://github.com/csilk-dev/csilk-ai).

See the up-to-date Workflow documentation in `csilk-ai`:
- [Workflow Design (English)](https://github.com/csilk-dev/csilk-ai/blob/master/docs/en/workflow.md)
- [Workflow Design (中文)](https://github.com/csilk-dev/csilk-ai/blob/master/docs/zh-CN/workflow.md)
- Source package: `csilk-ai/packages/workflow/`
- Since `csilk-ai v2.1.0+`, `csilk_workflow` splits into `csilk_workflow::core`, `csilk_workflow::agent`, and `csilk_workflow::grid` sub-targets (with umbrella `csilk_workflow::workflow`) and gates implicit `/workflow/ui` route registration via `CSILK_WORKFLOW_UI_AUTO_REGISTER`.
