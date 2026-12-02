# Lab5 用户程序

本分支 lab5 保存 Lab5 的工程代码与全部实验材料。A 负责用户程序装载与退出等待，B 负责系统调用、异常恢复与 COW 写缺页，C 负责 fork 与地址空间复制。

## 目录结构

- `code/`：唯一的构建与评分工程。在该目录执行 `make`、`make qemu`、`make grade`。
- `report/`：实验报告与三人材料。
  - `materials/A/prompt-A.md`：A 部分四段式提示词。
  - `materials/B/`：B 的实现与验证材料、对接约定、双重 GDB 分析、证据截图与日志。

## B 部分材料索引

- [B 实现与验证总结](report/materials/B/B_materials.md)
- [双重 GDB 现场与 QEMU/TCG 分析](report/materials/B/GDB_OBSERVATIONS.md)
- [8 张截图和原始日志](report/materials/B/evidence/README.md)
- [A/C 对接约定](report/materials/B/INTERFACES_A_C.md)
- [独立 fixture 验证结果](report/materials/B/qemu-checks/README.md)

已完成：8 个目标编译单元检查、独立 fixture 的 11 个运行检查点、一次 SYS_putc 的用户态到内核再返回用户态的双重 GDB 记录。A/C 实际实现合入后执行完整联调与评分。
