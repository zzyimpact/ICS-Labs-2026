# PKU-ICS Proxy Lab 完成报告

- **姓名**：<REDACTED>
- **学号**：<REDACTED>
- **完成状态**：已全部完成，满足官方满分验收标准（100/100）

## 1. 官方评分结果

以下结果来自从最终提交包 `proxylab-handin.tar.gz` 独立解压并干净重新编译后运行 `./driver.sh` 的真实输出（同时在开发目录中连续运行 3 轮完整 `./driver.sh`，总计 4 次完整评测均稳定获得 100/100）：

| 评分项目 | 实际得分 | 满分 |
| --- | ---: | ---: |
| BasicCorrectness | 40 | 40 |
| Concurrency | 15 | 15 |
| Cache | 15 | 15 |
| RealPages | 30 | 30 |
| **Total** | **100** | **100** |

完整评分日志见 `grading-result.txt`。

## 2. 实现概况

- **新增/修改文件**：
  - 修改 `proxy.c`：实现 HTTP/1.0 GET 代理、URL/请求行/请求头解析与转发、有界多线程并发服务及异常处理。
  - 新增 `cache.h`、`cache.c`：独立解耦的线程安全内存缓存模块。
  - 修改 `Makefile`：增加 `cache.o` 构建规则并对自写模块启用 `-O2 -g -Wall -Wextra -Werror`，保留官方 `handin` 规则不变。
  - 所有官方提供文件（`csapp.c`、`csapp.h`、`driver.sh`、`webdriver_test.py`、`nop-server.py`、`tiny/*`、`README`）均未修改。
- **并发模型**：
  - 主线程循环 `accept()` 并为每个连接创建 `pthread_detach` 分离工作线程处理请求；
  - 使用 POSIX 信号量（`MAX_CONCURRENT_CONNS = 32`）限制最大并发工作线程数，在保证高并发与无队头阻塞的同时，严格确保总进程/线程数远低于 Autolab 100 进程上限；空闲时仅占用 1 个线程。
- **缓存与同步机制**：
  - 严格遵循 `MAX_CACHE_SIZE = 1049000`（仅计对象数据字节，不计元数据）和 `MAX_OBJECT_SIZE = 102400`，采用基于逻辑时钟的 LRU 淘汰策略（读写均更新最近使用时间）；
  - 使用哈希表 + 双向链表存储缓存对象，以规范化 `<lowercase_host>:<port><path>`（含 query string）作为键，使用 `memcpy` 安全处理任意二进制对象；
  - 使用 `pthread_rwlock_t` 读写锁配合 `__atomic_*` 原子时间戳更新，支持多个读线程完全并发读取缓存而无需互斥，且读取时先拷出数据再释放读锁进行网络发送，避免慢客户端阻塞写线程。
- **健壮性保障**：
  - 忽略 `SIGPIPE` 信号，全部请求处理链路使用非退出式底层 I/O（避免调用会 `exit()` 的 CS:APP 大写包装函数），妥善处理 `EPIPE`、`ECONNRESET`、`EINTR` 及读写超时；
  - 实时流式转发响应（`read` + `rio_writen`）并同步累积缓存，超过 `MAX_OBJECT_SIZE` 或连接中途异常中断时不写入缓存；
  - 对畸形请求、超长行/头返回 `400/414`，对非 GET 请求（POST/HEAD/CONNECT 等）返回 `501`，对不可达源站返回 `502`。

## 3. 环境配置与额外质量检查

- **远程环境**：`aliyun1`（Ubuntu 24.04.5 LTS x86_64，2 vCPU，1.7 GiB RAM + 4 GiB Swap）。
- **已配置依赖**：`poppler-utils`（解析 `proxylab.pdf`）、`python3-selenium` (4.18.1)、`google-chrome-stable` (159.0.8154.58) 及匹配版本的 `/usr/bin/chromedriver` (159.0.8154.59)。
- **额外验证**：
  - `make clean && make` 零警告干净编译；
  - AddressSanitizer + UBSan（40 并发请求及缓存单元测试）零报错、零泄漏；
  - ThreadSanitizer（45 并发读写请求）零数据竞争；
  - 11 项专项集成测试（请求头规范、二进制传输、畸形/非 GET/不可达错误码、客户端提前断开、服务端 RST、实时流式延迟、102400/102401 边界、LRU 淘汰顺序、慢请求下 120 并发缓存读、FD/线程泄漏检查）全部通过；
  - 35 并发客户端共 420 次混合压力测试 0 错误，峰值线程 23，空闲回落至 1 线程 / 4 FDs；
  - 最终提交包 `proxylab-handin.tar.gz` 已在独立临时目录干净解压编译并通过 `./driver.sh` 100/100 验收。

## 4. 交付路径

- **本地提交文件**：`./proxylab/proxylab-handin.tar.gz`
- **远程工作目录**：`/root/proxylab-<student>/proxylab-handout`
- **远程提交文件**：`/root/proxylab-<student>/proxylab-handin.tar.gz`
- **评分日志**：`./proxylab/grading-result.txt`（远程备份：`/root/proxylab-<student>/grading-result.txt`）

## 5. 遗留问题

无已知遗留问题（注：远程官方评分脚本与独立解包验证均稳定获得 100/100，最终课程成绩仍以课程网站 Autolab 实际评测结果为准）。
