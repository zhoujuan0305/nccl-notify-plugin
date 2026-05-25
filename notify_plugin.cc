/*************************************************************************
 * SPDX-License-Identifier: Apache-2.0
 *************************************************************************/

#include "nccl/profiler.h"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif

#ifndef SOCK_NONBLOCK
#define SOCK_NONBLOCK 0
#endif

#define NOTIFY_HIDDEN __attribute__((visibility("hidden")))

static const char* kNotifyAgentSockEnv = "NCCL_NOTIFY_AGENT_SOCK";
static const char* kDefaultNotifyAgentSock = "/tmp/nccl-agent.sock";

struct NcclCollectiveNotify {
  uint64_t timestamp_us;
  uint64_t collective_id;
};

static_assert(sizeof(NcclCollectiveNotify) == 16, "notify payload must remain 16 bytes");

struct NotifyContext;

struct NotifyCollEvent {
  uint64_t type;
  NotifyContext* ctx;
  uint64_t collective_id;
  uint64_t seq_number;
  int rank;
  int notified;
};

struct NotifyContext {
  bool configured;
  int fd;
  sockaddr_un agent_addr;
  socklen_t agent_addr_len;
  std::string agent_sock;
  int rank;
  int nranks;
  uint64_t comm_id;
  std::string comm_name;
  std::atomic<uint64_t> next_collective_id;
  std::atomic<bool> finalizing;
  ncclDebugLogger_t log_fn;
  std::mutex events_lock;
  std::vector<NotifyCollEvent*> coll_events;

  NotifyContext()
      : configured(false),
        fd(-1),
        agent_addr_len(0),
        rank(-1),
        nranks(0),
        comm_id(0),
        next_collective_id(0),
        finalizing(false),
        log_fn(nullptr) {
    std::memset(&agent_addr, 0, sizeof(agent_addr));
  }

  ~NotifyContext() {
    if (fd >= 0) close(fd);
    for (size_t i = 0; i < coll_events.size(); ++i) delete coll_events[i];
  }
};

#define NOTIFY_LOG_FN(logfn, level, flags, fmt, ...)                                      \
  do {                                                                                    \
    if (logfn) {                                                                          \
      (logfn)(level, flags, __FILE__, __LINE__, "PROFILER/notify: " fmt, ##__VA_ARGS__); \
    }                                                                                     \
  } while (0)

#define NOTIFY_LOG_CTX(ctx, level, flags, fmt, ...) \
  NOTIFY_LOG_FN((ctx) ? (ctx)->log_fn : nullptr, level, flags, fmt, ##__VA_ARGS__)

static int createUnixDgramSocket() {
  int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0 && errno == EINVAL) fd = socket(AF_UNIX, SOCK_DGRAM, 0);
  if (fd >= 0) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
  }
  return fd;
}

static bool configureAgentSocket(NotifyContext* ctx, const char* path, int* err_out) {
  if (err_out) *err_out = 0;
  if (path == nullptr || path[0] == 0) path = kDefaultNotifyAgentSock;

  size_t path_len = std::strlen(path);
  if (path_len >= sizeof(ctx->agent_addr.sun_path)) {
    if (err_out) *err_out = ENAMETOOLONG;
    return false;
  }

  int fd = createUnixDgramSocket();
  if (fd < 0) {
    if (err_out) *err_out = errno;
    return false;
  }

  ctx->fd = fd;
  ctx->agent_sock = path;
  ctx->agent_addr.sun_family = AF_UNIX;
  std::memcpy(ctx->agent_addr.sun_path, path, path_len + 1);
  ctx->agent_addr_len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path_len + 1);
  return true;
}

static uint64_t realtimeUs() {
  timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
  return static_cast<uint64_t>(ts.tv_sec) * 1000000ull +
         static_cast<uint64_t>(ts.tv_nsec) / 1000ull;
}

static void sendNotify(NotifyCollEvent* coll) {
  NotifyContext* ctx = coll ? coll->ctx : nullptr;
  if (ctx == nullptr || !ctx->configured || ctx->rank != 0 || ctx->fd < 0) return;

  NcclCollectiveNotify msg;
  msg.timestamp_us = realtimeUs();
  msg.collective_id = coll->collective_id;

  // Wire compatibility with the old Python server is `<QQ`: little-endian
  // timestamp_us and collective_id. NCCL common Linux deployments are
  // little-endian x86_64/aarch64, so sending this native 16-byte struct to the
  // local agent preserves the existing UDP server format. Big-endian hosts
  // would need explicit byte conversion.
  ssize_t rc = sendto(ctx->fd, &msg, sizeof(msg), MSG_DONTWAIT | MSG_NOSIGNAL,
                      reinterpret_cast<sockaddr*>(&ctx->agent_addr), ctx->agent_addr_len);
  if (rc != static_cast<ssize_t>(sizeof(msg))) {
    NOTIFY_LOG_CTX(ctx, NCCL_LOG_TRACE, NCCL_COLL,
                   "dropped notify to agent=%s collective_id=%llu seq=%llu errno=%d",
                   ctx->agent_sock.c_str(),
                   static_cast<unsigned long long>(coll->collective_id),
                   static_cast<unsigned long long>(coll->seq_number), errno);
  }
}

NOTIFY_HIDDEN ncclResult_t notifyProfilerInit(void** context, uint64_t comm_id,
                                              int* e_activation_mask,
                                              const char* comm_name, int n_nodes,
                                              int nranks, int rank,
                                              ncclDebugLogger_t logfn) {
  (void)n_nodes;
  if (context) *context = nullptr;
  if (e_activation_mask) *e_activation_mask = 0;

  NotifyContext* ctx = new (std::nothrow) NotifyContext();
  if (ctx == nullptr) {
    NOTIFY_LOG_FN(logfn, NCCL_LOG_WARN, NCCL_INIT,
                  "failed to allocate context; notify profiler disabled for comm_id=%llu rank=%d",
                  static_cast<unsigned long long>(comm_id), rank);
    return ncclSuccess;
  }

  ctx->rank = rank;
  ctx->nranks = nranks;
  ctx->comm_id = comm_id;
  ctx->comm_name = comm_name ? comm_name : "";
  ctx->log_fn = logfn;

  const char* agent_sock = std::getenv(kNotifyAgentSockEnv);
  int err = 0;
  if (!configureAgentSocket(ctx, agent_sock, &err)) {
    NOTIFY_LOG_CTX(ctx, NCCL_LOG_WARN, NCCL_INIT,
                   "failed to configure local notify agent socket %s (err=%d); notify profiler disabled for comm_id=%llu rank=%d",
                   (agent_sock && agent_sock[0]) ? agent_sock : kDefaultNotifyAgentSock, err,
                   static_cast<unsigned long long>(comm_id), rank);
    delete ctx;
    return ncclSuccess;
  }

  ctx->configured = true;
  if (context) *context = ctx;
  if (e_activation_mask) *e_activation_mask = ncclProfileColl | ncclProfileKernelCh;

  NOTIFY_LOG_CTX(ctx, NCCL_LOG_INFO, NCCL_INIT,
                 "configured comm_id=%llu comm_name=%s rank=%d/%d agent_sock=%s%s",
                 static_cast<unsigned long long>(comm_id), ctx->comm_name.c_str(), rank, nranks,
                 ctx->agent_sock.c_str(), rank == 0 ? "" : " (rank suppressed)");
  return ncclSuccess;
}

NOTIFY_HIDDEN ncclResult_t notifyProfilerStartEvent(void* context, void** e_handle,
                                                    ncclProfilerEventDescr_v6_t* e_descr) {
  if (e_handle) *e_handle = nullptr;
  NotifyContext* ctx = reinterpret_cast<NotifyContext*>(context);
  if (ctx == nullptr || !ctx->configured || e_descr == nullptr || e_handle == nullptr) {
    return ncclSuccess;
  }
  if (ctx->finalizing.load(std::memory_order_acquire)) return ncclSuccess;

  if (e_descr->type == ncclProfileColl) {
    if (ctx->rank != 0) return ncclSuccess;

    NotifyCollEvent* event = new (std::nothrow) NotifyCollEvent();
    if (event == nullptr) return ncclSuccess;

    event->type = ncclProfileColl;
    event->ctx = ctx;
    event->collective_id = ctx->next_collective_id.fetch_add(1, std::memory_order_relaxed) + 1;
    event->seq_number = e_descr->coll.seqNumber;
    event->rank = e_descr->rank;
    event->notified = 0;

    try {
      std::lock_guard<std::mutex> lock(ctx->events_lock);
      ctx->coll_events.push_back(event);
    } catch (...) {
      delete event;
      return ncclSuccess;
    }
    *e_handle = event;
  } else if (e_descr->type == ncclProfileKernelCh) {
    NotifyCollEvent* parent = reinterpret_cast<NotifyCollEvent*>(e_descr->parentObj);
    if (parent == nullptr || parent->type != ncclProfileColl) return ncclSuccess;
    if (parent->ctx == nullptr || parent->ctx->rank != 0) return ncclSuccess;

    int expected = 0;
    if (__atomic_compare_exchange_n(&parent->notified, &expected, 1, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      sendNotify(parent);
    }
  }

  return ncclSuccess;
}

NOTIFY_HIDDEN ncclResult_t notifyProfilerStopEvent(void* e_handle) {
  (void)e_handle;
  return ncclSuccess;
}

NOTIFY_HIDDEN ncclResult_t notifyProfilerRecordEventState(
    void* e_handle, ncclProfilerEventState_v6_t e_state,
    ncclProfilerEventStateArgs_v6_t* e_state_args) {
  (void)e_handle;
  (void)e_state;
  (void)e_state_args;
  return ncclSuccess;
}

NOTIFY_HIDDEN ncclResult_t notifyProfilerFinalize(void* context) {
  NotifyContext* ctx = reinterpret_cast<NotifyContext*>(context);
  if (ctx == nullptr) return ncclSuccess;

  ctx->finalizing.store(true, std::memory_order_release);
  NOTIFY_LOG_CTX(ctx, NCCL_LOG_INFO, NCCL_DESTROY,
                 "finalize comm_id=%llu rank=%d collective_events=%zu next_collective_id=%llu",
                 static_cast<unsigned long long>(ctx->comm_id), ctx->rank,
                 ctx->coll_events.size(),
                 static_cast<unsigned long long>(ctx->next_collective_id.load(std::memory_order_relaxed)));
  delete ctx;
  return ncclSuccess;
}

extern "C" {
__attribute__((visibility("default"))) ncclProfiler_v6_t ncclProfiler_v6 = {
    "notify",
    notifyProfilerInit,
    notifyProfilerStartEvent,
    notifyProfilerStopEvent,
    notifyProfilerRecordEventState,
    notifyProfilerFinalize,
};
}
