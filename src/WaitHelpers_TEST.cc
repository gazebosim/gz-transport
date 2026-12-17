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
#include "gtest/gtest.h"

#include <gz/msgs/int32.pb.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <set>
#include <thread>

#ifndef _WIN32
  #include <fcntl.h>
  #include <unistd.h>
#endif

#include "gz/transport/WaitHelpers.hh"
#include "gz/transport/Node.hh"
#include "test_utils.hh"

#include <gz/utils/Environment.hh>

using namespace gz;

namespace
{
//////////////////////////////////////////////////
/// \brief Wait until waitForShutdown() can catch a signal. Raising it earlier
/// would run the default action and kill the test.
/// \param[in] _signal The signal to wait for: SIGINT or SIGTERM.
/// \return True when the handler is installed.
bool WaitForShutdownHandler(const int _signal)
{
#ifdef _WIN32
  // The handler cannot be queried without replacing it: give the waiter
  // time to install it.
  (void)_signal;
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  return true;
#else
  return transport::waitUntil([_signal]
  {
    struct sigaction action = {};
    sigaction(_signal, nullptr, &action);
    return action.sa_handler != SIG_DFL && action.sa_handler != SIG_IGN;
  }, std::chrono::seconds(5));
#endif
}

#ifndef _WIN32
/// \brief Watchdog, in seconds, of the tests that run in a child process. A
/// child that blocks is killed by SIGALRM and ASSERT_EXIT() reports it.
constexpr unsigned int kWatchdogSec = 30;

//////////////////////////////////////////////////
/// \brief Child process body: after a shutdown, raise more signals than
/// bytes fit in a pipe while nobody reads it. The handler must not block.
void SignalsDoNotBlock()
{
  alarm(kWatchdogSec);
  std::thread waiter([] { transport::waitForShutdown(); });
  if (!WaitForShutdownHandler(SIGINT))
    _exit(1);
  raise(SIGINT);
  waiter.join();

  for (int i = 0; i < 200000; ++i)
    raise(SIGINT);
  _exit(0);
}

//////////////////////////////////////////////////
/// \brief The file descriptors that are open in this process.
/// \return The open descriptors below 1024.
std::set<int> OpenFds()
{
  std::set<int> fds;
  for (int fd = 0; fd < 1024; ++fd)
  {
    if (fcntl(fd, F_GETFD) != -1)
      fds.insert(fd);
  }
  return fds;
}

//////////////////////////////////////////////////
/// \brief Child process body: make the write() of the signal handler fail
/// and check that the interrupted code keeps its errno. The write fails
/// because this function closes the descriptor that the handler writes to,
/// like a program that closes every descriptor it does not know about.
/// The exit code tells which check failed.
void SignalHandlerPreservesErrno()
{
  alarm(kWatchdogSec);
  const std::set<int> before = OpenFds();
  std::thread waiter([] { transport::waitForShutdown(); });
  if (!WaitForShutdownHandler(SIGINT))
    _exit(1);

  // The only write-only descriptor that waitForShutdown() opened is the one
  // that the handler uses.
  int closed = 0;
  for (const int fd : OpenFds())
  {
    if (before.count(fd) == 0 && (fcntl(fd, F_GETFL) & O_ACCMODE) == O_WRONLY)
    {
      close(fd);
      ++closed;
    }
  }
  if (closed != 1)
    _exit(2);

  errno = EBUSY;
  raise(SIGINT);
  // The waiter is still blocked: leave without joining it.
  _exit(errno == EBUSY ? 0 : 3);
}

//////////////////////////////////////////////////
/// \brief Child process body: two threads call waitForShutdown(). None may
/// return before the signal. After one signal both must return, and so must a
/// later call. The exit code tells which check failed.
/// \param[in] _signal The signal to raise: SIGINT or SIGTERM.
void WakesAllWaiters(const int _signal)
{
  alarm(kWatchdogSec);
  std::atomic<int> returned{0};
  auto waiter = [&returned]
  {
    transport::waitForShutdown();
    ++returned;
  };
  std::thread firstThread(waiter);
  std::thread secondThread(waiter);
  if (!WaitForShutdownHandler(_signal))
    _exit(1);

  // Nobody asked for a shutdown yet. A waiter that does not block would
  // have returned by the end of this pause.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  if (returned != 0)
    _exit(2);

  raise(_signal);
  firstThread.join();
  secondThread.join();

  // Shutdown stays requested: this call must not block.
  transport::waitForShutdown();
  _exit(0);
}
#endif
}  // namespace

//////////////////////////////////////////////////
/// \brief waitUntil: predicate immediately returns true near-instantly.
TEST(WaitHelpersTest, WaitUntilImmediatelyTrue)
{
  auto t1 = std::chrono::steady_clock::now();
  EXPECT_TRUE(transport::waitUntil([]{ return true; }));
  auto t2 = std::chrono::steady_clock::now();
  auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
  EXPECT_LT(elapsed, 100);
}

//////////////////////////////////////////////////
/// \brief waitUntil: predicate never returns false after timeout.
TEST(WaitHelpersTest, WaitUntilNeverTrue)
{
  auto t1 = std::chrono::steady_clock::now();
  EXPECT_FALSE(transport::waitUntil([]{ return false; },
      std::chrono::milliseconds(100)));
  auto t2 = std::chrono::steady_clock::now();
  auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
  EXPECT_GE(elapsed, 90);
  EXPECT_LT(elapsed, 500);
}

//////////////////////////////////////////////////
/// \brief waitUntil: predicate becomes true mid-wait.
TEST(WaitHelpersTest, WaitUntilBecomesTrueMidWait)
{
  std::atomic<int> callCount{0};
  auto pred = [&]() -> bool {
    return ++callCount >= 5;
  };
  EXPECT_TRUE(transport::waitUntil(pred, std::chrono::milliseconds(5000),
      std::chrono::milliseconds(10)));
  EXPECT_GE(callCount.load(), 5);
}

//////////////////////////////////////////////////
/// \brief waitUntil: zero timeout.
TEST(WaitHelpersTest, WaitUntilZeroTimeout)
{
  EXPECT_FALSE(transport::waitUntil([]{ return false; },
      std::chrono::milliseconds(0)));
  EXPECT_TRUE(transport::waitUntil([]{ return true; },
      std::chrono::milliseconds(0)));
}

//////////////////////////////////////////////////
/// \brief waitUntil: elapsed time is close to timeout on failure.
TEST(WaitHelpersTest, WaitUntilElapsedCloseToTimeout)
{
  auto t1 = std::chrono::steady_clock::now();
  EXPECT_FALSE(transport::waitUntil([]{ return false; },
      std::chrono::milliseconds(200)));
  auto t2 = std::chrono::steady_clock::now();
  auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
  EXPECT_GE(elapsed, 180);
  EXPECT_LT(elapsed, 1000);
}

//////////////////////////////////////////////////
/// \brief waitForService: service not advertised returns false.
TEST(WaitHelpersTest, WaitForServiceNotAdvertised)
{
  gz::utils::setenv("GZ_PARTITION", testing::getRandomNumber());
  transport::Node node;
  EXPECT_FALSE(transport::waitForService(node, "/nonexistent",
      std::chrono::milliseconds(200)));
}

//////////////////////////////////////////////////
/// \brief waitForService: service already advertised returns true.
TEST(WaitHelpersTest, WaitForServiceAlreadyAdvertised)
{
  gz::utils::setenv("GZ_PARTITION", testing::getRandomNumber());
  transport::Node node;

  std::function<bool(const msgs::Int32 &, msgs::Int32 &)> cb =
      [](const msgs::Int32 &_req, msgs::Int32 &_rep) -> bool {
    _rep.set_data(_req.data());
    return true;
  };
  EXPECT_TRUE(node.Advertise("/test_svc", cb));

  EXPECT_TRUE(transport::waitForService(node, "/test_svc",
      std::chrono::milliseconds(2000)));
}

//////////////////////////////////////////////////
/// \brief waitForTopic: topic already advertised returns true.
TEST(WaitHelpersTest, WaitForTopicAlreadyAdvertised)
{
  gz::utils::setenv("GZ_PARTITION", testing::getRandomNumber());
  transport::Node node;
  auto pub = node.Advertise<msgs::Int32>("/test_topic");
  EXPECT_TRUE(pub);

  EXPECT_TRUE(transport::waitForTopic(node, "/test_topic",
      std::chrono::milliseconds(2000)));
}

//////////////////////////////////////////////////
/// \brief Create a separate thread, block it by calling waitForShutdown() and
/// emit a SIGINT signal. Check that the transport library captures the signal
/// and is able to terminate.
TEST(WaitHelpersTest, waitForShutdownSIGINT)
{
  std::thread aThread([]{transport::waitForShutdown();});
  ASSERT_TRUE(WaitForShutdownHandler(SIGINT));
  raise(SIGINT);
  aThread.join();
}

//////////////////////////////////////////////////
/// \brief Create a separate thread, block it by calling waitForShutdown() and
/// emit a SIGTERM signal. Check that the transport library captures the signal
/// and is able to terminate.
TEST(WaitHelpersTest, waitForShutdownSIGTERM)
{
  std::thread aThread([]{transport::waitForShutdown();});
  ASSERT_TRUE(WaitForShutdownHandler(SIGTERM));
  raise(SIGTERM);
  aThread.join();
}

//////////////////////////////////////////////////
/// \brief Stress-test re-entry into waitForShutdown(). The implementation
/// keeps a process-wide self-pipe alive across calls; this test loops the
/// wait-and-signal cycle to flush out edge cases in the persistent state
/// (e.g. left-over bytes in the pipe, handler installation order).
TEST(WaitHelpersTest, waitForShutdownReEntryStress)
{
  for (int i = 0; i < 10; ++i)
  {
    std::thread aThread([]{transport::waitForShutdown();});
    ASSERT_TRUE(WaitForShutdownHandler(SIGINT));
    raise(SIGINT);
    aThread.join();
  }
}

#ifndef _WIN32
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wswitch-default"
#endif
//////////////////////////////////////////////////
/// \brief One shutdown signal, SIGINT or SIGTERM, releases every thread
/// blocked in waitForShutdown() and makes any later call return immediately.
/// Each signal runs in its own process: shutdown stays requested, so in this
/// process only the first test that raises a signal finds a blocked waiter.
TEST(WaitHelpersTest, waitForShutdownWakesAllWaiters)
{
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  ASSERT_EXIT(WakesAllWaiters(SIGINT),
      ::testing::ExitedWithCode(0), "");
  ASSERT_EXIT(WakesAllWaiters(SIGTERM),
      ::testing::ExitedWithCode(0), "");
}

//////////////////////////////////////////////////
/// \brief Signals that arrive when nobody is waiting do not block the
/// signal handler.
TEST(WaitHelpersTest, waitForShutdownSignalsDoNotBlock)
{
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  ASSERT_EXIT(SignalsDoNotBlock(),
      ::testing::ExitedWithCode(0), "");
}

//////////////////////////////////////////////////
/// \brief The signal handler does not change the errno of the interrupted
/// thread, even when its own write() fails.
TEST(WaitHelpersTest, waitForShutdownSignalHandlerPreservesErrno)
{
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  ASSERT_EXIT(SignalHandlerPreservesErrno(),
      ::testing::ExitedWithCode(0), "");
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#endif
