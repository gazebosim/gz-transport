/*
 * Copyright (C) 2017 Open Source Robotics Foundation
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

#include <google/protobuf/descriptor.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/dynamic_message.h>
#include <google/protobuf/text_format.h>
#include "gtest/gtest.h"
#include <gz/msgs/any.pb.h>
#include <gz/msgs/boolean.pb.h>
#include <gz/msgs/convert/StdTypes.hh>
#include <gz/msgs/discovery.pb.h>
#include <gz/msgs/double.pb.h>
#include <gz/msgs/duration.pb.h>
#include <gz/msgs/empty.pb.h>
#include <gz/msgs/float.pb.h>
#include <gz/msgs/image.pb.h>
#include <gz/msgs/int32.pb.h>
#include <gz/msgs/param.pb.h>
#include <gz/msgs/pose.pb.h>
#include <gz/msgs/stringmsg.pb.h>
#include <gz/msgs/time.pb.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <string>
#include <iostream>
#include <iterator>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#include "gz.hh"
#include "gz/transport/Node.hh"
#include "gz/transport/WaitHelpers.hh"

#include <gz/utils/Environment.hh>

#include "test_utils.hh"

using namespace gz;

// Global constants.
static const std::string g_topic   = "/topic"; // NOLINT(*)
static const std::string g_service = "/echo"; // NOLINT(*)
static const std::string g_intType = "gz_msgs.Int32"; // NOLINT(*)
static const std::string g_reqData = "data: 10"; // NOLINT(*)

// Global variables.
static std::string     g_partition; // NOLINT(*)
static std::streambuf *g_stdOutFile;
static std::streambuf *g_stdErrFile;
static int             g_onewayData = 0;
static int             g_echoTopicCount = 0;

// \brief Redirect stdout and stderr to streams.
void redirectIO(std::stringstream &_stdOutBuffer,
                std::stringstream &_stdErrBuffer)
{
  g_stdOutFile = std::cout.rdbuf(_stdOutBuffer.rdbuf());
  g_stdErrFile = std::cerr.rdbuf(_stdErrBuffer.rdbuf());
}

// \brief Clear all streams (including state flags).
void clearIOStreams(std::stringstream &_stdOutBuffer,
                    std::stringstream &_stdErrBuffer)
{
  _stdOutBuffer.str("");
  _stdOutBuffer.clear();
  _stdErrBuffer.str("");
  _stdErrBuffer.clear();
}

/// \brief Restore stdout and stderr redirections.
void restoreIO()
{
  std::cout.rdbuf(g_stdOutFile);
  std::cerr.rdbuf(g_stdErrFile);
}

/// \brief Provide a service.
bool srvEchoFail(const msgs::Int32 &_req, msgs::Int32 &_rep)
{
  _rep.set_data(_req.data());
  return false;
}

/// \brief Provide a service.
bool srvEchoOk(const msgs::Int32 &_req, msgs::Int32 &_rep)
{
  _rep.set_data(_req.data());
  return true;
}

/// \brief Provide a StringMsg echo service
bool srvEchoStringOk(const msgs::StringMsg &_req, msgs::StringMsg &_rep)
{
  _rep.set_data(_req.data());
  return true;
}

/// \brief Provide a one-way service.
void srvOnewayInt(const msgs::Int32 &_req)
{
  g_onewayData = _req.data();
}

/// \brief Provide a one-way service with a different request type.
void srvOnewayString(const msgs::StringMsg &)
{
}

//////////////////////////////////////////////////
/// \brief Check cmdTopicInfo running the advertiser on a the same process.
TEST(gzTest, cmdTopicInfo)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  transport::Node node;

  // A null topic name should generate an error message.
  cmdTopicInfo(nullptr);
  EXPECT_EQ(stdErrBuffer.str(), "Invalid topic. Topic must not be empty.\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // A topic without advertisers should show an empty list of publishers.
  cmdTopicInfo(g_topic.c_str());
  EXPECT_TRUE(stdOutBuffer.str().find("No publishers on topic [/topic]\n") !=
    std::string::npos);
  EXPECT_TRUE(stdOutBuffer.str().find("No subscribers on topic [/topic]\n") !=
    std::string::npos);
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check cmdServiceInfo running the advertiser on a the same process.
TEST(gzTest, cmdServiceInfo)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  transport::Node node;

  // A null service name should generate an error message.
  cmdServiceInfo(nullptr);
  EXPECT_EQ(stdErrBuffer.str(),
    "Invalid service. Service must not be empty.\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // A service without advertisers should show no service providers.
  cmdServiceInfo(g_service.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "No service providers on service [/echo]\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check cmdTopicPub running the advertiser on a the same process.
TEST(gzTest, cmdTopicPub)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  transport::Node node;

  // A null topic name should generate an error message.
  cmdTopicPub(nullptr, g_intType.c_str(), g_reqData.c_str());
  EXPECT_EQ(stdErrBuffer.str(), "Topic name is null\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // A null msgType name should generate an error message.
  cmdTopicPub(g_topic.c_str(), nullptr, g_reqData.c_str());
  EXPECT_EQ(stdErrBuffer.str(), "Message type is null\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // Null data should generate an error message.
  cmdTopicPub(g_topic.c_str(), g_intType.c_str(), nullptr);
  EXPECT_EQ(stdErrBuffer.str(), "Message data is null\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check cmdServiceReq running the advertiser on a the same process.
TEST(gzTest, cmdServiceReq)
{
  std::stringstream  stdOutBuffer;
  std::stringstream  stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  const std::string kUnknownType = "_unknown_type_";
  const int         kTimeout     = 10;

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_service, srvEchoFail));

  msgs::Int32 msg;
  msg.set_data(10);

  // A null service name should generate an error message.
  cmdServiceReq(nullptr, g_intType.c_str(), g_intType.c_str(),
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdErrBuffer.str(), "Service name is null\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // Null data should generate an error message.
  cmdServiceReq(g_service.c_str(), g_intType.c_str(),
    g_intType.c_str(), kTimeout, nullptr);
  EXPECT_EQ(stdErrBuffer.str(), "Request data is null\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // It's not possible to request a service using a request parameter that is
  // not part of Gazebo Messages.
  cmdServiceReq(g_service.c_str(), kUnknownType.c_str(),
    g_intType.c_str(), kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdErrBuffer.str(),
    "Unable to create request of type[_unknown_type_] with data[data: 10].\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // It's not possible to request a service using a response type that is not
  // part of Gazebo Messages.
  cmdServiceReq(g_service.c_str(), g_intType.c_str(),
    kUnknownType.c_str(), kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdErrBuffer.str(),
    "Unable to create response of type[_unknown_type_].\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // The service request is valid, received and containing a "false" result.
  cmdServiceReq(g_service.c_str(), g_intType.c_str(),
    g_intType.c_str(), kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "Service call failed\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // The service request is valid but will expire because there's no service
  // available.
  cmdServiceReq("_unknown_service_", g_intType.c_str(),
    g_intType.c_str(), kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdErrBuffer.str(), "Service call timed out\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check cmdServiceReq with type resolution
TEST(gzTest, cmdServiceReqInferTypes)
{
  std::stringstream  stdOutBuffer;
  std::stringstream  stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  const std::string kUnknownType = "_unknown_type_";
  const int         kTimeout     = 10;
  const int         value        = 10;
  const std::string value_s      = std::to_string(value);

  transport::Node node;
  EXPECT_TRUE(node.Advertise(g_service, srvEchoOk));

  msgs::Int32 msg;
  msg.set_data(value);

  // A null service request type should be automatically inferred. In
  // verbose mode the inferred type is reported on stderr.
  cmdServiceReq(g_service.c_str(), nullptr, g_intType.c_str(),
    kTimeout, g_reqData.c_str(), 1);
  EXPECT_EQ(stdOutBuffer.str(), "data: " + value_s + "\n\n");
  EXPECT_EQ(stdErrBuffer.str(), "Inferred types: request=gz.msgs.Int32\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // A null service response type should be automatically inferred
  cmdServiceReq(g_service.c_str(), g_intType.c_str(), nullptr,
    kTimeout, g_reqData.c_str(), 1);
  EXPECT_EQ(stdOutBuffer.str(), "data: " + value_s + "\n\n");
  EXPECT_EQ(stdErrBuffer.str(), "Inferred types: response=gz.msgs.Int32\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  cmdServiceReq(g_service.c_str(), nullptr, nullptr,
    kTimeout, g_reqData.c_str(), 1);
  EXPECT_EQ(stdOutBuffer.str(), "data: " + value_s + "\n\n");
  EXPECT_EQ(stdErrBuffer.str(),
    "Inferred types: request=gz.msgs.Int32, response=gz.msgs.Int32\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // Without verbose mode the inference is silent.
  cmdServiceReq(g_service.c_str(), nullptr, nullptr,
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "data: " + value_s + "\n\n");
  EXPECT_EQ(stdErrBuffer.str(), "");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check cmdServiceReq with type resolution and no service providers
TEST(gzTest, cmdServiceReqNoProviders)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  const int kTimeout = 100;

  // The types cannot be resolved because nobody advertises the service.
  cmdServiceReq("/unadvertised", nullptr, nullptr,
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "");
  EXPECT_EQ(stdErrBuffer.str(),
    "No service providers on service [/unadvertised] after waiting 100 ms.\n"
    "Use --reqtype and --reptype to request without discovery.\n");

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check cmdServiceReq with type resolution and an invalid service
/// name.
TEST(gzTest, cmdServiceReqInvalidService)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  const int kTimeout = 10;

  // The types cannot be resolved because the service name is not valid.
  cmdServiceReq("invalid service", nullptr, nullptr,
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "");
  EXPECT_EQ(stdErrBuffer.str(),
    "Service [invalid service] is not valid.\n");

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check that an explicit "gz.msgs.Empty" response type (what the
/// --oneway flag maps to) disambiguates between a two-way and a one-way
/// provider on the same service.
TEST(gzTest, cmdServiceReqOnewayDisambiguation)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  const int kTimeout = 10;
  const std::string service = "/mixed_echo";
  g_onewayData = 0;

  transport::Node node1;
  transport::Node node2;

  EXPECT_TRUE(node1.Advertise(service, srvEchoOk));
  EXPECT_TRUE(node2.Advertise(service, srvOnewayInt));

  // Without any explicit type the service is ambiguous. One of the
  // providers is one-way, so --oneway is suggested.
  cmdServiceReq(service.c_str(), nullptr, nullptr,
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "");
  EXPECT_EQ(stdErrBuffer.str(),
      "Ambiguous service types for service [/mixed_echo]:\n"
      "  request=gz.msgs.Int32, response=gz.msgs.Int32\n"
      "  request=gz.msgs.Int32, response=gz.msgs.Empty\n"
      "Use --reqtype and --reptype to specify explicitly.\n"
      "Use --oneway to select the one-way provider.\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // An explicit "gz.msgs.Empty" response type resolves the request type
  // (all the providers agree on it) and reaches the one-way provider.
  cmdServiceReq(service.c_str(), nullptr, "gz.msgs.Empty",
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "");
  EXPECT_EQ(stdErrBuffer.str(), "");
  EXPECT_EQ(10, g_onewayData);
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // An explicit two-way response type selects the two-way provider.
  cmdServiceReq(service.c_str(), nullptr, "gz.msgs.Int32",
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "data: 10\n\n");
  EXPECT_EQ(stdErrBuffer.str(), "");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // The underscore spelling of a type is normalized, so it selects the
  // one-way provider just like the canonical spelling does.
  g_onewayData = 0;
  cmdServiceReq(service.c_str(), nullptr, "gz_msgs.Empty",
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "");
  EXPECT_EQ(stdErrBuffer.str(), "");
  EXPECT_EQ(10, g_onewayData);

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check that a one-way request with an inferred type is reported,
/// rather than silently dropped, when no provider offers the requested
/// types, while explicit types remain best effort.
TEST(gzTest, cmdServiceReqOnewayNoCompatibleProvider)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  const int kTimeout = 10;
  const std::string service = "/twoway_only";

  // The only provider is two-way.
  transport::Node node;
  EXPECT_TRUE(node.Advertise(service, srvEchoOk));

  // Asking for a one-way request cannot be served by it. The request type
  // is inferred, so the resolver reports the incompatibility.
  cmdServiceReq(service.c_str(), nullptr, "gz.msgs.Empty",
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "");
  EXPECT_EQ(stdErrBuffer.str(),
      "No provider on service [/twoway_only] offers "
      "response type [gz.msgs.Empty].\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  // With both types given explicitly discovery is not consulted: the
  // request is sent best effort and nothing is reported.
  cmdServiceReq(service.c_str(), "gz.msgs.Int32", "gz.msgs.Empty",
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "");
  EXPECT_EQ(stdErrBuffer.str(), "");

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check that --oneway is not suggested when the response type is
/// already explicit and the request type is the ambiguous one.
TEST(gzTest, cmdServiceReqOnewayAmbiguousRequest)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  const int kTimeout = 10;
  const std::string service = "/oneway_ambiguous";

  transport::Node node1;
  transport::Node node2;

  // Two one-way providers that disagree on the request type.
  EXPECT_TRUE(node1.Advertise(service, srvOnewayInt));
  EXPECT_TRUE(node2.Advertise(service, srvOnewayString));

  cmdServiceReq(service.c_str(), nullptr, "gz.msgs.Empty",
    kTimeout, g_reqData.c_str());
  EXPECT_EQ(stdOutBuffer.str(), "");
  EXPECT_EQ(stdErrBuffer.str(),
      "Ambiguous service types for service [/oneway_ambiguous]:\n"
      "  request=gz.msgs.Int32, response=gz.msgs.Empty\n"
      "  request=gz.msgs.StringMsg, response=gz.msgs.Empty\n"
      "Use --reqtype and --reptype to specify explicitly.\n");

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check cmdServiceReq with ambiguous types
TEST(gzTest, cmdServiceReqAmbiguousTypes)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  const int kTimeout = 10;
  const std::string service = "/ambiguous_echo";

  transport::Node node1;
  transport::Node node2;
  transport::Node node3;

  // node3 repeats node1's types: the error should list each distinct
  // request/response pair only once.
  EXPECT_TRUE(node1.Advertise(service, srvEchoOk));
  EXPECT_TRUE(node2.Advertise(service, srvEchoStringOk));
  EXPECT_TRUE(node3.Advertise(service, srvEchoOk));

  cmdServiceReq(service.c_str(), nullptr, nullptr,
      kTimeout, g_reqData.c_str());

  EXPECT_EQ(stdOutBuffer.str(), "");
  EXPECT_EQ(stdErrBuffer.str(),
      "Ambiguous service types for service [/ambiguous_echo]:\n"
      "  request=gz.msgs.Int32, response=gz.msgs.Int32\n"
      "  request=gz.msgs.StringMsg, response=gz.msgs.StringMsg\n"
      "Use --reqtype and --reptype to specify explicitly.\n");
  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Check cmdTopicEcho running the advertiser on a the same process.
TEST(gzTest, cmdTopicEcho)
{
  std::stringstream  stdOutBuffer;
  std::stringstream  stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  const std::string kInvalidTopic = "/";
  transport::Node node;

  // Requesting a null topic should trigger an error message.
  cmdTopicEcho(nullptr, 10.00, 0, MsgOutputFormat::kDefault);
  EXPECT_EQ(stdErrBuffer.str(), "Invalid topic. Topic must not be empty.\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  cmdTopicEcho(kInvalidTopic.c_str(), 5.00, 0, MsgOutputFormat::kDefault);
  EXPECT_EQ(stdErrBuffer.str(), "Topic [/] is not valid.\n");
  clearIOStreams(stdOutBuffer, stdErrBuffer);

  restoreIO();
}

/////////////////////////////////////////////////
TEST(gzTest, cmdTopicEchoOutputFormats)
{
  std::stringstream  stdOutBuffer;
  std::stringstream  stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  transport::Node node;
  gz::msgs::Int32 msg;
  msg.set_data(5);

  clearIOStreams(stdOutBuffer, stdErrBuffer);

  auto getSubscriberOutput = [&](MsgOutputFormat _outputFormat)
  {
    cmdTopicEcho(g_topic.c_str(), 3.00, 1, _outputFormat);
    return stdOutBuffer.str();
  };

  auto defaultOutput = std::async(std::launch::async, getSubscriberOutput,
                                  MsgOutputFormat::kDefault);

  std::string str;
  ASSERT_TRUE(google::protobuf::TextFormat::PrintToString(msg, &str));
  cmdTopicPub(g_topic.c_str(), g_intType.c_str(), str.c_str());
  EXPECT_EQ("data: 5\n\n", defaultOutput.get());

  clearIOStreams(stdOutBuffer, stdErrBuffer);

  auto jsonOutput = std::async(std::launch::async, getSubscriberOutput,
                               MsgOutputFormat::kJSON);

  msg.set_data(10);
  ASSERT_TRUE(google::protobuf::TextFormat::PrintToString(msg, &str));
  cmdTopicPub(g_topic.c_str(), g_intType.c_str(), str.c_str());
  EXPECT_EQ("{\"data\":10}\n", jsonOutput.get());

  clearIOStreams(stdOutBuffer, stdErrBuffer);

  restoreIO();
}

//////////////////////////////////////////////////
namespace
{
/// \brief An Int32 message with header.stamp set.
/// \param[in] _sec Stamp seconds.
/// \param[in] _nsec Stamp nanoseconds.
/// \return Message with header.stamp populated.
msgs::Int32 stamped(int64_t _sec, int32_t _nsec)
{
  msgs::Int32 msg;
  msg.mutable_header()->mutable_stamp()->set_sec(_sec);
  msg.mutable_header()->mutable_stamp()->set_nsec(_nsec);
  return msg;
}

/// \brief Message types built at runtime in their own descriptor pool, as
/// dynamically loaded types are, plus variants with malformed headers.
class RuntimeTypes
{
  /// \brief Constructor.
  /// \param[in] _secType Field type used for gz.msgs.Time.sec.
  public: explicit RuntimeTypes(const std::string &_secType = "TYPE_INT64")
  {
    std::string gzProto = R"(
      name: "runtime_gz.proto" package: "gz.msgs" syntax: "proto3"
      message_type { name: "Time"
        field { name: "sec" number: 1 label: LABEL_OPTIONAL type: SEC_TYPE }
        field { name: "nsec" number: 2 label: LABEL_OPTIONAL type: TYPE_INT32 }
      }
      message_type { name: "Header"
        field { name: "stamp" number: 1 label: LABEL_OPTIONAL
                type: TYPE_MESSAGE type_name: ".gz.msgs.Time" }
      })";
    gzProto.replace(gzProto.find("SEC_TYPE"), 8, _secType);
    const std::string testProto = R"(
      name: "runtime_test.proto" package: "test" syntax: "proto3"
      dependency: "runtime_gz.proto"
      message_type { name: "Sensor"
        field { name: "header" number: 1 label: LABEL_OPTIONAL
                type: TYPE_MESSAGE type_name: ".gz.msgs.Header" }
      }
      message_type { name: "NoHeader"
        field { name: "data" number: 1 label: LABEL_OPTIONAL type: TYPE_INT32 }
      }
      message_type { name: "ScalarHeader"
        field { name: "header" number: 1 label: LABEL_OPTIONAL
                type: TYPE_INT32 }
      }
      message_type { name: "RepeatedHeader"
        field { name: "header" number: 1 label: LABEL_REPEATED
                type: TYPE_MESSAGE type_name: ".gz.msgs.Header" }
      }
      message_type { name: "OtherHeader"
        field { name: "stamp" number: 1 label: LABEL_OPTIONAL
                type: TYPE_MESSAGE type_name: ".gz.msgs.Time" }
      }
      message_type { name: "WrongHeader"
        field { name: "header" number: 1 label: LABEL_OPTIONAL
                type: TYPE_MESSAGE type_name: ".test.OtherHeader" }
      })";
    for (const auto &text : {gzProto, testProto})
    {
      google::protobuf::FileDescriptorProto file;
      EXPECT_TRUE(google::protobuf::TextFormat::ParseFromString(text, &file));
      EXPECT_NE(nullptr, this->pool.BuildFile(file));
    }
  }

  /// \brief Parse the serialized form of a message as another type.
  /// \param[in] _type Full name of the runtime type.
  /// \param[in] _msg Message to reinterpret.
  /// \return The parsed message.
  public: std::unique_ptr<transport::ProtoMsg> Parse(
      const std::string &_type, const transport::ProtoMsg &_msg)
  {
    const auto *desc = this->pool.FindMessageTypeByName(_type);
    EXPECT_NE(nullptr, desc) << _type;
    std::unique_ptr<transport::ProtoMsg> msg(
        this->factory.GetPrototype(desc)->New());
    EXPECT_TRUE(msg->ParseFromString(_msg.SerializeAsString()));
    EXPECT_NE(msg->GetDescriptor()->file()->pool(),
              msgs::Int32::descriptor()->file()->pool());
    return msg;
  }

  /// \brief Pool holding the runtime types.
  private: google::protobuf::DescriptorPool pool;

  /// \brief Factory for messages of the runtime types.
  private: google::protobuf::DynamicMessageFactory factory{&pool};
};
}  // namespace

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyHeaderTime)
{
  std::ostringstream out, err;
  auto receive = transport::topicFrequencyCallback(true, out, err);

  // Zero is a valid first stamp. Ten intervals need eleven samples.
  for (int i = 0; i < 10; ++i)
    receive(stamped(0, i * 10000000));
  EXPECT_TRUE(out.str().empty());
  receive(stamped(0, 100000000));
  EXPECT_NE(std::string::npos, out.str().find("time source: header.stamp\n"));
  EXPECT_NE(std::string::npos, out.str().find(
      "average rate: 100\nmin: 0.01s max: 0.01s std dev: 0s window: 10\n"));

  // The last stamp starts the next window. Alternate 10 and 30 ms gaps.
  out.str("");
  int32_t nsec = 100000000;
  for (int i = 1; i <= 10; ++i)
    receive(stamped(0, nsec += (i % 2 ? 10000000 : 30000000)));
  EXPECT_NE(std::string::npos, out.str().find(
      "average rate: 50\nmin: 0.01s max: 0.03s std dev: 0.01s window: 10\n"));
  EXPECT_TRUE(err.str().empty());
}

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyAcrossZero)
{
  std::ostringstream out, err;
  auto receive = transport::topicFrequencyCallback(true, out, err);
  // Use Gazebo's own encoding. For -50 ms, Set gives (0, -50000000).
  for (int i = -5; i <= 5; ++i)
  {
    msgs::Int32 msg;
    msgs::Set(msg.mutable_header()->mutable_stamp(),
              std::chrono::milliseconds(i * 10));
    receive(msg);
  }
  EXPECT_TRUE(err.str().empty()) << err.str();
  EXPECT_NE(std::string::npos, out.str().find(
      "average rate: 100\nmin: 0.01s max: 0.01s std dev: 0s window: 10\n"));
}

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyStampRange)
{
  std::ostringstream out, err;
  auto receive = transport::topicFrequencyCallback(true, out, err);

  // INT64_MIN and INT64_MIN + 1, using the two encodings of negative time.
  receive(stamped(-9223372037, 145224192));
  receive(stamped(-9223372036, -854775807));
  // Cross a gap wider than INT64_MAX nanoseconds and finish at INT64_MAX.
  receive(stamped(-5000000000, 0));
  for (int64_t sec = 5000000000; sec < 5000000007; ++sec)
    receive(stamped(sec, 0));
  receive(stamped(9223372036, 854775807));
  EXPECT_NE(std::string::npos, out.str().find("min: 1e-09s max: 1e+10s"));
  EXPECT_TRUE(err.str().empty());
}

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyArrivalTime)
{
  std::ostringstream out, err;
  auto receive = transport::topicFrequencyCallback(false, out, err);

  // Arrival time samples eleven messages and reports on the twelfth.
  for (int report = 0; report < 2; ++report)
  {
    out.str("");
    for (int i = 0; i < 11; ++i)
    {
      receive(msgs::Empty());
      EXPECT_TRUE(out.str().empty());
    }
    receive(msgs::Empty());
    EXPECT_NE(std::string::npos, out.str().find("window: 10\n"));
    EXPECT_EQ(std::string::npos, out.str().find("time source"));
  }
  EXPECT_TRUE(err.str().empty());
}

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyReport)
{
  // Arrival intervals can be zero on a coarse clock or negative after a
  // clock step. min and max must come from the samples themselves.
  const std::vector<std::pair<int64_t, std::string>> cases = {
    {0, "average rate: inf\nmin: 0s max: 0s std dev: 0s window: 10\n"},
    {-1000000,
     "average rate: -1000\nmin: -0.001s max: -0.001s std dev: 0s window: 10\n"},
    {10000000,
     "average rate: 100\nmin: 0.01s max: 0.01s std dev: 0s window: 10\n"},
  };
  for (const auto &[step, expected] : cases)
  {
    transport::FrequencySamples samples;
    for (size_t i = 0; i < samples.size(); ++i)
      samples[i] = 1700000000000000000 + static_cast<int64_t>(i) * step;
    std::ostringstream out;
    transport::printFrequencyReport(samples, false, out);
    EXPECT_NE(std::string::npos, out.str().find(expected)) << out.str();
  }
}

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyClockStep)
{
  // A clock adjustment can put the last arrival back at the first.
  // A running average of the intervals can leave a rounding residual.
  transport::FrequencySamples samples{};
  for (size_t i = 1; i + 1 < samples.size(); ++i)
    samples[i] = static_cast<int64_t>(i) * 1000000;
  std::ostringstream out;
  transport::printFrequencyReport(samples, false, out);
  EXPECT_NE(std::string::npos, out.str().find(
      "average rate: inf\n"
      "min: -0.009s max: 0.001s std dev: 0.003s window: 10\n"))
      << out.str();
}

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyDynamicMessage)
{
  RuntimeTypes types;
  std::ostringstream out, err;
  auto receive = transport::topicFrequencyCallback(true, out, err);

  // Cross a second boundary at a large epoch, 8 us apart. Converting to
  // floating-point seconds before subtracting would lose this precision.
  for (int i = -5; i <= 5; ++i)
  {
    receive(*types.Parse("test.Sensor", i < 0 ?
        stamped(1999999999, 1000000000 + i * 8000) :
        stamped(2000000000, i * 8000)));
  }
  EXPECT_NE(std::string::npos, out.str().find("average rate: 125000\n"
      "min: 8e-06s max: 8e-06s std dev: 0s window: 10\n"));
  EXPECT_TRUE(err.str().empty());
}

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyRestart)
{
  // Backwards time jumps start a new window from the new stamp.
  for (int32_t restart : {80000000, 0})
  {
    SCOPED_TRACE(restart);
    std::ostringstream out, err;
    auto receive = transport::topicFrequencyCallback(true, out, err);
    for (int i = 0; i < 10; ++i)
      receive(stamped(0, i * 10000000));
    for (int i = 0; i <= 10; ++i)
    {
      EXPECT_TRUE(out.str().empty());
      receive(stamped(0, restart + i * 20000000));
    }
    EXPECT_NE(std::string::npos, out.str().find("average rate: 50\n"));
    const std::string warning = "Decreasing header.stamp on "
        "gz.msgs.Int32. Restarting frequency window.\n";
    EXPECT_EQ(warning, err.str());

    // A rewind right after a report also restarts, without a new warning.
    out.str("");
    for (int i = 0; i <= 10; ++i)
    {
      EXPECT_TRUE(out.str().empty());
      receive(stamped(0, i * 25000000));
    }
    EXPECT_NE(std::string::npos, out.str().find("average rate: 40\n"));
    EXPECT_EQ(warning, err.str());
  }

  // A rewind followed by a duplicate of the new start stamp keeps the window.
  {
    std::ostringstream out, err;
    auto receive = transport::topicFrequencyCallback(true, out, err);
    receive(stamped(0, 0));
    receive(stamped(0, 20000000));
    receive(stamped(0, 10000000));
    receive(stamped(0, 10000000));
    for (int i = 1; i <= 10; ++i)
    {
      EXPECT_TRUE(out.str().empty());
      receive(stamped(0, 10000000 + i * 10000000));
    }
    EXPECT_NE(std::string::npos, out.str().find(
        "average rate: 100\nmin: 0.01s max: 0.01s std dev: 0s window: 10\n"));
    EXPECT_EQ("Decreasing header.stamp on gz.msgs.Int32. "
              "Restarting frequency window.\n"
              "Repeated header.stamp on gz.msgs.Int32. "
              "Skipping duplicate stamps.\n", err.str());
  }
}

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyRepeatedStamp)
{
  const std::string warning = "Repeated header.stamp on "
      "gz.msgs.Int32. Skipping duplicate stamps.\n";

  // A duplicate mid-window is skipped while keeping earlier intervals.
  {
    std::ostringstream out, err;
    auto receive = transport::topicFrequencyCallback(true, out, err);
    receive(stamped(0, 0));
    receive(stamped(0, 10000000));
    receive(stamped(0, 10000000));
    EXPECT_EQ(warning, err.str());
    for (int i = 2; i <= 10; ++i)
    {
      EXPECT_TRUE(out.str().empty());
      receive(stamped(0, i * 10000000));
    }
    EXPECT_NE(std::string::npos, out.str().find(
        "average rate: 100\nmin: 0.01s max: 0.01s std dev: 0s window: 10\n"));

    // A duplicate right after a report is also skipped without a new warning.
    out.str("");
    receive(stamped(0, 100000000));
    for (int i = 11; i <= 20; ++i)
    {
      EXPECT_TRUE(out.str().empty());
      receive(stamped(0, i * 10000000));
    }
    EXPECT_NE(std::string::npos, out.str().find(
        "average rate: 100\nmin: 0.01s max: 0.01s std dev: 0s window: 10\n"));
    EXPECT_EQ(warning, err.str());
  }

  // Every stamp arriving twice still produces ten positive intervals per
  // report, including across report boundaries.
  {
    std::ostringstream out, err;
    auto receive = transport::topicFrequencyCallback(true, out, err);
    for (int report = 0; report < 2; ++report)
    {
      out.str("");
      const int start = report == 0 ? 0 : 11;
      const int end = report == 0 ? 10 : 20;
      for (int i = start; i <= end; ++i)
      {
        EXPECT_TRUE(out.str().empty());
        receive(stamped(0, i * 10000000));
        if (i == end)
        {
          EXPECT_NE(std::string::npos, out.str().find(
              "average rate: 100\n"
              "min: 0.01s max: 0.01s std dev: 0s window: 10\n"));
          out.str("");
        }
        receive(stamped(0, i * 10000000));
        EXPECT_TRUE(out.str().empty());
      }
    }
    EXPECT_EQ(warning, err.str());
  }

  // A constant stamp warns once and never reports.
  {
    std::ostringstream out, err;
    auto receive = transport::topicFrequencyCallback(true, out, err);
    for (int i = 0; i < 15; ++i)
      receive(stamped(0, 0));
    EXPECT_TRUE(out.str().empty());
    EXPECT_EQ(warning, err.str());
  }

  // Equivalent encodings of the same negative stamp count as a duplicate.
  {
    std::ostringstream out, err;
    auto receive = transport::topicFrequencyCallback(true, out, err);
    receive(stamped(-1, 950000000));
    receive(stamped(0, -50000000));
    for (int i = -4; i <= 5; ++i)
    {
      EXPECT_TRUE(out.str().empty());
      msgs::Int32 msg;
      msgs::Set(msg.mutable_header()->mutable_stamp(),
                std::chrono::milliseconds(i * 10));
      receive(msg);
    }
    EXPECT_NE(std::string::npos, out.str().find(
        "average rate: 100\nmin: 0.01s max: 0.01s std dev: 0s window: 10\n"));
    EXPECT_EQ(warning, err.str());
  }

  // After a rejected message clears the window, the same stamp as before the
  // error starts the new window instead of being skipped against stale state.
  {
    std::ostringstream out, err;
    auto receive = transport::topicFrequencyCallback(true, out, err);
    receive(stamped(0, 0));
    receive(stamped(0, 10000000));
    receive(msgs::Int32());
    for (int i = 1; i <= 11; ++i)
    {
      EXPECT_TRUE(out.str().empty());
      receive(stamped(0, i * 10000000));
    }
    EXPECT_NE(std::string::npos, out.str().find(
        "average rate: 100\nmin: 0.01s max: 0.01s std dev: 0s window: 10\n"));
    EXPECT_EQ("Missing or invalid header.stamp on gz.msgs.Int32. "
              "Restarting frequency window.\n", err.str());
  }

  // Distinct issues each warn once so skipping duplicates does not hide a
  // later window restart or incompatible message type.
  {
    std::ostringstream out, err;
    auto receive = transport::topicFrequencyCallback(true, out, err);
    receive(stamped(0, 0));
    receive(stamped(0, 0));
    receive(stamped(0, 0));
    receive(stamped(0, 20000000));
    receive(stamped(0, 10000000));
    receive(stamped(0, 5000000));
    receive(msgs::Int32());
    receive(msgs::Int32());
    receive(msgs::Empty());
    receive(msgs::Empty());
    EXPECT_TRUE(out.str().empty());
    EXPECT_EQ(
        warning +
        "Decreasing header.stamp on gz.msgs.Int32. "
        "Restarting frequency window.\n"
        "Missing or invalid header.stamp on gz.msgs.Int32. "
        "Restarting frequency window.\n"
        "gz.msgs.Empty has no header.stamp field. "
        "Use --time-source arrival for this topic.\n",
        err.str());
  }
}

//////////////////////////////////////////////////
TEST(gzTest, TopicFrequencyRejectedMessages)
{
  // A rejected message warns by itself, is not a sample, and discards the
  // partial window, so eleven valid stamps are needed after it.
  auto expectRejected = [](const transport::ProtoMsg &_msg,
                           const std::string &_warning)
  {
    std::ostringstream out, err;
    auto receive = transport::topicFrequencyCallback(true, out, err);
    for (int i = 0; i < 5; ++i)
      receive(stamped(0, i * 10000000));
    receive(_msg);
    EXPECT_EQ(_warning, err.str());
    for (int i = 0; i <= 10; ++i)
    {
      EXPECT_TRUE(out.str().empty());
      receive(stamped(1, i * 10000000));
    }
    EXPECT_NE(std::string::npos, out.str().find("average rate: 100\n"));
  };

  // The type has header.stamp, but the value is missing or invalid.
  for (const char *text : {
      "",
      "header {}",
      "header { stamp { sec: 1 nsec: -1 } }",
      "header { stamp { nsec: -1000000000 } }",
      "header { stamp { sec: -9223372037 nsec: 145224191 } }",
      "header { stamp { sec: -9223372036 nsec: -854775809 } }",
      "header { stamp { nsec: -2147483648 } }",
      "header { stamp { nsec: 1000000000 } }",
      "header { stamp { sec: -9223372036854775808 } }",
      "header { stamp { sec: 9223372036854775807 } }",
      "header { stamp { sec: 9223372036 nsec: 854775808 } }"})
  {
    SCOPED_TRACE(text);
    msgs::Int32 msg;
    ASSERT_TRUE(google::protobuf::TextFormat::ParseFromString(text, &msg));
    expectRejected(msg, "Missing or invalid header.stamp on gz.msgs.Int32. "
                        "Restarting frequency window.\n");
  }

  // The type has no usable gz.msgs.Header header.stamp.
  const std::string noField =
      " has no header.stamp field. Use --time-source arrival for this topic.\n";
  expectRejected(msgs::Empty(), "gz.msgs.Empty" + noField);
  RuntimeTypes types;
  for (const char *type : {"test.NoHeader", "test.ScalarHeader"})
  {
    SCOPED_TRACE(type);
    expectRejected(*types.Parse(type, msgs::Empty()), type + noField);
  }
  for (const char *type : {"test.RepeatedHeader", "test.WrongHeader"})
  {
    SCOPED_TRACE(type);
    expectRejected(*types.Parse(type, stamped(1, 0)), type + noField);
  }
  RuntimeTypes int32Sec("TYPE_INT32");
  expectRejected(*int32Sec.Parse("test.Sensor", stamped(1, 0)),
                 "test.Sensor" + noField);
}

//////////////////////////////////////////////////
TEST(gzTest, cmdTopicFrequencyInvalidTopic)
{
  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  cmdTopicFrequency(nullptr, true);
  EXPECT_EQ("Invalid topic. Topic must not be empty.\n", stdErrBuffer.str());
  EXPECT_TRUE(stdOutBuffer.str().empty());

  clearIOStreams(stdOutBuffer, stdErrBuffer);

  cmdTopicFrequency("", true);
  EXPECT_EQ("Invalid topic. Topic must not be empty.\n", stdErrBuffer.str());
  EXPECT_TRUE(stdOutBuffer.str().empty());

  restoreIO();
}

//////////////////////////////////////////////////
/// \brief Pass messages to a callback created by topicFieldCallback(), until
/// one of them is rejected.
/// \param[in] _field Path of the field to echo.
/// \param[in] _msgs Messages to receive. Their types can be different.
/// \return The field values, followed by "ERR: " and the diagnostics if there
/// are any.
template <typename... MessagesT>
std::string fieldOutput(const std::string &_field, const MessagesT &..._msgs)
{
  std::ostringstream out, err;
  auto receive = transport::topicFieldCallback(_field, out, err);
  const bool valid = (receive(_msgs) && ...);
  EXPECT_EQ(valid, err.str().empty()) << err.str();
  return valid ? out.str() : out.str() + "ERR: " + err.str();
}

//////////////////////////////////////////////////
/// \brief Check that a field of each supported type is printed.
TEST(gzTest, TopicEchoFieldTypes)
{
  msgs::Image image;
  image.set_width(320);
  image.set_pixel_format_type(msgs::RGB_INT8);
  EXPECT_EQ("320\n", fieldOutput("width", image));
  EXPECT_EQ("RGB_INT8\n", fieldOutput("pixel_format_type", image));

  // An enum value without a name is printed as a number.
  image.set_pixel_format_type(static_cast<msgs::PixelFormatType>(99));
  EXPECT_EQ("99\n", fieldOutput("pixel_format_type", image));

  msgs::Int32 int32Msg;
  int32Msg.set_data(-5);
  EXPECT_EQ("-5\n", fieldOutput("data", int32Msg));

  msgs::Duration duration;
  duration.set_sec(std::numeric_limits<int64_t>::min());
  EXPECT_EQ("-9223372036854775808\n", fieldOutput("sec", duration));

  msgs::Discovery discovery;
  discovery.mutable_pub()->mutable_msg_pub()->set_msgs_per_sec(
    std::numeric_limits<uint64_t>::max());
  EXPECT_EQ("18446744073709551615\n",
    fieldOutput("pub.msg_pub.msgs_per_sec", discovery));

  // Floating point values are printed without losing precision.
  msgs::Float floatMsg;
  floatMsg.set_data(0.1f);
  EXPECT_EQ("0.1\n", fieldOutput("data", floatMsg));

  msgs::Double doubleMsg;
  doubleMsg.set_data(1234567.890123);
  EXPECT_EQ("1234567.890123\n", fieldOutput("data", doubleMsg));

  msgs::Boolean trueMsg;
  trueMsg.set_data(true);
  EXPECT_EQ("true\nfalse\n", fieldOutput("data", trueMsg, msgs::Boolean()));
}

//////////////////////////////////////////////////
/// \brief Check that strings are quoted, and that they cannot send control
/// characters to the terminal or use more than one line.
TEST(gzTest, TopicEchoFieldString)
{
  const std::vector<std::pair<std::string, std::string>> cases = {
    {"", R"("")"},
    {"some text", R"("some text")"},
    {"some \"text\"", R"("some \"text\"")"},
    {"it's", R"("it\'s")"},
    {"one\r\ntwo \\n", R"("one\r\ntwo \\n")"},
    {"a\tb", R"("a\tb")"},
    // ANSI escape sequences: set the color, and set the window title.
    {"\033[31mred\033[0m", R"("\033[31mred\033[0m")"},
    {"\033]0;title\a", R"("\033]0;title\007")"},
    {std::string("\0\b\v\f\x7f", 5), R"("\000\010\013\014\177")"},
    // UTF-8 text is readable.
    {"caf\xc3\xa9", "\"caf\xc3\xa9\""},
    // U+009B is a control character equivalent to "\033[".
    {"\xc2\x9b" "31mred", R"("\302\23331mred")"},
  };
  for (const auto &[data, expected] : cases)
  {
    msgs::StringMsg msg;
    msg.set_data(data);
    EXPECT_EQ(expected + "\n", fieldOutput("data", msg));
  }
}

//////////////////////////////////////////////////
/// \brief Check that a zero is not the same as a field that is not set.
TEST(gzTest, TopicEchoFieldPresence)
{
  // The scalar has no presence, but the message that contains it does.
  msgs::Pose two;
  two.mutable_position()->set_x(2);
  msgs::Pose zero;
  zero.mutable_position()->set_x(0);
  msgs::Pose noPosition;
  noPosition.set_name("no position");
  EXPECT_EQ("2\n0\n<unset>\n",
    fieldOutput("position.x", two, zero, noPosition));

  // Without presence, a field that was never set has its default value.
  EXPECT_EQ("0\n", fieldOutput("id", msgs::Pose()));

  // The members of a oneof have presence.
  msgs::Any intZero;
  intZero.set_int_value(0);
  msgs::Any other;
  other.set_double_value(1.5);
  EXPECT_EQ("0\n<unset>\n<unset>\n",
    fieldOutput("int_value", intZero, other, msgs::Any()));

  // Optional scalars have presence. The descriptor of this message declares
  // them, as in proto2.
  EXPECT_EQ("<unset>\n",
    fieldOutput("name", google::protobuf::DescriptorProto()));
  google::protobuf::DescriptorProto emptyName;
  emptyName.set_name("");
  EXPECT_EQ("\"\"\n", fieldOutput("name", emptyName));
}

//////////////////////////////////////////////////
/// \brief Check the reason given for each path that is not valid.
TEST(gzTest, TopicEchoFieldInvalid)
{
  const msgs::Image image;
  EXPECT_EQ("ERR: Invalid field path [wdth]. "
    "Message type [gz.msgs.Image] has no field [wdth].\n",
    fieldOutput("wdth", image));
  EXPECT_EQ("ERR: Invalid field path [width.x]. "
    "Field [width] is not a message, so it has no field [x].\n",
    fieldOutput("width.x", image));
  EXPECT_EQ("ERR: Invalid field path [data]. "
    "Field [data] has unsupported type [bytes].\n",
    fieldOutput("data", image));

  // The path is not valid, regardless of the position not being set.
  EXPECT_EQ("ERR: Invalid field path [position.w]. "
    "Message type [gz.msgs.Vector3d] has no field [w].\n",
    fieldOutput("position.w", msgs::Pose()));
  EXPECT_EQ("ERR: Invalid field path [position]. Field [position] is a "
    "message of type [gz.msgs.Vector3d]. Select one of its fields.\n",
    fieldOutput("position", msgs::Pose()));

  // Repeated fields and maps, at the end and in the middle of the path.
  EXPECT_EQ("ERR: Invalid field path [children]. "
    "Repeated field [children] is not supported.\n",
    fieldOutput("children", msgs::Param()));
  EXPECT_EQ("ERR: Invalid field path [header.data.key]. "
    "Repeated field [data] is not supported.\n",
    fieldOutput("header.data.key", msgs::Param()));
  EXPECT_EQ("ERR: Invalid field path [params]. "
    "Map field [params] is not supported.\n",
    fieldOutput("params", msgs::Param()));

  // A valid type does not hide a later type without the field.
  EXPECT_EQ("0\nERR: Invalid field path [width]. "
    "Message type [gz.msgs.Pose] has no field [width].\n",
    fieldOutput("width", image, msgs::Pose()));
}

//////////////////////////////////////////////////
/// \brief Check that an empty path, or a path with an empty name, is rejected
/// without waiting for messages.
TEST(gzTest, TopicEchoFieldEmpty)
{
  for (const std::string path : {"", ".", ".x", "position.", "position..x"})
  {
    const std::string error = "Invalid field path [" + path +
      "]. Field names must not be empty.\n";

    std::ostringstream out, err;
    EXPECT_FALSE(transport::topicFieldCallback(path, out, err));
    EXPECT_EQ("", out.str());
    EXPECT_EQ(error, err.str());

    std::stringstream stdOutBuffer;
    std::stringstream stdErrBuffer;
    redirectIO(stdOutBuffer, stdErrBuffer);
    const int exitCode = cmdTopicEcho(g_topic.c_str(), -1, 1,
      MsgOutputFormat::kDefault, path.c_str());
    restoreIO();

    EXPECT_NE(0, exitCode);
    EXPECT_EQ("", stdOutBuffer.str());
    EXPECT_EQ(error, stdErrBuffer.str());
  }
}

//////////////////////////////////////////////////
/// \brief Check that the path resolved for a type is used again for that type,
/// and never for another type with the same name.
TEST(gzTest, TopicEchoFieldTypeCache)
{
  msgs::Time time;
  time.set_sec(5);

  // These types are also named gz.msgs.Time, but their sec is different.
  RuntimeTypes stringTypes("TYPE_STRING");
  const auto stringTime = stringTypes.Parse("gz.msgs.Time", msgs::Empty());
  RuntimeTypes bytesTypes("TYPE_BYTES");
  const auto bytesTime = bytesTypes.Parse("gz.msgs.Time", msgs::Empty());

  std::ostringstream out, err;
  auto receive = transport::topicFieldCallback("sec", out, err);
  std::string expectedErr;
  for (int i = 0; i < 3; ++i)
  {
    out.str("");
    time.set_sec(i);
    EXPECT_TRUE(receive(time));
    EXPECT_TRUE(receive(*stringTime));
    EXPECT_EQ(std::to_string(i) + "\n\"\"\n", out.str());
    EXPECT_EQ(expectedErr, err.str());

    EXPECT_FALSE(receive(*bytesTime));
    expectedErr += "Invalid field path [sec]. "
      "Field [sec] has unsupported type [bytes].\n";
    EXPECT_EQ(expectedErr, err.str());
  }

  // Each callback has its own path, also when they receive the same type.
  EXPECT_EQ("0\n", fieldOutput("nsec", time));
}

//////////////////////////////////////////////////
/// \brief Check nested fields of a type loaded at runtime.
TEST(gzTest, TopicEchoFieldDynamicMessage)
{
  RuntimeTypes types;
  const auto set = types.Parse("test.Sensor", stamped(5, 7));
  const auto unset = types.Parse("test.Sensor", msgs::Empty());
  EXPECT_EQ("7\n<unset>\n7\n",
    fieldOutput("header.stamp.nsec", *set, *unset, stamped(5, 7)));
}

//////////////////////////////////////////////////
/// \brief Check that a callback can be used from several threads.
TEST(gzTest, TopicEchoFieldThreads)
{
  // The callback keeps descriptors, so the types have to outlive it.
  std::vector<RuntimeTypes> types(4);
  std::vector<std::unique_ptr<transport::ProtoMsg>> messages;
  for (auto &type : types)
    messages.push_back(type.Parse("test.Sensor", stamped(5, 0)));

  std::ostringstream out, err;
  const auto receive = transport::topicFieldCallback("header.stamp.sec",
    out, err);

  std::vector<std::thread> threads;
  for (const auto &msg : messages)
  {
    threads.emplace_back([&receive, &msg]
    {
      for (int j = 0; j < 100; ++j)
        EXPECT_TRUE(receive(*msg) && receive(stamped(5, 0)));
    });
  }
  for (auto &thread : threads)
    thread.join();

  std::string expected;
  for (int i = 0; i < 800; ++i)
    expected += "5\n";
  EXPECT_EQ(expected, out.str());
  EXPECT_EQ("", err.str());
}

//////////////////////////////////////////////////
/// \brief Result of cmdTopicEcho.
struct EchoResult
{
  /// \brief Value returned, or -1 if it did not return.
  int exitCode{-1};

  /// \brief What was printed to stdout.
  std::string out;

  /// \brief What was printed to stderr.
  std::string err;
};

//////////////////////////////////////////////////
/// \brief Run cmdTopicEcho and publish messages to it.
/// \param[in] _msgs Messages to publish. They must have the same type.
/// \param[in] _field Path of the field to echo, or null for all the message.
/// It must be a string literal.
/// \param[in] _duration Duration (seconds) to run.
/// \param[in] _count Number of messages to echo.
/// \param[in] _format Message output format.
/// \param[in] _signal Signal to raise after publishing, or 0 for none.
/// \return Result of the command.
template <typename MessageT>
EchoResult runTopicEcho(const std::vector<MessageT> &_msgs,
  const char *_field, double _duration, int _count,
  MsgOutputFormat _format = MsgOutputFormat::kDefault, int _signal = 0)
{
  // Use a new topic every time, as the message type can change.
  const std::string topic =
    "/echo_field_" + std::to_string(g_echoTopicCount++);

  std::stringstream stdOutBuffer;
  std::stringstream stdErrBuffer;
  redirectIO(stdOutBuffer, stdErrBuffer);

  transport::Node node;
  auto pub = node.Advertise<MessageT>(topic);

  // The thread does not use local variables. If the command never returns, the
  // thread is detached and only this test fails.
  std::packaged_task<int()> echo([=]
  {
    return cmdTopicEcho(topic.c_str(), _duration, _count, _format, _field);
  });
  auto exitCode = echo.get_future();
  std::thread thread(std::move(echo));

  const bool connected = transport::waitUntil(
    [&pub]{return pub.HasConnections();},
    std::chrono::milliseconds(5000), std::chrono::milliseconds(10));
  for (const auto &msg : _msgs)
    pub.Publish(msg);

  // The command captures signals before it subscribes. Do not raise the signal
  // otherwise, as it would end the test program.
  if (connected && _signal != 0)
    std::raise(_signal);

  const bool finished =
    exitCode.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
  if (finished)
    thread.join();
  else
    thread.detach();
  restoreIO();

  EXPECT_TRUE(connected);
  EXPECT_TRUE(finished) << "cmdTopicEcho did not return";
  return {finished ? exitCode.get() : -1, stdOutBuffer.str(),
    stdErrBuffer.str()};
}

//////////////////////////////////////////////////
/// \brief Check that cmdTopicEcho prints a field of each message received.
TEST(gzTest, cmdTopicEchoField)
{
  msgs::Pose pose;
  pose.mutable_position()->set_x(2);

  const auto result =
    runTopicEcho<msgs::Pose>({pose, msgs::Pose()}, "position.x", -1, 2);
  EXPECT_EQ(0, result.exitCode);
  EXPECT_EQ("2\n<unset>\n", result.out);
  EXPECT_EQ("", result.err);
}

//////////////////////////////////////////////////
/// \brief Check that the first message without the field ends cmdTopicEcho,
/// even if it has to run forever, for more messages or for a longer time.
TEST(gzTest, cmdTopicEchoFieldInvalid)
{
  const std::vector<std::pair<double, int>> limits =
    {{-1, -1}, {-1, 3}, {3600, -1}};
  for (const auto &[duration, count] : limits)
  {
    SCOPED_TRACE("duration " + std::to_string(duration) + ", count " +
      std::to_string(count));
    const auto result =
      runTopicEcho<msgs::Pose>({msgs::Pose()}, "position.w", duration, count);
    EXPECT_EQ(1, result.exitCode);
    EXPECT_EQ("", result.out);
    EXPECT_EQ("Invalid field path [position.w]. "
      "Message type [gz.msgs.Vector3d] has no field [w].\n", result.err);
  }

  // The error is printed once, even if there are more messages.
  const auto result = runTopicEcho<msgs::Pose>(
    std::vector<msgs::Pose>(5), "position.w", -1, 5);
  EXPECT_EQ(1, result.exitCode);
  EXPECT_EQ("", result.out);
  EXPECT_EQ("Invalid field path [position.w]. "
    "Message type [gz.msgs.Vector3d] has no field [w].\n", result.err);
}

//////////////////////////////////////////////////
/// \brief Check that a signal ends cmdTopicEcho without an error when it echoes
/// a field forever, and that the signal does not affect later calls.
TEST(gzTest, cmdTopicEchoFieldShutdown)
{
  for (const int signalNumber : {SIGINT, SIGTERM, SIGINT})
  {
    SCOPED_TRACE(signalNumber);
    auto result = runTopicEcho<msgs::Pose>({}, "position.x", -1, -1,
      MsgOutputFormat::kDefault, signalNumber);
    EXPECT_EQ(0, result.exitCode);
    EXPECT_EQ("", result.out);
    EXPECT_EQ("", result.err);

    // It still waits for messages, and ends with the invalid one.
    result = runTopicEcho<msgs::Pose>({msgs::Pose()}, "position.w", -1, -1);
    EXPECT_EQ(1, result.exitCode);
    EXPECT_NE("", result.err);
  }
}

#ifdef __linux__
//////////////////////////////////////////////////
/// \brief Check that cmdTopicEcho does not leave threads running after an
/// invalid field. Do not raise signals here, as they could end those threads.
TEST(gzTest, cmdTopicEchoFieldThreads)
{
  auto threadCount = []
  {
    using Iterator = std::filesystem::directory_iterator;
    return std::distance(Iterator("/proc/self/task"), Iterator());
  };

  // The first node starts threads that are shared by all the nodes.
  transport::Node node;
  const auto before = threadCount();
  for (int i = 0; i < 3; ++i)
  {
    EXPECT_EQ(1, runTopicEcho<msgs::Pose>(
      {msgs::Pose()}, "position.w", -1, -1).exitCode);
  }

  // A thread can be listed for a moment after it is joined.
  EXPECT_TRUE(transport::waitUntil([&]{return threadCount() <= before;},
    std::chrono::milliseconds(2000), std::chrono::milliseconds(10)))
    << "Threads before: " << before << ", after: " << threadCount();
}
#endif

//////////////////////////////////////////////////
/// \brief Check that cmdTopicEcho prints entire messages without a field.
TEST(gzTest, cmdTopicEchoNoField)
{
  msgs::Pose pose;
  pose.set_name("foo");
  pose.mutable_position()->set_x(2);

  auto result =
    runTopicEcho<msgs::Pose>({pose, msgs::Pose()}, nullptr, -1, 2);
  EXPECT_EQ(0, result.exitCode);
  EXPECT_EQ("name: \"foo\"\nposition {\n  x: 2\n}\n\n\n", result.out);
  EXPECT_EQ("", result.err);

  result = runTopicEcho<msgs::Pose>({pose, msgs::Pose()}, nullptr, -1, 2,
    MsgOutputFormat::kJSON);
  EXPECT_EQ(0, result.exitCode);
  EXPECT_EQ("{\"name\":\"foo\",\"position\":{\"x\":2}}\n{}\n", result.out);
  EXPECT_EQ("", result.err);
}

/////////////////////////////////////////////////
/// Main
int main(int argc, char **argv)
{
  // Get a random partition name.
  g_partition = testing::getRandomNumber();

  // Set the partition name for this process.
  gz::utils::setenv("GZ_PARTITION", g_partition);

  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
