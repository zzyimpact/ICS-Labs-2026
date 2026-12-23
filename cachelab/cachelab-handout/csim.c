/*
 * PKU-ICS Cache Lab - Part A
 * 姓名：<REDACTED>
 * 学号：<REDACTED>
 * 功能：Cache 模拟器
 *
 * csim.c - 读入 valgrind 生成的访存 trace，模拟一个组相联度、
 *          行数、块大小均可由命令行指定的 Cache，替换策略为 LRU，
 *          运行结束后调用 printSummary 输出 hits/misses/evictions。
 *
 * 用法: ./csim [-hv] -s <s> -E <E> -b <b> -t <tracefile>
 *   -s  组索引位数，组的数量 S = 2^s
 *   -E  相联度，每组的行数
 *   -b  块偏移位数，块大小 B = 2^b
 *   -t  待回放的 valgrind trace 文件
 *   -v  逐条打印访存结果，便于与 csim-ref 对比调试
 */

#include <stdio.h>
#include <stdlib.h>
#include <getopt.h>
#include <unistd.h>
#include "cachelab.h"

/* Cache 中的一行：有效位、标记位，以及最近一次被使用的时刻 */
typedef struct {
    int valid;                  /* 有效位，0 表示该行是空闲的 */
    unsigned long long tag;     /* 标记位 */
    unsigned long long used;    /* 最近使用时刻，越小表示越久未使用 */
} line_t;

/* 全局的 Cache 参数与统计数据 */
static line_t *cache = NULL;    /* 展平的二维数组：cache[set * E + way] */
static unsigned long long set_mask = 0;  /* 组索引掩码，即 S - 1 */
static int s_bits = 0;          /* 组索引位数 s */
static int e_lines = 0;         /* 相联度 E */
static int b_bits = 0;          /* 块偏移位数 b */
static int verbose = 0;         /* -v 详细输出开关 */
static int hit_count = 0;
static int miss_count = 0;
static int eviction_count = 0;
static unsigned long long clock_tick = 0;  /* 单调递增的逻辑时钟 */

/*
 * usage - 打印命令行用法说明
 */
static void usage(const char *prog)
{
    printf("Usage: %s [-hv] -s <num> -E <num> -b <num> -t <file>\n", prog);
    printf("Options:\n");
    printf("  -h         Print this help message.\n");
    printf("  -v         Optional verbose flag.\n");
    printf("  -s <num>   Number of set index bits.\n");
    printf("  -E <num>   Number of lines per set.\n");
    printf("  -b <num>   Number of block offset bits.\n");
    printf("  -t <file>  Trace file.\n");
}

/*
 * alloc_cache - 按 (s, E) 动态分配 Cache 存储空间并全部置为无效
 *   成功返回 1，参数过大或内存不足返回 0
 */
static int alloc_cache(void)
{
    unsigned long long num_sets = 1ULL << s_bits;
    unsigned long long total;
    unsigned long long i;

    /* 防止乘法溢出，同时避免申请超出实际内存的规模 */
    if ((unsigned long long)e_lines > (1ULL << 40) / num_sets)
        return 0;

    total = num_sets * (unsigned long long)e_lines;
    cache = malloc((size_t)total * sizeof(line_t));
    if (cache == NULL)
        return 0;

    for (i = 0; i < total; i++) {
        cache[i].valid = 0;
        cache[i].tag = 0;
        cache[i].used = 0;
    }
    set_mask = num_sets - 1;
    return 1;
}

/*
 * free_cache - 释放 Cache 占用的内存，避免内存泄漏
 */
static void free_cache(void)
{
    free(cache);
    cache = NULL;
}

/*
 * cache_access - 模拟一次数据访存，并更新统计计数
 *   addr:     64 位内存地址（假定访存不会跨越块边界，故忽略 size）
 *   evicted:  输出参数，为 1 表示本次缺失替换掉了一行
 *   返回值:   1 表示命中，0 表示缺失
 */
static int cache_access(unsigned long long addr, int *evicted)
{
    unsigned long long set_index = (addr >> b_bits) & set_mask;
    unsigned long long tag = addr >> (b_bits + s_bits);
    line_t *set = cache + set_index * (unsigned long long)e_lines;
    int way;
    int victim = -1;

    *evicted = 0;

    /* 第一步：在本组中查找标记相同的有效行 */
    for (way = 0; way < e_lines; way++) {
        if (set[way].valid && set[way].tag == tag) {
            set[way].used = ++clock_tick;
            hit_count++;
            return 1;
        }
    }

    /* 第二步：缺失。优先使用空闲行，本组已满时替换最久未使用的行 */
    miss_count++;
    for (way = 0; way < e_lines; way++) {
        if (!set[way].valid) {
            victim = way;
            break;
        }
    }
    if (victim < 0) {
        victim = 0;
        for (way = 1; way < e_lines; way++) {
            if (set[way].used < set[victim].used)
                victim = way;
        }
        eviction_count++;
        *evicted = 1;
    }

    set[victim].valid = 1;
    set[victim].tag = tag;
    set[victim].used = ++clock_tick;
    return 0;
}

/*
 * print_result - 在 verbose 模式下打印一次访存的结果
 *   输出格式与 csim-ref 保持一致："miss "、"hit "、"eviction "
 */
static void print_result(int is_hit, int evicted)
{
    if (!verbose)
        return;
    printf("%s ", is_hit ? "hit" : "miss");
    if (evicted)
        printf("eviction ");
}

/*
 * main - 解析命令行参数、回放 trace 文件并输出统计结果
 */
int main(int argc, char *argv[])
{
    char *trace_file = NULL;
    char buf[128];
    FILE *fp;
    int opt;

    while ((opt = getopt(argc, argv, "hvs:E:b:t:")) != -1) {
        switch (opt) {
        case 'h':
            usage(argv[0]);
            return 0;
        case 'v':
            verbose = 1;
            break;
        case 's':
            s_bits = atoi(optarg);
            break;
        case 'E':
            e_lines = atoi(optarg);
            break;
        case 'b':
            b_bits = atoi(optarg);
            break;
        case 't':
            trace_file = optarg;
            break;
        default:
            usage(argv[0]);
            return 1;
        }
    }

    /* 参数合法性检查：s、E、b 必须为正，且 s + b 不能超过地址位数 */
    if (trace_file == NULL || s_bits < 1 || e_lines < 1 || b_bits < 1 ||
        s_bits + b_bits > 62) {
        fprintf(stderr, "%s: 参数缺失或不合法\n", argv[0]);
        usage(argv[0]);
        return 1;
    }

    if (!alloc_cache()) {
        fprintf(stderr, "%s: Cache 存储空间分配失败\n", argv[0]);
        return 1;
    }

    fp = fopen(trace_file, "r");
    if (fp == NULL) {
        fprintf(stderr, "%s: 无法打开 trace 文件 %s\n", argv[0], trace_file);
        free_cache();
        return 1;
    }

    /* 逐行回放 trace。每行形如 " L 04f6b868,8"，指令访问 "I" 顶格无空格 */
    while (fgets(buf, sizeof(buf), fp) != NULL) {
        unsigned long long addr;
        char op;
        int size;
        int evicted;
        int is_hit;

        if (sscanf(buf, " %c %llx,%d", &op, &addr, &size) != 3)
            continue;

        /* 本实验只关心数据 Cache，忽略指令访问 */
        if (op == 'I')
            continue;
        if (op != 'L' && op != 'S' && op != 'M')
            continue;

        if (verbose)
            printf("%c %llx,%d ", op, addr, size);

        is_hit = cache_access(addr, &evicted);
        print_result(is_hit, evicted);

        /* M 表示修改：等价于对同一地址先 load 再 store */
        if (op == 'M') {
            is_hit = cache_access(addr, &evicted);
            print_result(is_hit, evicted);
        }

        if (verbose)
            printf("\n");
    }

    fclose(fp);
    free_cache();
    printSummary(hit_count, miss_count, eviction_count);
    return 0;
}
