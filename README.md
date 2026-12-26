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
│   ├── server.c         # 单进程 epoll 事件循环，支持 LT/ET、超时和后台任务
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

## 实验一、二运行与验证

```bash
make cli
make test-lab1 test-lab2
make bench
./bin/miniredis --aof --autosave 30
```

输入 `SET course Linux OS`、`SAVE`、`SET course Unix`、`EXIT`，再次使用相同参数启动后，`GET course` 应返回 `Unix`。默认只使用 RDB，需要显式执行 SAVE 或开启自动保存。EXIT 等待正在进行的快照，不会自行创建新快照。

纯快照采用版本 1。启用 AOF 后保存版本 2，在原 16 字节文件头之后增加 8 字节日志偏移和 4 字节日志前缀 CRC32。恢复时流式校验前缀，只执行检查点之后的完整记录。版本 1 没有检查点，启用 AOF 时从日志开头回放。残缺尾行在下一次追加前清理。追加失败时命令返回 ERR 并说明内存中的修改已经生效。日志未逐条 fsync，不能保证断电后零丢失。

请为每个实例使用独立的数据文件，保持 AOF 开关和路径一致。备份时配套保留快照和日志。开启 AOF 后，若日志与快照检查点不匹配，程序会停止启动。旧程序无法读取版本 2 的快照。

## 实验三运行与验证

在 `miniredis/` 下打开两个 Linux 终端。第一个终端执行

```bash
make all
./bin/miniredis-server --ip 127.0.0.1 --port 6379 --timeout 30
```

第二个终端执行 `./bin/miniredis-client 127.0.0.1 6379`，逐行输入

```text
SET name Alice
GET name
GET not_exist
STATS
SAVE
EXIT
```

前三条应依次返回 `OK`、`Alice`、`(nil)`。`STATS` 显示本次查询前的连接和请求统计。`SAVE` 启动后台快照，`EXIT` 仅关闭当前连接。等待服务端提示保存成功后，按 Ctrl+C 停止服务，再用相同参数启动并重新连接，执行 `GET name` 应返回 `Alice`。

网络命令以 LF 结尾，兼容 CRLF。请求上限为 8192 字节（含行尾），键最多 1023 字节。网络版 `SET` 的键和值都必须为单个字段，本地 CLI 仍支持带空格的值。实验四沿用同一客户端和协议，未指定 `--timeout` 时不主动断开空闲连接。

自动测试需要 GCC、GNU Make、GNU ld、Bash、Python 3、iproute2 和 Valgrind。执行 `make test-lab3` 会在本机回环地址启动临时服务，检查连接、异常输入、重启恢复、超时及内存使用。测试专用版本通过链接器限制单次读写长度，验证长请求和响应的完整性。前三阶段回归使用 `make test-lab1 test-lab2 test-lab3`。

## 实验四并发服务

默认使用水平触发。下面的命令启用边缘触发，省略 `--et` 即可切回 LT。

```bash
make all
./bin/miniredis-server --ip 127.0.0.1 --port 6379 --et
```

另开三个终端分别执行 `./bin/miniredis-client 127.0.0.1 6379`。A 输入 `SET course Linux` 后保持连接，B 和 C 分别输入 `GET course`，均应返回 `Linux`。B 输入 `EXIT` 后，C 用 `STATS` 应看到 `active_conns=2`。

```bash
make test-lab4
python3 tests/test_lab4.py bin/miniredis-server --valgrind
make test-lab1 test-lab2 test-lab3 test-lab4
```

实验四测试使用临时目录和回环端口，自动覆盖两种模式、半包隔离、异常断开、慢读与半关闭、32 路流水线、空闲超时、RDB 与 AOF 恢复。

## 迭代里程碑（Git Tag 规划）

- `v0-scaffold`：工程框架与模块接口定义
- `v1-lab1`：内存 KV 引擎（动态哈希表）+ 本地 CLI + DEL/带空格 Value/数据结构性能对比
- `v2-lab2`：RDB 二进制快照 + CRC32 校验 + `fork()`/COW + 临时文件原子重命名 + AOF 与联合恢复
- `v3-lab3`：简化文本协议 + 单客户端 TCP C/S + 粘包/拆包处理 + 统计/超时/抓包分析
- `v4-lab4`：`epoll` 非阻塞并发服务器（支持 LT/ET 模式切换）+ 多端压测与持久化联调
