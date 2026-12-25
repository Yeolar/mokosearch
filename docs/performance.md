# mokosearch 性能评估

> 评估日期：2026-12-21。硬件与单次运行数据，结果用于指导后续实现，不等同于
> Elasticsearch / Meilisearch 的端到端全文检索基准。
>
> 更新（2026-12-24）：检索语义层已实现 analyzer、查询解析/执行和 BM25，
> 见 [search.md](search.md)。本文数字仍只衡量存储/索引内核，不包含分析器和
> 查询执行开销；搜索层尚未纳入本文基准。

## 结论摘要

- **批量写是最大瓶颈**。优化前单文档一条 LMDB 事务，5,000 文档索引约
  60.9 s（82 docs/s），单个 commit 的 fsync 占主导；引入按 term 分组的
  term/postings 批量更新和 `WriteBatch` 后，同一语料单批提交降到约
  0.51–0.56 s（8,870–9,870 docs/s），批量吞吐提升约两个数量级。
- **单文档同步写仍然受 fsync 限制**。改造后 seq 模式约 88–93 docs/s，与上一版
  （约 82–109 docs/s，明显受磁盘波动影响；见原始日志）基本同一量级。需要高吞吐时使用
  `WriteBatch`；`syncWrites=false` 可进一步提升至 batch 500 下约 13,992 docs/s，
  但会牺牲崩溃持久性。
- **倒排存储变得更紧凑、查询更快**。5,000 文档、139,294 个 term 记录的时刻，
  postings DBI 从 139,294 个 key 降为约 60,835 个 block key；压缩后的数据库
  13.64 MiB → 9.28–9.69 MiB。`getPostings` 对 5,000 个 posting 的扫描从
  0.346 ms 降到约 0.18–0.22 ms（约 1.5–1.9x）。
- **50,000 文档规模**下，batch 1,000 索引 7.27 s（6,879 docs/s），压缩后数据
  52.78 MiB，`getPostings` 返回 50,000 个 posting 用时 2.44 ms（约 49 ns/posting）。
- **通用性缺口仍然很大**。本次评估时仍是存储/索引内核；后续已实现基础
  analyzer/查询/BM25（见 [search.md](search.md)），但 filter/facet/sort、
  高亮、JSON/HTTP API、分布式能力仍未实现，且搜索层尚未纳入本文基准。
  详见 [comparison.md](comparison.md)。

## 环境与负载

| 项目 | 配置 |
| --- | --- |
| 机器 | Apple M2，8 核，8 GiB 内存 |
| 系统 | macOS 26.5.1，APFS；数据目录在 T7 卷 |
| 编译器 | Apple Clang 21.0.0，CMake Release |
| LMDB | 0.9.90，16 KiB page，默认 map 1 GiB |
| 默认持久性 | `syncWrites=true`（每个写事务 fsync） |
| 基准程序 | `mokosearch/benchmarks/bench.cpp`，进程内直接调用库 API |

合成语料：

- 字段：`id`、`title`、`body`、`views`、`published`、`tags`；所有 token
  都是合成的 ASCII 词（没有 CJK 文本或真实语料），`title` 和 `body` 的
  posting 由基准程序按空格切分后显式传入，**不包含 analyzer 开销**。
- 每篇：title 4 个 token，body 24 个 token；词汇表 50,000 个合成词；
  `common` 出现在每篇，`frequent` 每 2 篇、`medium` 每 64 篇、`rare` 每 4096 篇
  出现一次；另有 4 个热点词按约 5% 概率出现。
- 5,000 文档：140,000 个 token，139,294 个唯一的 (field, term) 文档项；
  50,000 文档：1,400,000 个 token，1,392,949 个文档项。
- 随机种子 12,345，所有对比使用同一语料生成器。

“优化前”指本次重构前的版本：每个 (term, doc) 一个独立 LMDB key，逐文档
一个写事务，没有批量 API、压缩 API 和 sync 配置。两组数据均来自同一台机器
和同一语料。

**测量限制**：单次运行、OS 页缓存已热；没有重复取中位数。`getDocument` 等
微秒级结果波动较大。批量与单文档提交的 fsync 开销差异是确定性的，但具体的
单文档 docs/s 会随磁盘状态波动（本次同一基线跑出过 82.2 和 109.0 docs/s；
后者来自只做索引、查询负载极小的保留环境运行，索引阶段配置相同）。
逐次查询是 LMDB 快照读，不是排序/打分后的完整搜索请求。

## 5,000 文档：写入、更新与删除

| 指标 | 优化前（单文档事务） | 优化后 seq（单文档事务） | 优化后 batch（500 文档/事务） |
| --- | ---: | ---: | ---: |
| 索引耗时 | 60.860 s | 53.847 s | 0.507 s |
| 索引吞吐 | 82.2 docs/s | 92.9 docs/s | 9,870 docs/s |
| 更新 200 篇 | 3.795 s / 52.7 op/s | 3.176 s / 63.0 op/s | 0.063 s / 3,186 op/s |
| 删除 100 篇 | 1.351 s / 74.0 op/s | 1.208 s / 82.8 op/s | 0.027 s / 3,673 op/s |

表中更新/删除行是 2026-12-21 的数据；2026-12-22/23 的更新路径优化和
A/B 结果见下文。

- 同负载第二次 batch 运行（`2026-12-21-batch-5000-run2.txt`）为索引 0.564 s
  （8,870 docs/s）、更新 0.068 s（2,935 op/s）、删除 0.030 s（3,388 op/s）。
  单次运行存在约 10–20% 波动；表中取首次运行，结论的量级不变。
- batch 索引相对上一版单文档事务约 **80–120 倍**（取决于运行和上一版 fsync
  波动）；相对本次 seq 约 **96–106 倍**。
- batch 更新/删除分别约为上一版单文档事务的 **56–60 倍 / 46–50 倍**。
- `syncWrites=false`、batch 500 时，索引 13,992 docs/s，更新 5,139 op/s，
  删除 9,040 op/s；这是关闭事务 fsync 后的上限参考。
- batch size 与索引吞吐（5,000 文档，无更新/删除，最小查询负载）：

  | batch size | 索引耗时 | 吞吐 | data.mdb 高水位 |
  | ---: | ---: | ---: | ---: |
  | 50 | 2.398 s | 2,085 docs/s | 21.31 MiB |
  | 100 | 1.224 s | 4,085 docs/s | 21.30 MiB |
  | 250 | 0.765 s | 6,535 docs/s | 21.89 MiB |
  | 500 | 0.613 s | 8,162 docs/s | 21.02 MiB |
  | 1000 | 0.444 s | 11,272 docs/s | 20.00 MiB |

  批越大吞吐越高，但事务更大、内存和单次提交延迟更高；benchmark 默认使用
  500，用户应按场景选择。该扫描是独立的一次运行，绝对吞吐与主表存在运行间
  波动。`data.mdb` 高水位明显高于实际必要大小，原因和压缩方式见下一节。
  原始输出见
  [`2026-12-21-batch-size-sweep.txt`](../mokosearch/benchmarks/results/2026-12-21-batch-size-sweep.txt)。

## 5,000 文档：读取原语

以下均在同一批语料上测量；优化后读取使用 batch 运行的数据（seq 与 batch
共享同一读取路径）。读操作均通过公开 `Shard` API，返回完整 `Value` 或
`Posting` 列表。`getDocument` 行是 2026-12-21 的数据；2026-12-22 的读取
路径优化见下节。

| 操作 | 优化前 | 优化后 |
| --- | ---: | ---: |
| `getDocument`（2,000 次随机） | 324,186 ops/s（3.09 µs） | 453,189 ops/s（2.21 µs） |
| `getTermStats`（5,000 次随机） | 1,275,402 ops/s（0.78 µs） | 1,717,844 ops/s（0.58 µs） |
| `getPostings(common)`，df=5,000 | 0.346 ms | 0.183 ms |
| `getPostings(frequent)`，df=2,500 | 0.178 ms | 0.091 ms |
| `getPostings(medium)`，df=79 | 0.013 ms | 0.004 ms |
| `listTerms("")`，44,129 term | 2.471 ms | 2.011 ms |
| `listTerms("t00")`，8,825 term | 0.510 ms | 0.426 ms |
| `listTerms("t000")`，889 term | 0.046 ms | 0.038 ms |

`getPostings` 对常见词约 1.5–1.9 倍提升，主要来自按 block 遍历替代逐 key 遍历；
对稀有词，单次调用开销（LMDB 事务、key 构造和返回对象分配）占主导。当前
API 返回全部 postings 并逐项分配位置数组，查询层需要排序/打分时还会增加
内存分配；这属于下一阶段的优化点。

读取微基准对调度噪声敏感：同一次 seq 运行中的 `getDocument` 只有约
92,654 ops/s（10.79 µs），远低于 batch 运行和上一版基线；另一次 seq 运行
（`2026-12-21-seq-5000-run2.txt`）则为 348,404 ops/s，`getPostings(common)`
为 0.243 ms。seq 与 batch 共享同一读取路径，这些差异属于单次测量噪声，
不应解读为模式之间的读取性能差异；上表统一采用 batch 首次运行数据。
同负载第二次 batch 运行（`2026-12-21-batch-5000-run2.txt`）的对应值分别为
416,453 ops/s、1,284,975 ops/s、0.224 ms 和 2.347 ms（`listTerms("")`），
波动约 ±20%。

### getDocument 直读优化（2026-12-22）

上一段里 `getDocument` 的路径有三层中间复制：

1. `lmdbGet` 把整条 MKR1 记录从 LMDB 映射页复制到 `std::string`；
2. `RecordCodec::decode` 又把 record buffer 和每个 arena block 复制到
   `Bytes`/`Arena`；
3. 最后构造 `Value` 时才把字符串等字段复制成拥有所有权的数据。

优化后：

- `Shard::getDocument` 通过 `lmdbGetView` 直接取得指向 LMDB 映射页的
  `std::string_view`，在同一个读事务内解码；
- `RecordCodec::decode` 原地解析 record buffer 和 arena block，不再整块
  复制；只有字段数据进入返回的 `Value` 时复制一次（`Value` 需要拥有字符串，
  因此这一步仍需保留）；
- `lmdbGetView` 的 view 不离开读事务；返回值 `Value` 不引用 LMDB 内存，
  因此在事务结束、shard 关闭或记录被更新后仍然有效。

同一负载（5,000 文档、batch=1000、`syncWrites=true`、100,000 次随机
`getDocument`）两次运行：

| 版本 | getDocument 吞吐 | 平均耗时 |
| --- | ---: | ---: |
| 优化前（复制 MKR1 + decode 内复制） | 511,051–519,472 ops/s | 1.925–1.957 µs |
| 优化后（borrowed view 原地 decode） | 641,462–663,342 ops/s | 1.508–1.559 µs |

吞吐约提升 24–30%（平均延迟下降约 20–22%）。原始日志见
[`2026-12-22-getdocument-direct-decode.txt`](../mokosearch/benchmarks/results/2026-12-22-getdocument-direct-decode.txt)。
如果后续需要进一步消除 `Value` 的字段物化复制，可以增加一个在事务期间
有效的只读文档视图 API（返回指向 mmap 的 string view）；当前没有提供这种
借用型 API，以免把事务生命周期暴露给调用方。

### 更新路径拷贝优化（2026-12-22）

更新和删除路径做了同样的“消费借用 view、避免整块复制”改造，并进一步去掉
posting 搬运中的拷贝：

- **不再复制旧正排记录**：更新时原来读取旧 record 只是为了确认它存在；
  现在只做 `lmdbHas()` 存在性检查，不把整条旧文档复制出来。
- **旧 docTerms / term 字典 / doc 映射改用 view**：`applyPreparedBatch`、
  `removeDocument` 和 `applyTermChangeMap` 在写事务内通过 `lmdbGetView()`
  读取 `docids`、`docTerms` 和 term entry，并在任何写操作之前完成解码；
  view 不跨写操作保存。
- **旧 posting block 不再整块复制**：`locateBlockForDoc` 直接在 LMDB cursor
  返回的 block 字节上 `decodePostingBlock`，不再先复制成 `std::string`。
- **新增 posting 不再复制进 block**：`applyTermChanges` 把 additions 中的
  `Posting`（含 positions）移动到新/修改后的 block，而不是拷贝；没有旧 block
  的新词路径也直接 move。
- **block 编码直接读区间**：`writeBlocks` 通过
  `encodePostingBlock(firstDocId, pointer, count)` 从原 vector 的连续区间
  编码，不再先复制一个 chunk vector。
- **term key move**：把 termKey 以 move 方式放入 `changes` map。

同一负载、6 轮交替 A/B（5,000 文档、batch=1000、`syncWrites=true`），
对比“更新路径优化前/后”的二进制：

| 操作 | 优化前中位数 | 优化后中位数 | 变化 |
| --- | ---: | ---: | ---: |
| 更新全部 5,000 篇（5 批） | 6,562 op/s | 7,061 op/s | 约 +7.6% |
| 删除全部 5,000 篇（5 批） | 13,201 op/s | 13,772 op/s | 约 +4.3% |

这里仍然保留了必要的复制：输入 `Value`/postings 编码成 MKR1/block 字节、
修改后的 block 编码、以及 LMDB 页写入。去掉的是旧数据读取、block 解码前
的整块复制和 posting 在 block 之间的搬运复制。原始日志见
[`2026-12-22-update-path-ab.txt`](../mokosearch/benchmarks/results/2026-12-22-update-path-ab.txt)。

### 更新路径低风险优化与批更新模式（2026-12-23）

实现：

- **跳过完全相同的 posting**：同一 term 对同一文档先 remove 再 add，且
  frequency/positions 完全相同时，不再修改 block，只保留统计增量；因此只有
  这类事件的 block 不会重写。
- **term 统计无变化不写**：`newDf == oldDf && newTotal == oldTotal` 时跳过
  `terms` 字典写入；term 新建和删除仍正常处理。
- **新旧 block key 差集**：先编码最终 block 并按 key 排序；旧 key 如果仍存在
  直接覆盖写入，只有真正消失的旧 key 才 `erase`，不再对同 key 做
  erase + put。
- **批更新模式**：库层沿用 `WriteBatch`（批量 upsert/remove）和
  `Shard::upsertDocument`（单文档）；benchmark 新增
  `--update-mode seq|batch`（默认跟随 `--mode`）和 `--update-same`
  （用原始文档和 postings 做相同更新），并支持独立于索引模式选择更新方式。

更新路径 A/B（5,000 文档，`syncWrites=true`，4 轮交替取中位数；“优化前”为
2026-12-22 代码，两个二进制使用同一 benchmark 选项）：

| 工作负载 | 优化前 | 优化后 | 变化 |
| --- | ---: | ---: | ---: |
| 更新 5,000 篇（内容改变，batch=1000） | 10,408 op/s | 10,626 op/s | 约 +2.1% |
| 删除 5,000 篇（batch=1000） | 20,202 op/s | 20,532 op/s | 约 +1.6% |
| 更新 5,000 篇（`--update-same`，batch=1000） | 14,775 op/s | 24,737 op/s | 约 +67% |
| 单文档更新 200 篇（seq） | 112.1 op/s | 112.7 op/s | 基本不变 |
| 批量更新 200 篇（batch=200） | 4,995 op/s | 5,087 op/s | 约 +1.8% |

- 对于真正改变索引内容的更新，净 key 复用和 term 跳过写带来的收益约 2%；
  主要因为 block 仍需改写、term 统计通常也变化。
- 对于 postings 没变的更新，跳过相同 posting 和 term 统计写收益明显
  （+67%）；单文档同步更新仍受 fsync 限制，约 113 op/s。
- 批量更新相比单文档更新收益最大：200 篇更新单文档约 1.78 s，批量约
  0.04 s（约 45 倍）；同一实现还可通过增大 batch 进一步减少重复改写和
  commit 次数。

batch 大小影响（5,000 文档、3 轮中位数、同一会话；该组数据在本次低风险
优化之前测得，用于说明批更新模式的量级）：

| batch size | 更新 5,000 篇 | 删除 5,000 篇 |
| ---: | ---: | ---: |
| 500 | 8,559 op/s | 16,279 op/s |
| 1000 | 10,534 op/s | 20,092 op/s |
| 5000 | 18,290 op/s | 31,570 op/s |

更大的 batch 会减少热门 term 的重复 block/term 改写和 fsync 次数，但也会
增加事务持锁时间、内存占用和单次提交延迟。原始日志见
[`2026-12-23-update-optimizations-ab.txt`](../mokosearch/benchmarks/results/2026-12-23-update-optimizations-ab.txt)
和
[`2026-12-23-batch-size-update-delete.txt`](../mokosearch/benchmarks/results/2026-12-23-batch-size-update-delete.txt)。

## 存储占用

同一 5,000 文档语料、无后续更新的环境下，对比 LMDB 文件大小、压缩后副本
大小及 `mdb_stat` 的 live pages：

| 版本 | data.mdb 高水位 | compactTo 后 | live pages（约） |
| --- | ---: | ---: | ---: |
| 优化前（逐 posting key） | 15.641 MiB | 13.641 MiB | 870 |
| 优化后 seq | 11.188 MiB | 9.281 MiB | 591 |
| 优化后 batch 500 | 21.016 MiB | 9.688 MiB | 617 |

- 逻辑数据量：139,294 个 posting 记录；优化前 postings DBI 有 139,294 个 key，
  优化后只有约 60,835 个 block key（绝大多数 term 只有一篇文档，仍占一个
  block）。
- 压缩后占用从 13.641 MiB 降到 9.281–9.688 MiB，减少约 29–32%。
- live pages 由 `moko-lmdb-stats <workdir>`（读取 LMDB 的
  `mdb_env_info` / `mdb_stat`）统计；compacted 副本由 `Shard::compactTo` 的
  `mdb_env_copy2(..., MDB_CP_COMPACT)` 生成。完整页统计见
  `2026-12-21-storage-stats.txt`。
- **注意 `data.mdb` 高水位**：LMDB 用写时复制；批量事务一次修改大量 B-tree
  页，旧页在事务提交后才能回收，`data.mdb` 不会自动缩小。因此 batch 模式的
  文件高水位（21–25 MiB）看起来比 live 数据（约 10 MiB）大。`Shard::compactTo`
  会把 live pages 顺序写到新环境；上线批量导入后，应执行压缩或把数据导入
  分片后再切换。原始数据见
  [`2026-12-21-storage-stats.txt`](../mokosearch/benchmarks/results/2026-12-21-storage-stats.txt)。

## 50,000 文档规模

batch size 1,000、`syncWrites=true`；执行顺序为索引、读取测试、1,000 次
更新、500 次删除、最后压缩。峰值内存（`/usr/bin/time -l` 的 peak memory
footprint，包含预生成的语料、LMDB 映射和进程本身）约 242.7 MB。

| 指标 | 结果 |
| --- | ---: |
| 索引耗时 | 7.268 s |
| 索引吞吐 | 6,879 docs/s |
| 更新 1,000 篇 | 0.389 s / 2,568 op/s |
| 删除 500 篇 | 0.109 s / 4,575 op/s |
| data.mdb（索引后） | 88.156 MiB |
| data.mdb（更新/删除后） | 118.047 MiB |
| compactTo 后 | 52.781 MiB（压缩 0.086 s） |
| `getDocument`，5,000 次随机 | 291,885 ops/s（3.43 µs） |
| `getTermStats`，10,000 次随机 | 1,534,831 ops/s（0.65 µs） |
| `getPostings(common)`，df=50,000 | 2.440 ms（48.8 ns/posting） |
| `getPostings(frequent)`，df=25,000 | 1.118 ms（44.7 ns/posting） |
| `getPostings(medium)`，df=782 | 0.035 ms |
| `listTerms("")`，50,008 term | 2.686 ms |
| `listTerms("t000")`，999 term | 0.056 ms |

规模扩大 10 倍后，批量索引吞吐从约 9,870 docs/s 降到约 6,879 docs/s：词汇表
和字典 B-tree 更大，每个 term 的 block 数、LMDB 深页和写放大增加。常见词
posting 扫描仍保持约 45–49 ns/posting。

## 为什么变快 / 仍然慢的地方

变快的原因：

1. 写事务从每文档一次变成每批一次，fsync 次数减少 500–1,000 倍；
2. 同一批内相同 term 的 postings 合并成一次 block 读取、修改和写回，而不是
   每篇文档重写一次 term 统计和 posting key；
3. 倒排 key 从“field + term + doc”变短为“term id + first doc id”，posting
   值按 doc/position delta 编码，B-tree key 数量和页数显著下降。

仍然慢或需要取舍的地方：

1. 单文档同步写是 fsync 绑定的，~100 docs/s 已经接近单事务提交的成本；需要
   高吞吐就使用 `WriteBatch` 或关闭 sync；
2. 更新/删除需要在 block 内做读改写并重写 block；高频随机更新在 block 过大时
   会放大写成本（当前按 128 个 posting 分块，未合并小块）；
3. 批量导入的 LMDB 文件高水位会保留大量空闲页，目前需要显式调用
   `compactTo()`；
4. 读取 `getPostings` 返回全量结果；没有流式迭代器、top-k 提前结束、
   postings skip/block-max、term 前缀索引等查询层优化；
5. 本次评估没有 analyzer/打分/查询执行器；检索语义层现已实现（见
   [search.md](search.md)），但端到端搜索延迟尚未测量，本文基准也不含
   分析/查询开销。

## 复现

以下命令从仓库根目录执行。`--workdir` 在每次运行开始时会被清空；如果目录
已经存在且非空，需要显式加 `--force`。`--keep` 只保留运行结束后的环境。

```bash
cd /path/to/mokosearch
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j8

# 5k batch
./build-release/mokosearch/moko-bench --docs 5000 --updates 200 --deletes 100 \
  --doc-queries 2000 --term-lookups 5000 --postings-iters 10 --list-iters 5 \
  --mode batch --batch-size 500 --sync 1 --compact

# 5k sequential
./build-release/mokosearch/moko-bench --docs 5000 --updates 200 --deletes 100 \
  --doc-queries 2000 --term-lookups 5000 --postings-iters 10 --list-iters 5 \
  --mode seq --sync 1 --compact

# 50k batch
./build-release/mokosearch/moko-bench --docs 50000 --updates 1000 --deletes 500 \
  --doc-queries 5000 --term-lookups 10000 --postings-iters 5 --list-iters 3 \
  --mode batch --batch-size 1000 --sync 1 --compact
```

保留环境后（例如追加 `--keep`）可以用 `moko-lmdb-stats` 查看 LMDB 页统计：

```bash
./build-release/mokosearch/moko-lmdb-stats build-release/bench-data
```

原始输出：

- [上一版 seq 5k](../mokosearch/benchmarks/results/2026-12-21-baseline-seq-5000.txt)
- [上一版 seq 5k，保留环境 / 最小查询](../mokosearch/benchmarks/results/2026-12-21-baseline-seq-5000-keep.txt)
- [优化后 seq 5k](../mokosearch/benchmarks/results/2026-12-21-seq-5000.txt)
- [优化后 seq 5k，第二次运行](../mokosearch/benchmarks/results/2026-12-21-seq-5000-run2.txt)
- [优化后 batch 5k](../mokosearch/benchmarks/results/2026-12-21-batch-5000.txt)
- [优化后 batch 5k，第二次运行](../mokosearch/benchmarks/results/2026-12-21-batch-5000-run2.txt)
- [优化后 batch 50k](../mokosearch/benchmarks/results/2026-12-21-batch-50000.txt)
- [优化后 batch 50k 的耗时与峰值内存](../mokosearch/benchmarks/results/2026-12-21-batch-50000-time.txt)
- [优化后 batch 5k，关 sync](../mokosearch/benchmarks/results/2026-12-21-batch-nosync-5000.txt)
- [batch size 扫描](../mokosearch/benchmarks/results/2026-12-21-batch-size-sweep.txt)
- [存储统计与 close 后的页信息](../mokosearch/benchmarks/results/2026-12-21-storage-stats.txt)
- [getDocument 直读优化前后微基准](../mokosearch/benchmarks/results/2026-12-22-getdocument-direct-decode.txt)
- [更新路径 A/B 微基准](../mokosearch/benchmarks/results/2026-12-22-update-path-ab.txt)
- [更新路径低风险优化与批更新模式 A/B](../mokosearch/benchmarks/results/2026-12-23-update-optimizations-ab.txt)
- [更新/删除 batch size 对照](../mokosearch/benchmarks/results/2026-12-23-batch-size-update-delete.txt)
