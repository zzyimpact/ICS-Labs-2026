/*
 * PKU-ICS Cache Lab - Part B
 * 姓名：<REDACTED>
 * 学号：<REDACTED>
 * 功能：Cache 友好的矩阵转置优化
 *
 * trans.c - Matrix transpose B = A^T
 *
 * Each transpose function must have a prototype of the form:
 * void transpose(int M, int N, int A[N][M], int B[M][N]);
 *
 * A transpose function is evaluated by counting the number of misses
 * on a 1KB direct mapped cache with a block size of 32 bytes.
 *
 * 本文件按矩阵规模分派到三种实现，实测（s=5, E=1, b=5）结果：
 *   32x32 : 288 misses   （8x8 分块 + 8 个临时变量）
 *   64x64 : 1211 misses  （8x8 分块 + 借用 B 的相邻块暂存）
 *   60x68 : 1430 misses  （24x4 分块，通用实现，含边界处理）
 *
 * 局部变量统计：transpose_submit 0 个，trans_32 / trans_64 各 11 个，
 * trans_generic 9 个；调用链上同时存在的 int 局部变量最多 11 个，
 * 未使用数组、malloc、递归或内联汇编，且不修改矩阵 A。
 */
#include <stdio.h>
#include "cachelab.h"
#include "contracts.h"

int is_transpose(int M, int N, int A[N][M], int B[M][N]);

/*
 * trans_32 - 32x32 矩阵的转置
 *
 * Cache 为 32 组、每块 8 个 int 的直接映射 Cache。矩阵行距 32 个 int
 * （128 字节 = 4 个 Cache 行），因此 A 的第 i+k 行与 B 的第 j+k 行在
 * i == j（对角块）时落入同一组，会互相驱逐。
 *
 * 采用 8x8 分块：块内每次把 A 的一整行 8 个元素先读入临时变量，再
 * 一次性写入 B 的 8 行。这样每条 A 的 Cache 行只被读一次，即使随后
 * 被 B 的写操作驱逐也不会造成额外缺失；非对角块的 8 条 A 行与 8 条
 * B 行分属不同的组，各自也只缺失一次。
 */
static void trans_32(int M, int N, int A[N][M], int B[M][N])
{
    int i, j, k;
    int a0, a1, a2, a3, a4, a5, a6, a7;

    for (i = 0; i < N; i += 8) {
        for (j = 0; j < M; j += 8) {
            for (k = i; k < i + 8; k++) {
                /* 先取 A 的一行，避免写 B 时把 A 的行挤掉后重复读 */
                a0 = A[k][j];   a1 = A[k][j+1];
                a2 = A[k][j+2]; a3 = A[k][j+3];
                a4 = A[k][j+4]; a5 = A[k][j+5];
                a6 = A[k][j+6]; a7 = A[k][j+7];
                /* 再按列写入 B 的 8 行，每行各填一个元素 */
                B[j][k] = a0;   B[j+1][k] = a1;
                B[j+2][k] = a2; B[j+3][k] = a3;
                B[j+4][k] = a4; B[j+5][k] = a5;
                B[j+6][k] = a6; B[j+7][k] = a7;
            }
        }
    }
}

/*
 * trans_64 - 64x64 矩阵的转置
 *
 * 行距 64 个 int（256 字节 = 8 个 Cache 行），因此 A 的第 k 行与第 k+4
 * 行同组，B 的第 t 行与第 t+4 行也同组。若直接对 8x8 块做转置，8 条
 * B 行只能占用 4 个组，写入时互相驱逐，缺失数会翻倍。
 *
 * 解决办法是把 8x8 块拆成两半，并借用 B 中相邻块的区域做暂存：
 *   第一步：读 A 的一整行 8 个元素，左半 4 个写入最终位置
 *           B[j..j+3][k]，右半 4 个暂存到 B[j..j+3][k-8]
 *           （即上一个行块的 Q1 区域，该块随后才会被处理）；
 *   第二步：把暂存的右半搬到最终位置 B[j+4..j+7][k]。
 * 行块按 i 递减的顺序处理，于是本块暂存时取入的 4 条 B 行，正好是
 * 下一个行块（i-8）要写入的目标行，可以直接命中，使每条 A 行和每条
 * B 行都只缺失一次。
 * i = 0 的行块没有更小的列块可借用，退化为两阶段（4 列一批）处理。
 */
static void trans_64(int M, int N, int A[N][M], int B[M][N])
{
    int i, j, k;
    int a0, a1, a2, a3, a4, a5, a6, a7;

    for (j = 0; j < M; j += 8) {
        for (i = N - 8; i >= 8; i -= 8) {
            for (k = i; k < i + 8; k++) {
                a0 = A[k][j];   a1 = A[k][j+1];
                a2 = A[k][j+2]; a3 = A[k][j+3];
                a4 = A[k][j+4]; a5 = A[k][j+5];
                a6 = A[k][j+6]; a7 = A[k][j+7];
                /* 左半直接写入最终位置 */
                B[j][k] = a0;   B[j+1][k] = a1;
                B[j+2][k] = a2; B[j+3][k] = a3;
                /* 右半暂存到上一个行块的 Q1 区域 */
                B[j][k-8] = a4;   B[j+1][k-8] = a5;
                B[j+2][k-8] = a6; B[j+3][k-8] = a7;
            }
            /* 把暂存的右半搬到 B 的后 4 行 */
            for (k = i; k < i + 8; k++) {
                a0 = B[j][k-8];   a1 = B[j+1][k-8];
                a2 = B[j+2][k-8]; a3 = B[j+3][k-8];
                B[j+4][k] = a0;   B[j+5][k] = a1;
                B[j+6][k] = a2;   B[j+7][k] = a3;
            }
        }

        /* 第一个行块（i = 0）：分两批各处理 4 列 */
        for (k = 0; k < 8; k++) {
            a0 = A[k][j];   a1 = A[k][j+1];
            a2 = A[k][j+2]; a3 = A[k][j+3];
            B[j][k] = a0;   B[j+1][k] = a1;
            B[j+2][k] = a2; B[j+3][k] = a3;
        }
        for (k = 0; k < 8; k++) {
            a0 = A[k][j+4]; a1 = A[k][j+5];
            a2 = A[k][j+6]; a3 = A[k][j+7];
            B[j+4][k] = a0; B[j+5][k] = a1;
            B[j+6][k] = a2; B[j+7][k] = a3;
        }
    }
}

/*
 * trans_generic - 其余规模（评分用的 60x68 走这一支）的通用分块转置
 *
 * 60x68 时 A 的行距为 60 个 int（240 字节），B 的行距为 68 个 int
 * （272 字节），都不是 32 字节的整数倍，Cache 行的对齐方式随行号在
 * 两种相位间交替。实测比较了多种分块参数，24 行 x 4 列的组合缺失最少：
 * 列宽取 4 使每次读 A 只涉及 1 条 Cache 行，行高取 24 使 B 的 4 行在
 * 写满前不会被驱逐，同时 A 的行也还能保留在 Cache 中供相邻列块复用。
 * 边界上不足一块的部分用 ei、ej 收敛循环范围，并跳过不存在的元素。
 */
static void trans_generic(int M, int N, int A[N][M], int B[M][N])
{
    int i, j, k, ei, ej;
    int a0, a1, a2, a3;

    for (i = 0; i < N; i += 24) {
        ei = (i + 24 <= N) ? 24 : (N - i);
        for (j = 0; j < M; j += 4) {
            ej = (j + 4 <= M) ? 4 : (M - j);
            for (k = 0; k < ei; k++) {
                a0 = A[i+k][j];
                a1 = (ej > 1) ? A[i+k][j+1] : 0;
                a2 = (ej > 2) ? A[i+k][j+2] : 0;
                a3 = (ej > 3) ? A[i+k][j+3] : 0;
                B[j][i+k] = a0;
                if (ej > 1) B[j+1][i+k] = a1;
                if (ej > 2) B[j+2][i+k] = a2;
                if (ej > 3) B[j+3][i+k] = a3;
            }
        }
    }
}

/*
 * transpose_submit - This is the solution transpose function that you
 *     will be graded on for Part B of the assignment. Do not change
 *     the description string "Transpose submission", as the driver
 *     searches for that string to identify the transpose function to
 *     be graded. The REQUIRES and ENSURES from 15-122 are included
 *     for your convenience. They can be removed if you like.
 *
 * 按矩阵规模分派到对应的优化实现，其余规模使用通用分块版本。
 */
char transpose_submit_desc[] = "Transpose submission";
void transpose_submit(int M, int N, int A[N][M], int B[M][N])
{
    REQUIRES(M > 0);
    REQUIRES(N > 0);

    if (M == 32 && N == 32)
        trans_32(M, N, A, B);
    else if (M == 64 && N == 64)
        trans_64(M, N, A, B);
    else
        trans_generic(M, N, A, B);

    ENSURES(is_transpose(M, N, A, B));
}

/*
 * trans - A simple baseline transpose function, not optimized for the cache.
 */
char trans_desc[] = "Simple row-wise scan transpose";
void trans(int M, int N, int A[N][M], int B[M][N])
{
    int i, j, tmp;

    REQUIRES(M > 0);
    REQUIRES(N > 0);

    for (i = 0; i < N; i++) {
        for (j = 0; j < M; j++) {
            tmp = A[i][j];
            B[j][i] = tmp;
        }
    }

    ENSURES(is_transpose(M, N, A, B));
}

/*
 * registerFunctions - This function registers your transpose
 *     functions with the driver.  At runtime, the driver will
 *     evaluate each of the registered functions and summarize their
 *     performance. This is a handy way to experiment with different
 *     transpose strategies.
 */
void registerFunctions()
{
    /* Register your solution function */
    registerTransFunction(transpose_submit, transpose_submit_desc);

    /* Register any additional transpose functions */
    registerTransFunction(trans, trans_desc);
}

/*
 * is_transpose - This helper function checks if B is the transpose of
 *     A. You can check the correctness of your transpose by calling
 *     it before returning from the transpose function.
 */
int is_transpose(int M, int N, int A[N][M], int B[M][N])
{
    int i, j;

    for (i = 0; i < N; i++) {
        for (j = 0; j < M; ++j) {
            if (A[i][j] != B[j][i]) {
                return 0;
            }
        }
    }
    return 1;
}
