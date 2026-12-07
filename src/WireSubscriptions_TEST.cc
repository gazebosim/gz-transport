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

#include <gz/msgs/int32.pb.h>
#include <gz/msgs/stringmsg.pb.h>

#include <zmq.hpp>

#include <string>
#include <vector>

#include "gtest/gtest.h"

#include "gz/transport/Node.hh"
#include "gz/transport/NodeOptions.hh"
#include "gz/transport/TopicUtils.hh"
#include "gz/transport/TransportTypes.hh"
#include "gz/transport/WaitHelpers.hh"

#include "WireSubscriptions.hh"
#include "test_utils.hh"

using namespace gz;
using namespace transport;

static const std::string kTopic = "@partition@/topic";  // NOLINT(*)
static const std::string kOtherTopic = "@partition@/other";  // NOLINT(*)
static const std::string kType = "gz.msgs.StringMsg";  // NOLINT(*)
static const std::string kOtherType = "gz.msgs.Int32";  // NOLINT(*)
static const std::string kProc1 = "process-uuid-1";  // NOLINT(*)
static const std::string kProc2 = "process-uuid-2";  // NOLINT(*)

//////////////////////////////////////////////////
/// \brief Build a message as read from an XPUB socket.
/// \param[in] _subscription The subscription.
/// \return The message that reports the subscription.
static std::string Sub(const std::string &_subscription)
{
  return std::string(1, '\1') + _subscription;
}

//////////////////////////////////////////////////
/// \brief Build a message as read from an XPUB socket.
/// \param[in] _subscription The subscription.
/// \return The message that reports the unsubscription.
static std::string Unsub(const std::string &_subscription)
{
  return std::string(1, '\0') + _subscription;
}

//////////////////////////////////////////////////
/// \brief A marker never matches a data message.
TEST(WireSubscriptionsTest, Marker)
{
  const auto marker = WireSubscriptions::Marker(kTopic, kType, kProc1);
  using namespace std::string_literals;
  EXPECT_EQ("\0gz.sub\0@partition@/topic\0gz.msgs.StringMsg\0process-uuid-1"s,
    marker);

  // ZeroMQ matches by prefix and a fully qualified topic starts with '@'.
  EXPECT_NE('@', marker.front());
}

//////////////////////////////////////////////////
/// \brief A subscriber needs the plain subscription and a compatible marker.
TEST(WireSubscriptionsTest, TypedSubscriber)
{
  WireSubscriptions subs;
  EXPECT_FALSE(subs.HasSubscriber(kTopic, kType));

  // The marker alone is not enough: the data does not flow yet.
  auto first = subs.OnMessage(
    Sub(WireSubscriptions::Marker(kTopic, kType, kProc1)));
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(kProc1, first->pUuid);
  EXPECT_FALSE(subs.HasSubscriber(kTopic, kType));

  EXPECT_FALSE(subs.OnMessage(Sub(kTopic)).has_value());
  EXPECT_TRUE(subs.HasSubscriber(kTopic, kType));
  EXPECT_FALSE(subs.HasSubscriber(kTopic, kOtherType));
  EXPECT_FALSE(subs.HasSubscriber("@partition@/other", kType));

  // A generic subscriber accepts any type.
  subs.OnMessage(
    Sub(WireSubscriptions::Marker(kTopic, kGenericMessageType, kProc2)));
  EXPECT_TRUE(subs.HasSubscriber(kTopic, kOtherType));
  subs.OnMessage(
    Unsub(WireSubscriptions::Marker(kTopic, kGenericMessageType, kProc2)));
  EXPECT_FALSE(subs.HasSubscriber(kTopic, kOtherType));

  // Without the plain subscription the data does not flow any more.
  subs.OnMessage(Unsub(kTopic));
  EXPECT_FALSE(subs.HasSubscriber(kTopic, kType));
  subs.OnMessage(Sub(kTopic));
  EXPECT_TRUE(subs.HasSubscriber(kTopic, kType));

  subs.OnMessage(Unsub(WireSubscriptions::Marker(kTopic, kType, kProc1)));
  EXPECT_FALSE(subs.HasSubscriber(kTopic, kType));
}

//////////////////////////////////////////////////
/// \brief A type shared by two processes stays until both leave.
TEST(WireSubscriptionsTest, TwoProcesses)
{
  WireSubscriptions subs;
  subs.OnMessage(Sub(kTopic));
  subs.OnMessage(Sub(WireSubscriptions::Marker(kTopic, kType, kProc1)));
  subs.OnMessage(Sub(WireSubscriptions::Marker(kTopic, kType, kProc2)));
  subs.OnMessage(Sub(WireSubscriptions::Marker(kTopic, kOtherType, kProc2)));

  subs.OnMessage(Unsub(WireSubscriptions::Marker(kTopic, kType, kProc1)));
  EXPECT_TRUE(subs.HasSubscriber(kTopic, kType));
  EXPECT_TRUE(subs.HasSubscriber(kTopic, kOtherType));

  subs.OnMessage(Unsub(WireSubscriptions::Marker(kTopic, kType, kProc2)));
  EXPECT_FALSE(subs.HasSubscriber(kTopic, kType));
  EXPECT_TRUE(subs.HasSubscriber(kTopic, kOtherType));
}

//////////////////////////////////////////////////
/// \brief The first marker of a process on each topic is reported once.
TEST(WireSubscriptionsTest, FirstMarkerPerTopic)
{
  WireSubscriptions subs;
  EXPECT_FALSE(subs.HasMarker(kTopic, kProc1));

  const auto marker1 = WireSubscriptions::Marker(kTopic, kType, kProc1);
  const auto marker2 = WireSubscriptions::Marker(kTopic, kOtherType, kProc1);
  const auto other = WireSubscriptions::Marker(kOtherTopic, kType, kProc1);

  auto first = subs.OnMessage(Sub(marker1));
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(kTopic, first->topic);
  EXPECT_EQ(kProc1, first->pUuid);
  EXPECT_TRUE(subs.HasMarker(kTopic, kProc1));
  EXPECT_FALSE(subs.HasMarker(kTopic, kProc2));
  EXPECT_FALSE(subs.HasMarker(kOtherTopic, kProc1));

  // Another type on the same topic, or a repeated marker: not the first.
  EXPECT_FALSE(subs.OnMessage(Sub(marker2)).has_value());
  EXPECT_FALSE(subs.OnMessage(Sub(marker2)).has_value());

  // The first marker on another topic is reported.
  first = subs.OnMessage(Sub(other));
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(kOtherTopic, first->topic);

  subs.OnMessage(Unsub(marker1));
  EXPECT_TRUE(subs.HasMarker(kTopic, kProc1));

  // An unknown marker does not change anything.
  subs.OnMessage(Unsub(marker1));
  EXPECT_TRUE(subs.HasMarker(kTopic, kProc1));

  subs.OnMessage(Unsub(marker2));
  EXPECT_FALSE(subs.HasMarker(kTopic, kProc1));
  EXPECT_TRUE(subs.HasMarker(kOtherTopic, kProc1));

  // Reported again when it comes back.
  EXPECT_TRUE(subs.OnMessage(Sub(marker1)).has_value());
}

//////////////////////////////////////////////////
/// \brief A plain subscription alone says nothing about the message type.
TEST(WireSubscriptionsTest, SubscriberWithoutMarkers)
{
  WireSubscriptions subs;
  EXPECT_FALSE(subs.HasPlainSubscription(kTopic));

  subs.OnMessage(Sub(kTopic));
  EXPECT_TRUE(subs.HasPlainSubscription(kTopic));
  EXPECT_FALSE(subs.HasPlainSubscription("@partition@/other"));
  EXPECT_FALSE(subs.HasSubscriber(kTopic, kType));

  subs.OnMessage(Unsub(kTopic));
  EXPECT_FALSE(subs.HasPlainSubscription(kTopic));
}

//////////////////////////////////////////////////
/// \brief Malformed messages are ignored.
TEST(WireSubscriptionsTest, Malformed)
{
  WireSubscriptions subs;
  const std::string prefix(WireSubscriptions::kMarkerPrefix);

  EXPECT_FALSE(subs.OnMessage("").has_value());
  EXPECT_FALSE(subs.OnMessage(Sub(prefix)).has_value());
  EXPECT_FALSE(subs.OnMessage(Sub(prefix + kTopic)).has_value());
  EXPECT_FALSE(
    subs.OnMessage(Sub(prefix + kTopic + '\0' + kType)).has_value());
  EXPECT_FALSE(subs.OnMessage(Unsub(prefix + kTopic)).has_value());

  subs.OnMessage(Sub(kTopic));
  EXPECT_FALSE(subs.HasSubscriber(kTopic, kType));
  EXPECT_FALSE(subs.HasMarker(kTopic, ""));
}

//////////////////////////////////////////////////
/// \brief A bare SUB socket: like a subscriber whose discovery registration
/// got lost.
class WireSubscriberTest : public testing::Test
{
  // Documentation inherited.
  protected: void SetUp() override
  {
    CHECK_UNSUPPORTED_IMPLEMENTATION("zenoh")

    this->options.SetPartition(testing::getRandomNumber());
    this->node = std::make_unique<Node>(this->options);

    ASSERT_TRUE(TopicUtils::FullyQualifiedName(this->options.Partition(),
      this->options.NameSpace(), "/foo", this->topic));
    ASSERT_TRUE(TopicUtils::FullyQualifiedName(this->options.Partition(),
      this->options.NameSpace(), "/ready", this->readyTopic));

    this->pub = this->node->Advertise<msgs::StringMsg>("/foo");
    this->readyPub = this->node->Advertise<msgs::StringMsg>("/ready");
    ASSERT_TRUE(this->pub);
    ASSERT_TRUE(this->readyPub);

    std::vector<MessagePublisher> publishers;
    std::vector<MessagePublisher> subscribers;
    ASSERT_TRUE(this->node->TopicInfo("/foo", publishers, subscribers));
    ASSERT_EQ(1u, publishers.size());

    this->subscriber.set(zmq::sockopt::linger, 0);
    this->subscriber.set(zmq::sockopt::rcvtimeo, 5000);
    this->subscriber.connect(publishers[0].Addr());
  }

  /// \brief Wait until the publisher has seen the earlier subscriptions.
  protected: void WaitUntilDelivered()
  {
    this->subscriber.set(zmq::sockopt::subscribe, this->readyTopic);
    this->subscriber.set(zmq::sockopt::subscribe,
      WireSubscriptions::Marker(this->readyTopic, kType, kProc2));
    EXPECT_TRUE(waitUntil([this]{return this->readyPub.HasConnections();},
      std::chrono::seconds(5)));
  }

  /// \brief Node options.
  protected: NodeOptions options;

  /// \brief The node.
  protected: std::unique_ptr<Node> node;

  /// \brief Publisher under test.
  protected: Node::Publisher pub;

  /// \brief Publisher used to wait for the subscriber socket.
  protected: Node::Publisher readyPub;

  /// \brief Fully qualified name of the topic under test.
  protected: std::string topic;

  /// \brief Fully qualified name of the ready topic.
  protected: std::string readyTopic;

  /// \brief ZeroMQ context of the subscriber.
  protected: zmq::context_t context;

  /// \brief The subscriber.
  protected: zmq::socket_t subscriber{context, ZMQ_SUB};
};

//////////////////////////////////////////////////
/// \brief Data flows without a discovery registration.
TEST_F(WireSubscriberTest, MatchingType)
{
  EXPECT_FALSE(this->pub.HasConnections());

  this->subscriber.set(zmq::sockopt::subscribe, this->topic);
  this->subscriber.set(zmq::sockopt::subscribe,
    WireSubscriptions::Marker(this->topic, kType, kProc1));

  ASSERT_TRUE(waitUntil([this]{return this->pub.HasConnections();},
    std::chrono::seconds(5)));

  // The first message after HasConnections() arrives.
  msgs::StringMsg msg;
  msg.set_data("hello");
  EXPECT_TRUE(this->pub.Publish(msg));

  zmq::message_t frame;
  ASSERT_TRUE(this->subscriber.recv(frame));
  EXPECT_EQ(this->topic, frame.to_string());
  while (frame.more())
    ASSERT_TRUE(this->subscriber.recv(frame));

  this->subscriber.close();
  EXPECT_TRUE(waitUntil([this]{return !this->pub.HasConnections();},
    std::chrono::seconds(5)));
}

//////////////////////////////////////////////////
/// \brief The publisher does not count a subscriber of another type.
TEST_F(WireSubscriberTest, OtherType)
{
  this->subscriber.set(zmq::sockopt::subscribe, this->topic);
  this->subscriber.set(zmq::sockopt::subscribe,
    WireSubscriptions::Marker(this->topic, kOtherType, kProc1));
  this->WaitUntilDelivered();
  EXPECT_FALSE(this->pub.HasConnections());

  // A second subscriber with the right type in the same process.
  this->subscriber.set(zmq::sockopt::subscribe,
    WireSubscriptions::Marker(this->topic, kType, kProc1));
  EXPECT_TRUE(waitUntil([this]{return this->pub.HasConnections();},
    std::chrono::seconds(5)));

  this->subscriber.set(zmq::sockopt::unsubscribe,
    WireSubscriptions::Marker(this->topic, kType, kProc1));
  EXPECT_TRUE(waitUntil([this]{return !this->pub.HasConnections();},
    std::chrono::seconds(5)));
}

//////////////////////////////////////////////////
/// \brief A marker without the plain subscription does not count.
TEST_F(WireSubscriberTest, MarkerWithoutPlainSubscription)
{
  this->subscriber.set(zmq::sockopt::subscribe,
    WireSubscriptions::Marker(this->topic, kType, kProc1));
  this->WaitUntilDelivered();
  EXPECT_FALSE(this->pub.HasConnections());
}

//////////////////////////////////////////////////
/// \brief A subscriber without markers also needs a discovery registration.
TEST_F(WireSubscriberTest, SubscriberWithoutMarkers)
{
  this->subscriber.set(zmq::sockopt::subscribe, this->topic);
  this->WaitUntilDelivered();
  EXPECT_FALSE(this->pub.HasConnections());
}
