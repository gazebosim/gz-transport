/*
 * Copyright (C) 2018 Open Source Robotics Foundation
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

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

#include <gz/msgs/int32.pb.h>
#include <gz/msgs/stringmsg.pb.h>

#include <gz/transport/log/Log.hh>
#include <gz/transport/log/Playback.hh>
#include <gz/transport/log/Recorder.hh>
#include <gz/transport/Node.hh>
#include <gz/utilities/ExtraTestMacros.hh>

#include "ChirpParams.hh"

static std::string partition;

struct MessageInformation
{
  public: std::string data;
  public: std::string type;
  public: std::string topic;
};

static std::mutex dataMutex;

//////////////////////////////////////////////////
/// \brief This is used within lambda callbacks to keep track of incoming
/// messages.
/// \param[out] _archive A vector that will store the incoming message
/// information. This must be passed from a lambda which has captured a vector.
/// \param[in] _data The data passed by the SubscribeRaw
/// \param[in] _len The length of data passed by the SubscribeRaw
/// \param[in] _msgInfo The metainfo about the message, provided by the
/// SubscribeRaw.
void TrackMessages(std::vector<MessageInformation> &_archive,
                   const char *_data,
                   std::size_t _len,
                   const gz::transport::MessageInfo &_msgInfo)
{
  MessageInformation info;
  info.data = std::string(_data, _len);
  info.type = _msgInfo.Type();
  info.topic = _msgInfo.Topic();

  std::unique_lock<std::mutex> lock(dataMutex);
  _archive.push_back(info);
}


//////////////////////////////////////////////////
/// \brief Compares two messages.
/// \param[in] _recorded message that was recorded
/// \param[in] _played message that was published
/// \param[out] a boolean
bool MessagesAreEqual(
    const MessageInformation &_recorded,
    const MessageInformation &_played)
{
  return _recorded.data  == _played.data &&
        _recorded.type  == _played.type &&
        _recorded.topic == _played.topic;
}

//////////////////////////////////////////////////
/// \brief Compares two vectors of messages.
/// \param[in] _recorded vector of messages that were recorded
/// \param[in] _played vector of messages that were published
/// \param[out] a boolean
bool ExpectSameMessages(
    const std::vector<MessageInformation> &_recorded,
    const std::vector<MessageInformation> &_played)
{
  for (std::size_t i = 0; i < _recorded.size() && i < _played.size(); ++i)
  {
    if (!MessagesAreEqual(_recorded[i], _played[i])) return false;
  }
  if (_recorded.size() != _played.size()) return false;
  return true;
}


//////////////////////////////////////////////////
/// \brief Record a log and then play it back. Verify that the playback matches
/// the original.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(ReplayLog))
{
  std::vector<std::string> topics = {"/foo", "/bar", "/baz"};

  std::vector<MessageInformation> incomingData;

  auto callback = [&incomingData](
      const char *_data,
      std::size_t _len,
      const gz::transport::MessageInfo &_msgInfo)
  {
    TrackMessages(incomingData, _data, _len, _msgInfo);
  };

  gz::transport::Node node;
  gz::transport::log::Recorder recorder;

  for (const std::string &topic : topics)
  {
    node.SubscribeRaw(topic, callback);
    recorder.AddTopic(topic);
  }

  const std::string logName = "file:playbackReplayLog?mode=memory&cache=shared";
  EXPECT_EQ(gz::transport::log::RecorderError::SUCCESS,
    recorder.Start(logName));

  const int numChirps = 100;
  testing::forkHandlerType chirper =
    gz::transport::log::test::BeginChirps(topics, numChirps, partition);

  // Wait for the chirping to finish
  testing::waitAndCleanupFork(chirper);

  // Wait to make sure our callbacks are done processing the incoming messages
  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Create playback before stopping so sqlite memory database is shared
  gz::transport::log::Playback playback(logName);
  recorder.Stop();

  // Make a copy of the data so we can compare it later
  std::vector<MessageInformation> originalData = incomingData;

  // Clear out the old data so we can recreate it during the playback
  incomingData.clear();

  for (const std::string &topic : topics)
  {
    playback.AddTopic(topic);
  }

  const auto handle = playback.Start();
  std::cout << "Waiting to for playback to finish..." << std::endl;
  handle->WaitUntilFinished();
  std::cout << " Done waiting..." << std::endl;
  handle->Stop();
  std::cout << "Playback finished!" << std::endl;

  // Ensure playback times are reasonable.
  const std::chrono::milliseconds expectedDuration{
    numChirps * gz::transport::log::test::DelayBetweenChirps_ms};
  // Windows uses system clock for sleep, and playback uses a steady clock.
  // This can lead to errors.
#ifdef _WIN32
  EXPECT_GE((handle->EndTime() - handle->StartTime()).count(),
      expectedDuration.count() * 0.5);
#else
  EXPECT_GE(handle->EndTime() - handle->StartTime(), expectedDuration);
#endif
  EXPECT_EQ(handle->EndTime(), handle->CurrentTime());

  // Wait to make sure our callbacks are done processing the incoming messages
  // (Strangely, Windows throws an exception when this is ~1s or more)
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  EXPECT_TRUE(ExpectSameMessages(originalData, incomingData));
}


//////////////////////////////////////////////////
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(ReplayNoSuchTopic))
{
  gz::transport::log::Recorder recorder;
  const std::string logName =
    "file:playbackReplayNoSuchTopic?mode=memory&cache=shared";
  EXPECT_EQ(gz::transport::log::RecorderError::SUCCESS,
    recorder.Start(logName));

  gz::transport::log::Playback playback(logName);
  recorder.Stop();

  EXPECT_FALSE(playback.AddTopic("/DNE"));
  EXPECT_EQ(0, playback.AddTopic(std::regex("/DNE")));
}


//////////////////////////////////////////////////
/// \brief Record a log and then play it back. Verify that the playback matches
/// the original.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(ReplayLogRegex))
{
  std::vector<std::string> topics = {"/foo", "/bar", "/baz"};

  std::vector<MessageInformation> incomingData;

  auto callback = [&incomingData](
      const char *_data,
      std::size_t _len,
      const gz::transport::MessageInfo &_msgInfo)
  {
    TrackMessages(incomingData, _data, _len, _msgInfo);
  };

  gz::transport::Node node;
  gz::transport::log::Recorder recorder;

  for (const std::string &topic : topics)
  {
    node.SubscribeRaw(topic, callback);
  }
  recorder.AddTopic(std::regex(".*"));

  const std::string logName =
    "file:playbackReplayLogRegex?mode=memory&cache=shared";
  EXPECT_EQ(gz::transport::log::RecorderError::SUCCESS,
    recorder.Start(logName));

  const int numChirps = 100;
  testing::forkHandlerType chirper =
      gz::transport::log::test::BeginChirps(topics, numChirps, partition);

  // Wait for the chirping to finish
  testing::waitAndCleanupFork(chirper);

  // Wait to make sure our callbacks are done processing the incoming messages
  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Create playback before stopping so sqlite memory database is shared
  gz::transport::log::Playback playback(logName);
  recorder.Stop();

  // Make a copy of the data so we can compare it later
  std::vector<MessageInformation> originalData = incomingData;

  // Clear out the old data so we can recreate it during the playback
  incomingData.clear();

  const auto handle = playback.Start();
  EXPECT_FALSE(handle->Finished());
  std::cout << "Waiting to for playback to finish..." << std::endl;
  handle->WaitUntilFinished();
  std::cout << " Done waiting..." << std::endl;
  handle->Stop();
  std::cout << "Playback finished!" << std::endl;
  EXPECT_TRUE(handle->Finished());

  // Wait to make sure our callbacks are done processing the incoming messages
  // (Strangely, Windows throws an exception when this is ~1s or more)
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  EXPECT_TRUE(ExpectSameMessages(originalData, incomingData));
}

//////////////////////////////////////////////////
/// \brief Record a log and then play it back after removing some topics. Verify
/// that the playback matches the original.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(RemoveTopic))
{
  std::vector<std::string> topics = {"/foo", "/bar", "/baz"};

  std::vector<MessageInformation> incomingData;

  auto callback = [&incomingData](
      const char *_data,
      std::size_t _len,
      const gz::transport::MessageInfo &_msgInfo)
  {
    TrackMessages(incomingData, _data, _len, _msgInfo);
  };

  gz::transport::Node node;
  gz::transport::log::Recorder recorder;

  for (const std::string &topic : topics)
  {
    node.SubscribeRaw(topic, callback);
  }
  recorder.AddTopic(std::regex(".*"));

  const std::string logName =
    "file:playbackReplayLogRegex?mode=memory&cache=shared";
  EXPECT_EQ(gz::transport::log::RecorderError::SUCCESS,
    recorder.Start(logName));

  const int numChirps = 100;
  testing::forkHandlerType chirper =
      gz::transport::log::test::BeginChirps(topics, numChirps, partition);

  // Wait for the chirping to finish
  testing::waitAndCleanupFork(chirper);

  // Wait to make sure our callbacks are done processing the incoming messages
  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Create playback before stopping so sqlite memory database is shared
  gz::transport::log::Playback playback(logName);
  recorder.Stop();

  // Clear out the old data so we can recreate it during the playback
  incomingData.clear();

  // Remove some topics without calling AddTopic(). This tells the Playback that
  // it should play all topics except for these.
  EXPECT_TRUE(playback.RemoveTopic("/foo"));
  EXPECT_TRUE(playback.RemoveTopic("/baz"));

  {
    const auto handle = playback.Start();
    EXPECT_FALSE(handle->Finished());
    std::cout << "Waiting to for playback to finish..." << std::endl;
    handle->WaitUntilFinished();
    std::cout << " Done waiting..." << std::endl;
    handle->Stop();
    std::cout << "Playback finished!" << std::endl;
    EXPECT_TRUE(handle->Finished());

    // Wait to make sure our callbacks are done processing the incoming messages
    // (Strangely, Windows throws an exception when this is ~1s or more)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  // Every message that we received should be from the /bar topic, because
  // we removed the other two.
  EXPECT_EQ(numChirps, static_cast<int>(incomingData.size()));
  for (const MessageInformation &info : incomingData)
  {
    EXPECT_EQ("/bar", info.topic);
  }


  // Clear out the old data so we can recreate it during the playback
  incomingData.clear();

  // Add the original two topics, but then remove all topics beginning with /b
  EXPECT_TRUE(playback.AddTopic("/foo"));
  EXPECT_TRUE(playback.AddTopic("/baz"));
  EXPECT_EQ(2, playback.RemoveTopic(std::regex("/b.*")));

  {
    const auto handle = playback.Start();
    EXPECT_FALSE(handle->Finished());
    std::cout << "Waiting to for playback to finish..." << std::endl;
    handle->WaitUntilFinished();
    std::cout << " Done waiting..." << std::endl;
    handle->Stop();
    std::cout << "Playback finished!" << std::endl;
    EXPECT_TRUE(handle->Finished());

    // Wait to make sure our callbacks are done processing the incoming messages
    // (Strangely, Windows throws an exception when this is ~1s or more)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  // Every message that we received should be from the /foo topic, because
  // we removed the other two.
  EXPECT_EQ(numChirps, static_cast<int>(incomingData.size()));
  for (const MessageInformation &info : incomingData)
  {
    EXPECT_EQ("/foo", info.topic);
  }
}

//////////////////////////////////////////////////
/// \brief Record a log and then play it back. Verify that the playback matches
/// the original.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(ReplayLogMoveInstances))
{
  std::vector<std::string> topics = {"/foo", "/bar", "/baz"};

  std::vector<MessageInformation> incomingData;

  auto callback = [&incomingData](
      const char *_data,
      std::size_t _len,
      const gz::transport::MessageInfo &_msgInfo)
  {
    TrackMessages(incomingData, _data, _len, _msgInfo);
  };

  gz::transport::Node node;
  gz::transport::log::Recorder recorder_orig;

  for (const std::string &topic : topics)
  {
    node.SubscribeRaw(topic, callback);
  }
  recorder_orig.AddTopic(std::regex(".*"));

  gz::transport::log::Recorder recorder(std::move(recorder_orig));

  const std::string logName =
    "file:playbackReplayLogRegex?mode=memory&cache=shared";
  EXPECT_EQ(gz::transport::log::RecorderError::SUCCESS,
    recorder.Start(logName));

  const int numChirps = 100;
  testing::forkHandlerType chirper =
      gz::transport::log::test::BeginChirps(topics, numChirps, partition);

  // Wait for the chirping to finish
  testing::waitAndCleanupFork(chirper);

  // Wait to make sure our callbacks are done processing the incoming messages
  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Create playback before stopping so sqlite memory database is shared
  gz::transport::log::Playback playback_orig(logName);
  recorder.Stop();

  // Make a copy of the data so we can compare it later
  std::vector<MessageInformation> originalData = incomingData;

  // Clear out the old data so we can recreate it during the playback
  incomingData.clear();

  playback_orig.AddTopic(std::regex(".*"));
  gz::transport::log::Playback playback(std::move(playback_orig));
  const auto handle = playback.Start();

  std::cout << "Waiting to for playback to finish..." << std::endl;
  handle->WaitUntilFinished();
  std::cout << " Done waiting..." << std::endl;
  handle->Stop();
  std::cout << "Playback finished!" << std::endl;

  // Wait to make sure our callbacks are done processing the incoming messages
  // (Strangely, Windows throws an exception when this is ~1s or more)
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  EXPECT_TRUE(ExpectSameMessages(originalData, incomingData));
}

//////////////////////////////////////////////////
/// \brief Record a log and then play it back calling the Pause and Resume
/// methods to control the playback flow.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(ReplayPauseResume))
{
  std::vector<std::string> topics = {"/foo", "/bar", "/baz"};

  std::vector<MessageInformation> incomingData;

  auto callback = [&incomingData](
      const char *_data,
      std::size_t _len,
      const gz::transport::MessageInfo &_msgInfo)
  {
    TrackMessages(incomingData, _data, _len, _msgInfo);
  };

  gz::transport::Node node;
  gz::transport::log::Recorder recorder;

  for (const std::string &topic : topics)
  {
    node.SubscribeRaw(topic, callback);
    recorder.AddTopic(topic);
  }

  const std::string logName = "file:playbackReplayLog?mode=memory&cache=shared";
  EXPECT_EQ(gz::transport::log::RecorderError::SUCCESS,
    recorder.Start(logName));

  const int numChirps = 100;
  testing::forkHandlerType chirper =
    gz::transport::log::test::BeginChirps(topics, numChirps, partition);

  // Wait for the chirping to finish
  testing::waitAndCleanupFork(chirper);

  // Wait to make sure our callbacks are done processing the incoming messages
  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Create playback before stopping so sqlite memory database is shared
  gz::transport::log::Playback playback(logName);
  recorder.Stop();

  // Make a copy of the data so we can compare it later
  std::vector<MessageInformation> originalData = incomingData;

  // Clear out the old data so we can recreate it during the playback
  incomingData.clear();

  for (const std::string &topic : topics)
  {
    playback.AddTopic(topic);
  }

  const auto handle = playback.Start();

  // Wait until approximately half of the chirps have been played back
  std::this_thread::sleep_for(
        std::chrono::milliseconds(
          gz::transport::log::test::DelayBetweenChirps_ms *
          numChirps / 2));

  // Pause Playback
  handle->Pause();

  // Wait for incomingData to catch up with the played back messages
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // The playback must be paused now
  EXPECT_TRUE(handle->IsPaused());

  // Make a copy of the last received message
  const MessageInformation originalMessage{incomingData.back()};

  // Pause for an arbitrary amount of time.
  std::this_thread::sleep_for(std::chrono::milliseconds(500));

  // If the playback has been successfully paused,
  // the last incoming message shouldn't change over time.
  MessageInformation lastReceivedMessage{incomingData.back()};

  EXPECT_TRUE(MessagesAreEqual(originalMessage, lastReceivedMessage));

  std::cout << "Resuming playback..." << std::endl;

  handle->Resume();

  // Playback around a quarter of the total number of chirps
  std::this_thread::sleep_for(
        std::chrono::milliseconds(
          gz::transport::log::test::DelayBetweenChirps_ms *
          numChirps / 4));

  handle->Pause();

  // Wait for incomingData to catch up with the played back messages
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // If the playback hasn't been paused, the message received must differ
  // from the one recorded an instant before.
  lastReceivedMessage = incomingData.back();

  EXPECT_FALSE(MessagesAreEqual(originalMessage, lastReceivedMessage));

  handle->Resume();

  std::cout << "Waiting to for playback to finish..." << std::endl;
  handle->WaitUntilFinished();
  std::cout << " Done waiting..." << std::endl;
  handle->Stop();
  std::cout << "Playback finished!" << std::endl;

  // Checks that the stream of messages hasn't been corrupted in between
  // pausing and resuming.
  EXPECT_TRUE(ExpectSameMessages(originalData, incomingData));

  // Wait to make sure our callbacks are done processing the incoming messages
  // (Strangely, Windows throws an exception when this is ~1s or more)
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

//////////////////////////////////////////////////
/// \brief Record a log and then play it back calling the Step method to control
/// the playback workflow.
TEST(playback, IGN_UTILS_TEST_ENABLED_ONLY_ON_LINUX(ReplayStep))
{
  std::vector<std::string> topics = {"/foo", "/bar", "/baz"};

  std::vector<MessageInformation> incomingData;

  auto callback = [&incomingData](
      const char *_data,
      std::size_t _len,
      const gz::transport::MessageInfo &_msgInfo)
  {
    TrackMessages(incomingData, _data, _len, _msgInfo);
  };

  gz::transport::Node node;
  gz::transport::log::Recorder recorder;

  for (const std::string &topic : topics)
  {
    node.SubscribeRaw(topic, callback);
    recorder.AddTopic(topic);
  }

  const std::string logName = "file:playbackReplayLog?mode=memory&cache=shared";
  EXPECT_EQ(gz::transport::log::RecorderError::SUCCESS,
    recorder.Start(logName));

  const int numChirps = 100;
  testing::forkHandlerType chirper =
    gz::transport::log::test::BeginChirps(topics, numChirps, partition);

  // Wait for the chirping to finish
  testing::waitAndCleanupFork(chirper);

  // Wait to make sure our callbacks are done processing the incoming messages
  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Create playback before stopping so sqlite memory database is shared
  gz::transport::log::Playback playback(logName);
  recorder.Stop();

  // Make a copy of the data so we can compare it later
  std::vector<MessageInformation> originalData = incomingData;

  // Clear out the old data so we can recreate it during the playback
  incomingData.clear();

  for (const std::string &topic : topics)
  {
    playback.AddTopic(topic);
  }

  const auto handle = playback.Start();

  std::chrono::milliseconds totalDurationMs(
      gz::transport::log::test::DelayBetweenChirps_ms * numChirps);

  // Wait until approximately an tenth of the chirps have been played back
  std::this_thread::sleep_for(totalDurationMs / 10);

  // Pause Playback
  handle->Pause();

  // Wait for incomingData to catch up with the played back messages
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // Make a copy of the last received message
  const MessageInformation firstMessageData{incomingData.back()};

  std::cout << "Stepping playback..." << std::endl;

  // Step for 10 milliseconds
  handle->Step(std::chrono::milliseconds(10));

  // Wait for incomingData to catch up with the played back messages
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  const MessageInformation secondMessageData{incomingData.back()};

  // The last message received after the Step was executed must differ from
  // the one received before executing it
  EXPECT_FALSE(MessagesAreEqual(firstMessageData, secondMessageData));

  // Step for 10 milliseconds
  handle->Step(std::chrono::milliseconds(10));

  // Wait for incomingData to catch up with the played back messages
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // Make a copy of the last received message
  const MessageInformation thirdMessageData{incomingData.back()};

  // The last message received after the Step was executed must differ from
  // the one received before executing it
  EXPECT_FALSE(MessagesAreEqual(secondMessageData, thirdMessageData));

  handle->Resume();

  std::cout << "Waiting to for playback to finish..." << std::endl;
  handle->WaitUntilFinished();
  std::cout << " Done waiting..." << std::endl;
  handle->Stop();
  std::cout << "Playback finished!" << std::endl;

  // Checks that the stream of messages hasn't been corrupted in between
  // pausing and resuming.
  EXPECT_TRUE(ExpectSameMessages(originalData, incomingData));

  // Wait to make sure our callbacks are done processing the incoming messages
  // (Strangely, Windows throws an exception when this is ~1s or more)
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

//////////////////////////////////////////////////
/// \brief Record a log and then play it back calling the Seek method to control
/// the playback workflow.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(ReplaySeek))
{
  std::vector<std::string> topics = {"/foo", "/bar", "/baz"};

  std::vector<MessageInformation> incomingData;

  auto callback = [&incomingData](
      const char *_data,
      std::size_t _len,
      const gz::transport::MessageInfo &_msgInfo)
  {
    TrackMessages(incomingData, _data, _len, _msgInfo);
  };

  gz::transport::Node node;
  gz::transport::log::Recorder recorder;

  for (const std::string &topic : topics)
  {
    node.SubscribeRaw(topic, callback);
    recorder.AddTopic(topic);
  }

  const std::string logName = "file:playbackReplayLog?mode=memory&cache=shared";
  EXPECT_EQ(gz::transport::log::RecorderError::SUCCESS,
    recorder.Start(logName));

  const int numChirps = 100;
  testing::forkHandlerType chirper =
    gz::transport::log::test::BeginChirps(topics, numChirps, partition);

  // Wait for the chirping to finish
  testing::waitAndCleanupFork(chirper);

  // Wait to make sure our callbacks are done processing the incoming messages
  std::this_thread::sleep_for(std::chrono::seconds(1));

  // Create playback before stopping so sqlite memory database is shared
  gz::transport::log::Playback playback(logName);
  recorder.Stop();

  // Clear out the old data so we can recreate it during the playback
  incomingData.clear();

  for (const std::string &topic : topics)
  {
    playback.AddTopic(topic);
  }

  const auto handle = playback.Start();

  std::chrono::milliseconds totalDurationMs(
      gz::transport::log::test::DelayBetweenChirps_ms * numChirps);

  // Wait until approximately an tenth of the chirps have been played back
  std::this_thread::sleep_for(totalDurationMs / 10);

  handle->Pause();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  using namespace std::chrono_literals;

  // Seek to time after about 10 messages have been published
  // and play two messages from that point of time.
  handle->Seek(std::chrono::milliseconds(
      gz::transport::log::test::DelayBetweenChirps_ms * 10));
  handle->Step(std::chrono::milliseconds(
      gz::transport::log::test::DelayBetweenChirps_ms * 2));

  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const MessageInformation firstMessageData{incomingData.back()};

  handle->Resume();

  // Play about 5 messages before pausing again
  std::this_thread::sleep_for(
      std::chrono::milliseconds(
        gz::transport::log::test::DelayBetweenChirps_ms * 5));

  handle->Pause();

  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const MessageInformation secondMessageData{incomingData.back()};

  EXPECT_FALSE(MessagesAreEqual(firstMessageData, secondMessageData));

  // Seek to time after about 10 messages have been published
  // and play two messages from that point of time.
  handle->Seek(std::chrono::milliseconds(
      gz::transport::log::test::DelayBetweenChirps_ms * 10));
  handle->Step(std::chrono::milliseconds(
      gz::transport::log::test::DelayBetweenChirps_ms * 2));

  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const MessageInformation thirdMessageData{incomingData.back()};

  // Expect the same message as the previous Seek, since reproduction should
  // be in the exact same position as the previous one
  EXPECT_TRUE(MessagesAreEqual(firstMessageData, thirdMessageData));

  // Resume Playback
  handle->Resume();

  std::cout << "Waiting to for playback to finish..." << std::endl;
  handle->WaitUntilFinished();
  std::cout << " Done waiting..." << std::endl;
  handle->Stop();
  std::cout << "Playback finished!" << std::endl;

  // Wait to make sure our callbacks are done processing the incoming messages
  // (Strangely, Windows throws an exception when this is ~1s or more)
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

//////////////////////////////////////////////////
/// \brief Wait until a condition is true or a timeout expires.
/// \param[in] _cond The condition.
/// \param[in] _timeout Maximum time to wait.
/// \return The value of the condition.
bool WaitFor(const std::function<bool()> &_cond,
             const std::chrono::milliseconds &_timeout)
{
  const auto deadline = std::chrono::steady_clock::now() + _timeout;
  while (!_cond() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  return _cond();
}

//////////////////////////////////////////////////
/// \brief Write a log file with one gz.msgs.StringMsg per time.
/// \param[in] _name Path of the log file.
/// \param[in] _topic Topic of the messages.
/// \param[in] _times Times of the messages.
/// \return True on success.
bool WriteLog(const std::string &_name, const std::string &_topic,
              const std::vector<std::chrono::nanoseconds> &_times)
{
  gz::transport::log::Log log;
  if (!log.Open(_name, std::ios_base::out))
    return false;

  gz::msgs::StringMsg msg;
  msg.set_data("x");
  const std::string data = msg.SerializeAsString();
  for (const auto &time : _times)
  {
    if (!log.InsertMessage(time, _topic, "gz.msgs.StringMsg",
          data.data(), data.size()))
    {
      return false;
    }
  }
  return true;
}

//////////////////////////////////////////////////
/// \brief Path of a log file in the temp directory, removed if it exists.
/// \param[in] _testName Name of the test.
/// \return The path.
std::string TempLogName(const std::string &_testName)
{
  const std::string name = (std::filesystem::temp_directory_path() /
    ("playback" + _testName + "_" + partition + ".tlog")).string();
  std::error_code ec;
  std::filesystem::remove(name, ec);
  return name;
}

//////////////////////////////////////////////////
/// \brief Pause while playback waits for the next message. That message must
/// not be published until playback resumes.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(PauseWhileWaiting))
{
  const std::string topic = "/pause_while_waiting";
  const std::string logName = TempLogName("PauseWhileWaiting");

  // A log with two messages two seconds apart.
  ASSERT_TRUE(WriteLog(logName, topic,
    {std::chrono::seconds(1), std::chrono::seconds(3)}));

  std::atomic<int> received{0};
  gz::transport::Node node;
  ASSERT_TRUE(node.SubscribeRaw(topic,
    [&received](const char *, std::size_t,
                const gz::transport::MessageInfo &)
    {
      ++received;
    }));

  // Scoped so playback closes the log before it is removed. Windows can't
  // remove an open file.
  {
    gz::transport::log::Playback playback(logName);
    ASSERT_EQ(1, playback.AddTopic(topic));
    const auto handle = playback.Start();
    ASSERT_NE(nullptr, handle);

    // Pause while playback waits for the second message.
    ASSERT_TRUE(WaitFor([&received]{return received == 1;},
      std::chrono::milliseconds(1500)));
    handle->Pause();

    // The second message was due after two seconds.
    std::this_thread::sleep_for(std::chrono::seconds(3));
    EXPECT_EQ(1, received);

    handle->Resume();
    handle->WaitUntilFinished();
    EXPECT_TRUE(WaitFor([&received]{return received == 2;},
      std::chrono::milliseconds(1000)));
  }

  std::error_code ec;
  std::filesystem::remove(logName, ec);
}

//////////////////////////////////////////////////
/// \brief Seek while playback waits for the next message. Playback must
/// continue from the new position right away, not when the message it was
/// waiting for was due.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(SeekWhileWaiting))
{
  const std::string topic = "/seek_while_waiting";
  const std::string logName = TempLogName("SeekWhileWaiting");

  // The second message is due ten seconds after the first one.
  ASSERT_TRUE(WriteLog(logName, topic,
    {std::chrono::seconds(1), std::chrono::seconds(11),
     std::chrono::seconds(12)}));

  std::atomic<int> received{0};
  gz::transport::Node node;
  ASSERT_TRUE(node.SubscribeRaw(topic,
    [&received](const char *, std::size_t,
                const gz::transport::MessageInfo &)
    {
      ++received;
    }));

  // Scoped so playback closes the log before it is removed. Windows can't
  // remove an open file.
  {
    gz::transport::log::Playback playback(logName);
    ASSERT_EQ(1, playback.AddTopic(topic));
    const auto handle = playback.Start();
    ASSERT_NE(nullptr, handle);

    ASSERT_TRUE(WaitFor([&received]{return received == 1;},
      std::chrono::milliseconds(1500)));

    // Jump to the second message, which is then published right away instead
    // of ten seconds after the first one.
    handle->Seek(std::chrono::seconds(10));
    EXPECT_TRUE(WaitFor([&received]{return received == 2;},
      std::chrono::milliseconds(3000)));

    // The third one follows one second later.
    EXPECT_TRUE(WaitFor([&received]{return received == 3;},
      std::chrono::milliseconds(3000)));
    handle->Stop();
  }

  std::error_code ec;
  std::filesystem::remove(logName, ec);
}

//////////////////////////////////////////////////
/// \brief Seek past the last message. The playback position doesn't change.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(SeekPastEnd))
{
  const std::string topic = "/seek_past_end";
  const std::string logName = TempLogName("SeekPastEnd");

  ASSERT_TRUE(WriteLog(logName, topic,
    {std::chrono::seconds(1), std::chrono::seconds(2)}));

  std::atomic<int> received{0};
  gz::transport::Node node;
  ASSERT_TRUE(node.SubscribeRaw(topic,
    [&received](const char *, std::size_t,
                const gz::transport::MessageInfo &)
    {
      ++received;
    }));

  // Scoped so playback closes the log before it is removed. Windows can't
  // remove an open file.
  {
    gz::transport::log::Playback playback(logName);
    ASSERT_EQ(1, playback.AddTopic(topic));
    const auto handle = playback.Start();
    ASSERT_NE(nullptr, handle);

    ASSERT_TRUE(WaitFor([&received]{return received == 1;},
      std::chrono::milliseconds(1500)));

    // The position doesn't change.
    const auto timeBeforeSeek = handle->CurrentTime();
    handle->Seek(std::chrono::seconds(100));
    EXPECT_EQ(timeBeforeSeek, handle->CurrentTime());

    handle->WaitUntilFinished();
    EXPECT_TRUE(WaitFor([&received]{return received == 2;},
      std::chrono::milliseconds(1000)));
  }

  std::error_code ec;
  std::filesystem::remove(logName, ec);
}

//////////////////////////////////////////////////
/// \brief Record and play back a message that serializes to zero bytes, such
/// as a gz.msgs.Int32 with data 0.
TEST(playback, IGN_UTILS_TEST_DISABLED_ON_MAC(ReplayEmptyMessage))
{
  const std::string topic = "/empty_message";
  const std::string doneTopic = "/empty_message_done";
  const std::string logName = TempLogName("ReplayEmptyMessage");

  gz::msgs::Int32 msg;
  msg.set_data(0);
  ASSERT_EQ(0u, msg.ByteSizeLong());

  // Declared before the node, so they outlive its subscriptions.
  std::atomic<bool> done{false};
  std::vector<MessageInformation> played;
  gz::transport::Node node;

  // Scoped so the recorder closes the log before it is read.
  {
    gz::transport::log::Recorder recorder;
    ASSERT_EQ(gz::transport::log::RecorderError::SUCCESS,
      recorder.AddTopic(topic));
    ASSERT_EQ(gz::transport::log::RecorderError::SUCCESS,
      recorder.Start(logName));

    ASSERT_TRUE(node.SubscribeRaw(doneTopic,
      [&done](const char *, std::size_t,
              const gz::transport::MessageInfo &)
      {
        done = true;
      }));

    auto pub = node.Advertise<gz::msgs::Int32>(topic);
    ASSERT_TRUE(pub);
    auto donePub = node.Advertise<gz::msgs::Int32>(doneTopic);
    ASSERT_TRUE(donePub);

    // Messages are delivered in order within a process, so the recorder has
    // the empty message once the second one arrives.
    ASSERT_TRUE(pub.Publish(msg));
    ASSERT_TRUE(donePub.Publish(msg));
    ASSERT_TRUE(WaitFor([&done]{return done.load();},
      std::chrono::milliseconds(2000)));
    ASSERT_TRUE(node.Unsubscribe(doneTopic));

    // Stop writes the queued messages.
    recorder.Stop();
  }

  // Scoped so the log is closed before it is removed. Windows can't remove an
  // open file.
  {
    gz::transport::log::Log log;
    ASSERT_TRUE(log.Open(logName));
    auto batch = log.QueryMessages();
    auto iter = batch.begin();
    ASSERT_NE(batch.end(), iter);
    EXPECT_EQ(topic, iter->Topic());
    EXPECT_EQ(msg.GetTypeName(), iter->Type());
    EXPECT_TRUE(iter->Data().empty());
    ++iter;
    EXPECT_EQ(batch.end(), iter);
  }

  ASSERT_TRUE(node.SubscribeRaw(topic,
    [&played](const char *_data, std::size_t _len,
              const gz::transport::MessageInfo &_msgInfo)
    {
      TrackMessages(played, _data, _len, _msgInfo);
    }));

  {
    gz::transport::log::Playback playback(logName);
    ASSERT_EQ(1, playback.AddTopic(topic));
    const auto handle = playback.Start();
    ASSERT_NE(nullptr, handle);
    handle->WaitUntilFinished();

    EXPECT_TRUE(WaitFor([&played]
      {
        std::lock_guard<std::mutex> lock(dataMutex);
        return played.size() == 1u;
      },
      std::chrono::milliseconds(2000)));
  }

  {
    std::lock_guard<std::mutex> lock(dataMutex);
    ASSERT_EQ(1u, played.size());
    EXPECT_EQ(topic, played[0].topic);
    EXPECT_EQ(msg.GetTypeName(), played[0].type);
    EXPECT_TRUE(played[0].data.empty());
  }

  std::error_code ec;
  std::filesystem::remove(logName, ec);
}

//////////////////////////////////////////////////
int main(int argc, char **argv)
{
  // Get a random partition name to avoid topic collisions between processes.
  partition = testing::getRandomNumber();

  // Set the partition name for this process.
  setenv("IGN_PARTITION", partition.c_str(), 1);

  setenv(gz::transport::log::SchemaLocationEnvVar.c_str(),
         IGN_TRANSPORT_LOG_SQL_PATH, 1);

  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
