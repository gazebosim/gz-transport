/*
 * Copyright (C) 2026 Open Source Robotics Foundation
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
*/

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
  #include <io.h>
  #include <fcntl.h>
#else
  #include <fcntl.h>
  #include <unistd.h>
#endif

#include "gz/transport/WaitHelpers.hh"
#include "gz/transport/Node.hh"

namespace gz::transport
{
inline namespace GZ_TRANSPORT_VERSION_NAMESPACE
{
namespace
{
// Platform shims for pipe / read / write. On Windows the C runtime
// provides POSIX-compatible _pipe / _read / _write in <io.h>. On both
// platforms the pipe is not inherited by child programs.
#ifdef _WIN32
  inline int gzPipe(int _fds[2])
  { return _pipe(_fds, 256, _O_BINARY | _O_NOINHERIT); }
  inline int gzRead(int _fd, void *_buf, unsigned int _n)
  { return _read(_fd, _buf, _n); }
  inline int gzWrite(int _fd, const void *_buf, unsigned int _n)
  { return _write(_fd, _buf, _n); }
#else
  inline int gzPipe(int _fds[2])
  {
    if (::pipe(_fds) != 0)
      return -1;
    // Keep the pipe out of the programs that this process executes.
    ::fcntl(_fds[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(_fds[1], F_SETFD, FD_CLOEXEC);
    return 0;
  }
  inline ssize_t gzRead(int _fd, void *_buf, size_t _n)
  { return ::read(_fd, _buf, _n); }
  inline ssize_t gzWrite(int _fd, const void *_buf, size_t _n)
  { return ::write(_fd, _buf, _n); }
#endif

/// \brief Read end of the self-pipe used to wake waitForShutdown() from the
/// signal handler. waitForShutdown() blocks on read(). It is written once,
/// inside the call_once that creates the pipe, and only read after it.
int g_shutdownReadFd = -1;

/// \brief Write end of the self-pipe. The signal handler writes one byte
/// (async-signal-safe on POSIX, a normal thread-safe kernel call on Windows).
/// It is atomic because the handler can run at any time on any thread, and
/// a lock-free atomic is safe to read from a signal handler.
std::atomic<int> g_shutdownWriteFd{-1};
static_assert(std::atomic<int>::is_always_lock_free,
    "The signal handler requires a lock-free atomic");

/// \brief Set by the first SIGINT or SIGTERM. The handler writes to the
/// self-pipe only that first time, and each waiter puts back the byte it
/// reads. There is a single byte in play, so the pipe never holds more than
/// one and no write() can block, no matter how many signals arrive or how
/// small the pipe is.
std::atomic<bool> g_shutdownRequested{false};
static_assert(std::atomic<bool>::is_always_lock_free,
    "The signal handler requires a lock-free atomic");

/// \brief Makes concurrent first calls to waitForShutdown() create the
/// self-pipe only once.
std::once_flag g_shutdownPipeOnce;
}  // namespace

//////////////////////////////////////////////////
/// \brief Function executed when a SIGINT or SIGTERM signal is captured.
/// Only async-signal-safe operations are used here: per signal-safety(7),
/// write() is on the POSIX async-signal-safe list, while mutex and condition
/// variable operations are not. errno is saved and restored so the code that
/// the signal interrupted does not see an error left behind by write().
/// \param[in] _signal Signal received.
static void signal_handler(const int _signal)
{
  if (_signal == SIGINT || _signal == SIGTERM)
  {
    const int fd = g_shutdownWriteFd.load();
    if (fd < 0)
      return;
    // Shutdown was already requested: the byte is in the pipe, or a waiter
    // is about to put it back. Writing another one could fill the pipe and
    // block here forever.
    if (g_shutdownRequested.exchange(true))
      return;
    const int savedErrno = errno;
    const char c = 'x';
    // On Windows a Ctrl+C handler runs on a runtime-spawned thread, so
    // this is just a thread-safe kernel call. The pipe is empty, so the
    // write does not block, and a single byte is sufficient to wake the
    // readers.
    auto n = gzWrite(fd, &c, 1);
    (void)n;
    errno = savedErrno;
  }
}

//////////////////////////////////////////////////
void waitForShutdown()
{
  // Lazily create the self-pipe on first call, exactly once even if
  // several threads make that first call at the same time. We never close
  // the fds: the OS reclaims them at exit.
  std::call_once(g_shutdownPipeOnce, []
  {
    int fds[2];
    if (gzPipe(fds) != 0)
      return;
    g_shutdownReadFd = fds[0];
    g_shutdownWriteFd.store(fds[1]);
  });
  if (g_shutdownReadFd < 0)
  {
    // The pipe is created only once, so this call and every later one
    // cannot wait. Say so instead of looking like a shutdown request.
    std::cerr << "waitForShutdown(): Unable to create the shutdown pipe. "
              << "Returning without waiting for a signal." << std::endl;
    return;
  }

  // Install handlers AFTER the pipe exists so a signal arriving between
  // the two calls cannot find an uninitialized pipe.
  std::signal(SIGINT,  signal_handler);
  std::signal(SIGTERM, signal_handler);

  // Block until there is a byte to read: the signal handler writes it and
  // each waiter puts it back. Retry on EINTR because the signal itself may
  // interrupt the read().
  char c;
  while (true)
  {
    auto n = gzRead(g_shutdownReadFd, &c, 1);
    if (n == 1)
    {
      // Put the byte back so every other waiter, and any later call, also
      // returns: shutdown stays requested once it has been signaled.
      auto w = gzWrite(g_shutdownWriteFd.load(), &c, 1);
      (void)w;
      break;
    }
    if (n < 0 && errno == EINTR)
      continue;
    break;  // EOF or unrecoverable error
  }
}

//////////////////////////////////////////////////
bool waitForService(
    const Node &_node,
    const std::string &_service,
    std::chrono::milliseconds _timeout)
{
  return waitUntil([&]() {
    std::vector<ServicePublisher> publishers;
    _node.ServiceInfo(_service, publishers);
    return !publishers.empty();
  }, _timeout, std::chrono::milliseconds(100));
}

//////////////////////////////////////////////////
bool waitForTopic(
    const Node &_node,
    const std::string &_topic,
    std::chrono::milliseconds _timeout)
{
  return waitUntil([&]() {
    std::vector<std::string> topics;
    _node.TopicList(topics);
    return std::find(topics.begin(), topics.end(), _topic) != topics.end();
  }, _timeout, std::chrono::milliseconds(100));
}
}  // namespace GZ_TRANSPORT_VERSION_NAMESPACE
}  // namespace gz::transport
