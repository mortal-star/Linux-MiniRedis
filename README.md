# MiniRedis（Linux 操作系统实验大作业）

使用纯 C 语言在 Linux (WSL2 Debian) 下分四阶段迭代实现的内存 Key-Value 数据库服务器。

## 目录结构

```text
miniredis/
├── Makefile             # 统一编译入口（CLI / Server / Client / Tests）
├── include/
│   ├── kvstore.h        # 实验一：内存 KV 存储引擎接口
│   ├── persistence.h    # 实验二：RDB 快照 + AOF 增量日志接口
│   ├── protocol.h       # 实验三：简化文本通信协议解析接口
│   └── server.h         # 实验三/四：TCP 服务端与 epoll 并发接口
├── src/
│   ├── kvstore.c        # 链地址法动态哈希表实现
│   ├── persistence.c    # Linux 文件 I/O、短读写封装、fork/COW 快照、AOF
│   ├── protocol.c       # 命令解析与响应生成
│   ├── server.c         # TCP Socket -> epoll 非阻塞事件驱动服务器
│   └── main.c           # 启动入口（CLI 模式 / Server 模式）
├── client/
│   └── client.c         # 独立 TCP 客户端
├── tests/               # 各阶段自动化测试与性能对比脚本
└── data/                # 运行时持久化数据目录（dump.rdb / appendonly.aof）
```

## 常用构建命令（在 WSL2 Debian 下执行）

```bash
make cli      # 编译实验一/二本地命令行版：bin/miniredis
make server   # 编译实验三/四网络服务端：bin/miniredis-server
make client   # 编译实验三/四独立客户端：bin/miniredis-client
make all      # 编译全部目标
make clean    # 清理构建产物
```

## 迭代里程碑（Git Tag 规划）

- `v0-scaffold`：工程框架与模块接口定义
- `v1-lab1`：内存 KV 引擎（动态哈希表）+ 本地 CLI + DEL/带空格 Value/数据结构性能对比
- `v2-lab2`：RDB 二进制快照 + CRC32 校验 + `fork()`/COW + 临时文件原子重命名 + AOF 与联合恢复
- `v3-lab3`：简化文本协议 + 单客户端 TCP C/S + 粘包/拆包处理 + 统计/超时/抓包分析
- `v4-lab4`：`epoll` 非阻塞并发服务器（支持 LT/ET 模式切换）+ 多端压测与持久化联调
