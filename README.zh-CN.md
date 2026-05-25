# NCCL notify profiler plugin

[English](README.md)

这个profiler插件用于在集合通信开始前通知控制面。

```text
集合通信开始通知 -> profiler插件 -> 本地agent -> 控制面
```

## 构建

```bash
make -C plugins/profiler/notify
```

输出文件：

```text
plugins/profiler/notify/libnccl-profiler-notify.so
```

## 运行

`server.py`是一个用于本地测试的最小UDP服务器端实现。生产环境可以按需替换为自己的控制面入口。

```bash
python3 plugins/profiler/notify/server.py --host 0.0.0.0 --port 19090
```

启动本地agent，并让它转发到这个服务器端或你的控制面入口：

```bash
python3 plugins/profiler/notify/agent.py \
  --sock /tmp/nccl-agent.sock \
  --server-host 127.0.0.1 \
  --server-port 19090
```

agent参数：

- `--sock`：plugin使用的本地AF_UNIX数据报套接字路径。默认值：`/tmp/nccl-agent.sock`。
- `--server-host`：服务器端或控制面的UDP目标host。默认值：`127.0.0.1`。
- `--server-port`：UDP目标端口。默认值：`19090`。
- `--keep-stale-sock`：绑定前不删除已有的stale socket文件。

运行NCCL前加载plugin：

```bash
export LD_LIBRARY_PATH=$PWD/plugins/profiler/notify:$LD_LIBRARY_PATH
export NCCL_PROFILER_PLUGIN=notify
export NCCL_NOTIFY_AGENT_SOCK=/tmp/nccl-agent.sock
```

agent也支持用环境变量替代命令行参数：

```bash
export NCCL_NOTIFY_AGENT_SOCK=/tmp/nccl-agent.sock
export NCCL_NOTIFY_SERVER_HOST=127.0.0.1
export NCCL_NOTIFY_SERVER_PORT=19090
```

## License

Apache-2.0。见[LICENSE](LICENSE)。
