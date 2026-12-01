# liblu

[<img src="https://img.shields.io/github/license/esrrhs/liblu">](https://github.com/esrrhs/liblu)
[<img src="https://img.shields.io/github/languages/top/esrrhs/liblu">](https://github.com/esrrhs/liblu)
[<img src="https://img.shields.io/github/actions/workflow/status/esrrhs/liblu/cmake.yml?branch=master">](https://github.com/esrrhs/liblu/actions)

> **面向游戏场景的轻量 C 风格 TCP 网络库：带帧转发、tick 驱动 IO，库内不再做加密 / 压缩。**

[English](README.md) | [中文说明](README_CN.md)

---

## 简介

**liblu** 是可嵌入的小型 TCP 框架，面向游戏服务器与工具。对外提供 C 风格 API（`newlu` / `ticklu` / `sendlu` / `dellu`），在单线程 tick 循环中驱动 IO，并原样转发长度前缀帧。

## 特性

* **TCP 服务端 / 客户端**：`lut_tcpserver` / `lut_tcpclient`，可配 backlog、linger、keepalive、nodelay 与缓冲区。
* **Tick 驱动 IO**：在主循环调用 `ticklu` — Linux 用 **epoll**，macOS / Windows（MinGW）用 **select**。
* **纯转发帧**：仅 `magic + size + payload`，库内无加密 / 压缩。
* **自定义分配器**：`lumalloc` / `lufree`。
* **连接级 userdata**：通过 `luuserdata` 挂宿主状态。

## 平台

| 平台 | IO | 工具链 |
|------|-----|--------|
| Linux | epoll | GCC / Clang |
| macOS | select | Apple Clang |
| Windows | select | MinGW-w64 |

## 前置依赖

* CMake (>= 3.12)
* C++11 编译器
* Windows：MinGW-w64（链接 `ws2_32`）

## 编译

```bash
./build.sh
```

或：

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Debug：

```bash
./build.sh Debug
```

AddressSanitizer + UndefinedBehaviorSanitizer：

```bash
./build.sh Sanitizer
```

产物在 `build/bin/`：

* `liblu.a` — 静态库
* `lu_test` — 示例 + smoke 测试
* `lu_protocol_test` — 帧解析、重同步与重连测试

## 快速开始

```cpp
#include "lu.h"

void on_conn_open(lu *l, int connid, luuserdata &userdata);
void on_conn_recv_packet(lu *l, int connid, const char *buff, size_t size, luuserdata &userdata);
void on_conn_close(lu *l, int connid, luuserdata &userdata, int reason);

int main() {
    inilu();

    luconfig cfg;
    cfg.type = lut_tcpserver; // 或 lut_tcpclient
    cfg.port = 8888;
    cfg.cco = on_conn_open;
    cfg.ccrp = on_conn_recv_packet;
    cfg.ccc = on_conn_close;

    lu *l = newlu(&cfg);
    while (/* running */) {
        ticklu(l);
    }
    dellu(l);
}
```

发送：

```cpp
sendlu(l, buffer, size, connid); // client 模式下 connid 可忽略
```

## 示例程序

```bash
./build/bin/lu_test server
./build/bin/lu_test client
./build/bin/lu_test smoke
./build/bin/lu_protocol_test
```

默认地址：`127.0.0.1:8888`（见 [`include/lu.h`](include/lu.h) 中的 `luconfig`）。

## 线格式

| 字段 | 类型 | 说明 |
|------|------|------|
| magic | `uint8` | `0xCC` |
| size | `uint32` | payload 长度，**网络字节序**（大端） |
| payload | `bytes` | 应用数据（原样转发） |

`recvbuff` 与 `sendbuff` 都必须至少为 `maxpacketlen + 5`（包头长度），否则 `newlu` 失败。

在使用 **select** 的平台（macOS / Windows）上，`maxconnnum + 1`（连接数加监听套接字）不能超过 `FD_SETSIZE`，否则 `newlu` 失败。默认 `maxconnnum` 为 1000，在 macOS 上通常可以（`FD_SETSIZE` 多为 1024），但在 Windows 上需要调小（`FD_SETSIZE` 经常是 64）。

## API 一览

| API | 作用 |
|-----|------|
| `inilu()` | 平台 socket 初始化（Windows 上 Winsock）。会识别 `LIBLU_LOG`。 |
| `newlu(luconfig*)` | 创建 server / client |
| `ticklu(lu*)` | 驱动 accept / 读写 / 重连 |
| `sendlu(lu*, buf, size, connid)` | 组帧入队 |
| `dellu(lu*)` | 销毁 |
| `setlulog(int)` | 打开（`1`）或关闭（`0`）写入 `liblu.log` 的日志，默认关闭 |
| `getlu_userdata` / `getlu_conn_userdata` | 宿主 userdata |

公共头文件：[`include/lu.h`](include/lu.h)。

## 客户端重连与 linger

* TCP 客户端连接始终先设为非阻塞，并在 `ticklu` 的可写事件中完成，避免重连失败卡住游戏主循环。
* 关闭或重连时会清空收发缓冲，半包和未发送数据不会带到新连接上。
* 重连使用指数退避（`reconnect_backoff_min_ms` 默认 50，上限 `reconnect_backoff_max_ms` 默认 2000）。关闭回调只负责安排重试，真正的重连由 `ticklu` 在延迟后再做，同一 tick 不会重连两次。
* 默认 `linger = 0` 不设置 `SO_LINGER`，使用正常的优雅关闭。将 `linger` 设为大于 0 才会启用 `SO_LINGER`（超时单位为秒）。

## 许可

MIT — 见 [LICENSE](LICENSE)。
