/*
 * Copyright (C) 2014 Open Source Robotics Foundation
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
#include <google/protobuf/text_format.h>
#include "gtest/gtest.h"

#include <gz/msgs/boolean.pb.h>
#include <gz/msgs/int32.pb.h>
#include <gz/msgs/stringmsg.pb.h>
#include <gz/msgs/vector3d.pb.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>

#include "gz/transport/MessageInfo.hh"
#include "gz/transport/Node.hh"
#include "gz/transport/NodeShared.hh"
#include "gz/transport/TransportTypes.hh"
#include "gz/transport/WaitHelpers.hh"

#include <gz/utils/Environment.hh>

#include "test_utils.hh"

using namespace gz;

static std::string partition; // NOLINT(*)
static std::string g_FQNPartition; // NOLINT(*)
static std::string g_topic = "/foo"; // NOLINT(*)
static std::string g_topic_remap = "/bar"; // NOLINT(*)
static std::mutex exitMutex;
static std::mutex cbMutex;
static std::condition_variable cbCondition;

static int data = 5;
static std::atomic<bool> cbExecuted;
static std::atomic<bool> cb2Executed;
static std::atomic<bool> genericCbExecuted;
static std::atomic<bool> cbVectorExecuted;
static std::atomic<bool> srvExecuted;
static std::atomic<bool> responseExecuted;
static std::atomic<bool> wrongResponseExecuted;
static std::atomic<int> counter{0};
static bool terminatePub = false;

//////////////////////////////////////////////////
/// \brief Initialize some global variables.
void reset()
{
  cbExecuted = false;
  cb2Executed = false;
  genericCbExecuted = false;
  srvExecuted = false;
  cbVectorExecuted = false;
  responseExecuted = false;
  wrongResponseExecuted = false;
  counter = 0;
  terminatePub = false;
}

//////////////////////////////////////////////////
/// \brief Function called each time a topic update is received.
void cb(const msgs::Int32 &_msg)
{
  EXPECT_EQ(_msg.data(), data);
  cbExecuted = true;
  ++counter;

  std::lock_guard<std::mutex> lk(cbMutex);
  cbCondition.notify_all();
}

//////////////////////////////////////////////////
/// \brief Function called each time a topic update is received.
void cb2(const msgs::Int32 &_msg)
{
  EXPECT_EQ(_msg.data(), data);
  cb2Executed = true;
}

//////////////////////////////////////////////////
/// \brief Function called each time a topic update is received.
/// This callback includes message information.
void cbInfo(const msgs::Int32 &_msg,
            const transport::MessageInfo &_info)
{
  EXPECT_EQ(_info.Topic(), g_topic);
  EXPECT_EQ(_msg.data(), data);
  EXPECT_EQ(g_FQNPartition, _info.Partition());
  EXPECT_EQ(_msg.GetTypeName(), _info.Type());
  EXPECT_TRUE(_info.IntraProcess());
  cbExecuted = true;
  ++counter;
}

//////////////////////////////////////////////////
void rawCbInfo(const char *_msgData, const size_t _size,
               const transport::MessageInfo &_info)
{
  EXPECT_EQ(_info.Topic(), g_topic);
  EXPECT_EQ(g_FQNPartition, _info.Partition());
  EXPECT_TRUE(_info.IntraProcess());
  cbExecuted = true;

  msgs::Int32 msg;
  EXPECT_TRUE(msg.ParseFromArray(_msgData, _size));
  EXPECT_EQ(msg.data(), data);

  ++counter;
}

//////////////////////////////////////////////////
/// \brief A generic callback.
void genericCb(const transport::ProtoMsg &_msg,
               const transport::MessageInfo &_info)
{
  std::string content;
  ASSERT_TRUE(google::protobuf::TextFormat::PrintToString(_msg, &content));
  EXPECT_TRUE(content.find(std::to_string(data)) != std::string::npos);
  genericCbExecuted = true;

  EXPECT_EQ(_info.Topic().find("@"), std::string::npos);
}

//////////////////////////////////////////////////
/// \brief Provide a service call.
bool srvEcho(const msgs::Int32 &_req,
  msgs::Int32 &_rep)
{
  srvExecuted = true;

  EXPECT_EQ(_req.data(), data);
  _rep.set_data(_req.data());
  return true;
}

//////////////////////////////////////////////////
/// \brief Provide a service call without input.
bool srvWithoutInput(msgs::Int32 &_rep)
{
  srvExecuted = true;
  _rep.set_data(data);
  return true;
}

//////////////////////////////////////////////////
/// \brief Provide a service call without waiting for response.
void srvWithoutOutput(const msgs::Int32 &_req)
{
  srvExecuted = true;

  EXPECT_EQ(_req.data(), data);
  ++counter;
}

//////////////////////////////////////////////////
/// \brief Service call response callback.
void response(const msgs::Int32 &_rep, const bool _result)
{
  EXPECT_EQ(_rep.data(), data);
  EXPECT_TRUE(_result);

  responseExecuted = true;
  ++counter;
}

//////////////////////////////////////////////////
/// \brief Service call response callback.
void wrongResponse(const msgs::Vector3d &/*_rep*/, bool /*_result*/)
{
  wrongResponseExecuted = true;
}

//////////////////////////////////////////////////
/// \brief Callback for receiving Vector3d data.
void cbVector(const msgs::Vector3d &/*_msg*/)
{
  cbVectorExecuted = true;
}

//////////////////////////////////////////////////
/// \brief A class for testing subscription, advertisement, and request passing
/// a member function as a callback.

class MyTestClass
{
  /// \brief Class constructor.
  public: MyTestClass()
    : callbackExecuted(false),
      callbackSrvExecuted(false),
      responseExecuted(false)
  {
  }

  /// \brief Create a subscriber.
  public: void Subscribe()
  {
    // Subscribe to an illegal topic.
    EXPECT_FALSE(this->node.Subscribe("Bad Topic", &MyTestClass::Cb, this));

    EXPECT_TRUE(this->node.Subscribe(g_topic, &MyTestClass::Cb, this));
  }

  /// \brief Create a subscriber with a callback that receives message info.
  public: void SubscribeWithMessageInfo()
  {
    // Subscribe to an illegal topic.
    EXPECT_FALSE(this->node.Subscribe("Bad Topic", &MyTestClass::CbInfo, this));

    EXPECT_TRUE(this->node.Subscribe(g_topic, &MyTestClass::CbInfo, this));
  }

  /// \brief Member function used as a callback for responding to a service
  /// call.
  public: bool Echo(const msgs::Int32 &_req,
    msgs::Int32 &_rep)
  {
    EXPECT_EQ(_req.data(), data);
    _rep.set_data(_req.data());
    this->callbackSrvExecuted = true;
    return true;
  }

  /// \brief Member function used as a callback for responding to a service
  /// call without input.
  public: bool WithoutInput(msgs::Int32 &_rep)
  {
    _rep.set_data(data);
    this->callbackSrvExecuted = true;
    return true;
  }

  // Member function used as a callback for responding to a service call
  // without without waiting for a response.
  public: void WithoutOutput(const msgs::Int32 &_req)
  {
    EXPECT_EQ(_req.data(), data);
    this->callbackSrvExecuted = true;
  }

  /// \brief Response callback to a service request.
  public: void EchoResponse(const msgs::Int32 &_rep,
    const bool _result)
  {
    EXPECT_EQ(_rep.data(), data);
    EXPECT_TRUE(_result);

    this->responseExecuted = true;
  }

  /// \brief Response callback to a service request without input.
  public: void WithoutInputResponse(const msgs::Int32 &_rep,
    const bool _result)
  {
    EXPECT_EQ(_rep.data(), data);
    EXPECT_TRUE(_result);

    this->responseExecuted = true;
  }

  /// \brief Member function called each time a topic update is received.
  public: void Cb(const msgs::Int32 &_msg)
  {
    EXPECT_EQ(_msg.data(), data);
    this->callbackExecuted = true;
  };

  /// \brief Member function called each time a topic update is received.
  /// This callback accepts a parameter with some message information.
  public: void CbInfo(const msgs::Int32 &_msg,
                      const transport::MessageInfo &_info)
  {
    EXPECT_EQ(_info.Topic(), g_topic);
    EXPECT_EQ(_msg.data(), data);
    EXPECT_EQ(g_FQNPartition, _info.Partition());
    EXPECT_EQ(_msg.GetTypeName(), _info.Type());
    EXPECT_TRUE(_info.IntraProcess());
    this->callbackExecuted = true;
  };

  /// \brief Advertise a topic and publish a message.
  public: void SendSomeData()
  {
    msgs::Int32 msg;
    msg.set_data(data);

    // Advertise an illegal topic.
    auto pub = this->node.Advertise<msgs::Int32>("invalid topic");
    EXPECT_FALSE(pub);
    EXPECT_FALSE(pub.HasConnections());

    auto pubId = this->node.Advertise<msgs::Int32>("invalid topic");
    EXPECT_FALSE(pubId);
    EXPECT_FALSE(pubId.Valid());

    pubId = this->node.Advertise<msgs::Int32>(g_topic);
    EXPECT_TRUE(pubId);
    EXPECT_TRUE(pubId.Valid());
    EXPECT_TRUE(pubId.HasConnections());
    EXPECT_TRUE(pubId.Publish(msg));
  }

  /// \brief Advertise a service, request a service using non-blocking and
  /// blocking call.
  public: void TestServiceCall()
  {
    msgs::Int32 req;
    msgs::Int32 rep;
    msgs::Vector3d wrongReq;
    msgs::Vector3d wrongRep;
    int timeout = 500;
    bool result;

    req.set_data(data);

    this->Reset();

    // Advertise an illegal service name.
    EXPECT_FALSE(this->node.Advertise("Bad Srv", &MyTestClass::Echo, this));

    // Advertise and request a valid service.
    EXPECT_TRUE(this->node.Advertise(g_topic, &MyTestClass::Echo, this));
    EXPECT_TRUE(this->node.Request(g_topic, req, timeout, rep, result));
    ASSERT_TRUE(result);
    EXPECT_EQ(rep.data(), data);
    EXPECT_TRUE(this->callbackSrvExecuted);

    this->Reset();

    // Request a valid service using a member function callback.
    this->node.Request(g_topic, req, &MyTestClass::EchoResponse, this);
    EXPECT_TRUE(this->responseExecuted);

    this->Reset();

    // Request a valid service using RequestRaw.
    std::string reqStr, repStr, repTypeName;
    ASSERT_TRUE(req.SerializeToString(&reqStr));
    EXPECT_TRUE(this->node.RequestRaw(g_topic, reqStr,
          std::string(req.GetTypeName()),
          std::string(rep.GetTypeName()), timeout, repStr, result));
    ASSERT_TRUE(rep.ParseFromString(repStr));
    ASSERT_TRUE(result);
    EXPECT_EQ(rep.data(), data);
    EXPECT_TRUE(this->callbackSrvExecuted);

    this->Reset();

    // Service requests with wrong types.
    EXPECT_FALSE(this->node.Request(g_topic, wrongReq, timeout, rep, result));
    EXPECT_FALSE(this->node.Request(g_topic, req, timeout, wrongRep, result));
    EXPECT_TRUE(this->node.Request(g_topic, wrongReq, response));
    EXPECT_TRUE(this->node.Request(g_topic, req, wrongResponse));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_FALSE(this->callbackSrvExecuted);
  }

  /// \brief Advertise a service without input, request a service without input
  /// using non-blocking and blocking call.
  public: void TestServiceCallWithoutInput()
  {
    msgs::Int32 rep;
    msgs::Vector3d wrongRep;
    int timeout = 500;
    bool result;

    this->Reset();

    // Advertise an illegal service name without input.
    EXPECT_FALSE(this->node.Advertise("Bad Srv", &MyTestClass::WithoutInput,
      this));

    // Advertise and request a valid service without input.
    EXPECT_TRUE(this->node.Advertise(g_topic, &MyTestClass::WithoutInput,
      this));
    EXPECT_TRUE(this->node.Request(g_topic, timeout, rep, result));
    ASSERT_TRUE(result);
    EXPECT_EQ(rep.data(), data);
    EXPECT_TRUE(this->callbackSrvExecuted);

    this->Reset();

    // Request a valid service without input using a member function callback.
    this->node.Request(g_topic, &MyTestClass::WithoutInputResponse, this);
    EXPECT_TRUE(this->responseExecuted);

    this->Reset();

    // Service requests without input with wrong types.
    EXPECT_FALSE(this->node.Request(g_topic, timeout, wrongRep, result));
    EXPECT_TRUE(this->node.Request(g_topic, wrongResponse));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_FALSE(this->callbackSrvExecuted);
  }

  /// \brief Advertise and request a service without waiting for response.
  public: void TestServiceCallWithoutOutput()
  {
    msgs::Int32 req;
    msgs::Vector3d wrongReq;

    req.set_data(data);

    this->Reset();

    // Advertise an illegal service name without waiting for response.
    EXPECT_FALSE(this->node.Advertise("Bad Srv", &MyTestClass::WithoutOutput,
                                      this));

    // Advertise and request a valid service without waiting for response.
    EXPECT_TRUE(this->node.Advertise(g_topic, &MyTestClass::WithoutOutput,
                                     this));
    EXPECT_TRUE(this->node.Request(g_topic, req));
    EXPECT_TRUE(this->callbackSrvExecuted);

    this->Reset();

    // Service requests without waiting for response with wrong types.
    EXPECT_TRUE(this->node.Request(g_topic, wrongReq));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_FALSE(this->callbackSrvExecuted);
  }

  /// \brief Advertise and request a service without waiting for response.
  public: void TestServiceCallRequestingBeforeAdvertising()
  {
    msgs::Int32 req;
    req.set_data(data);

    this->Reset();

    // Request a valid service using a member function callback.
    this->node.Request(g_topic, req, &MyTestClass::EchoResponse, this);

    // Advertise and request a valid service.
    EXPECT_TRUE(this->node.Advertise(g_topic, &MyTestClass::Echo, this));
    transport::waitUntil([&]{ return this->responseExecuted.load(); });
    EXPECT_TRUE(this->responseExecuted);
  }

  public: void Reset()
  {
    this->callbackExecuted = false;
    this->callbackSrvExecuted = false;
    this->responseExecuted = false;
  }

  /// \brief Member variables that flag when the actions are executed.
  public: std::atomic<bool> callbackExecuted;
  public: std::atomic<bool> callbackSrvExecuted;
  public: std::atomic<bool> responseExecuted;

  /// \brief Transport node;
  private: transport::Node node;
};

//////////////////////////////////////////////////
/// \brief Create a subscriber and wait for a callback to be executed.
void CreateSubscriber(const transport::NodeOptions &_nodeOptions)
{
  transport::Node node(_nodeOptions);
  EXPECT_TRUE(node.Subscribe(g_topic, cb));

  transport::waitUntil([&]{ return cbExecuted.load(); });
}

//////////////////////////////////////////////////
/// \brief Use two threads using their own transport nodes. One thread
/// will publish a message, whereas the other thread is subscribed to the topic.
/// \param[in] _scope Scope used to advertise the topic.
void CreatePubSubTwoThreads(
  const transport::NodeOptions &_nodeOptions,
  const transport::Scope_t &_sc = transport::Scope_t::ALL)
{
  reset();

  transport::AdvertiseMessageOptions opts;
  opts.SetScope(_sc);

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node(_nodeOptions);
  auto pub = node.Advertise<msgs::Int32>(g_topic, opts);
  EXPECT_TRUE(pub);

  // Subscribe to a topic in a different thread and wait until the callback is
  // received.
  std::thread subscribeThread(CreateSubscriber, _nodeOptions);

  // Wait until the subscriber is alive.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a msg on topic.
  EXPECT_TRUE(pub.Publish(msg));

  // Wait until the subscribe thread finishes.
  subscribeThread.join();

  // Check that the message was received.
  EXPECT_TRUE(cbExecuted);

  reset();
}

//////////////////////////////////////////////////
/// \brief Test the bool operator of the Node::Publisher class
TEST(NodePubTest, BoolOperatorTest)
{
  transport::Node node;
  transport::Node node2;
  transport::Node::Publisher pub;
  const transport::Node::Publisher pub_const;
  EXPECT_FALSE(pub);
  EXPECT_FALSE(pub_const);
  pub = node.Advertise<msgs::Vector3d>(g_topic);
  const transport::Node::Publisher pub2_const =
      node2.Advertise<msgs::Vector3d>(g_topic);
  EXPECT_TRUE(pub);
  EXPECT_TRUE(pub2_const);
}

//////////////////////////////////////////////////
TEST(NodePubTest, CallablePublisherOptions)
{
  using T = msgs::Int32;
  using Publisher = transport::Node::Publisher;
  struct Options : transport::AdvertiseMessageOptions
  {
    bool operator()(T &_rep) const { return srvWithoutInput(_rep); }
  };
  struct Convertible
  {
    operator transport::AdvertiseMessageOptions() const { return {}; }
    void operator()(const T &_req) const { srvWithoutOutput(_req); }
  };

  reset();
  transport::Node node;
  Options opts;
  const Options constOpts;
  auto pub = node.Advertise<T>(g_topic, opts);
  static_assert(std::is_same_v<decltype(pub), Publisher>);
  static_assert(std::is_same_v<decltype(node.Advertise<T>(g_topic, constOpts)),
      Publisher>);
  static_assert(std::is_same_v<decltype(node.Advertise<T>(g_topic, Options{})),
      Publisher>);
  static_assert(std::is_same_v<decltype(node.Advertise<T>(
      g_topic, Convertible{})), Publisher>);
  ASSERT_TRUE(pub);
  EXPECT_TRUE(pub.Publish(T{}));

  // Explicit service options make only the callback interpretation viable.
  transport::AdvertiseServiceOptions serviceOpts;
  ASSERT_TRUE(node.Advertise<T>("/reply", opts, serviceOpts));
  ASSERT_TRUE(node.Advertise<T>("/input", Convertible{}, serviceOpts));
  T rep;
  bool result = false;
  ASSERT_TRUE(node.Request("/reply", 1000u, rep, result));
  ASSERT_TRUE(result);
  EXPECT_EQ(data, rep.data());
  EXPECT_TRUE(node.Request("/input", rep));
  EXPECT_EQ(1, counter.load());
  reset();
}

//////////////////////////////////////////////////
/// \brief A message should not be published if it is not advertised before.
TEST(NodeTest, PubWithoutAdvertise)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  // Check that an invalid namespace is ignored. The callbacks are expecting an
  // empty namespace.
  transport::NodeOptions optionsNode1;
  transport::NodeOptions optionsNode2;
  optionsNode1.SetPartition(partition);
  optionsNode1.SetNameSpace("invalid namespace");
  optionsNode2.SetPartition(partition);
  transport::Node node1(optionsNode1);
  transport::Node node2(optionsNode2);

  // Check the advertised/subscribed topics and advertised services.
  EXPECT_TRUE(node1.AdvertisedTopics().empty());
  EXPECT_TRUE(node1.SubscribedTopics().empty());
  EXPECT_TRUE(node1.AdvertisedServices().empty());

  auto pub1 = node1.Advertise(g_topic, std::string(msg.GetTypeName()));
  EXPECT_TRUE(pub1);

  auto advertisedTopics = node1.AdvertisedTopics();
  ASSERT_EQ(advertisedTopics.size(), 1u);
  EXPECT_EQ(advertisedTopics.at(0), g_topic);

  auto pub2 = node2.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub2);
  advertisedTopics = node2.AdvertisedTopics();
  ASSERT_EQ(advertisedTopics.size(), 1u);
  EXPECT_EQ(advertisedTopics.at(0), g_topic);

  EXPECT_TRUE(node2.Subscribe(g_topic, cb));
  auto subscribedTopics = node2.SubscribedTopics();
  ASSERT_EQ(subscribedTopics.size(), 1u);
  EXPECT_EQ(subscribedTopics.at(0), g_topic);

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub1.HasConnections(); });

  std::unique_lock<std::mutex> lk(cbMutex);
  // Publish a message by each node.
  EXPECT_TRUE(pub1.Publish(msg));

  // Wait for the messages to arrive.
  cbCondition.wait(lk, []{return counter >= 1;});

  EXPECT_TRUE(pub2.Publish(msg));
  cbCondition.wait(lk, []{return counter >= 2;});

  // Check that the msg was received twice.
  EXPECT_TRUE(cbExecuted);
  EXPECT_EQ(counter, 2);

  reset();
}

//////////////////////////////////////////////////
/// \brief A thread can create a node, and send and receive messages.
TEST(NodeTest, PubSubSameThread)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;

  // Advertise an illegal topic.
  EXPECT_FALSE(node.Advertise<msgs::Int32>("invalid topic"));

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  // Subscribe to an illegal topic.
  EXPECT_FALSE(node.Subscribe("invalid topic", cb));

  EXPECT_TRUE(node.Subscribe(g_topic, cb));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a first message.
  EXPECT_TRUE(pub.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the message was received.
  EXPECT_TRUE(cbExecuted);

  reset();

  // Publish a second message on topic.
  EXPECT_TRUE(pub.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the data was received.
  EXPECT_TRUE(cbExecuted);

  reset();
}

//////////////////////////////////////////////////
/// \brief A thread can create a node, and send and receive messages.
TEST(NodeTest, PubSubSameThreadGenericCb)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  EXPECT_TRUE(node.Subscribe(g_topic, genericCb));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a first message.
  EXPECT_TRUE(pub.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return genericCbExecuted.load(); });

  // Check that the message was received.
  EXPECT_TRUE(genericCbExecuted);

  reset();

  // Publish a second message on topic.
  EXPECT_TRUE(pub.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return genericCbExecuted.load(); });

  // Check that the data was received.
  EXPECT_TRUE(genericCbExecuted);

  reset();
}

//////////////////////////////////////////////////
/// \brief A thread can create a node, and send and receive messages.
/// This test uses a callback that accepts a parameter with the message
/// information.
TEST(NodeTest, PubSubSameThreadMessageInfo)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;
  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  EXPECT_TRUE(node.Subscribe(g_topic, cbInfo));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a first message.
  EXPECT_TRUE(pub.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the message was received.
  EXPECT_TRUE(cbExecuted);

  reset();

  // Publish a second message on topic.
  EXPECT_TRUE(pub.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the data was received.
  EXPECT_TRUE(cbExecuted);

  reset();
}

//////////////////////////////////////////////////
TEST(NodeTest, RawPubSubSameThreadMessageInfo)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;
  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  EXPECT_TRUE(node.Subscribe(g_topic, cbInfo));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a first message.
  EXPECT_TRUE(pub.PublishRaw(msg.SerializeAsString(),
        std::string(msg.GetTypeName())));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the message was received.
  EXPECT_TRUE(cbExecuted);

  reset();

  // Publish a second message on topic.
  EXPECT_TRUE(pub.PublishRaw(msg.SerializeAsString(),
        std::string(msg.GetTypeName())));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the data was received.
  EXPECT_TRUE(cbExecuted);

  reset();
}

//////////////////////////////////////////////////
TEST(NodeTest, RawPubRawSubSameThreadMessageInfo)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;
  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  EXPECT_TRUE(node.SubscribeRaw(g_topic, rawCbInfo));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a first message.
  EXPECT_TRUE(pub.PublishRaw(msg.SerializeAsString(),
        std::string(msg.GetTypeName())));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the message was received.
  EXPECT_TRUE(cbExecuted);

  reset();

  // Publish a second message on topic.
  EXPECT_TRUE(pub.PublishRaw(msg.SerializeAsString(),
        std::string(msg.GetTypeName())));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the data was received.
  EXPECT_TRUE(cbExecuted);

  reset();
}

//////////////////////////////////////////////////
TEST(NodeTest, PubRawSubSameThreadMessageInfo)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;
  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  EXPECT_TRUE(node.SubscribeRaw(g_topic, rawCbInfo));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a first message.
  EXPECT_TRUE(pub.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the message was received.
  EXPECT_TRUE(cbExecuted);

  reset();

  // Publish a second message on topic.
  EXPECT_TRUE(pub.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the data was received.
  EXPECT_TRUE(cbExecuted);

  reset();
}

//////////////////////////////////////////////////
/// \brief Subscribe to a topic using a lambda function.
TEST(NodeTest, PubSubSameThreadLambda)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  std::mutex mutex;
  std::condition_variable condition;

  bool executed = false;
  std::function<void(const msgs::Int32&)> subCb =
    [&executed, &mutex, &condition](const msgs::Int32 &_msg)
  {
    EXPECT_EQ(_msg.data(), data);
    std::lock_guard<std::mutex> lk(mutex);
    executed = true;
    condition.notify_all();
  };

  EXPECT_TRUE(node.Subscribe(g_topic, subCb));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a first message.
  EXPECT_TRUE(pub.Publish(msg));

  // The local publish is asynchronous, which means we need to wait
  // for the callback.
  std::unique_lock<std::mutex> lk(mutex);
  condition.wait(lk, [&executed]{return executed;});

  EXPECT_TRUE(executed);

  reset();
}

//////////////////////////////////////////////////
/// \brief Subscribe to a topic using a lambda function.
/// This test uses a callback that accepts a parameter with the message
/// information.
TEST(NodeTest, PubSubSameThreadLambdaMessageInfo)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  bool executed = false;
  std::function<void(const msgs::Int32&,
                     const transport::MessageInfo &)> subCb =
    [&executed](const msgs::Int32 &_msg,
                const transport::MessageInfo &_info)
  {
    EXPECT_EQ(_info.Topic(), g_topic);
    EXPECT_EQ(_msg.data(), data);
    EXPECT_EQ(g_FQNPartition, _info.Partition());
    EXPECT_EQ(_msg.GetTypeName(), _info.Type());
    EXPECT_TRUE(_info.IntraProcess());
    std::lock_guard<std::mutex> lk(cbMutex);
    executed = true;
    cbCondition.notify_all();
  };

  EXPECT_TRUE(node.Subscribe(g_topic, subCb));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a first message.
  std::unique_lock<std::mutex> lk(cbMutex);
  EXPECT_TRUE(pub.Publish(msg));
  cbCondition.wait(lk, [&executed]{return executed;});

  EXPECT_TRUE(executed);

  reset();
}

//////////////////////////////////////////////////
/// \brief Test the bool operator of the Node::Subscriber class
TEST(NodeSubTest, BoolOperatorTest)
{
  transport::Node node;
  transport::Node::Subscriber sub;
  const transport::Node::Subscriber sub_const;
  EXPECT_FALSE(sub);
  EXPECT_FALSE(sub_const);

  std::function<void(const msgs::Int32 &)> cb =
    [](const msgs::Int32 &) {};

  sub = node.CreateSubscriber(g_topic, cb);
  EXPECT_TRUE(sub);

  EXPECT_TRUE(sub.Unsubscribe());
  EXPECT_FALSE(sub);

  const transport::Node::Subscriber sub2_const =
      node.CreateSubscriber(g_topic, cb);
  EXPECT_TRUE(sub2_const);
}

//////////////////////////////////////////////////
/// \brief Exercise the Subscriber move constructor.
TEST(NodeTest, MoveSubscriber)
{
  transport::Node node;
  std::vector<transport::Node::Subscriber> subscribers;
  subscribers.emplace_back(node.CreateSubscriber(g_topic, cb));
}

//////////////////////////////////////////////////
/// \brief Subscribe to a topic using CreateSubscriber API
TEST(NodeTest, PubSubWithCreateSubscriber)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  std::mutex mutex;
  std::condition_variable condition;

  bool executed = false;
  std::function<void(const msgs::Int32&)> subCb =
    [&executed, &mutex, &condition](const msgs::Int32 &_msg)
  {
    EXPECT_EQ(_msg.data(), data);
    std::lock_guard<std::mutex> lk(mutex);
    executed = true;
    condition.notify_all();
  };

  {
    transport::Node::Subscriber sub;
    sub = node.CreateSubscriber(g_topic, subCb);
    EXPECT_TRUE(sub);

    // Wait until the subscriber is connected.
    transport::waitUntil([&]{ return pub.HasConnections(); });

    // Publish a message.
    EXPECT_TRUE(pub.Publish(msg));

    // The local publish is asynchronous, which means we need to wait
    // for the callback.
    std::unique_lock<std::mutex> lk(mutex);
    condition.wait(lk, [&executed]{return executed;});

    EXPECT_TRUE(executed);
  }

  // Publish another message.
  EXPECT_TRUE(pub.Publish(msg));

  // The subscriber went out of scope so it should have already unsubscribed
  // to the topic. The callback should not be invoked.
  std::unique_lock<std::mutex> lk(mutex);
  condition.wait_for(lk, std::chrono::milliseconds(300),
                     [&executed]{return executed;});

  reset();
}

//////////////////////////////////////////////////
/// \brief Subscribe to a topic using dfferent Subscribe APIs
TEST(NodeTest, PubSubWithMixedSubscribeAPIs)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  // Subscriber1: Subscribe to topic using Subscribe(...)
  std::mutex mutex;
  std::condition_variable condition;
  bool executed = false;
  std::function<void(const msgs::Int32&)> subCb =
    [&executed, &mutex, &condition](const msgs::Int32 &_msg)
  {
    EXPECT_EQ(_msg.data(), data);
    std::lock_guard<std::mutex> lk(mutex);
    executed = true;
    condition.notify_all();
  };
  EXPECT_TRUE(node.Subscribe(g_topic, subCb));

  // Subscriber2: Subscribe to topic using CreateSubscriber(...)
  std::mutex mutex2;
  std::condition_variable condition2;
  bool executed2 = false;
  std::function<void(const msgs::Int32&)> subCb2 =
    [&executed2, &mutex2, &condition2](const msgs::Int32 &_msg)
  {
    EXPECT_EQ(_msg.data(), data);
    std::lock_guard<std::mutex> lk2(mutex2);
    executed2 = true;
    condition2.notify_all();
  };
  transport::Node::Subscriber sub2 = node.CreateSubscriber(g_topic, subCb2);
  EXPECT_TRUE(sub2);

  // Subscriber3: Subscribe to topic using CreateSubscriber(...)
  std::mutex mutex3;
  std::condition_variable condition3;
  bool executed3 = false;
  std::function<void(const msgs::Int32&)> subCb3 =
    [&executed3, &mutex3, &condition3](const msgs::Int32 &_msg)
  {
    EXPECT_EQ(_msg.data(), data);
    std::lock_guard<std::mutex> lk2(mutex3);
    executed3 = true;
    condition3.notify_all();
  };
  transport::Node::Subscriber sub3 = node.CreateSubscriber(g_topic, subCb3);
  EXPECT_TRUE(sub3);

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Publish a message.
  EXPECT_TRUE(pub.Publish(msg));

  // The local publish is asynchronous, which means we need to wait
  // for the callback.
  {
    std::unique_lock<std::mutex> lk(mutex);
    condition.wait(lk, [&executed]{return executed;});
    EXPECT_TRUE(executed);

    std::unique_lock<std::mutex> lk2(mutex2);
    condition2.wait(lk2, [&executed2]{return executed2;});
    EXPECT_TRUE(executed2);

    std::unique_lock<std::mutex> lk3(mutex3);
    condition3.wait(lk3, [&executed3]{return executed3;});
    EXPECT_TRUE(executed3);
  }

  executed = false;
  executed2 = false;
  executed3 = false;

  // Manually unsubscribe Subscriber2 and verify that the other subscribers
  // still receive messages
  EXPECT_TRUE(sub2.Unsubscribe());

  // Publish another message.
  EXPECT_TRUE(pub.Publish(msg));

  {
    // Subscriber1 should still receive msgs
    std::unique_lock<std::mutex> lk(mutex);
    condition.wait(lk, [&executed]{return executed;});
    EXPECT_TRUE(executed);

    // Subscriber2 should no longer receive msgs
    std::unique_lock<std::mutex> lk2(mutex2);
    condition2.wait_for(lk2, std::chrono::milliseconds(300),
                        [&executed2]{return executed2;});
    EXPECT_FALSE(executed2);

    // Subscriber3 should still receive msgs
    std::unique_lock<std::mutex> lk3(mutex3);
    condition.wait(lk3, [&executed3]{return executed3;});
    EXPECT_TRUE(executed3);
  }

  executed = false;
  executed2 = false;
  executed3 = false;

  // Unsubscribe node from topic and verify all subscribers no longer receive
  // messages
  EXPECT_TRUE(node.Unsubscribe(g_topic));

  // Publish another message.
  EXPECT_TRUE(pub.Publish(msg));

  {
    std::unique_lock<std::mutex> lk(mutex);
    condition.wait_for(lk, std::chrono::milliseconds(300),
                       [&executed]{return executed;});
    EXPECT_FALSE(executed);

    std::unique_lock<std::mutex> lk2(mutex2);
    condition2.wait_for(lk2, std::chrono::milliseconds(300),
                        [&executed2]{return executed2;});
    EXPECT_FALSE(executed2);

    std::unique_lock<std::mutex> lk3(mutex3);
    condition3.wait_for(lk3, std::chrono::milliseconds(300),
                        [&executed3]{return executed3;});
    EXPECT_FALSE(executed3);
  }

  reset();
}

//////////////////////////////////////////////////
/// \brief Advertise two topics with the same name. It's not possible to do it
/// within the same node but it's valid on separate nodes.
TEST(NodeTest, AdvertiseTwoEqualTopics)
{
  transport::Node node1;
  transport::Node node2;

  auto pub1 = node1.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub1);
  auto pub2 = node1.Advertise<msgs::StringMsg>(g_topic);
  EXPECT_FALSE(pub2);
  auto pub3 = node2.Advertise<msgs::StringMsg>(g_topic);
  EXPECT_TRUE(pub3);
}

//////////////////////////////////////////////////
/// \brief Advertise the same topic with the same type twice on the same node.
TEST(NodeTest, AdvertiseSameTopicSameTypeOnSameNode)
{
  transport::Node node;

  auto pub1 = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub1);
  auto pub2 = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_FALSE(pub2);
}

//////////////////////////////////////////////////
/// \brief Advertise a relative topic (no leading slash) twice on the same node.
TEST(NodeTest, AdvertiseRelativeTopicTwice)
{
  transport::Node node;

  auto pub1 = node.Advertise<msgs::Int32>("relative_topic");
  EXPECT_TRUE(pub1);
  auto pub2 = node.Advertise<msgs::Int32>("relative_topic");
  EXPECT_FALSE(pub2);
}

//////////////////////////////////////////////////
/// \brief Advertise a remapped topic twice on the same node.
TEST(NodeTest, AdvertiseRemappedTopicTwice)
{
  transport::NodeOptions opts;
  opts.AddTopicRemap("/remap_from", "/remap_to");
  transport::Node node(opts);

  auto pub1 = node.Advertise<msgs::Int32>("/remap_from");
  EXPECT_TRUE(pub1);
  auto pub2 = node.Advertise<msgs::Int32>("/remap_from");
  EXPECT_FALSE(pub2);
}

//////////////////////////////////////////////////
/// \brief Advertise a namespaced relative topic twice on the same node.
TEST(NodeTest, AdvertiseNamespacedTopicTwice)
{
  transport::NodeOptions opts;
  opts.SetNameSpace("my_ns");
  transport::Node node(opts);

  auto pub1 = node.Advertise<msgs::Int32>("ns_topic");
  EXPECT_TRUE(pub1);
  auto pub2 = node.Advertise<msgs::Int32>("ns_topic");
  EXPECT_FALSE(pub2);
}

//////////////////////////////////////////////////
/// \brief Use two threads using their own transport nodes. One thread
/// will publish a message, whereas the other thread is subscribed to the topic.
TEST(NodeTest, PubSubTwoThreadsSameTopic)
{
  transport::NodeOptions options;
  CreatePubSubTwoThreads(options);
}

//////////////////////////////////////////////////
/// \brief Check that two nodes in different threads are able to communicate
/// advertising a topic with "Process" scope.
TEST(NodeTest, ScopeProcess)
{
  transport::NodeOptions options;
  CreatePubSubTwoThreads(options, transport::Scope_t::PROCESS);
}

//////////////////////////////////////////////////
/// \brief Check that two nodes in different threads are able to communicate
/// advertising a topic with "Host" scope.
TEST(NodeTest, ScopeHost)
{
  transport::NodeOptions options;
  CreatePubSubTwoThreads(options, transport::Scope_t::HOST);
}

//////////////////////////////////////////////////
/// \brief Check that two nodes in different threads are able to communicate
/// advertising a topic with "All" scope.
TEST(NodeTest, ScopeAll)
{
  transport::NodeOptions options;
  CreatePubSubTwoThreads(options, transport::Scope_t::ALL);
}

//////////////////////////////////////////////////
/// \brief Use two threads using their own transport nodes. One thread
/// will publish a message, whereas the other thread is subscribed to the topic.
/// Topic remapping is enabled.
TEST(NodeTest, PubSubTwoThreadsSameTopicRemap)
{
  transport::NodeOptions options;
  options.AddTopicRemap(g_topic, g_topic_remap);
  CreatePubSubTwoThreads(options);
}

//////////////////////////////////////////////////
/// \brief Check that two nodes in different threads are able to communicate
/// advertising a topic with "Process" scope.
/// Topic remapping is enabled.
TEST(NodeTest, ScopeProcessRemap)
{
  transport::NodeOptions options;
  options.AddTopicRemap(g_topic, g_topic_remap);
  CreatePubSubTwoThreads(options, transport::Scope_t::PROCESS);
}

//////////////////////////////////////////////////
/// \brief Check that two nodes in different threads are able to communicate
/// advertising a topic with "Host" scope.
/// Topic remapping is enabled.
TEST(NodeTest, ScopeHostRemap)
{
  transport::NodeOptions options;
  options.AddTopicRemap(g_topic, g_topic_remap);
  CreatePubSubTwoThreads(options, transport::Scope_t::HOST);
}

//////////////////////////////////////////////////
/// \brief Check that two nodes in different threads are able to communicate
/// advertising a topic with "All" scope.
/// Topic remapping is enabled.
TEST(NodeTest, ScopeAllRemap)
{
  transport::NodeOptions options;
  options.AddTopicRemap(g_topic, g_topic_remap);
  CreatePubSubTwoThreads(options, transport::Scope_t::ALL);
}

//////////////////////////////////////////////////
/// \brief Use two different transport nodes on the same thread. Check that
/// both receive the updates when they are subscribed to the same topic. Check
/// also that when one of the nodes unsubscribes, no longer receives updates.
TEST(NodeTest, PubSubOneThreadTwoSubs)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node1;
  transport::Node node2;

  {
    auto pub1 = node1.Advertise<msgs::Int32>(g_topic);
    EXPECT_TRUE(pub1);

    // Subscribe to topic in node1.
    EXPECT_TRUE(node1.Subscribe(g_topic, cb));

    // Subscribe to topic in node2.
    EXPECT_TRUE(node2.Subscribe(g_topic, cb2));

    // Wait until the subscriber is connected.
    transport::waitUntil([&]{ return pub1.HasConnections(); });

    EXPECT_TRUE(pub1.Publish(msg));

    // Give some time to the subscribers.
    transport::waitUntil(
        [&]{ return cbExecuted.load() && cb2Executed.load(); });

    // Check that the msg was received by node1.
    EXPECT_TRUE(cbExecuted);
    // Check that the msg was received by node2.
    EXPECT_TRUE(cb2Executed);

    auto subscribedTopics = node1.SubscribedTopics();
    ASSERT_EQ(subscribedTopics.size(), 1u);
    EXPECT_EQ(subscribedTopics.at(0), g_topic);

    reset();

    // Try to unsubscribe from an invalid topic.
    EXPECT_FALSE(node1.Unsubscribe("invalid topic"));

    // Node1 is not interested in the topic anymore.
    EXPECT_TRUE(node1.Unsubscribe(g_topic));

    // Give some time to receive the unsubscription.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // Publish a second message.
    EXPECT_TRUE(pub1.Publish(msg));

    // Give some time to the subscribers.
    transport::waitUntil([&]{ return cb2Executed.load(); });

    // Check that the msg was not received by node1.
    EXPECT_FALSE(cbExecuted);
    // Check that the msg was received by node2.
    EXPECT_TRUE(cb2Executed);

    ASSERT_TRUE(node1.SubscribedTopics().empty());

    reset();
  }

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return node1.AdvertisedTopics().empty(); });

  auto advertisedTopics = node1.AdvertisedTopics();
  ASSERT_TRUE(advertisedTopics.empty());

  reset();
}

//////////////////////////////////////////////////
/// \brief Use the transport inside a class and check advertise, subscribe and
/// publish.
TEST(NodeTest, ClassMemberCallbackMessage)
{
  MyTestClass client;
  client.Subscribe();

  // Wait for the subscribers.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  client.SendSomeData();

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return client.callbackExecuted.load(); });
  EXPECT_TRUE(client.callbackExecuted);
}

//////////////////////////////////////////////////
/// \brief Use the transport inside a class and check advertise, subscribe and
/// publish. This test uses a callback that accepts message information.
TEST(NodeTest, ClassMemberCallbackMessageInfo)
{
  MyTestClass client;
  client.SubscribeWithMessageInfo();

  // Wait for the subscribers.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  client.SendSomeData();

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return client.callbackExecuted.load(); });
  EXPECT_TRUE(client.callbackExecuted);
}

//////////////////////////////////////////////////
/// \brief Make an asynchronous and synchronous service calls using member
/// function.
TEST(NodeTest, ClassMemberCallbackService)
{
  MyTestClass client;
  client.TestServiceCall();
}

//////////////////////////////////////////////////
/// \brief Make an asynchronous and synchronous service calls without input
/// using member function.
TEST(NodeTest, ClassMemberCallbackServiceWithoutInput)
{
  MyTestClass client;
  client.TestServiceCallWithoutInput();
}

//////////////////////////////////////////////////
TEST(NodeTest, ClassMemberCallbackServiceWithoutOutput)
{
  MyTestClass client;
  client.TestServiceCallWithoutOutput();
}

//////////////////////////////////////////////////
/// \brief Make an asynchronous service call, and then, advertise the service.
TEST(NodeTest, ClassMemberRequestServiceBeforeAdvertise)
{
  MyTestClass client;
  client.TestServiceCallRequestingBeforeAdvertising();
}

//////////////////////////////////////////////////
/// \brief Check that the types advertised and published match.
TEST(NodeTest, TypeMismatch)
{
  reset();

  msgs::Int32 rightMsg;
  msgs::Vector3d wrongMsg;
  rightMsg.set_data(1);
  wrongMsg.set_x(1);
  wrongMsg.set_y(2);
  wrongMsg.set_z(3);

  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  EXPECT_FALSE(pub.Publish(wrongMsg));
  EXPECT_TRUE(pub.Publish(rightMsg));

  reset();
}

//////////////////////////////////////////////////
/// \brief Make an asynchronous service call using free function.
TEST(NodeTest, ServiceCallAsync)
{
  reset();

  msgs::Int32 req;
  req.set_data(data);

  transport::Node node;

  // Advertise an invalid service name.
  EXPECT_FALSE(node.Advertise("invalid service", srvEcho));

  EXPECT_TRUE(node.Advertise(g_topic, srvEcho));

  auto advertisedServices = node.AdvertisedServices();
  ASSERT_EQ(advertisedServices.size(), 1u);
  EXPECT_EQ(advertisedServices.at(0), g_topic);

  // Request an invalid service name.
  EXPECT_FALSE(node.Request("invalid service", req, response));

  EXPECT_TRUE(node.Request(g_topic, req, response));

  transport::waitUntil([&]{ return srvExecuted.load(); });

  // Check that the service call response was executed.
  EXPECT_TRUE(responseExecuted);
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 1);

  // Make another request.
  reset();

  EXPECT_TRUE(node.Request(g_topic, req, response));

  transport::waitUntil([&]{ return responseExecuted.load(); });

  // Check that the service call response was executed.
  EXPECT_TRUE(responseExecuted);
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 1);

  // Try to unadvertise an invalid service.
  EXPECT_FALSE(node.UnadvertiseSrv("invalid service"));

  EXPECT_TRUE(node.UnadvertiseSrv(g_topic));

  ASSERT_TRUE(node.AdvertisedServices().empty());

  reset();
}

//////////////////////////////////////////////////
/// \brief Make an asynchronous service call without input using free function.
TEST(NodeTest, ServiceCallWithoutInputAsync)
{
  reset();

  transport::Node node;

  // Advertise an invalid service name.
  EXPECT_FALSE(node.Advertise("invalid service", srvWithoutInput));

  EXPECT_TRUE(node.Advertise(g_topic, srvWithoutInput));

  auto advertisedServices = node.AdvertisedServices();
  ASSERT_EQ(advertisedServices.size(), 1u);
  EXPECT_EQ(advertisedServices.at(0), g_topic);

  // Request an invalid service name.
  EXPECT_FALSE(node.Request("invalid service", response));

  EXPECT_TRUE(node.Request(g_topic, response));

  transport::waitUntil([&]{ return srvExecuted.load(); });

  // Check that the service call response was executed.
  EXPECT_TRUE(responseExecuted);
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 1);

  // Make another request.
  reset();

  EXPECT_TRUE(node.Request(g_topic, response));

  transport::waitUntil([&]{ return responseExecuted.load(); });

  // Check that the service call response was executed.
  EXPECT_TRUE(responseExecuted);
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 1);

  // Try to unadvertise an invalid service.
  EXPECT_FALSE(node.UnadvertiseSrv("invalid service"));

  EXPECT_TRUE(node.UnadvertiseSrv(g_topic));

  ASSERT_TRUE(node.AdvertisedServices().empty());

  reset();
}

//////////////////////////////////////////////////
/// \brief Make an asynchronous service call without waiting for a response
/// \using free function.
TEST(NodeTest, ServiceWithoutOutputCallAsync)
{
  reset();

  transport::Node node;
  msgs::Int32 req;
  req.set_data(data);

  // Advertise an invalid service name.
  EXPECT_FALSE(node.Advertise("invalid service", srvWithoutOutput));

  EXPECT_TRUE(node.Advertise(g_topic, srvWithoutOutput));

  auto advertisedServices = node.AdvertisedServices();
  ASSERT_EQ(advertisedServices.size(), 1u);
  EXPECT_EQ(advertisedServices.at(0), g_topic);

  // Request an invalid service name.
  EXPECT_FALSE(node.Request("invalid service", req));

  EXPECT_TRUE(node.Request(g_topic, req));

  transport::waitUntil([&]{ return srvExecuted.load(); });

  // Check that the service call was executed.
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 1);

  // Try to unadvertise an invalid service.
  EXPECT_FALSE(node.UnadvertiseSrv("invalid service"));

  EXPECT_TRUE(node.UnadvertiseSrv(g_topic));

  ASSERT_TRUE(node.AdvertisedServices().empty());
}

//////////////////////////////////////////////////
/// \brief Make an asynchronous service call using lambdas.
TEST(NodeTest, ServiceCallAsyncLambda)
{
  reset();

  std::function<bool(const msgs::Int32 &, msgs::Int32 &)>
    advCb = [](const msgs::Int32 &_req, msgs::Int32 &_rep)
    -> bool
  {
    EXPECT_EQ(_req.data(), data);
    _rep.set_data(_req.data());
    return true;
  };

  transport::Node node;
  EXPECT_TRUE((node.Advertise<msgs::Int32,
        msgs::Int32>(g_topic, advCb)));

  bool executed = false;
  std::function<void(const msgs::Int32 &, const bool)> reqCb =
    [&executed](const msgs::Int32 &_rep, const bool _result)
  {
    EXPECT_EQ(_rep.data(), data);
    EXPECT_TRUE(_result);
    executed = true;
  };

  msgs::Int32 req;
  req.set_data(data);

  EXPECT_TRUE((node.Request(g_topic, req, reqCb)));

  EXPECT_TRUE(executed);

  reset();
}

//////////////////////////////////////////////////
/// \brief Make an asynchronous service call without input using lambdas.
TEST(NodeTest, ServiceCallWithoutInputAsyncLambda)
{
  reset();

  std::function<bool(msgs::Int32 &)> advCb =
    [](msgs::Int32 &_rep) -> bool
  {
    _rep.set_data(data);
    return true;
  };

  transport::Node node;
  EXPECT_TRUE((node.Advertise<msgs::Int32>(g_topic, advCb)));

  bool executed = false;
  std::function<void(const msgs::Int32 &, const bool)> reqCb =
    [&executed](const msgs::Int32 &_rep, const bool _result)
  {
    EXPECT_EQ(_rep.data(), data);
    EXPECT_TRUE(_result);
    executed = true;
  };

  EXPECT_TRUE((node.Request(g_topic, reqCb)));

  EXPECT_TRUE(executed);

  reset();
}

//////////////////////////////////////////////////
/// \Make an asynchronous service call without waiting for response using
/// \lambdas.
TEST(NodeTest, ServiceCallWithoutOutputAsyncLambda)
{
  bool executed = false;

  std::function<void(const msgs::Int32 &)> advCb =
    [&executed](const msgs::Int32 &_req)
  {
    EXPECT_EQ(_req.data(), data);
    executed = true;
  };

  transport::Node node;
  EXPECT_TRUE((node.Advertise<msgs::Int32>(g_topic, advCb)));

  msgs::Int32 req;
  req.set_data(data);

  EXPECT_TRUE(node.Request(g_topic, req));
  EXPECT_TRUE(executed);
}

//////////////////////////////////////////////////
/// \brief Exercise the explicit Request call from gz-sim in PR #828.
class ServiceCallbackTest : public ::testing::Test
{
  protected: bool called = false;
  protected: transport::Node node;
};

TEST_F(ServiceCallbackTest, NonCapturingRequest)
{
  const std::string worldName = "test";
  msgs::StringMsg req;
  ASSERT_TRUE((this->node.Advertise<msgs::StringMsg, msgs::Boolean>(
      "/world/" + worldName + "/level/set_performer",
      [this](const msgs::StringMsg &, msgs::Boolean &_rep)
      {
        this->called = true;
        _rep.set_data(true);
        return true;
      })));

  EXPECT_TRUE((this->node.Request<msgs::StringMsg, msgs::Boolean>(
      "/world/" + worldName + "/level/set_performer", req,
      [](const msgs::Boolean &, const bool) {})));
  EXPECT_TRUE(this->called);
}

//////////////////////////////////////////////////
TEST(NodeTest, AsyncResponseCallbackSelection)
{
  using T = msgs::Int32;
  using Pointer = void (*)(const T &, bool);
  using Function = std::function<void(const T &, bool)>;
  struct Adapter
  {
    operator Pointer() const { return response; }
    void operator()(const T &, bool) const { ADD_FAILURE(); }
  };
  struct Derived : Function
  {
    using Function::Function;
    void operator()(const T &, bool) const { ADD_FAILURE(); }
  };

  reset();
  transport::Node node;
  ASSERT_TRUE(node.Advertise(g_topic, srvEcho));
  ASSERT_TRUE(node.Advertise("/no_input", srvWithoutInput));
  T req;
  req.set_data(data);
  auto check = [&](auto &_callback)
  {
    counter = 0;
    EXPECT_TRUE((node.Request<T, T>(g_topic, req, _callback)));
    EXPECT_EQ(1, counter.load());
    EXPECT_TRUE(node.Request<T>("/no_input", _callback));
    EXPECT_EQ(2, counter.load());
  };

  Pointer pointer = response;
  Function named = response;
  Adapter adapter;
  Derived derived(response);
  auto nonCapturing = [](const T &_rep, bool _ok) { response(_rep, _ok); };
  auto capturing = [pointer](const T &_rep, bool _ok) { pointer(_rep, _ok); };
  check(pointer);
  check(named);
  check(adapter);
  check(derived);
  check(nonCapturing);
  check(capturing);
  reset();
}

//////////////////////////////////////////////////
TEST(NodeTest, DirectServiceCallbacks)
{
  msgs::Int32 req;
  req.set_data(data);
  int replies = 0;
  transport::Node node;
  ASSERT_TRUE((node.Advertise<msgs::Int32, msgs::Int32>(g_topic,
      [](const msgs::Int32 &_req, msgs::Int32 &_rep)
      {
        _rep.set_data(_req.data());
        return true;
      })));
  EXPECT_TRUE((node.Request<msgs::Int32, msgs::Int32>(g_topic, req,
      [&replies](const msgs::Int32 &_rep, bool _result)
      {
        EXPECT_TRUE(_result);
        EXPECT_EQ(data, _rep.data());
        ++replies;
      })));

  auto callback = [](const auto &_req, auto &_rep)
  {
    _rep.set_data(_req.data() + 1);
    return true;
  };
  ASSERT_TRUE((node.Advertise<msgs::Int32, msgs::Int32>(
      "/increment", callback)));
  EXPECT_TRUE((node.Request<msgs::Int32, msgs::Int32>("/increment", req,
      std::function<void(const msgs::Int32 &, bool)>(
          [&replies](const msgs::Int32 &_rep, bool _result)
          {
            EXPECT_TRUE(_result);
            EXPECT_EQ(data + 1, _rep.data());
            ++replies;
          }))));
  EXPECT_EQ(2, replies);
}

//////////////////////////////////////////////////
TEST(NodeTest, DirectServiceCallbacksWithoutInput)
{
  int replies = 0;
  transport::Node node;
  ASSERT_TRUE(node.Advertise<msgs::Int32>(g_topic,
      [](msgs::Int32 &_rep)
      {
        _rep.set_data(data);
        return true;
      }));
  ASSERT_TRUE(node.Advertise<msgs::Int32>("/captured",
      [value = data](auto &_rep)
      {
        _rep.set_data(value);
        return true;
      }));
  for (const auto &topic : {g_topic, std::string("/captured")})
  {
    EXPECT_TRUE(node.Request<msgs::Int32>(topic,
        [&replies](const msgs::Int32 &_rep, bool _result)
        {
          EXPECT_TRUE(_result);
          EXPECT_EQ(data, _rep.data());
          ++replies;
        }));
  }
  EXPECT_EQ(2, replies);
}

//////////////////////////////////////////////////
TEST(NodeTest, DirectServiceCallbacksWithoutOutput)
{
  reset();
  msgs::Int32 req;
  req.set_data(data);
  int received = 0;
  transport::Node node;
  ASSERT_TRUE(node.Advertise<msgs::Int32>(g_topic,
      [](const msgs::Int32 &_req) { srvWithoutOutput(_req); }));
  ASSERT_TRUE(node.Advertise<msgs::Int32>("/captured",
      [&received](const msgs::Int32 &_req) { received = _req.data(); }));
  EXPECT_TRUE(node.Request(g_topic, req));
  EXPECT_EQ(1, counter.load());
  EXPECT_TRUE(node.Request("/captured", req));
  EXPECT_EQ(data, received);
  reset();
}

//////////////////////////////////////////////////
namespace
{
  // Probe overload participation without instantiating the function body.
  template<typename F, typename = void>
  constexpr bool canAdvertise = false;

  template<typename F>
  constexpr bool canAdvertise<F, std::void_t<decltype(
      std::declval<transport::Node &>().Advertise<msgs::Int32>(
          "", std::declval<F>()))>> = true;

  template<typename F, typename = void>
  constexpr bool canRequest = false;

  template<typename F>
  constexpr bool canRequest<F, std::void_t<decltype(
      std::declval<transport::Node &>().Request<msgs::Int32, msgs::Int32>(
          "", msgs::Int32{}, std::declval<F>()))>> = true;
}

//////////////////////////////////////////////////
TEST(NodeTest, ServiceCallbackConstraints)
{
  using T = msgs::Int32;
  auto constReply = [](const T &) { return true; };
  auto replyByValue = [](T) { return true; };
  auto genericConstReply = [](const auto &) { return true; };
  auto requestOnly = [](const T &) {};
  auto replyOnly = [](T &) { return true; };
  auto genericReply = [value = data](auto &_rep)
  {
    _rep.set_data(value);
    return true;
  };
  auto genericRequest = [value = data](auto &&_req)
  {
    static_assert(std::is_lvalue_reference_v<decltype(_req)>);
    EXPECT_EQ(value, _req.data());
  };
  static_assert(!canAdvertise<decltype(constReply)>);
  static_assert(!canAdvertise<decltype(replyByValue)>);
  static_assert(!canAdvertise<decltype(genericConstReply)>);
  static_assert(canAdvertise<decltype(requestOnly)>);
  static_assert(canAdvertise<decltype(genericRequest)>);
  static_assert(canAdvertise<decltype(replyOnly)>);
  static_assert(canAdvertise<decltype(genericReply)>);
  auto genericReplyByValue = [value = data](auto) { return value > 0; };
  auto forwardingReply = [value = data](auto &&_rep)
  {
    _rep.set_data(value);
    return true;
  };
  auto mutableReply = [value = data](T &_rep) mutable
  {
    _rep.set_data(++value);
    return true;
  };
  auto mutableConstReply = [value = data](const T &) mutable
  {
    return ++value > 0;
  };
  static_assert(!canAdvertise<decltype(genericReplyByValue)>);
  static_assert(canAdvertise<decltype(forwardingReply)>);
  static_assert(canAdvertise<decltype(mutableReply)>);
  static_assert(!canAdvertise<decltype(mutableConstReply)>);

  auto invalidRequest = [](const T &) { return 1; };
  auto invalidResponse = [](const T &, bool) { return true; };
  auto moveOnly = [p = std::make_unique<int>()](const T &) { ++*p; };
  static_assert(!canAdvertise<decltype(invalidRequest)>);
  static_assert(!canRequest<decltype(invalidResponse)>);
  static_assert(!canAdvertise<decltype(moveOnly)>);

  struct CopyOnly
  {
    CopyOnly() = default;
    // Suppress the implicit move constructor so rvalues use the copy.
    CopyOnly(const CopyOnly &) = default;
    void operator()(const T &_rep, bool _result) const
    {
      response(_rep, _result);
    }
  };
  static_assert(canRequest<CopyOnly &>);
  static_assert(canRequest<const CopyOnly &>);
  static_assert(canRequest<CopyOnly>);
  static_assert(!canRequest<volatile CopyOnly &>);

  struct DeletedMove : CopyOnly
  {
    DeletedMove() = default;
    DeletedMove(const DeletedMove &) = default;
    DeletedMove(DeletedMove &&) = delete;
  };
  static_assert(!canRequest<DeletedMove &>);
  static_assert(!canRequest<const DeletedMove &>);
  static_assert(!canRequest<DeletedMove>);

  reset();
  transport::Node node;
  auto service = &srvEcho;
  ASSERT_TRUE((node.Advertise<T, T>(g_topic, service)));
  T req;
  req.set_data(data);
  const CopyOnly callback;
  EXPECT_TRUE((node.Request<T, T>(g_topic, req, callback)));
  EXPECT_TRUE((node.Request<T, T>(g_topic, req, CopyOnly{})));
  EXPECT_EQ(2, counter.load());
  EXPECT_TRUE(responseExecuted);
  reset();
}

//////////////////////////////////////////////////
TEST(NodeTest, SingleMessageServiceDirection)
{
  using T = msgs::Int32;
  using Input = void (*)(const T &);
  using Output = bool (*)(T &);
  using InputFunction = std::function<void(const T &)>;
  struct Adapter
  {
    operator Input() const { return srvWithoutOutput; }
    bool operator()(T &) const { return false; }
  };
  struct CopyOnlyAdapter : Adapter
  {
    CopyOnlyAdapter() = default;
    CopyOnlyAdapter(const CopyOnlyAdapter &) = default;
    CopyOnlyAdapter(CopyOnlyAdapter &&) = delete;
  };
  struct Derived : InputFunction
  {
    using InputFunction::InputFunction;
    using InputFunction::operator();
    bool operator()(T &) const { return false; }
  };
  struct Reverse
  {
    operator Output() const { return srvWithoutInput; }
    void operator()(const T &) const { ADD_FAILURE(); }
  };
  struct Mixed
  {
    int operator()(T &) const { return 1; }
    void operator()(const T &_req) const { srvWithoutOutput(_req); }
  };

  reset();
  transport::Node node;
  Adapter adapter;
  Derived derived(srvWithoutOutput);
  Input input = srvWithoutOutput;
  ASSERT_TRUE(node.Advertise<T>("/adapter", adapter));
  ASSERT_TRUE(node.Advertise<T>("/derived", derived));
  ASSERT_TRUE(node.Advertise<T>("/copy", CopyOnlyAdapter{}));
  ASSERT_TRUE(node.Advertise<T>("/mixed", Mixed{}));
  ASSERT_TRUE(node.Advertise<T>("/pointer", input));
  T req;
  req.set_data(data);
  for (auto topic : {"/adapter", "/derived", "/copy", "/mixed", "/pointer"})
  {
    counter = 0;
    EXPECT_TRUE(node.Request(topic, req));
    EXPECT_EQ(1, counter.load()) << topic;
  }

  ASSERT_TRUE(node.Advertise<T>("/reverse", Reverse{}));
  T rep;
  bool result = false;
  ASSERT_TRUE(node.Request("/reverse", 1000u, rep, result));
  EXPECT_TRUE(result);
  EXPECT_EQ(data, rep.data());
  reset();
}

//////////////////////////////////////////////////
TEST(NodeTest, ResponseFunctionConversions)
{
  using T = msgs::Int32;
  reset();
  transport::Node node;
  ASSERT_TRUE(node.Advertise(g_topic, srvWithoutInput));
  const std::function<void(const T &, bool)> callback = response;
  EXPECT_TRUE(node.Request<T>(g_topic, callback));
  EXPECT_TRUE(node.Request<T>(g_topic,
      std::function<void(const T &, bool)>(callback)));
  EXPECT_EQ(2, counter.load());
  reset();
}

//////////////////////////////////////////////////
/// \brief Request multiple service calls at the same time.
TEST(NodeTest, MultipleServiceCallAsync)
{
  reset();

  msgs::Int32 req;
  req.set_data(data);

  transport::Node node;

  // Advertise an invalid service name.
  EXPECT_FALSE(node.Advertise("invalid service", srvEcho));

  EXPECT_TRUE(node.Advertise(g_topic, srvEcho));

  // Request an invalid service name.
  EXPECT_FALSE(node.Request("invalid service", req, response));

  EXPECT_TRUE(node.Request(g_topic, req, response));

  transport::waitUntil([&]{ return srvExecuted.load(); });

  // Check that the service call response was executed.
  EXPECT_TRUE(responseExecuted);
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 1);

  // Make another request.
  reset();

  EXPECT_TRUE(node.Request(g_topic, req, response));
  EXPECT_TRUE(node.Request(g_topic, req, response));
  EXPECT_TRUE(node.Request(g_topic, req, response));

  transport::waitUntil([&]{ return counter.load() >= 3; });

  // Check that the service call response was executed.
  EXPECT_TRUE(responseExecuted);
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 3);

  // Try to unadvertise an invalid service.
  EXPECT_FALSE(node.UnadvertiseSrv("invalid service"));

  EXPECT_TRUE(node.UnadvertiseSrv(g_topic));

  reset();
}

//////////////////////////////////////////////////
/// \brief Request multiple service calls without input at the same time.
TEST(NodeTest, MultipleServiceCallWithoutInputAsync)
{
  reset();

  transport::Node node;

  // Advertise an invalid service name.
  EXPECT_FALSE(node.Advertise("invalid service", srvWithoutInput));

  EXPECT_TRUE(node.Advertise(g_topic, srvWithoutInput));

  // Request an invalid service name.
  EXPECT_FALSE(node.Request("invalid service", response));

  EXPECT_TRUE(node.Request(g_topic, response));

  transport::waitUntil([&]{ return srvExecuted.load(); });

  // Check that the service call response was executed.
  EXPECT_TRUE(responseExecuted);
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 1);

  // Make another request.
  reset();

  EXPECT_TRUE(node.Request(g_topic, response));
  EXPECT_TRUE(node.Request(g_topic, response));
  EXPECT_TRUE(node.Request(g_topic, response));

  transport::waitUntil([&]{ return counter.load() >= 3; });

  // Check that the service call response was executed.
  EXPECT_TRUE(responseExecuted);
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 3);

  // Try to unadvertise an invalid service.
  EXPECT_FALSE(node.UnadvertiseSrv("invalid service"));

  EXPECT_TRUE(node.UnadvertiseSrv(g_topic));

  reset();
}

/// \brief Request multiple service calls without without waiting for a response
/// \ at the same time.
TEST(NodeTest, MultipleServiceWithoutOutputCallAsync)
{
  reset();

  transport::Node node;
  msgs::Int32 req;
  req.set_data(data);

  // Advertise an invalid service name.
  EXPECT_FALSE(node.Advertise("invalid service", srvWithoutOutput));

  EXPECT_TRUE(node.Advertise(g_topic, srvWithoutOutput));

  // Request an invalid service name.
  EXPECT_FALSE(node.Request("invalid service", req));

  EXPECT_TRUE(node.Request(g_topic, req));

  transport::waitUntil([&]{ return srvExecuted.load(); });

  // Check that the service call was executed.
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 1);

  // Make another request.
  reset();
  EXPECT_TRUE(node.Request(g_topic, req));
  EXPECT_TRUE(node.Request(g_topic, req));
  EXPECT_TRUE(node.Request(g_topic, req));

  transport::waitUntil([&]{ return counter.load() >= 3; });

  // Check that the service call was executed.
  EXPECT_TRUE(srvExecuted);
  EXPECT_EQ(counter, 3);

  // Try to unadvertise an invalid service.
  EXPECT_FALSE(node.UnadvertiseSrv("invalid service"));

  EXPECT_TRUE(node.UnadvertiseSrv(g_topic));
}

//////////////////////////////////////////////////
/// \brief Make a synchronous service call.
TEST(NodeTest, ServiceCallSync)
{
  reset();

  msgs::Int32 req;
  msgs::Int32 rep;
  bool result;
  unsigned int timeout = 1000;

  req.set_data(data);

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_topic, srvEcho));

  // Request an invalid service name.
  EXPECT_FALSE(node.Request("invalid service", req, timeout, rep, result));

  EXPECT_TRUE(node.Request(g_topic, req, timeout, rep, result));

  // Check that the service call response was executed.
  EXPECT_TRUE(result);
  EXPECT_EQ(rep.data(), req.data());

  reset();
}

//////////////////////////////////////////////////
/// \brief Make a synchronous service call without input.
TEST(NodeTest, ServiceCallWithoutInputSync)
{
  reset();

  msgs::Int32 rep;
  bool result;
  unsigned int timeout = 1000;

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_topic, srvWithoutInput));

  // Request an invalid service name.
  EXPECT_FALSE(node.Request("invalid service", timeout, rep, result));

  EXPECT_TRUE(node.Request(g_topic, timeout, rep, result));

  // Check that the service call response was executed.
  EXPECT_TRUE(result);
  EXPECT_EQ(rep.data(), data);

  reset();
}

//////////////////////////////////////////////////
/// \brief Check a timeout in a synchronous service call.
TEST(NodeTest, ServiceCallSyncTimeout)
{
  reset();

  msgs::Int32 req;
  msgs::Int32 rep;
  bool result;
  int64_t timeout = 1000;

  req.set_data(data);

  transport::Node node;

  auto t1 = std::chrono::steady_clock::now();
  bool executed = node.Request(g_topic, req, static_cast<unsigned int>(timeout),
      rep, result);
  auto t2 = std::chrono::steady_clock::now();

  int64_t elapsed =
    std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();

  // Check if the elapsed time was close to the timeout.
  auto diff = std::max(elapsed, timeout) - std::min(elapsed, timeout);
  EXPECT_LE(diff, 200);

  // Check that the service call response was not executed.
  EXPECT_FALSE(executed);

  reset();
}

//////////////////////////////////////////////////
/// \brief Check a timeout in a synchronous service call without input.
TEST(NodeTest, ServiceCallWithoutInputSyncTimeout)
{
  reset();

  msgs::Int32 rep;
  bool result;
  int64_t timeout = 1000;

  transport::Node node;

  auto t1 = std::chrono::steady_clock::now();
  bool executed = node.Request(g_topic, static_cast<unsigned int>(timeout),
      rep, result);
  auto t2 = std::chrono::steady_clock::now();

  int64_t elapsed =
    std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();

  // Check if the elapsed time was close to the timeout.
  auto diff = std::max(elapsed, timeout) - std::min(elapsed, timeout);
  EXPECT_LE(diff, 200);

  // Check that the service call response was not executed.
  EXPECT_FALSE(executed);

  reset();
}

//////////////////////////////////////////////////
/// \brief Check that service request and response types can be resolved
/// from the advertised providers.
TEST(NodeTest, ResolveServiceTypes)
{
  using Resolution = transport::Node::ServiceTypeResolution;

  reset();

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_topic, srvEcho));

  // Resolve both types.
  std::string reqType;
  std::string repType;
  EXPECT_EQ(Resolution::kResolved,
    node.ResolveServiceTypes(g_topic, reqType, repType));
  EXPECT_EQ("gz.msgs.Int32", reqType);
  EXPECT_EQ("gz.msgs.Int32", repType);

  // A non-empty type is left untouched, and selects the providers that the
  // empty type is resolved from.
  reqType = "gz.msgs.Int32";
  repType.clear();
  EXPECT_EQ(Resolution::kResolved,
    node.ResolveServiceTypes(g_topic, reqType, repType));
  EXPECT_EQ("gz.msgs.Int32", reqType);
  EXPECT_EQ("gz.msgs.Int32", repType);

  // A non-empty type that no provider offers is reported, instead of
  // resolving the other type from a provider that could never serve the
  // request.
  reqType = "custom.msgs.Type";
  repType.clear();
  EXPECT_EQ(Resolution::kIncompatibleTypes,
    node.ResolveServiceTypes(g_topic, reqType, repType));
  EXPECT_EQ("custom.msgs.Type", reqType);
  EXPECT_TRUE(repType.empty());

  // Nothing to resolve: no discovery involved, even without providers.
  reqType = "custom.msgs.Type";
  repType = "custom.msgs.Type";
  EXPECT_EQ(Resolution::kResolved,
    node.ResolveServiceTypes("/unadvertised", reqType, repType));

  // An invalid service name.
  reqType.clear();
  repType.clear();
  EXPECT_EQ(Resolution::kInvalidService,
    node.ResolveServiceTypes("invalid service", reqType, repType));

  // No providers: expect to wait for approximately the timeout.
  auto t1 = std::chrono::steady_clock::now();
  EXPECT_EQ(Resolution::kNoProviders,
    node.ResolveServiceTypes("/unadvertised", reqType, repType, 300));
  auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::steady_clock::now() - t1).count();
  EXPECT_GE(elapsed, 300);
  EXPECT_TRUE(reqType.empty());
  EXPECT_TRUE(repType.empty());

  reset();
}

//////////////////////////////////////////////////
/// \brief Check that type resolution keeps waiting for a provider that
/// appears after the call started but before the timeout expires.
TEST(NodeTest, ResolveServiceTypesWaitsForProvider)
{
  using Resolution = transport::Node::ServiceTypeResolution;

  reset();

  std::atomic<bool> testDone{false};
  std::thread advertiser([&testDone]
  {
    // Advertise the service while the main thread is already waiting.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    transport::Node providerNode;
    EXPECT_TRUE(providerNode.Advertise(g_topic, srvEcho));

    // Keep the provider alive until the main thread is done resolving.
    while (!testDone)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
  });

  transport::Node node;
  std::string reqType;
  std::string repType;
  auto t1 = std::chrono::steady_clock::now();
  EXPECT_EQ(Resolution::kResolved,
    node.ResolveServiceTypes(g_topic, reqType, repType, 5000));
  auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::steady_clock::now() - t1).count();

  // The call must have waited for the provider, not exhausted the timeout.
  EXPECT_LT(elapsed, 5000);
  EXPECT_EQ("gz.msgs.Int32", reqType);
  EXPECT_EQ("gz.msgs.Int32", repType);

  testDone = true;
  advertiser.join();

  reset();
}

//////////////////////////////////////////////////
/// \brief Check that type resolution detects providers that disagree on the
/// types being resolved and ignores disagreements on explicit types.
TEST(NodeTest, ResolveServiceTypesAmbiguous)
{
  using Resolution = transport::Node::ServiceTypeResolution;

  reset();

  transport::Node node1;
  transport::Node node2;

  // Same request type as srvEcho, different response type.
  std::function<bool(const msgs::Int32 &, msgs::StringMsg &)> mixedCb =
    [](const msgs::Int32 &, msgs::StringMsg &)
    {
      return true;
    };

  EXPECT_TRUE(node1.Advertise(g_topic, srvEcho));
  EXPECT_TRUE(node2.Advertise(g_topic, mixedCb));

  // The response type is ambiguous.
  std::string reqType;
  std::string repType;
  EXPECT_EQ(Resolution::kAmbiguousTypes,
    node1.ResolveServiceTypes(g_topic, reqType, repType));

  // An explicit response type selects one of the two providers, so the
  // request type is no longer ambiguous.
  reqType.clear();
  repType = "gz.msgs.StringMsg";
  EXPECT_EQ(Resolution::kResolved,
    node1.ResolveServiceTypes(g_topic, reqType, repType));
  EXPECT_EQ("gz.msgs.Int32", reqType);

  // An explicit response type that neither provider offers is reported as
  // incompatible rather than resolved from the wrong provider.
  reqType.clear();
  repType = "gz.msgs.Vector3d";
  EXPECT_EQ(Resolution::kIncompatibleTypes,
    node1.ResolveServiceTypes(g_topic, reqType, repType));
  EXPECT_TRUE(reqType.empty());

  reset();
}

//////////////////////////////////////////////////
/// \brief Create a publisher that sends messages "forever". This function will
/// be used emitting a SIGINT or SIGTERM signal, to make sure that the transport
/// library captures the signals, stop all the tasks and signal the event with
/// the method Interrupted().
void createInfinitePublisher()
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);
  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  auto i = 0;
  bool exitLoop = false;
  while (!exitLoop)
  {
    EXPECT_TRUE(pub.Publish(msg));
    ++i;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    {
      std::lock_guard<std::mutex> lock(exitMutex);
      if (terminatePub)
        exitLoop = true;
    }
  }

  EXPECT_LT(i, 200);

  reset();
}

//////////////////////////////////////////////////
/// \brief Capture SIGINT and SIGTERM and flag that we want to exit.
void signal_handler(int _signal)
{
  std::lock_guard<std::mutex> lock(exitMutex);
  if (_signal == SIGINT || _signal == SIGTERM)
    terminatePub = true;
}

//////////////////////////////////////////////////
/// \brief Check that an external program can capture a SIGINT and terminate
/// the program without problems.
TEST(NodeTest, SigIntTermination)
{
  reset();

  // Install a signal handler for SIGINT.
  std::signal(SIGINT, signal_handler);

  auto thread = std::thread(createInfinitePublisher);

  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  std::raise(SIGINT);

  if (thread.joinable())
    thread.join();
}

//////////////////////////////////////////////////
/// \brief Check that an external program can capture a SIGTERM and terminate
/// the program without problems.
TEST(NodeTest, SigTermTermination)
{
  reset();

  // Install a signal handler for SIGTERM.
  std::signal(SIGTERM, signal_handler);

  auto thread = std::thread(createInfinitePublisher);

  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  std::raise(SIGTERM);

  if (thread.joinable())
    thread.join();
}

//////////////////////////////////////////////////
/// \brief Check that a message is not published if the type does not match
/// the type advertised.
TEST(NodeTest, PubSubWrongTypesOnPublish)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);
  msgs::Vector3d msgV;
  msgV.set_x(1);
  msgV.set_y(2);
  msgV.set_z(3);

  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  EXPECT_TRUE(node.Subscribe(g_topic, cb));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub.HasConnections(); });

  // Send a message with a wrong type.
  EXPECT_FALSE(pub.Publish(msgV));

  // Check that the message was not received.
  EXPECT_FALSE(cbExecuted);

  reset();

  // Publish a second message on topic.
  EXPECT_TRUE(pub.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the data was received.
  EXPECT_TRUE(cbExecuted);

  reset();
}

//////////////////////////////////////////////////
/// \brief Check that a message is not received if the callback does not use
/// the advertised types.
TEST(NodeTest, PubSubWrongTypesOnSubscription)
{
  reset();

  msgs::Vector3d msgV;
  msgV.set_x(1);
  msgV.set_y(2);
  msgV.set_z(3);

  transport::Node node;

  auto pub = node.Advertise<msgs::Vector3d>(g_topic);
  EXPECT_TRUE(pub);

  EXPECT_TRUE(node.Subscribe(g_topic, cb));

  // Wait some time before publishing.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // Send a message with a wrong type.
  EXPECT_TRUE(pub.Publish(msgV));

  // Check that the message was not received.
  EXPECT_FALSE(cbExecuted);

  reset();
}

//////////////////////////////////////////////////
/// \brief This test spawns two subscribers on the same topic. One of the
/// subscribers has a wrong callback (types in the callback does not match the
/// advertised type). Check that only the good callback is executed.
TEST(NodeTest, PubSubWrongTypesTwoSubscribers)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node1;
  transport::Node node2;

  auto pub1 = node1.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub1);

  // Good subscriber.
  EXPECT_TRUE(node1.Subscribe(g_topic, cb));

  // Bad subscriber: cbVector does not match the types advertised by node1.
  EXPECT_TRUE(node2.Subscribe(g_topic, cbVector));

  // Wait until the subscriber is connected.
  transport::waitUntil([&]{ return pub1.HasConnections(); });

  EXPECT_TRUE(pub1.Publish(msg));

  // Give some time to the subscribers.
  transport::waitUntil([&]{ return cbExecuted.load(); });

  // Check that the message was received by node1.
  EXPECT_TRUE(cbExecuted);

  // Check that the message was not received by node2.
  EXPECT_FALSE(cbVectorExecuted);

  reset();
}

//////////////////////////////////////////////////
/// \brief This test creates one publisher and one subscriber. The publisher
/// publishes at higher frequency than the rate set by the subscriber.
TEST(NodeTest, SubThrottled)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  transport::SubscribeOptions opts;
  opts.SetMsgsPerSec(1u);
  EXPECT_TRUE(node.Subscribe(g_topic, cb, opts));

  for (auto i = 0; i < 3; ++i)
  {
    // Should always be true, because this is unthrottled.
    EXPECT_TRUE(pub.ThrottledUpdateReady());
    EXPECT_TRUE(pub.Publish(msg));

    // Rate: 10 msgs/sec.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  // Node published 3 messages in ~0.3 sec. We should only receive 1 message.
  EXPECT_EQ(1, counter);

  reset();
}

//////////////////////////////////////////////////
/// \brief This test creates one publisher and one subscriber. The publisher
/// publishes at a throttled frequency .
TEST(NodeTest, PubThrottled)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;

  transport::AdvertiseMessageOptions opts;
  opts.SetMsgsPerSec(1u);
  auto pub = node.Advertise<msgs::Int32>(g_topic, opts);
  EXPECT_TRUE(pub);

  EXPECT_TRUE(node.Subscribe(g_topic, cb));

  // Should be true the first time
  EXPECT_TRUE(pub.ThrottledUpdateReady());
  for (auto i = 0; i < 3; ++i)
  {
    EXPECT_TRUE(pub.Publish(msg));
    // False afterwards, because targeting 1 msg/second.
    EXPECT_FALSE(pub.ThrottledUpdateReady());

    // Rate: 10 msgs/sec.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  // Node published 3 messages in ~0.3 sec. We should only receive 1 message.
  EXPECT_EQ(1, counter);

  reset();
}

//////////////////////////////////////////////////
/// \brief This test creates one local publisher and subscriber and
/// checks that no messages are received when using SetIgnoreLocalMessages
/// is set to true.
TEST(NodeTest, IgnoreLocalMessages)
{
  reset();

  msgs::Int32 msg;
  msg.set_data(data);

  transport::Node node;

  auto pub = node.Advertise<msgs::Int32>(g_topic);
  EXPECT_TRUE(pub);

  transport::SubscribeOptions opts;
  EXPECT_FALSE(opts.IgnoreLocalMessages());
  opts.SetIgnoreLocalMessages(true);
  EXPECT_TRUE(opts.IgnoreLocalMessages());
  EXPECT_TRUE(node.Subscribe(g_topic, cb, opts));

  // Should be true the first time
  for (auto i = 0; i < 3; ++i)
  {
    EXPECT_TRUE(pub.Publish(msg));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  // No messages should be received.
  EXPECT_EQ(0, counter);

  reset();
}

//////////////////////////////////////////////////
/// \brief This test spawns a service responser and a service requester. The
/// requester uses a wrong type for the request argument. The test should verify
/// that the service call does not succeed.
TEST(NodeTest, SrvRequestWrongReq)
{
  reset();

  msgs::Vector3d wrongReq;
  msgs::Int32 rep;
  bool result;
  unsigned int timeout = 1000;

  wrongReq.set_x(1);
  wrongReq.set_y(2);
  wrongReq.set_z(3);

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_topic, srvEcho));

  // Request an asynchronous service call with wrong type in the request.
  EXPECT_TRUE(node.Request(g_topic, wrongReq, response));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_FALSE(responseExecuted);

  // Request a synchronous service call with wrong type in the request.
  EXPECT_FALSE(node.Request(g_topic, wrongReq, timeout, rep, result));

  reset();
}

//////////////////////////////////////////////////
/// \brief This test spawns a service responser and a service requester. The
/// requester uses a wrong type for the response argument. The test should
/// verify that the service call does not succeed.
TEST(NodeTest, SrvRequestWrongRep)
{
  reset();

  msgs::Int32 req;
  msgs::Vector3d wrongRep;
  bool result;
  unsigned int timeout = 1000;

  req.set_data(data);

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_topic, srvEcho));

  // Request an asynchronous service call with wrong type in the response.
  EXPECT_TRUE(node.Request(g_topic, req, wrongResponse));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_FALSE(wrongResponseExecuted);

  // Request a synchronous service call with wrong type in the response.
  EXPECT_FALSE(node.Request(g_topic, req, timeout, wrongRep, result));

  reset();
}

//////////////////////////////////////////////////
/// \brief This test spawns a service that doesn't accept input parameters. The
/// service requester uses a wrong type for the response argument. The test
/// should verify that the service call does not succeed.
TEST(NodeTest, SrvWithoutInputRequestWrongRep)
{
  reset();

  msgs::Vector3d wrongRep;
  bool result;
  unsigned int timeout = 1000;

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_topic, srvWithoutInput));

  // Request an asynchronous service call with wrong type in the response.
  EXPECT_TRUE(node.Request(g_topic, wrongResponse));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_FALSE(wrongResponseExecuted);

  // Request a synchronous service call with wrong type in the response.
  EXPECT_FALSE(node.Request(g_topic, timeout, wrongRep, result));

  reset();
}

//////////////////////////////////////////////////
/// \brief This test spawns a service responser and two service requesters. The
/// service requesters use incorrect types in some of the requests. The test
/// should verify that a response is received only when the appropriate types
/// are used.
TEST(NodeTest, SrvTwoRequestsOneWrong)
{
  reset();

  msgs::Int32 req;
  msgs::Int32 goodRep;
  msgs::Vector3d badRep;
  bool result;
  unsigned int timeout = 1000;

  req.set_data(data);

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_topic, srvEcho));

  // Request service calls with wrong types in the response.
  EXPECT_FALSE(node.Request(g_topic, req, timeout, badRep, result));
  EXPECT_TRUE(node.Request(g_topic, req, wrongResponse));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_FALSE(wrongResponseExecuted);

  // Valid service requests.
  EXPECT_TRUE(node.Request(g_topic, req, timeout, goodRep, result));
  EXPECT_TRUE(node.Request(g_topic, req, response));
  transport::waitUntil([&]{ return responseExecuted.load(); });
  EXPECT_TRUE(responseExecuted);

  reset();
}

//////////////////////////////////////////////////
/// \brief This test spawns a service that doesn't accept input parameters. The
/// service requesters use incorrect types in some of the requests. The test
/// should verify that a response is received only when the appropriate types
/// are used.
TEST(NodeTest, SrvWithoutInputTwoRequestsOneWrong)
{
  reset();

  msgs::Int32 goodRep;
  msgs::Vector3d badRep;
  bool result;
  unsigned int timeout = 1000;

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_topic, srvWithoutInput));

  // Request service calls with wrong types in the response.
  EXPECT_FALSE(node.Request(g_topic, timeout, badRep, result));
  EXPECT_TRUE(node.Request(g_topic, wrongResponse));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_FALSE(wrongResponseExecuted);

  // Valid service requests.
  EXPECT_TRUE(node.Request(g_topic, timeout, goodRep, result));
  EXPECT_TRUE(node.Request(g_topic, response));
  transport::waitUntil([&]{ return responseExecuted.load(); });
  EXPECT_TRUE(responseExecuted);

  reset();
}

//////////////////////////////////////////////////
/// \brief This test creates two nodes and advertises some topics. The test
/// verifies that TopicList() returns the list of all the topics advertised.
TEST(NodeTest, TopicList)
{
  std::vector<std::string> topics;
  transport::Node node1;
  transport::Node node2;

  auto pub1 = node1.Advertise<msgs::Int32>("topic1");
  auto pub2 = node2.Advertise<msgs::Int32>("topic2");

  node1.TopicList(topics);
  EXPECT_EQ(topics.size(), 2u);
  topics.clear();

  auto start = std::chrono::steady_clock::now();
  node1.TopicList(topics);
  auto end = std::chrono::steady_clock::now();
  EXPECT_EQ(topics.size(), 2u);

  // The first TopicList() call might block if the discovery is still
  // initializing (it may happen if we run this test alone).
  // However, the second call should never block.
  auto elapsed = end - start;
  EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>
      (elapsed).count(), 2);
}

//////////////////////////////////////////////////
/// \brief This test creates two nodes and advertises some topics. The test
/// verifies that TopicList() returns the list of all the topics advertised.
/// Topic remapping is enabled.
TEST(NodeTest, TopicListRemap)
{
  std::vector<std::string> topics;
  transport::NodeOptions nodeOptions;
  nodeOptions.AddTopicRemap(g_topic, g_topic_remap);
  transport::Node node(nodeOptions);

  auto pub = node.Advertise<msgs::Int32>(g_topic);

  node.TopicList(topics);
  ASSERT_EQ(1u, topics.size());

  // The topic advertised should be remapped.
  EXPECT_EQ(g_topic_remap, topics.at(0));
}

//////////////////////////////////////////////////
/// \brief This test creates a node that subscribes to a topic without any
/// publisher. The test verifies that TopicList() includes topics that are
/// only subscribed within this process.
TEST(NodeTest, TopicListSubscriberOnly)
{
  std::vector<std::string> topics;
  transport::Node node;

  EXPECT_TRUE(node.Subscribe(g_topic, cb));

  node.TopicList(topics);
  ASSERT_EQ(1u, topics.size());
  EXPECT_EQ(g_topic, topics.at(0));

  // After unsubscribing, the topic should not be listed anymore.
  EXPECT_TRUE(node.Unsubscribe(g_topic));
  topics.clear();
  node.TopicList(topics);
  EXPECT_TRUE(topics.empty());
}

//////////////////////////////////////////////////
/// \brief This test creates a node that subscribes to a topic without any
/// publisher. The test verifies that TopicInfo() includes the subscribers
/// from this process.
TEST(NodeTest, TopicInfoSubscriberOnly)
{
  transport::Node node;

  EXPECT_TRUE(node.Subscribe(g_topic, cb));

  std::vector<transport::MessagePublisher> publishers;
  std::vector<transport::MessagePublisher> subscribers;
  EXPECT_TRUE(node.TopicInfo(g_topic, publishers, subscribers));
  EXPECT_EQ(publishers.size(), 0u);
  ASSERT_EQ(subscribers.size(), 1u);
  EXPECT_EQ(subscribers.front().MsgTypeName(), "gz.msgs.Int32");
}

//////////////////////////////////////////////////
/// \brief This test creates multiple nodes that publish and subscribe to
/// different topics. The test verifies that AllTopicInfo() returns publisher
/// and subscriber information for all the topics.
TEST(NodeTest, AllTopicInfo)
{
  transport::Node node1;
  transport::Node node2;
  transport::Node node3;
  transport::Node node4;

  auto pub1 = node1.Advertise<msgs::Int32>("/topic1");
  auto pub2 = node2.Advertise<msgs::Int32>("/topic2");
  EXPECT_TRUE(node2.Subscribe("/topic1", cb));
  EXPECT_TRUE(node3.Subscribe("/topic3", cb2));

  std::vector<transport::TopicInfo> topicInfo;
  EXPECT_TRUE(node4.AllTopicInfo(topicInfo));
  ASSERT_EQ(topicInfo.size(), 3u);

  auto findTopic = [&topicInfo](const std::string &_topicname)
  {
    return std::find_if(topicInfo.begin(), topicInfo.end(),
        [&_topicname](const transport::TopicInfo &_info)
        {
          return _info.topicName == _topicname;
        });
  };

  auto topic1 = findTopic("/topic1");
  ASSERT_NE(topic1, topicInfo.end());
  EXPECT_EQ(topic1->publishers.size(), 1u);
  EXPECT_EQ(topic1->subscribers.size(), 1u);

  auto topic2 = findTopic("/topic2");
  ASSERT_NE(topic2, topicInfo.end());
  EXPECT_EQ(topic2->publishers.size(), 1u);
  EXPECT_EQ(topic2->subscribers.size(), 0u);

  auto topic3 = findTopic("/topic3");
  ASSERT_NE(topic3, topicInfo.end());
  EXPECT_EQ(topic3->publishers.size(), 0u);
  EXPECT_EQ(topic3->subscribers.size(), 1u);
}

//////////////////////////////////////////////////
/// \brief This test creates two nodes and advertises some services. The test
/// verifies that ServiceList() returns the list of all the services advertised.
TEST(NodeTest, ServiceList)
{
  std::vector<std::string> services;
  transport::Node node;

  node.Advertise(g_topic, srvEcho);

  node.ServiceList(services);
  EXPECT_EQ(services.size(), 1u);
  services.clear();

  auto start = std::chrono::steady_clock::now();
  node.ServiceList(services);
  auto end = std::chrono::steady_clock::now();
  EXPECT_EQ(services.size(), 1u);

  // The first TopicList() call might block if the discovery is still
  // initializing (it may happen if we run this test alone).
  // However, the second call should never block.
  auto elapsed = end - start;
  EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>
      (elapsed).count(), 2);
}

//////////////////////////////////////////////////
/// \brief This test creates two nodes and advertises some services. The test
/// verifies that ServiceList() returns the list of all the services advertised.
/// Topic remapping is enabled.
TEST(NodeTest, ServiceListRemap)
{
  std::vector<std::string> services;
  transport::NodeOptions nodeOptions;
  nodeOptions.AddTopicRemap(g_topic, g_topic_remap);
  transport::Node node(nodeOptions);

  node.Advertise(g_topic, srvEcho);

  node.ServiceList(services);
  ASSERT_EQ(1u, services.size());
  EXPECT_EQ(g_topic_remap, services.at(0));
}

//////////////////////////////////////////////////
/// \brief Check bad topic remap use cases.
TEST(NodeTest, WrongTopicRemap)
{
  transport::NodeOptions nodeOptions;

  // Invalid topics.
  EXPECT_FALSE(nodeOptions.AddTopicRemap("  ", g_topic_remap));
  EXPECT_FALSE(nodeOptions.AddTopicRemap(g_topic, "  "));

  // Repeated topic.
  EXPECT_TRUE(nodeOptions.AddTopicRemap(g_topic, g_topic_remap));
  EXPECT_FALSE(nodeOptions.AddTopicRemap(g_topic, g_topic_remap));
}

/////////////////////////////////////////////////
/// \brief Check the high water mark of the receiving message buffer.
TEST(NodeTest, RcvHwm)
{
  // RcvHwm is only applicable to ZeroMQ backend.
  // For Zenoh, the function returns -1 since ZMQ sockets don't exist.
  if (transport::NodeShared::Instance()->GzImplementation() == "zeromq")
    EXPECT_EQ(transport::kDefaultRcvHwm, transport::rcvHwm());
  else
    EXPECT_EQ(-1, transport::rcvHwm());
}

//////////////////////////////////////////////////
/// \brief Check the high water mark of the sending message buffer.
TEST(NodeTest, SndHwm)
{
  // SndHwm is only applicable to ZeroMQ backend.
  // For Zenoh, the function returns -1 since ZMQ sockets don't exist.
  if (transport::NodeShared::Instance()->GzImplementation() == "zeromq")
    EXPECT_EQ(transport::kDefaultSndHwm, transport::sndHwm());
  else
    EXPECT_EQ(-1, transport::sndHwm());
}

//////////////////////////////////////////////////
/// \brief Check the default local queue capacity.
TEST(NodeTest, LocalHwm)
{
  // LocalHwm is applicable to all backends.
  EXPECT_EQ(transport::kDefaultLocalHwm, transport::localHwm());
}

//////////////////////////////////////////////////
/// \brief Check that we destruct a Node object before a Node::Publisher.
TEST(NodePubTest, DestructionOrder)
{
  transport::Node::Publisher pub;

  {
    transport::Node node;
    pub = node.Advertise<msgs::Vector3d>(g_topic);
  }
}

//////////////////////////////////////////////////
/// \brief Test topic statistics with no statistics available.
TEST(NodeTest, statistics)
{
  transport::Node node;
  EXPECT_TRUE(node.EnableStats("/test", true));
  EXPECT_EQ(std::nullopt, node.TopicStats("/test"));
}

//////////////////////////////////////////////////
/// \brief Test adding and querying relays
TEST(NodeTest, relay) {
  transport::Node node;

  // Make sure the relay we're about to add hasn't already been configured.
  const std::vector<std::string> relaysBeforeAdd = node.GlobalRelays();
  {
    auto relaysBeforeIt = std::find_if(
        relaysBeforeAdd.cbegin(), relaysBeforeAdd.cend(),
        [](const std::string &relay) { return relay == "127.0.0.123"; });
    ASSERT_EQ(relaysBeforeIt, relaysBeforeAdd.cend());
  }
  node.AddGlobalRelay("127.0.0.123");

  const std::vector<std::string> relaysAfterAdd = node.GlobalRelays();
  {
    EXPECT_EQ(relaysAfterAdd.size(), relaysBeforeAdd.size() + 1);
    auto relayIt = std::find_if(
        relaysAfterAdd.cbegin(), relaysAfterAdd.cend(),
        [](const std::string &relay) { return relay == "127.0.0.123"; });
    EXPECT_NE(relayIt, relaysAfterAdd.cend());
  }
}

//////////////////////////////////////////////////
int main(int argc, char **argv)
{
  // Get a random partition name.
  partition = testing::getRandomNumber();
  g_FQNPartition = std::string("/") + partition;

  // Set the partition name for this process.
  gz::utils::setenv("GZ_PARTITION", partition);

  // Enable verbose mode.
  gz::utils::setenv("GZ_VERBOSE", "1");

  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
