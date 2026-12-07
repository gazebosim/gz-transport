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

#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <variant>

#ifdef __linux__
#include <sys/resource.h>
#endif

#include <gz/msgs/int32.pb.h>

#include "gz/transport/config.hh"
#include "gz/transport/SubscriptionHandler.hh"

// Self-guarding: brings in zenoh.hxx (and the Z_FEATURE_* macros) only
// when Zenoh is available.
#include "ShmHelpers.hh"

using namespace gz;
using namespace transport;

//////////////////////////////////////////////////
// CreateMsgFromBuffer: typed SubscriptionHandler parses from a raw buffer
// through the message factory registered on construction. Requires
// neither Zenoh nor SHM.
TEST(ShmHelpersTest, CreateMsgFromBufferTyped)
{
  SubscribeOptions opts;
  SubscriptionHandler<gz::msgs::Int32> handler(
    "proc-uuid", "node-uuid", opts);

  // Serialize a message.
  gz::msgs::Int32 original;
  original.set_data(42);
  std::string serialized;
  ASSERT_TRUE(original.SerializeToString(&serialized));

  // Deserialize from raw buffer.
  auto msg = handler.CreateMsgFromBuffer(
    serialized.data(), serialized.size(), "gz.msgs.Int32");
  ASSERT_NE(msg, nullptr);

  auto *typed = dynamic_cast<const gz::msgs::Int32 *>(msg.get());
  ASSERT_NE(typed, nullptr);
  EXPECT_EQ(42, typed->data());
}

//////////////////////////////////////////////////
// CreateMsgFromBuffer and CreateMsg: data that can't be parsed returns
// nullptr for both the typed and the generic handlers.
TEST(ShmHelpersTest, CreateMsgFromBufferInvalidData)
{
  SubscribeOptions opts;
  SubscriptionHandler<gz::msgs::Int32> typed(
    "proc-uuid", "node-uuid", opts);
  SubscriptionHandler<ProtoMsg> generic(
    "proc-uuid", "node-uuid", opts);

  // Field number 0 is never valid in protobuf, so parsing always fails.
  const char garbage[] = {0x00, 0x01, 0x02, 0x03};
  const std::string garbageStr(garbage, sizeof(garbage));

  EXPECT_EQ(nullptr, typed.CreateMsgFromBuffer(
    garbage, sizeof(garbage), "gz.msgs.Int32"));
  EXPECT_EQ(nullptr, generic.CreateMsgFromBuffer(
    garbage, sizeof(garbage), "gz.msgs.Int32"));
  EXPECT_EQ(nullptr, typed.CreateMsg(garbageStr, "gz.msgs.Int32"));
  EXPECT_EQ(nullptr, generic.CreateMsg(garbageStr, "gz.msgs.Int32"));
}

//////////////////////////////////////////////////
// CreateMsgFromBuffer: generic SubscriptionHandler<ProtoMsg>
TEST(ShmHelpersTest, CreateMsgFromBufferGeneric)
{
  SubscribeOptions opts;
  SubscriptionHandler<ProtoMsg> handler(
    "proc-uuid", "node-uuid", opts);

  // Serialize a message.
  gz::msgs::Int32 original;
  original.set_data(99);
  std::string serialized;
  ASSERT_TRUE(original.SerializeToString(&serialized));

  // Deserialize from raw buffer using the generic handler,
  // which looks up the type by name at runtime.
  auto msg = handler.CreateMsgFromBuffer(
    serialized.data(), serialized.size(), "gz.msgs.Int32");
  ASSERT_NE(msg, nullptr);

  auto *typed = dynamic_cast<const gz::msgs::Int32 *>(msg.get());
  ASSERT_NE(typed, nullptr);
  EXPECT_EQ(99, typed->data());
}

//////////////////////////////////////////////////
// CreateMsgFromBuffer: generic handler with unknown type
TEST(ShmHelpersTest, CreateMsgFromBufferGenericUnknownType)
{
  SubscribeOptions opts;
  SubscriptionHandler<ProtoMsg> handler(
    "proc-uuid", "node-uuid", opts);

  const char data[] = {0x08, 0x01};
  auto msg = handler.CreateMsgFromBuffer(
    data, sizeof(data), "gz.msgs.NonExistentType");
  EXPECT_EQ(nullptr, msg);
}

#ifdef HAVE_ZENOH

//////////////////////////////////////////////////
// withPayloadView / payloadToString: see the payload of heap-backed
// bytes. Requires Zenoh but not SHM.
TEST(ShmHelpersTest, WithPayloadViewHeap)
{
  const std::string data = "hello payload";
  zenoh::Bytes bytes(data);

  auto copied = withPayloadView(bytes,
    [](const char *_data, std::size_t _size)
    {
      return std::string(_data, _size);
    });
  EXPECT_EQ(data, copied);
  EXPECT_EQ(data, payloadToString(bytes));
}

// The remaining tests exercise the real SHM helpers, which need both the
// SHM feature and the unstable API (same guard as ShmHelpers.hh).
#if defined(Z_FEATURE_SHARED_MEMORY) && defined(Z_FEATURE_UNSTABLE_API)

/// \brief Threshold used by the SHM tests.
static constexpr std::size_t kTestThreshold = 4096;

/// \brief Pool size used by the SHM tests.
static constexpr std::size_t kTestPoolSize = 4u * 1024u * 1024u;

//////////////////////////////////////////////////
/// \brief Open a Zenoh session with the SHM subsystem initialized eagerly
/// so the provider is available right after open.
/// \param[in] _shmEnabled Whether to enable shared memory at all.
/// \return The session, or nullptr if it could not be opened (e.g. the
/// host cannot provide shared memory).
static std::shared_ptr<zenoh::Session> OpenTestSession(bool _shmEnabled)
{
  zenoh::Config config = zenoh::Config::create_default();
  config.insert_json5("transport/shared_memory/enabled",
      _shmEnabled ? "true" : "false");
  config.insert_json5("transport/shared_memory/mode", "\"init\"");
  config.insert_json5(kZenohShmPoolSizeKey, std::to_string(kTestPoolSize));
  config.insert_json5(kZenohShmThresholdKey,
      std::to_string(kTestThreshold));

  try
  {
    return std::make_shared<zenoh::Session>(
      zenoh::Session::open(std::move(config)));
  }
  catch (const zenoh::ZException &)
  {
    return nullptr;
  }
}

//////////////////////////////////////////////////
/// \brief Wait until the session's provider is ready.
/// \param[in] _shm The SHM state attached to the session.
/// \return The provider, or nullptr after the timeout.
static const zenoh::ShmProvider *WaitForProvider(ZenohShm &_shm)
{
  const auto deadline =
    std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline)
  {
    if (auto *provider = _shm.Provider())
      return provider;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return nullptr;
}

//////////////////////////////////////////////////
/// \brief Fixture owning a SHM-enabled session and the SHM state attached
/// to it, like NodeSharedPrivate does.
class ZenohShmTest : public ::testing::Test
{
  protected: void SetUp() override
  {
    this->session = OpenTestSession(true);
    if (!this->session)
      GTEST_SKIP() << "Shared memory unavailable in this environment";

    this->shm.Init(this->session, kTestThreshold);
    this->provider = WaitForProvider(this->shm);
    if (!this->provider)
      GTEST_SKIP() << "Session SHM provider never became ready";
  }

  protected: std::shared_ptr<zenoh::Session> session;
  protected: ZenohShm shm;
  protected: const zenoh::ShmProvider *provider{nullptr};
};

//////////////////////////////////////////////////
// Without a session everything falls back to the heap path, whether the
// state was never initialized or initialized with no session.
TEST(ShmHelpersTest, NoSession)
{
  ZenohShm fresh;
  EXPECT_EQ(nullptr, fresh.Provider());
  EXPECT_FALSE(static_cast<bool>(allocShmChunk(fresh, 1000000)));

  ZenohShm shm;
  shm.Init(nullptr, 100);
  EXPECT_EQ(100u, shm.Threshold());
  EXPECT_EQ(nullptr, shm.Provider());
  EXPECT_FALSE(static_cast<bool>(allocShmChunk(shm, 1000)));
  EXPECT_FALSE(allocShmBuf(nullptr, 1000).has_value());
}

/// \brief Number of times _needle occurs in _text.
static int Count(const std::string &_text, const std::string &_needle)
{
  int count = 0;
  for (auto pos = _text.find(_needle); pos != std::string::npos;
       pos = _text.find(_needle, pos + 1))
  {
    ++count;
  }
  return count;
}

/// \brief Start of the warning printed when the pool cannot be created.
static const char kPoolErrorWarning[] =
    "Zenoh could not create its shared memory pool";

/// \brief Start of the warning printed when the pool has no room.
static const char kPoolExhaustedWarning[] = "Could not allocate ";

//////////////////////////////////////////////////
// SHM disabled in the session configuration: the provider stays null, and
// nothing is reported since the user asked for it.
TEST(ShmHelpersTest, DisabledInConfig)
{
  auto session = OpenTestSession(false);
  if (!session)
    GTEST_SKIP() << "Unable to open a Zenoh session";

  ZenohShm shm;
  shm.Init(session, kTestThreshold);
  testing::internal::CaptureStderr();
  EXPECT_EQ(nullptr, shm.Provider());
  // A second call must not flip the answer.
  EXPECT_EQ(nullptr, shm.Provider());
  EXPECT_FALSE(static_cast<bool>(allocShmChunk(shm, kTestThreshold)));
  EXPECT_EQ("", testing::internal::GetCapturedStderr());
}

#ifdef __linux__
//////////////////////////////////////////////////
// The pool cannot be created because it does not fit in the locked-memory
// limit (SHM_PROVIDER_ERROR): the provider stays null and one warning
// names the configuration key and the limit.
TEST(ShmHelpersTest, PoolCreationFailureWarnsOnce)
{
  struct rlimit original;
  ASSERT_EQ(0, getrlimit(RLIMIT_MEMLOCK, &original));
  // Half the test pool: the session opens, the pool cannot be locked.
  struct rlimit low = original;
  low.rlim_cur = kTestPoolSize / 2;
  if (original.rlim_cur != RLIM_INFINITY && original.rlim_cur < low.rlim_cur)
    low.rlim_cur = original.rlim_cur;
  ASSERT_EQ(0, setrlimit(RLIMIT_MEMLOCK, &low));
  auto session = OpenTestSession(true);

  // Wait for the session's own answer, without going through ZenohShm.
  bool ready = false;
  bool failed = false;
  const auto deadline =
    std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (session && std::chrono::steady_clock::now() < deadline)
  {
    auto result = session->obtain_shm_provider();
    if (std::holds_alternative<zenoh::SharedShmProvider>(result))
    {
      ready = true;
      break;
    }
    const auto state = std::get<zenoh::ShmProviderNotReadyState>(result);
    if (state != zenoh::ShmProviderNotReadyState::SHM_PROVIDER_INITIALIZING)
    {
      failed =
        state == zenoh::ShmProviderNotReadyState::SHM_PROVIDER_ERROR;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  ZenohShm shm;
  shm.Init(session, kTestThreshold);
  testing::internal::CaptureStderr();
  const zenoh::ShmProvider *first = shm.Provider();
  const zenoh::ShmProvider *second = shm.Provider();
  const bool allocated =
    static_cast<bool>(allocShmChunk(shm, kTestThreshold));
  const std::string err = testing::internal::GetCapturedStderr();
  EXPECT_EQ(0, setrlimit(RLIMIT_MEMLOCK, &original));

  if (!session)
    GTEST_SKIP() << "Unable to open a Zenoh session";
  if (ready)
  {
    GTEST_SKIP() << "The pool was created despite the locked-memory limit "
                 << "(e.g. CAP_IPC_LOCK)";
  }
  if (!failed)
    GTEST_SKIP() << "The provider did not report an error within 10 s";
  EXPECT_EQ(nullptr, first);
  EXPECT_EQ(nullptr, second);
  EXPECT_FALSE(allocated);
  EXPECT_EQ(1, Count(err, kPoolErrorWarning)) << err;
  EXPECT_EQ(1, Count(err, kZenohShmPoolSizeKey)) << err;
  EXPECT_EQ(1, Count(err, "(ulimit -l: " +
      std::to_string(low.rlim_cur / 1024u) + " KiB)")) << err;
  EXPECT_EQ(0, Count(err, kPoolExhaustedWarning)) << err;
}
#endif

//////////////////////////////////////////////////
// The provider is the session's and stable across calls.
TEST_F(ZenohShmTest, ProviderIsStable)
{
  EXPECT_EQ(kTestThreshold, this->shm.Threshold());
  EXPECT_EQ(this->provider, this->shm.Provider());
}

//////////////////////////////////////////////////
// allocShmBuf: pool exhaustion fails instead of blocking.
TEST_F(ZenohShmTest, AllocShmBufPoolExhausted)
{
  auto result = allocShmBuf(this->provider, kTestPoolSize + 1);
  EXPECT_FALSE(result.has_value());
}

//////////////////////////////////////////////////
// allocShmBuf: buffers are distinct and writable.
TEST_F(ZenohShmTest, AllocShmBufMultiple)
{
  auto buf1 = allocShmBuf(this->provider, kTestThreshold);
  auto buf2 = allocShmBuf(this->provider, kTestThreshold);
  ASSERT_TRUE(buf1.has_value());
  ASSERT_TRUE(buf2.has_value());
  EXPECT_GE(buf1->len(), kTestThreshold);
  EXPECT_NE(buf1->data(), buf2->data());

  memset(buf1->data(), 0x42, kTestThreshold);
  EXPECT_EQ(0x42, buf1->data()[0]);
  EXPECT_EQ(0x42, buf1->data()[kTestThreshold - 1]);
}

//////////////////////////////////////////////////
// allocShmChunk: empty below threshold, usable at or above it.
TEST_F(ZenohShmTest, AllocShmChunk)
{
  auto emptyChunk = allocShmChunk(this->shm, kTestThreshold - 1);
  EXPECT_FALSE(static_cast<bool>(emptyChunk));
  EXPECT_EQ(nullptr, emptyChunk.Data());

  auto chunk = allocShmChunk(this->shm, kTestThreshold);
  ASSERT_TRUE(static_cast<bool>(chunk));
  ASSERT_NE(nullptr, chunk.Data());

  // Write through Data(), then convert to Bytes and read it back.
  memset(chunk.Data(), 0x5A, kTestThreshold);
  zenoh::Bytes bytes = chunk.TakeBytes();
  EXPECT_FALSE(static_cast<bool>(chunk));
  EXPECT_EQ(kTestThreshold, bytes.size());
  EXPECT_EQ(std::string(kTestThreshold, 0x5A), bytes.as_string());
}

//////////////////////////////////////////////////
// withPayloadView / payloadToString: see the payload of SHM-backed bytes.
TEST_F(ZenohShmTest, WithPayloadViewShm)
{
  const std::string data(kTestThreshold, 'D');
  auto chunk = allocShmChunk(this->shm, data.size());
  ASSERT_TRUE(static_cast<bool>(chunk));
  memcpy(chunk.Data(), data.data(), data.size());
  zenoh::Bytes bytes = chunk.TakeBytes();

  auto copied = withPayloadView(bytes,
    [](const char *_data, std::size_t _size)
    {
      return std::string(_data, _size);
    });
  EXPECT_EQ(data, copied);
  EXPECT_EQ(data, payloadToString(bytes));
}

//////////////////////////////////////////////////
// allocShmChunk: nothing is reported while messages fit or stay below the
// threshold; a message the pool has no room for falls back to the heap
// path, and that is reported once per session.
TEST_F(ZenohShmTest, AllocShmChunkPoolExhaustedWarnsOnce)
{
  testing::internal::CaptureStderr();
  auto below = allocShmChunk(this->shm, kTestThreshold - 1);
  auto fits = allocShmChunk(this->shm, kTestThreshold);
  const std::string quiet = testing::internal::GetCapturedStderr();

  testing::internal::CaptureStderr();
  auto tooLarge = allocShmChunk(this->shm, kTestPoolSize + 1);
  auto fitsAgain = allocShmChunk(this->shm, kTestThreshold);
  auto tooLargeAgain = allocShmChunk(this->shm, kTestPoolSize + 2);
  const std::string err = testing::internal::GetCapturedStderr();

  EXPECT_FALSE(static_cast<bool>(below));
  EXPECT_TRUE(static_cast<bool>(fits));
  EXPECT_EQ("", quiet);
  EXPECT_FALSE(static_cast<bool>(tooLarge));
  EXPECT_TRUE(static_cast<bool>(fitsAgain));
  EXPECT_FALSE(static_cast<bool>(tooLargeAgain));
  EXPECT_EQ(1, Count(err, kPoolExhaustedWarning)) << err;
  EXPECT_EQ(1, Count(err, std::string(kPoolExhaustedWarning) +
      std::to_string(kTestPoolSize + 1) + " bytes")) << err;
  EXPECT_EQ(1, Count(err, kZenohShmPoolSizeKey)) << err;
  EXPECT_EQ(0, Count(err, kPoolErrorWarning)) << err;
}

//////////////////////////////////////////////////
// allocShmChunk: an empty message never asks the pool for a buffer, even
// with a zero threshold, so it is not reported as an exhausted pool.
TEST_F(ZenohShmTest, AllocShmChunkEmptyMessageIsSilent)
{
  ZenohShm zeroThreshold;
  zeroThreshold.Init(this->session, 0);
  ASSERT_NE(nullptr, WaitForProvider(zeroThreshold));

  testing::internal::CaptureStderr();
  auto empty = allocShmChunk(zeroThreshold, 0);
  const std::string err = testing::internal::GetCapturedStderr();

  EXPECT_FALSE(static_cast<bool>(empty));
  EXPECT_EQ("", err);
}

#endif  // Z_FEATURE_SHARED_MEMORY && Z_FEATURE_UNSTABLE_API
#endif  // HAVE_ZENOH

//////////////////////////////////////////////////
int main(int argc, char **argv)
{
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
