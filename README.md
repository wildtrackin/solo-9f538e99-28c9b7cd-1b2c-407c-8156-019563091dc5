# 水囊拉带断裂顺序求解服务

根据均匀囊压下的方膜平衡方程，模拟从空囊按给定目标体积序列缓慢充/排液时，
四条贯通拉带的**断裂顺序、断裂体积、断裂前后压力**，并给出各目标点的平衡压力
与独立求解器的收敛对照。

## 1. 物理与数学模型

无量纲方膜域 \(\Omega=[0,1]^2\)，四边固支 \(w=0\)：

\[
-\Delta w + k(\mathbf{x})\,w = p,\qquad p\ \text{均匀}
\]

- 四条拉带沿 \(y\) 贯通、带宽 \(1/8\)，中心依次在
  \(x=1/8,\ 3/8,\ 5/8,\ 7/8\)。
- 完好带内 \(k=K\)，带外及已断带内 \(k=0\)。
- 计入软管后总液量：
  \[
  V=\iint_\Omega w\,\mathrm dx\,\mathrm dy + 0.01\,p
  \]
- 某条带**带内平均挠度**达到其（正）阈值即永久断裂；同一时刻达限的带
  在同一轮一起断。断裂瞬间 \(V\) 不变，允许在固定 \(V\) 下连续（链式）断裂。

由于方程关于 \(w,p\) 线性，固定完好构型下 \(w=p\,w^{(1)}\)，其中 \(w^{(1)}\)
是单位压力解。记

\[
A=\iint w^{(1)},\qquad a_s=\text{带 }s\text{ 内的平均 }w^{(1)},
\]

则 \(p=V/(A+0.01)\)，带 \(s\) 的平均挠度为 \(a_s p\)，其临界（断裂）体积为

\[
V^{\rm crit}_s=\dfrac{\tau_s\,(A+0.01)}{a_s}.
\]

充液时取最小临界体积作为下一轮断裂体积；临界体积在容差内重合的带同轮断裂；
若上一轮断裂使固定 \(V\) 下压力升高、又有带已达限，则在该 \(V\) 触发链式断裂。
排液只降低挠度，不会产生新断裂；已断带在后续充液中保持断裂。

## 2. 数值方法（C++ 求解库 `solver/`）

- **主求解器（谱 + 三对角）**：沿 \(y\) 作正弦展开
  \(w=\sum_m\phi_m(x)\sin(m\pi y)\)。均匀压力只激励奇数模态；每个模态在
  \(x\) 方向是带分段刚度 \(k(x)\) 的三对角线性方程组，用 Thomas 算法求解。
  复杂度约 \(O(N^2)\)，单次求解毫秒级。
- **独立对照求解器（二维五点差分 + 共轭梯度 CG）**：与谱方法完全独立的离散，
  用于交叉验证柔度（单位压力下的 \(\iint w\)），输出两者最大偏差与 CG 迭代数。
- **多网格收敛对照**：默认在 \(N=1024,512,256\) 三档网格上各跑完整流程，
  并列输出断裂体积、断前/断后压力、目标点压力，便于判断网格收敛性。
- **内存可跟踪、有硬上限**：求解器所有分配都经过 `MemoryTracker`，累计在途
  内存超过 **32 MiB** 即抛 `bad_alloc` 并由 API 返回干净错误；响应同时报告
  `peakMemoryBytes`。基准工况跟踪峰值约 2.5 MiB，整个服务进程 RSS 峰值约 5.7 MiB。

### 离散约定

顶点中心网格，内部节点 \(j=1..N-1\) 位于 \(x=j/N\)，边界节点 \(w=0\)。
带 \(s\) 覆盖单元区间 \([N/16+sN/4,\ N/16+sN/4+N/8)\)，并以该半开单元区间
作为内部未知量的索引区间（\(N\) 取 16 的倍数时为精确整数区间）。

## 3. HTTP 服务（`service/`）

零第三方依赖的 C++ HTTP 服务，**直接链接**求解库对象；自带极简 JSON 解析/序列化。

- `GET /health` → `{"status":"ok"}`
- `POST /simulate`，请求体：

```json
{
  "K": 100,
  "thresholds": [0.4, 0.6, 0.7, 0.4],
  "targets": [1.1, 0.5],
  "hoseCoeff": 0.01,
  "levelsN": [1024, 512, 256],
  "fdCheckN": 256
}
```

后三项可省略（使用默认值）。取值域：`K∈[50,200]`、四个阈值均为正、
每个目标体积 `V∈[0,2]`、目标序列非空；越界返回 `{"error": ...}`。

响应包含：

- `events`：每轮 `straps`（1 基带号）、`V`、`pressureBefore`、`pressureAfter`；
- `targetPoints`：每个目标体积的平衡 `pressure` 与仍完好的带 `intact`；
- `convergence`：各网格档的断裂体积/压力、FD 对照偏差、CG 迭代数、内存峰值；
- `peakMemoryBytes` / `memoryLimitBytes`。

## 4. 基准工况验证

`K=100`，阈值 `(0.4,0.6,0.7,0.4)`，目标序列充至 `1.1` 再排至 `0.5`
（见 `docs/benchmark_output.txt`，N=1024 主网格）：

| 量 | 本服务结果 | 参考值 | 容差 | 结论 |
|---|---|---|---|---|
| 首轮断裂带号 | 2 | 2 | — | 一致 |
| 次轮断裂带号（链式，V 不变） | 1 | 1 | — | 一致 |
| 断裂体积 V | 0.9560 | 0.9562 | ≤0.001 | 通过 |
| 断前压力 | 45.42 | 45.43 | ≤0.05 | 通过 |
| 2 号断后 / 1 号断前压力 | 36.31 | 36.32 | ≤0.05 | 通过 |
| 1 号断后压力 | 32.09 | 32.12 | ≤0.05 | 通过 |
| V=1.1 平衡压力 | 36.92 | 36.95 | ≤0.05 | 通过 |
| V=0.5 平衡压力 | 16.78 | 16.79 | ≤0.05 | 通过 |

谱方法与独立 FD-CG 的柔度偏差约 \(6\times10^{-7}\)，三档网格结果单调趋近参考值。

## 5. 构建与运行

### 本机（g++，无第三方依赖）

```bash
make all          # 静态库 libbladder.a、动态库 libbladder.so、服务、健康检查、基准程序
make test         # 运行基准工况
make cabi-test    # C 程序经 C ABI 链接动态库（也可用 dlopen，见 tests/）
make run          # 启动 HTTP 服务（默认 :8080，可用 PORT 覆盖）
make api-test     # 端到端 HTTP 自测（39 项；需先启动服务或设 BLADDER_URL）
```

### 台架链接 C++ 求解库

- C++ 直接使用：包含 `solver/solver.h`，链接 `solver/libbladder.a`
  或 `service/libbladder.so`，调用 `bladder::simulate(const Params&)`。
- C / 其他运行时：使用头文件中的 `extern "C"` ABI（`bladder_simulate` 等），
  链接 `libbladder.so`，或 `dlopen` 后按符号名取函数。`tests/cabi_smoke.c`
  同时演示了直接链接方式。

### Docker Compose

```bash
docker compose up --build -d
curl -s localhost:8080/health
docker compose ps        # 健康检查由内置 C 客户端 /app/healthcheck 完成
```

Compose 将容器硬限制在 **32 MiB**（`mem_limit`/`memswap_limit`，关闭 swap），
与求解器内部的 32 MiB 跟踪上限双重保证工作内存不超限。运行镜像基于
`debian:bookworm-slim`，仅含服务二进制、健康检查与动态库，以非 root 用户运行。

## 6. 目录结构

```
solver/   solver.h / solver.cpp     求解库（谱+Thomas、FD-CG、内存跟踪、编排、C ABI）
          test_benchmark.cpp        基准工况可执行程序
service/  server.cpp                零依赖 C++ HTTP 服务
          healthcheck.cpp           容器健康检查客户端
          libbladder.so             动态库（构建产物）
tests/    api_check.py              HTTP 端到端自测（标准库，python3 -I）
          cabi_smoke.c              C ABI 链接冒烟测试
docs/     benchmark_output.txt      基准工况数值证据
Dockerfile  docker-compose.yml  Makefile
```
