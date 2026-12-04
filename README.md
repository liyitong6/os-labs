# Lab5 用户程序

本分支 `lab5` 保存 riscv64-ucore Lab5 的完整工程代码、实验报告与验证材料。小组分工如下：

- **A（2413524）**：PCB 初始化、用户程序装载、进程退出与等待回收、实验总报告整理；
- **B（2412933）**：系统调用分发、异常恢复、调度迁移、COW 写缺页与双重 GDB 调试；
- **C（2413646）**：`fork`、地址空间复制、COW 共享映射、内存回收与整组联调评分。

## 目录结构

- `code/`：唯一的构建与评分工程。在该目录执行 `make`、`make qemu`、`make grade`。
- `report.md`：Lab5 小组实验总报告。
- `prompt.md`：三人实验提示词与 spec 汇总。
- `report/`：分模块原始材料、调试记录、日志与现场截图。
  - `report/materials/A/prompt-A.md`：A 模块四段式提示词。
  - `report/materials/B/`：B 模块实现说明、接口约定、双重 GDB 分析、截图与原始日志。
  - `report/2413646/`：C 模块实现小结、提示词与评分/COW 截图。

## 核心材料索引

- [Lab5 实验总报告](report.md)
- [Lab5 提示词汇总](prompt.md)
- [B 模块实现与验证总结](report/materials/B/B_materials.md)
- [双重 GDB 现场与 QEMU/TCG 分析](report/materials/B/GDB_OBSERVATIONS.md)
- [双重 GDB 现场截图与原始日志](report/materials/B/evidence/README.md)
- [模块接口对接约定](report/materials/B/INTERFACES_A_C.md)
- [B 模块独立验证记录](report/materials/B/qemu-checks/README.md)
- [C 模块实现小结](report/2413646/report_2413646_draft.md)

## 当前状态

A/B/C 三部分实现均已合入 `code/` 并完成联调：

- `make grade`（QEMU 4.1.1）：13 个官方测例全部通过，总分 **130/130**；
- `make build-cowtest && make qemu`：COW 专项与只读权限回归通过（`cowtest pass.` + `init check memory pass.`）；
- 双重 GDB 完成一次 `SYS_putc` 用户态到内核态再返回用户态的完整往返追踪与源码分析。
