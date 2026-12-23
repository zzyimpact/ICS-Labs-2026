# PKU-ICS 2026 Labs & Lab Test 闭卷复习仓库

本仓库整理了 2026 年北京大学《计算机系统导论》（PKU-ICS）全部 8 个实验的官方 handout、writeup、满分实现代码（8 个 Lab 均 100/100）、2025 年 Lab Test 原题与参考答案解析，以及面向闭卷 Lab Test 的全套交互式 HTML 复习讲义。

> **隐私与脱敏说明**：仓库中全部源码、文档与笔记已完成脱敏处理（不含个人姓名与学号）；内嵌 Autolab 账号标识的个性化二进制文件（`bomb`、`ctarget`、`rtarget`、`starget`）已通过 `.gitignore` 排除。

---

## 目录结构

| 目录 | 内容说明 | 成绩 |
| :--- | :--- | :---: |
| [`datalab/`](./datalab/) | **L1 DataLab**：`datalab.pdf` + 完整 handout + 16 道位运算/补码/IEEE 754 题解 (`bits.c`) | 100/100 |
| [`bomblab/`](./bomblab/) | **L2 BombLab**：`bomblab.pdf` + `bomb675/` + 反汇编分析报告 (`report.md`, `notes.md`, `psol.txt`) | 100/100 |
| [`attacklab/`](./attacklab/) | **L3 AttackLab**：`attacklab.pdf` + `target706/`（含 `farm.c`, `cookie.txt`, `hex2raw`） | 100/100 |
| [`archlab/`](./archlab/) | **L4 ArchLab**：`archlab.pdf` + `archlab-handout/`（Part A `.ys`、Part B/C `.hcl`、工具链）+ `extra/` | 100/100 |
| [`cachelab/`](./cachelab/) | **L5 CacheLab**：`cachelab.pdf` + `cachelab-handout/`（`csim.c`, `trans.c` 及测试集）+ `exp/` | 100/100 |
| [`shelllab/`](./shelllab/) | **L6 ShellLab**：`tshlab.pdf` + `tshlab-handout/`（`tsh.c` 及 31 个测试 trace） | 100/100 |
| [`malloclab/`](./malloclab/) | **L7 MallocLab**：`malloclab.pdf` + `malloclab-handout/`（最终 `mm.c`）+ `versions/` 迭代记录 | 100/100 |
| [`proxylab/`](./proxylab/) | **L8 ProxyLab**：`proxylab.pdf` + `proxylab-handout/`（`proxy.c`, `cache.c`, `cache.h`, `tiny/`）+ 报告与演示 | 100/100 |
| [`2025-labtest/`](./2025-labtest/) | **2025 年 Lab 测验原题与参考解析**：`2025Lab测验-无答案.pdf` + [`2025Lab测验-答案与解析.md`](./2025-labtest/2025Lab测验-答案与解析.md) | 50 题全解 |
| [`review/`](./review/) | **闭卷 Lab Test 交互式复习讲义（HTML）**：打开 [`review/index.html`](./review/index.html) 即可浏览全部 L0~L8 讲义 | 9 份 HTML |
| [`notes/`](./notes/) | 课程期末学习规划笔记 | — |

---

## 闭卷 Lab Test 复习入口（推荐直接用浏览器打开）

打开 [`review/index.html`](./review/index.html) 即可进入总目录，或直接打开各模块独立 HTML（支持离线浏览、深色模式、真题/模拟题即时判分与考前 3 分钟记忆卡）：

- **L0（20 分）**：[`review/lab0-linux-toolchain.html`](./review/lab0-linux-toolchain.html) — Linux 命令行、权限、SSH/SCP、Makefile、GCC 与 Binutils
- **L1（10 分）**：[`review/lab1-datalab.html`](./review/lab1-datalab.html) — DataLab 位运算套路、补码、IEEE 754 与 2026 全部 16 题
- **L2（10 分）**：[`review/lab2-bomblab.html`](./review/lab2-bomblab.html) — BombLab GDB 断点原理、命令速查与 x86-64 反汇编口诀
- **L3（10 分）**：[`review/lab3-attacklab.html`](./review/lab3-attacklab.html) — AttackLab 栈溢出、CI/ROP、ASLR/NX/Canary 绕过与 `hex2raw`
- **L4（10 分）**：[`review/lab4-archlab.html`](./review/lab4-archlab.html) — ArchLab `iopq`、流水线演化与 `c = cpe + 2*ac` 关键路径优化
- **L5（10 分）**：[`review/lab5-cachelab.html`](./review/lab5-cachelab.html) — CacheLab `(s,E,b)`、Valgrind Trace、`getopt` 与矩阵分块转置
- **L6（10 分）**：[`review/lab6-shelllab.html`](./review/lab6-shelllab.html) — ShellLab `tsh` vs 真实 Shell、进程组、信号防竞态与 `sigsuspend`
- **L7（10 分）**：[`review/lab7-malloclab.html`](./review/lab7-malloclab.html) — MallocLab 8 字节对齐、`mem_sbrk`、$2^{32}$ 偏移优化与 `mm_checkheap`
- **L8（10 分）**：[`review/lab8-proxylab.html`](./review/lab8-proxylab.html) — ProxyLab HTTP/1.0、并发、读写锁缓存、健壮性与网络编程基础
