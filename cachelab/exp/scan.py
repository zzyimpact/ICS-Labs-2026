#!/usr/bin/env python3
"""
scan.py - 实验用测量脚本（不属于官方评分流程）
用法: python3 scan.py <M> <N> [func索引列表...]
对每个已注册的转置函数：用 valgrind 生成 trace，按 test-trans.c 相同的规则
过滤，再用官方 csim-ref (s=5,E=1,b=5) 统计 hits/misses/evictions。
"""
import os
import re
import subprocess
import sys

HANDOUT = os.path.expanduser("~/ics-2026/cachelab/cachelab-handout")


def func_names():
    """按注册顺序取出各转置函数的名字"""
    src = open(os.path.join(HANDOUT, "trans.c")).read()
    m = re.search(r"void\s+registerFunctions\s*\(\s*\)\s*\{(.*?)\n\}",
                  src, re.S)
    body = m.group(1) if m else ""
    names = []
    for tok in re.finditer(r"registerTransFunction\(\s*(\w+)\s*,|"
                           r"\bRG\(\s*(\w+)\s*\)", body):
        names.append(tok.group(1) or tok.group(2))
    return names


def measure(M, N, idx):
    cmd = ("valgrind --tool=lackey --trace-mem=yes --log-fd=1 -v "
           "./tracegen -M %d -N %d -F %d" % (M, N, idx))
    p = subprocess.run(cmd, shell=True, cwd=HANDOUT, stdout=subprocess.PIPE)
    if p.returncode != 0:
        return None
    with open(os.path.join(HANDOUT, ".marker")) as f:
        ms, me = f.read().split()
    marker_start, marker_end = int(ms, 16), int(me, 16)

    out, flag = [], False
    for raw in p.stdout.decode(errors="replace").splitlines():
        if len(raw) < 5 or raw[0] != ' ' or raw[2] != ' ':
            continue
        if raw[1] not in ('S', 'M', 'L'):
            continue
        try:
            addr = int(raw[3:].split(',')[0], 16)
        except ValueError:
            continue
        if addr == marker_start:
            flag = True
        if flag and addr < 0xffffffff:
            out.append(raw)
        if addr == marker_end:
            break

    with open(os.path.join(HANDOUT, "trace.scan"), "w") as f:
        f.write("\n".join(out) + "\n")
    subprocess.run("./csim-ref -s 5 -E 1 -b 5 -t trace.scan > /dev/null",
                   shell=True, cwd=HANDOUT, check=True)
    with open(os.path.join(HANDOUT, ".csim_results")) as f:
        h, m_, e = f.read().split()
    return int(h), int(m_), int(e)


def main():
    M, N = int(sys.argv[1]), int(sys.argv[2])
    names = func_names()
    idxs = ([int(x) for x in sys.argv[3:]] if len(sys.argv) > 3
            else range(len(names)))
    print("=== M=%d N=%d ===" % (M, N))
    rows = []
    for i in idxs:
        res = measure(M, N, i)
        nm = names[i] if i < len(names) else "?"
        if res is None:
            print("%-3d %-16s INVALID" % (i, nm))
        else:
            rows.append((res[1], i, nm, res))
            print("%-3d %-16s hits:%-7d misses:%-7d evictions:%-7d" %
                  (i, nm, res[0], res[1], res[2]))
    print("--- 按 misses 排序（前 12）---")
    for misses, i, nm, res in sorted(rows)[:12]:
        print("%-3d %-16s misses:%-7d hits:%-7d evictions:%d" %
              (i, nm, res[1], res[0], res[2]))


if __name__ == "__main__":
    main()
