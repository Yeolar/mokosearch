# mokosearch 与 Elasticsearch / Meilisearch 对比

> 对比日期：2026-12-21。Elasticsearch 9.6.0（Lucene 10.5.x、JDK 27）与
> Meilisearch 1.60.2 为当时的最新稳定版本。对比时 mokosearch 是可嵌入的
> 存储/索引内核，尚未实现分析器、查询执行器和 HTTP 服务；本文比较的是
> 架构和功能宽度，不把不同层面的性能数字直接并列。
>
> 更新（2026-12-24）：mokosearch 已实现第一阶段检索语义层（analyzer、
> 查询解析/执行、BM25），详见 [search.md](search.md)。下文矩阵中相关行已
> 同步为当前能力；性能数字仍是存储内核基准，不含分析/查询开销。

## 结论

- **Elasticsearch** 是面向大规模分布式部署的完整搜索引擎：Lucene 不可变
  segment + 后台 merge、事务日志、refresh、成熟的查询 DSL、BM25、聚合、
  动态 mapping、分片副本、快照和安全体系。[2][3][4][5][12][13][14][20][23]
- **Meilisearch** 是轻量、易用的单机/云服务路线：索引主要由 LMDB 承载，
  milli 把文档、word roaring bitmap、位置/字段/前缀信息及 FST 分库管理，
  更新通过异步任务队列和批处理完成；分片/复制属于 Enterprise Edition。[7][8][9][10]
- **mokosearch** 目前处在更底层的位置：LMDB 上的正排记录、带 term id 的
  倒排字典、按 128 个 posting 分块的 delta 编码 posting block、原子批量
  写入和压缩；2026-12-24 已补齐基础 analyzer、布尔/短语/前缀/字段查询和
  BM25。它已经是一个可用的存储与词法检索内核，但离完整“搜索引擎”还差
  filter/sort/facet、highlight、typo/同义词、协议和分布式能力。与
  Meilisearch 一样选择 LMDB 和内联更新路线，不依赖 segment/merge；这让
  实现简洁，但大规模更新和查询期优化需要后续补上。

## 架构对比

| 维度 | mokosearch（当前） | Elasticsearch 9.6 / Lucene | Meilisearch 1.60 / milli |
| --- | --- | --- | --- |
| 存储引擎 | 每个 shard 一个 LMDB 环境，named DBIs | 每个 shard 一个 Lucene 索引，磁盘 segment | 每个 index 一个 LMDB 环境，多个 DBI |
| term 字典 | LMDB B-tree，key 为 field tag + 转义 term，值为 term id/df/totalFreq | block-tree term dictionary（带前缀 trie 索引） | FST 词表和前缀 FST |
| postings | 每 term 多个 block；block 最多 128 篇，doc/position delta varint，含 tf 和位置 | 256-doc packet + VInt tail，含 skip data、positions、impacts | word → roaring bitmap（文档级）；位置等在其他 DBI |
| 正排/文档 | MKR1 记录按内部 ordinal 存储，字段级 schema | stored fields（压缩）、doc values、`_source` | OBKV 文档，JSON 扁平化存储 |
| 更新模型 | 事务内直接定位并改写对应 block；`docterms` 记录旧 term | 写入新 segment + 删除位图，后台 merge | 异步任务中批量做差分合并/内联更新 |
| 删除 | 事务内移除 posting、term 统计与文档记录 | 删除位图，merge 时物理回收 | 任务批内删除/合并 |
| 删除/重建代价 | 单文档/批都可原子；未合并小块 | 写入快，空间在 merge 时回收 | 批量更新有任务队列和自动批处理 |
| 持久性/可见性 | LMDB commit；可配置 fsync 或 `MDB_NOSYNC`；读快照立即可见 | translog + Lucene commit + 默认约 1s refresh；主分片事务日志 fsync | LMDB 事务，任务完成后可见；提交粒度按批 |
| 事务/一致性 | 单文档或一个 `WriteBatch` 内原子，其他写入串行 | 单文档原子；没有跨文档 ACID | 单批内原子，任务系统负责调度 |
| 压缩 | LMDB 写时复制；`compactTo` 把 live pages 写到新环境 | 自动 segment merge，回收删除/旧版本 | LMDB 不自动缩小，手动 compact |
| schema | 静态 schema；不支持演进 | 动态/显式 mapping、模板 | schemaless，推断字段 |
| 分析器 | 部分（standard / cjk-bigram / english；无同义词） | 内置/自定义分析器、语言分析器、同义词等 | Charabia 分词/规范化、语言支持、同义词；不支持自定义分析链 |
| 查询/排序 | 部分（布尔、短语、前缀、字段、BM25；无 filter/sort/facet） | 完整 DSL、BM25、聚合、script、向量/地理 | 搜索 API、ranking rules、filter/facet/sort、高亮、typo 等 |
| 扩展性 | 当前只有单环境 API | 分片、副本、快照、跨集群 | CE 快照/转储；EE 分片/复制 |
| 安全/观测 | 无 | RBAC、TLS、审计、监控、ILM 等 | API key、tenant token、TLS；无完整 RBAC/SSO |

架构来源：mokosearch 为本地实现；Elasticsearch/Lucene 见 [1][2][3][4][5][20]；
Meilisearch/milli 见 [7][8][9][10][11]；Elasticsearch 批量摄入见 [6]。

## 通用性矩阵

“通用性”指用户能否直接用它将文档变成可查询、可排序、可运维的搜索服务。
mokosearch 当前定位为内核，已具备基础词法查询能力，但大量能力仍是“否”；
这是下一阶段要补齐的工作，不应理解为永久限制。

| 能力 | mokosearch | Elasticsearch | Meilisearch |
| --- | --- | --- | --- |
| 操作/映射；动态字段 | 否，仅静态 C++ schema | 是（显式/动态 mapping、模板） | 是（schemaless/推断；嵌套扁平化） |
| schema 演进 | 否 | 部分（加字段常见；类型变更需 reindex） | 是（schemaless、异步 settings；部分需 reindex） |
| 分析器/分词/语言 | 部分（standard / cjk-bigram / english；无同义词、可插拔分析链） | 是（内置/自定义/语言分析器） | 部分（Charabia、语言/分隔符/字典） |
| stemming | 部分（english 简单复数归一化；无语言级 stemmer） | 是 | 无独立 stemmer 配置（Charabia 做分词/规范化；按官方文档） |
| 停用词/同义词 | 部分（english 停用词；无同义词） | 是 | 是（停用词/同义词） |
| 查询语法：布尔/短语/前缀/模糊/字段 | 部分（布尔、短语、前缀、字段、`*`；无模糊） | 是（Query DSL、query_string、ES\|QL 等） | 部分（短语、前缀、typo、字段搜索等；无完整布尔 DSL） |
| filter/facet/sort | 否 | 是 | 是 |
| highlight/snippet | 否 | 是 | 是 |
| BM25/相关性排序 | 基础 BM25（字段权重、phrase boost；无持久化字段长度/explain） | 是（BM25、可配置 similarity/script score） | 无 BM25；使用 ranking rules（词数、typo、位置、排序等） |
| typo/fuzzy | 否 | 是 | 是 |
| 向量/混合检索 | 否 | 是（dense/sparse、kNN、semantic 等） | 是（Hannoy、embedder、hybrid） |
| geo | 否 | 是 | 是 |
| 聚合/脚本 | 否 | 是（metric/bucket/pipeline aggs、Painless） | 部分（facet/统计；实验性 Rhai 文档编辑） |
| JSON/bulk 摄入 | 否；只有 C++ API | 是（JSON、`_bulk` NDJSON、ingest pipelines） | 是（JSON、NDJSON、CSV；无 ingest pipeline） |
| 更新/删除 | 是；单文档和 `WriteBatch` 事务 | 是（文档级原子；无跨文档 ACID） | 是（按 id/filter 替换、合并、删除） |
| 多租户/索引管理 | 否；基础 shard 封装 | 是（indices、data streams、alias、ILM 等） | 部分（索引/swap、scoped key、tenant token） |
| 分片/复制/快照 | 否；只有环境目录和 `compactTo` | 是（shard/replica、快照/SLM、CCR） | EE 支持分片/复制；CE 有快照/转储 |
| 安全/鉴权 | 否 | 是（RBAC、API key、TLS 等） | 部分（API key、tenant token、TLS） |
| 可观测性 | 否 | 是（stats、监控、日志、健康检查） | 部分（统计、实验性 Prometheus、任务进度） |

矩阵按以下资料整理：Elasticsearch [2][6][12][13][14][23]；Meilisearch
[8][9][10][11][15][16]；Lucene postings 细节见 [20]。其中 Meilisearch 的
分片/复制属于 Enterprise Edition。Meilisearch 的排序不是 BM25，而是可配置
的 ranking rules，因此把它简单标成“相关性差”并不公平：它优化的是易用性和
默认排序体验，而不是 BM25 的可调性。

## 性能语境：能比什么、不能比什么

mokosearch 的基准数字在 [performance.md](performance.md)：

- 5,000 文档、批量 500：索引约 0.51–0.56 s（8,870–9,870 docs/s，两次运行）；
  50,000 文档、批量 1,000：索引 7.268 s（6,879 docs/s，单次运行）。
- 这两个数字是**已分词 postings 直接写入**的进程内吞吐，不含 JSON 解析、
  分析器、BM25、HTTP、refresh、事务日志或副本复制；即使搜索层已实现，
  这些数字仍只衡量存储内核，不能直接与 Elasticsearch/Meilisearch 的服务端
  “文档写入速度”对比。
- 5,000 文档时 `getPostings(common)` 约 37–45 ns/posting、`getDocument`
  约 2.2–2.4 µs（2026-12-22 直读优化后约 1.5–1.6 µs）；50,000 文档时分别
  约 44.7–48.8 ns/posting 和 3.43 µs。
  这同样是 LMDB 存储原语，不是完整查询延迟。

可参考的外部公开数据（均为第三方/不同硬件和配置，仅用于说明量级）：

- goforj/search 的 1M 合成文档基准（Apple M4 Max 16 核/48GB，OrbStack
  16 CPU/~20GB，单客户端单次运行）：Elasticsearch 9.5.6（512MiB heap、
  1 shard、100ms refresh）可搜索文档写入约 9,061 docs/s，Meilisearch 1.17.0
  约 3,637 docs/s；选择性命中查询的 p50/p95 分别约 2.18/5.34 ms 和
  1.35/1.83 ms。该结果来自第三方，Meilisearch 版本较早且只跑了一次。[17]
- Yonik 的 SearchBench：10M Wikipedia 文档、Ryzen 9 9955HX（16 核 32 线程；
  服务端 14 核、压测客户端 2 核）/64GB、
  tmpfs、20GB heap、32 个 bulk 连接；Elasticsearch 9.7 快照构建单个 segment
  约 177–190 s（文档可见约 66–69 s 后），索引约 10.59 GiB。[18]
- Meilisearch 官方文档给出了“常见搜索通常低于 50 ms”的厂商表述，以及
  indexer 版本升级的相对吞吐/更新/占用改善；`BENCHMARKS.md` 提供基准工具和
  工作负载说明，但没有与 mokosearch 可直接对齐的公开绝对吞吐数据。[19][21][22]

因此，本文不把 mokosearch 的约 6,879–9,870 docs/s 与 Elasticsearch 的
9,061 docs/s 或 Meilisearch 的 3,637 docs/s 放在同一张表里下结论。要做
公平对比，需要先补齐分析器、查询和评分，然后对同一语料、同一分词器、
同一批查询、相同持久性/可见性语义、相同客户端并发分别测量。建议分三层：

1. **内核层**：预分词 postings 的批量写入、更新/删除、term 扫描、点查、
   压缩后占用、恢复时间；
2. **查询层**：同一相关性协议（Elasticsearch 用 BM25，Meilisearch 用其原生
   ranking rules）下的 top-k、精确计数、短语/前缀/filter/facet、1/8/32 并发；
3. **服务层**：同一 HTTP/批量 API、refresh/任务可见性、durability 设置和
   端到端延迟。

## 当前实现是否“够好”

作为**存储/索引内核**，目前已经达到可继续开发的标准：

- 正排/倒排职责清楚，字段级 schema、可变长数组、位置和词频都能表达；
- 批量写和压缩把最主要的初始化瓶颈解决掉；批量索引约几千 docs/s，单文档
  同步写保留正确性和简单性；
- 单文档/批量事务保证正排、倒排、词典统计和文档计数一致；损坏数据有基本
  校验；
- term id、posting block 和 `compactTo` 为后续 query layer 和运维留了空间。
  2026-12-24 已在其上实现第一阶段检索语义层（见 [search.md](search.md)）。

作为**通用搜索引擎**，目前还远远不够：

- 已有基础分析、查询和 BM25，但还没有 filter/sort/facet、highlight、
  typo/同义词和 explain；
- 没有 JSON 文档模型、动态字段、schema 演进和通用写入协议；
- 没有向量/geo 等搜索平台常规能力；
- 没有 HTTP API、索引管理、快照、分片副本、鉴权、监控和生态集成。

## 建议的下一步

1. **已完成（2026-12-24）**：基础 analyzer、term/AND/OR/NOT、短语、前缀、
   字段查询、`*`/`field:*` 和 BM25；详见 [search.md](search.md)。
2. **查询与排序扩展**：typed filter、sort、facet、字段投影；highlight/snippet；
   同义词、typo、explain；持久化字段长度统计；流式 posting 迭代和
   top-k/early-exit。
3. **服务化**：JSON/NDJSON 写入、字段映射与主键、HTTP JSON API、索引管理、
   错误模型、可观测性和恢复；
   之后再考虑 console。
4. **规模与存储优化**：posting block 合并/后台压缩、block-max/skip data、
   词表前缀压缩或 FST、位置按需读取、bitmap 候选集；若单机从几百 GB 继续
   增长，再评估 Lucene 式不可变 segment+merge 是否比 LMDB 内联更新更合适。
5. **分布式能力**：多 shard/多副本、快照/恢复、任务队列和一致性模型；
   这部分可以复用 Meilisearch 的任务/分片经验，或 Elasticsearch 的
   shard/replica 思路，但需要先完成查询层和数据模型。

## 参考资料

1. Elasticsearch 9.6.0 release: https://github.com/elastic/elasticsearch/releases/tag/v9.6.0
2. Elasticsearch index basics: https://www.elastic.co/docs/manage-data/data-store/index-basics
3. Elasticsearch near real-time search: https://www.elastic.co/docs/manage-data/data-store/near-real-time-search
4. Elasticsearch translog: https://www.elastic.co/docs/reference/elasticsearch/index-settings/translog
5. Elasticsearch merge policy: https://www.elastic.co/docs/reference/elasticsearch/index-settings/merge
6. Elasticsearch bulk API: https://www.elastic.co/docs/api/elasticsearch/operation/operation-bulk
7. Meilisearch 1.60.2 release: https://github.com/meilisearch/meilisearch/releases/tag/v1.60.2
8. Meilisearch storage internals: https://www.meilisearch.com/docs/resources/internals/storage
9. Meilisearch asynchronous tasks and batches: https://www.meilisearch.com/docs/capabilities/indexing/tasks_and_batches/async_operations
10. Meilisearch compacting an index: https://www.meilisearch.com/docs/capabilities/indexing/how_to/compact_an_index
11. Meilisearch ranking and tokenization: https://www.meilisearch.com/docs/resources/internals/ranking ; https://www.meilisearch.com/docs/capabilities/indexing/advanced/tokenization
12. Elasticsearch mapping and text analysis: https://www.elastic.co/docs/manage-data/data-store/mapping ; https://www.elastic.co/docs/manage-data/data-store/text-analysis
13. Elasticsearch Query DSL: https://www.elastic.co/docs/explore-analyze/query-filter/languages/querydsl
14. Elasticsearch aggregations and highlighting: https://www.elastic.co/docs/explore-analyze/query-filter/aggregations ; https://www.elastic.co/docs/reference/elasticsearch/rest-apis/highlighting
15. Meilisearch Enterprise Edition and security: https://www.meilisearch.com/docs/resources/self_hosting/enterprise_edition ; https://www.meilisearch.com/docs/resources/self_hosting/security/overview
16. Meilisearch snapshots and hybrid search: https://www.meilisearch.com/docs/resources/self_hosting/data_backup/snapshots ; https://www.meilisearch.com/docs/capabilities/hybrid_search/overview
17. goforj/search benchmark documentation and raw rows: https://github.com/goforj/search/blob/main/docs/bench/README.md ; https://raw.githubusercontent.com/goforj/search/main/docs/bench/benchmarks_rows.json
18. Yonik SearchBench indexing: https://yonik.com/bench/indexing/
19. Meilisearch benchmark harness: https://github.com/meilisearch/meilisearch/blob/v1.60.2/BENCHMARKS.md
20. Lucene 10.5.2 postings format: https://github.com/apache/lucene/blob/releases/lucene/10.5.2/lucene/core/src/java/org/apache/lucene/codecs/lucene104/Lucene104PostingsFormat.java
21. Meilisearch overview: https://www.meilisearch.com/docs/getting_started/overview
22. Meilisearch indexer 2024: https://meilisearch.dev/blog/introducing-indexer-2024
23. Elasticsearch security and subscriptions: https://www.elastic.co/docs/deploy-manage/security ; https://www.elastic.co/subscriptions
