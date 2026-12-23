# x86-64 程序分析与 GDB 调试教学实验证据记录

## 实验规范摘要

- 来源：`bomblab.pdf`，共 7 页，已完整阅读。
- 实验必须在课程 xLab 容器中进行；实验二进制不应在本地运行。
- 正式阶段为 `phase_1` 到 `phase_6`，分值依次为 15、15、15、15、20、20。
- 每次失败处理最多扣 0.5 分，累计最多扣 20 分；writeup 明确要求不要暴力枚举。
- 可用输入文件重放已完成阶段；完成阶段输入后从程序正常入口继续。
- `phase_5` 的阶段输入只能包含数字和字母。
- 允许使用 GDB 断点、单步、反汇编、寄存器和内存检查；禁止用 `jump` 或修改寄存器/内存绕过阶段逻辑。
- 最终验证必须从正常入口连续经过六个正式阶段。

## 远程环境与实验文件

- SSH 别名：`ics`
- 主机：`tc-01a0a3795d68`
- 用户：`<student>`
- 实验目录：`/home/<student>/ics-2026/bomb247`
- 归档：`bomb247.tar`
- 归档 SHA-256：`7c719ddfd33710e258786a69d15d159f2bed55b693c40130f4a92bcc77188cf0`
- 实验二进制：64-bit LSB PIE x86-64 ELF，未剥离，含 debug_info。
- README：`This is bomb 247 for lab bomblab.`

## 初始静态观察

`nm -C bomb` 显示正式函数地址（文件内偏移）为：

```text
phase_1 0x1571
phase_2 0x1591
phase_3 0x15e5
phase_4 0x1783
phase_5 0x17da
phase_6 0x184f
explode_bomb 0x1d57
```

主要函数关系和约束：

- `phase_1` 调用 `strings_not_equal`，比较输入与只读字符串 `0x3218`。
- `phase_2` 调用 `read_six_numbers`，先要求前两项为 `0, 1`，之后每项等于前两项之和。
- `phase_3` 用格式串 `"%d %c %d"` 读取整数、字符、整数，通过 `0..7` 的跳转表选择整数/字符配对。
- `phase_4` 用 `"%d %d"` 读取两个整数，第二个整数要求在 `2..4`，第一个整数必须等于 `func4(5, second)`。
- `phase_5` 用 `"%d %d"` 读取两个整数，将第一个整数与 `0xf` 相与后沿 `array.0` 迭代到 15，并检查步数与累加和。
- `phase_6` 读取六个整数，要求是 `1..6` 的无重复排列，再按节点编号重排静态链表，最终链表节点值非递减（汇编为 `cmp current,next; jle`）。

节点静态数据（`objdump -s --section=.data`）为：

```text
node1: value=108, index=1, next=node2
node2: value=199, index=2, next=node3
node3: value=963, index=3, next=node4
node4: value=176, index=4, next=node5
node5: value=254, index=5, next=node6
node6: value=772, index=6, next=NULL
```

因此按非递减值排序的编号应为 `1 4 2 5 6 3`。

## 动态证据与最终验证

- GDB 在 `phase_1` 入口用 `x/s $rdi` 观察到输入与 `0x3218` 的只读字符串完全一致。
- `phase_2` 解析后栈数组为 `0 1 1 2 3 5`。
- `phase_3` 最终字符比较前观察到索引字段为 0、整数为 984、字符为 `121 ('y')`，期望字符码 `%eax=121`。
- `phase_4` 比较前观察到 `func4` 返回 `%eax=24`，第二个参数为 2。
- `phase_5` 循环结束处观察到 `%edx=1`、`%ecx=15`、终止表值 15。
- `phase_6` 读取的排列为 `1 4 2 5 6 3`；节点值和链接关系已通过 GDB 检查。
- 修正输入后，带 `explode_bomb` 保护断点的正常入口 GDB 运行连续经过六阶段，并正常退出；失败处理函数断点未命中。
- 远程 `./bomb psol.txt` 输出全阶段完成提示，退出状态为 0。没有直接查询 Autolab scoreboard。

第一次候选使用了错误的 phase_6 顺序 `3 6 5 2 4 1`。GDB 在 `explode_bomb` 入口断点停下，回溯为 `explode_bomb <- phase_6 <- main`；失败处理函数主体未执行，也未进入其 `send_msg`。此前 phase_1 至 phase_5 已通过并到达 phase_6。该受保护的失败路径入口观察已在报告中如实记录。

最终远程 `psol.txt` SHA-256：`902ae3658981e87b7d5a0ef3d5e9fc522ddf13768f7891cd1fef8c9ff4058cb4`。
