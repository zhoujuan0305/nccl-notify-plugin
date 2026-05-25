# NCCL notify profiler plugin

[中文版本](README.zh-CN.md)

This profiler plugin notifies the control plane before a collective communication operation starts. 

```text
collective start notification -> profiler plugin -> local agent -> control plane
```

## Build

```bash
make -C plugins/profiler/notify
```

The output is:

```text
plugins/profiler/notify/libnccl-profiler-notify.so
```

## Run

`server.py` is a minimal UDP server implementation for local testing. In production, replace it with your own control-plane endpoint as needed.

```bash
python3 plugins/profiler/notify/server.py --host 0.0.0.0 --port 19090
```

Start the local agent and point it at the server or your control-plane endpoint:

```bash
python3 plugins/profiler/notify/agent.py \
  --sock /tmp/nccl-agent.sock \
  --server-host 127.0.0.1 \
  --server-port 19090
```

Agent arguments:

- `--sock`: local AF_UNIX datagram socket path used by the plugin. Default: `/tmp/nccl-agent.sock`.
- `--server-host`: UDP destination host for the server or control plane. Default: `127.0.0.1`.
- `--server-port`: UDP destination port. Default: `19090`.
- `--keep-stale-sock`: do not remove a stale socket file before binding.

Load the plugin before running NCCL:

```bash
export LD_LIBRARY_PATH=$PWD/plugins/profiler/notify:$LD_LIBRARY_PATH
export NCCL_PROFILER_PLUGIN=notify
export NCCL_NOTIFY_AGENT_SOCK=/tmp/nccl-agent.sock
```

The agent also accepts these environment variables as alternatives to CLI flags:

```bash
export NCCL_NOTIFY_AGENT_SOCK=/tmp/nccl-agent.sock
export NCCL_NOTIFY_SERVER_HOST=127.0.0.1
export NCCL_NOTIFY_SERVER_PORT=19090
```

## License

Apache-2.0. See [LICENSE](LICENSE).
