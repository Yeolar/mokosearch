# 检索语义层：实现范围与路线图

> 更新日期：2026-12-24。本文件描述 `moko/search` 的语义约定、当前实现范围
> 和后续分步计划。性能基线的测量范围见 [performance.md](performance.md)。

## 目标与分层

`moko/search` 是 `Shard` 之上的词法检索语义层，不改变底层正排/倒排格式：

```text
SearchEngine API
  └─ Query parser / AST / executor
       ├─ Analyzer（索引和查询共用，保证 term 一致）
       ├─ BM25 + 字段权重 + phrase boost
       └─ Hit 组装（按内部 ordinal 读取正排）
            └─ Shard（LMDB 正排 + 倒排 + 事务）
```

`Shard` 仍然可以脱离 `SearchEngine` 使用，由调用方自己提供 postings；需要
自动分词、查询解析和相关性排序时使用 `SearchEngine`。

## 当前能力（第一阶段，已实现）

### 索引

- `SearchEngine` 维护 `RecordMeta`、`primaryKey`、可搜索字段配置
  （`FieldOptions`：字段名、analyzer、权重）和 BM25 参数。
- `putDocument(Value)` 校验文档，用各字段配置的 analyzer 生成 term/位置，
  再调用 `Shard::upsertDocument` 原子写入。更新/删除旧 postings 由 `Shard`
  通过 `docterms` 完成。
- 可搜索字段支持标量 string 和 string 数组。数组元素之间用位置间隔分开，
  短语不会跨越数组元素匹配；定长数组只分析前 `count` 个元素，与记录编码的
  截断规则一致。
- `primaryKey` 必须是标量 string 字段；其值作为文档外部 id，并出现在 hit 中。
- `fields` 为空时，所有 string 类型字段（主键字段除外）按 schema 顺序成为
  可搜索字段，使用 `defaultAnalyzer`，权重 1.0。

### Analyzer

实现位于 `moko/search/Analyzer.h/.cpp`，索引和查询必须使用同一字段配置。

| 模式 | 行为 |
| --- | --- |
| `standard` | ASCII 字母数字小写化；每个 CJK 码点一个 token |
| `cjk-bigram` | ASCII 词 + CJK 连续串的重叠 bigram；长度 1 的 CJK 串退化为单字 |
| `english` | ASCII 词小写化；去除英文停用词；简单复数归一化（`stories`→`story`，`docs`→`doc`）；不索引 CJK |

无效 UTF-8 字节会被跳过；非 CJK 的非 ASCII 字符作为分隔符。`Token` 记录
term、位置和原始字节区间（供后续高亮使用）。

### 查询语法与语义

查询语法由 `parseQuery` 解析为 AST，语义如下：

- 普通 term、前缀 `term*`、短语 `"a b"`；
- 字段限定：`field:term`、`field:"phrase"`、`field:(group)`、`field:*`；
- 布尔运算：`AND`、`OR`、`NOT`（大小写不敏感）、一元 `-`、括号；
  `AND` 优先级高于 `OR`；
- 相邻操作数使用 `defaultOperator`（默认 `or`，可设为 `and`）；
- `-term`/`NOT` 在相邻位置按 `AND NOT` 处理，所以 `a -b` 等价于
  `a AND NOT b`；显式 `OR NOT` 才表示补集并入；
- 单独的 `*` 匹配所有文档；`field:*` 是字段存在性查询（字段存在且非 null）；
- 空查询解析为 `*`。

字段限定在查询中写作 `name:`。执行器按 schema 校验字段：

- 字段不存在：产生 warning，不匹配文档；
- 字段存在但不是可搜索字段：产生 warning，不匹配文档；
- `field:*` 存在性查询允许任意 schema 字段（即使不可搜索）。

**term 的多 token 语义**：一个 term 经 analyzer 可能产生多个 token（例如
CJK bigram 查询 `无线耳机` 产生 `无线`、`线耳`、`耳机`）。term 节点按
**OR** 语义匹配：任一 token 命中即文档命中，命中多个 token 的分数相加。
需要严格相邻时使用短语 `"无线耳机"`。

**短语语义**：短语内所有分析后 token 必须在同一字段中按顺序连续出现；
短语分数为各组成 token 的 BM25 之和乘以 `phraseBoost`。数组元素间的强制
位置间隔保证短语不跨元素。

**前缀语义**：对分析后的每个 token 做词典前缀扫描，命中 term 的 BM25 分数
累加；每次前缀展开最多使用 `maxPrefixTerms` 个 term（按字典序取前 N 个），
截断时产生 warning。

### BM25 与结果

- 文档频率、总词频、文档数来自倒排统计；平均字段长度按
  `平均长度 = 字段所有 term 的 totalFreq 之和 / 文档总数` 计算。
- 单文档字段长度在查询时从正排记录重新分析该字段得到；单个查询内缓存。
- 公式（每个 term/字段）：

```text
idf = log(1 + (N - df + 0.5) / (df + 0.5))
score = fieldWeight * idf * tf * (k1 + 1)
        / (tf + k1 * (1 - b + b * dl / avgdl))
```

- 默认 `k1=1.2`、`b=0.75`、`phraseBoost=1.5`；字段权重由
  `FieldOptions::weight` 给出；`k1`、`b` 的合法性在构造时校验。
- 结果按 `score` 降序、内部 `docId` 升序排序；没有正向打分贡献的匹配
  （例如纯 `NOT` 或 `*`）分数为 0。
- `total` 是分页前匹配数；`limit`/`offset` 控制返回 hits；`limit=0` 只返回
  `total`。
- 每个 hit 包含主键值 `id`、内部 `docId`、`score` 和完整正排 `fields`。

### 错误与 warning

- 非法 `SearchOptions`、非法文档、非法 `defaultOperator` 抛异常
  （`std::invalid_argument`）。
- 查询语法错误采用 best-effort 解析，返回 warning 和尽可能解析出的 AST；
  执行期未知字段、不可搜索字段、前缀截断等产生 `SearchResponse::warnings`。
- 执行查询时，多个 `Shard` 读取调用目前各自打开读事务；单次查询尚未绑定到
  一个统一的 LMDB 快照，并发写入下可能看到跨版本的组合。这是下一步要补的
  基础设施。

## 第二阶段（计划）：结构化过滤、排序与分面

1. **过滤器**：`eq`/`neq`、`in`/`nin`、数值/日期范围、`exists`、前缀；
   先支持对正排字段求值，再按选择率决定是否引入字段级索引。
2. **排序**：`relevance`、任意可排序字段、缺失值规则、稳定 tie-break；
   top-k 排序与分页统一。
3. **字段投影**：只返回请求字段，减少命中读取和序列化开销。
4. **分面（facet）**：按字段值计数，支持过滤后的 facet 统计。
5. **查询扩展**：字段权重/查询 boost、`minimum_should_match`、可配置的
   phrase/prefix 语义。

## 第三阶段（计划）：结果展示与容错

1. **高亮与 snippet**：基于 `Token` 的字节区间和 hit 正排文本生成高亮、
   片段；处理 CJK、多字段和短语高亮。
2. **拼写容错**：词典上的有界编辑距离扫描（前缀/短语保持精确）。
3. **同义词**：索引词/短语同义词扩展，记录扩展来源以便 explain。
4. **排序规则与 explain**：字段权重、短语、词数、typo 等可组合规则；
   输出打分分解。

## 第四阶段（计划）：接入与规模优化

1. **JSON/配置**：JSON 文档与 NDJSON 批量摄入，持久化搜索配置/字段映射
   （避免重开时配置漂移），分析器/字段配置校验。
2. **快照一致性**：为查询执行提供单一 LMDB 读快照；在不阻塞写入的前提下
   保证一次查询看到一致版本。
3. **字段统计持久化**：将字段长度/文档统计随写入持久化，避免查询时重新
   分析正排和首次查询扫描词典；配合平均长度增量维护。
4. **流式 postings 与 top-k 优化**：增量归并、block-max/skip、WAND/BMW、
   phrase 提前终止；减少全量 postings 加载和正排读取。
5. **服务化**：HTTP JSON API、错误模型、可观测性；之后再评估分布式
   分片/副本、geo/向量检索和 sharding。

## 已知限制

- 不持久化搜索配置：重开时必须传入与索引时一致的 schema、analyzer 和字段
  配置；分析器/权重变化需要重建索引。
- BM25 文档长度在查询时从正排重新分析；首次查询后统计缓存，写入会使缓存
  失效，下次查询重新扫描词典 totalFreq。
- 一次查询的多次 `Shard` 读取不是一个 LMDB 快照；并发更新下应视为近实时
  读，后续提供显式 read snapshot。
- 无 filter/sort/facet/highlight/snippet/typo/synonym/explain。
- 无 JSON/HTTP 层、批量 `SearchEngine` 写入、字段投影、geo/vector 检索。
