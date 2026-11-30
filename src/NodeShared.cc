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
#include <gz/msgs/empty.pb.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <shared_mutex>  //NOLINT
#include <string>
#include <thread>
#include <vector>
#include <unordered_map>

#ifdef HAVE_ZENOH
#include <zenoh.hxx>
#endif
#include <zmq.hpp>

#include "gz/transport/AdvertiseOptions.hh"
#include "gz/transport/Helpers.hh"
#include "gz/transport/NodeShared.hh"
#include "gz/transport/RepHandler.hh"
#include "gz/transport/ReqHandler.hh"
#include "gz/transport/SubscriptionHandler.hh"
#include "gz/transport/TransportTypes.hh"
#include "gz/transport/Uuid.hh"
#include "gz/transport/WaitHelpers.hh"

#include "Discovery.hh"
#include "NodeSharedPrivate.hh"
#ifdef HAVE_ZENOH
#include "ShmHelpers.hh"
#endif

using namespace std::chrono_literals;

const char kGzAuthDomain[] = "gz-auth";

// Enum that encapsulates the possible values for ZeroMQ's setsocketopt
// for ZMQ_PLAIN_SERVER. A value of 1 enables
// plain authentication server, and a value of 0 disables.
enum class ZmqPlainSecurityServerOptions
{
  // Value to disable plain security server
  ZMQ_PLAIN_SECURITY_SERVER_DISABLED = 0,
  // Value to enable plain security server
  ZMQ_PLAIN_SECURITY_SERVER_ENABLED = 1,
};

//////////////////////////////////////////////////
// Helper to get the username and password
bool userPass(std::string &_user, std::string &_pass)
{
  char *username = std::getenv("GZ_TRANSPORT_USERNAME");
  char *password = std::getenv("GZ_TRANSPORT_PASSWORD");

  if (!username || !password)
  {
    return false;
  }

  _user = username;
  _pass = password;
  return true;
}

//////////////////////////////////////////////////
// Helper to send messages
#ifdef GZ_ZMQ_POST_4_3_1
int sendHelper(zmq::socket_t &_pub, const std::string &_data,
    const zmq::send_flags &_type)
{
  zmq::message_t msg(_data.data(), _data.size());

  auto res = _pub.send(msg, _type);
  if (!res)
    return 0;
  else
    return *res;
}
#endif

int sendHelper(zmq::socket_t &_pub, const std::string &_data, int _type)
{
  zmq::message_t msg(_data.data(), _data.size());

#ifdef GZ_ZMQ_POST_4_3_1
  zmq::send_flags flags = zmq::send_flags::none;
  switch (_type)
  {
    case ZMQ_SNDMORE:
      flags = zmq::send_flags::sndmore;
      break;
    case ZMQ_DONTWAIT:
      flags = zmq::send_flags::dontwait;
      break;
    case 0:
      break;
    default:
      break;
  }
  return sendHelper(_pub, _data, flags);
#else
  return _pub.send(msg, _type);
#endif
}

//////////////////////////////////////////////////
// Helper to receive messages
std::string receiveHelper(zmq::socket_t &_socket)
{
  zmq::message_t msg(0);

#ifdef GZ_ZMQ_POST_4_3_1
  if (!_socket.recv(msg))
#else
  if (!_socket.recv(&msg, 0))
#endif
    return std::string();

  return std::string(reinterpret_cast<char *>(msg.data()), msg.size());
}

//////////////////////////////////////////////////
// Helper to send an authentication error. This is used by basic
// authentication.
void sendAuthErrorHelper(zmq::socket_t &_socket, const std::string &_err)
{
  std::cerr << _err << std::endl;
#ifdef GZ_ZMQ_POST_4_3_1
  sendHelper(_socket, "400", zmq::send_flags::sndmore);
  sendHelper(_socket, _err, zmq::send_flags::sndmore);
  sendHelper(_socket, "", zmq::send_flags::sndmore);
  sendHelper(_socket, "", zmq::send_flags::none);
#else
  sendHelper(_socket, "400", ZMQ_SNDMORE);
  sendHelper(_socket, _err, ZMQ_SNDMORE);
  sendHelper(_socket, "", ZMQ_SNDMORE);
  sendHelper(_socket, "", 0);
#endif
}

namespace gz::transport
{
#ifdef HAVE_ZENOH
namespace
{
//////////////////////////////////////////////////
/// \brief Fire a service request through a Zenoh Querier.
/// Asynchronous: the reply closure notifies the handler, mirroring the
/// ZeroMQ flow. The closure holds a weak_ptr to the handler, so a reply
/// is delivered while somebody still owns the handler (the requests
/// storage, or a synchronous Node::Request waiting on it, which also
/// covers requests with an Empty reply that leave the storage as soon as
/// they are sent), and dropped once nobody does.
/// \param[in] _handler The request handler. Only a weak_ptr is kept.
/// \param[in] _querier Persistent Querier for the service, from
/// NodeShared::GetOrDeclareZenohQuerier.
/// \param[in] _service The service.
/// \param[in] _onDone Called once from a Zenoh thread when the query
/// is over, after the reply (if any) was delivered or the Zenoh timeout
/// expired.
/// \return True if the query was fired, false otherwise (the caller
/// should leave the handler pending so it is retried).
bool zenohGet(const std::shared_ptr<IReqHandler> &_handler,
              const std::shared_ptr<zenoh::Querier> &_querier,
              const std::string &_service,
              std::function<void()> _onDone)
{
  if (!_querier)
  {
    std::cerr << "gz-transport zenoh: no Querier for [" << _service
              << "]; aborting request.\n";
    return false;
  }

  // Capture everything BY VALUE: the closure can fire on a Zenoh worker
  // thread long after this stack frame has returned.
  std::weak_ptr<IReqHandler> weakHandler = _handler;
  auto onReply = [weakHandler, _service](const zenoh::Reply &_reply)
  {
    auto handler = weakHandler.lock();
    if (!handler)
      return;

    if (_reply.is_ok())
    {
      const auto &sample = _reply.get_ok();
      // Reads through a direct pointer into the (SHM) buffer when the
      // payload is contiguous.
      handler->NotifyResult(payloadToString(sample.get_payload()), true);
    }
    else
    {
      std::cerr << "gz-transport zenoh: error reply on [" << _service
                << "]: "
                << _reply.get_err().get_payload().as_string() << "\n";
    }
  };

  zenoh::Querier::GetOptions getOpts =
    zenoh::Querier::GetOptions::create_default();
  std::string payload;
  _handler->Serialize(payload);
  if (!payload.empty())
    getOpts.payload = zenoh::Bytes(payload);

  // Fire and forget: the caller (Node::Request) waits on the handler's
  // condition variable via WaitUntil, mirroring the ZeroMQ flow.
  // Blocking here instead would stall the calling thread while it holds
  // NodeShared::mutex.
  auto onDone = [_onDone = std::move(_onDone)]()
  {
    if (_onDone)
      _onDone();
  };

  try
  {
    _querier->get("", onReply, std::move(onDone), std::move(getOpts));
  }
  catch (const zenoh::ZException &e)
  {
    std::cerr << "gz-transport zenoh: querier.get failed for ["
              << _service << "]: " << e.what() << "\n";
    return false;
  }
  return true;
}
}  // namespace
#endif

//////////////////////////////////////////////////
NodeShared *NodeShared::Instance()
{
  // Create an instance of NodeShared per process so the ZMQ context
  // is not shared between different processes.
  //
  // The instance is intentionally never destroyed (see issues #101 and
  // #954). Reference counting it against the live Nodes was tried in
  // #484 and reverted in #490, so ~NodeShared does not run in practice
  // and everything owned here, including the Zenoh session, discovery
  // objects and Querier cache, is released by process exit. Do not add
  // teardown logic that depends on the destructor running.

  static std::shared_mutex mutex;
  static std::unordered_map<unsigned int, NodeShared*> nodeSharedMap;

  // Get current process ID.
  auto pid = getProcessId();

  // Check if there's already a NodeShared instance for this process.
  // Use a shared_lock so multiple threads can read simultaneously.
  // This will only block if there's another thread locking exclusively
  // for writing. Since most of the time threads will be reading,
  // we make the read operation faster at the expense of making the write
  // operation slower. Use exceptions for their zero-cost when successful.
  try
  {
    std::shared_lock readLock(mutex);
    return nodeSharedMap.at(pid);
  }
  catch (...)
  {
    // Multiple threads from the same process could have arrived here
    // simultaneously, so after locking, we need to make sure that there's
    // not an already constructed NodeShared instance for this process.
    std::lock_guard writeLock(mutex);

    auto iter = nodeSharedMap.find(pid);
    if (iter != nodeSharedMap.end())
    {
      // There's already an instance for this process, return it.
      return iter->second;
    }

    // No instance, construct a new one.
    auto ret = nodeSharedMap.insert({pid, new NodeShared});
    assert(ret.second);  // Insert operation should be successful.
    return ret.first->second;
  }
}

//////////////////////////////////////////////////
NodeShared::NodeShared()
  : dataPtr(new NodeSharedPrivate)
{
  // Set the multicast IP used for discovery.
  std::string envDiscoveryIp;
  if (env("GZ_DISCOVERY_MULTICAST_IP", envDiscoveryIp) &&
      !envDiscoveryIp.empty())
  {
    this->discoveryIP = envDiscoveryIp;
  }

  // Set the port used for msg discovery.
  this->msgDiscPort = this->dataPtr->NonNegativeEnvVar(
    "GZ_DISCOVERY_MSG_PORT", this->kDefaultMsgDiscPort);

  // Set the port used for srv discovery.
  this->srvDiscPort = this->dataPtr->NonNegativeEnvVar(
    "GZ_DISCOVERY_SRV_PORT", this->kDefaultSrvDiscPort);

  // Sanity check: the discovery ports should be unique.
  if (this->msgDiscPort == this->srvDiscPort)
  {
    if (this->msgDiscPort < 65535)
      this->srvDiscPort++;
    else
      this->srvDiscPort--;

    std::cerr << "Your discovery ports are the same [" << this->msgDiscPort
              << "]. Using [" << this->msgDiscPort << "] for messages and ["
              << this->srvDiscPort << "] for services" << std::endl;
  }

  std::string gzStats;

  if (env("GZ_TRANSPORT_TOPIC_STATISTICS", gzStats) && !gzStats.empty())
  {
    this->dataPtr->topicStatsEnabled = (gzStats == "1");
  }

  // My process UUID.
  Uuid uuid;
  this->pUuid = uuid.ToString();

  // Initialize my discovery services.
  this->dataPtr->msgDiscovery.reset(
      new MsgDiscovery(this->pUuid, this->discoveryIP, this->msgDiscPort));

  this->dataPtr->srvDiscovery.reset(
      new SrvDiscovery(this->pUuid, this->discoveryIP, this->srvDiscPort));

  // Set the callback to notify discovery updates (new topics).
  this->dataPtr->msgDiscovery->ConnectionsCb(
      std::bind(&NodeShared::OnNewConnection, this, std::placeholders::_1));

  // Set the callback to notify discovery updates (invalid topics).
  this->dataPtr->msgDiscovery->DisconnectionsCb(
      std::bind(&NodeShared::OnNewDisconnection, this, std::placeholders::_1));

  this->dataPtr->msgDiscovery->RegistrationsCb(
      std::bind(&NodeShared::OnNewRegistration, this, std::placeholders::_1));

  this->dataPtr->msgDiscovery->UnregistrationsCb(
      std::bind(&NodeShared::OnEndRegistration, this, std::placeholders::_1));

  this->dataPtr->msgDiscovery->SubscribersCb(
      std::bind(&NodeShared::OnSubscribers, this));

  // Set the callback to notify svc discovery updates (new services).
  this->dataPtr->srvDiscovery->ConnectionsCb(
    std::bind(&NodeShared::OnNewSrvConnection, this, std::placeholders::_1));

  // Implementation-specific initialization.
  std::string impl = this->GzImplementation();
  if (impl == "zeromq")
  {
    // Initialize the 0MQ objects.
    if (!this->InitializeSockets())
      return;

    if (this->dataPtr->verbose)
    {
      std::cout << "Host address: " << this->dataPtr->hostAddr << std::endl;
      std::cout << "Process UUID: " << this->pUuid << std::endl;
      std::cout << "Bind at: [udp://" << this->discoveryIP << ":"
                << this->msgDiscPort << "] for msg discovery\n";
      std::cout << "Bind at: [udp://" << this->discoveryIP << ":"
                << this->srvDiscPort << "] for srv discovery\n";
      std::cout << "Bind at: [" << this->dataPtr->myAddress
                << "] for pub/sub\n";
      std::cout << "Bind at: [" << this->dataPtr->myReplierAddress << "]"
                << " for srv. calls\n";
      std::cout << "Identity for receiving srv. requests: ["
                << this->replierId.ToString() << "]" << std::endl;
      std::cout << "Identity for receiving srv. responses: ["
                << this->responseReceiverId.ToString() << "]" << std::endl;
    }

    // Start the ZMQ reception thread.
    this->threadReception = std::thread(&NodeShared::RunReceptionTask, this);

    // Set the callback to notify svc discovery updates (invalid services).
    this->dataPtr->srvDiscovery->DisconnectionsCb(
      std::bind(&NodeShared::OnNewSrvDisconnection,
        this, std::placeholders::_1));

    // Start the discovery services.
    this->dataPtr->msgDiscovery->Start();
    this->dataPtr->srvDiscovery->Start();
  }
#ifdef HAVE_ZENOH
  else if (impl == "zenoh")
  {
    // Cold-start readiness: synchronously drain the currently-alive
    // liveliness tokens before subscribing to updates.
    // Every reachable publisher and service token is fed into the
    // discovery info structures so the first user request finds
    // the queryable already known.
    constexpr int kZenohLivelinessGetTimeoutMs = 1000;

    try
    {
      zenoh::Session::LivelinessGetOptions opts =
        zenoh::Session::LivelinessGetOptions::create_default();
      opts.timeout_ms = kZenohLivelinessGetTimeoutMs;

      zenoh::ZResult result = Z_OK;
      auto replies = this->Session()->liveliness_get(
        zenoh::KeyExpr("@gz/**"),
        zenoh::channels::FifoChannel(SIZE_MAX - 1),
        std::move(opts),
        &result);

      if (result == Z_OK)
      {
        for (auto res = replies.recv();
             std::holds_alternative<zenoh::Reply>(res);
             res = replies.recv())
        {
          const auto &reply = std::get<zenoh::Reply>(res);
          if (reply.is_ok())
          {
            const auto &sample = reply.get_ok();
            this->dataPtr->msgDiscovery->LivelinessMsgDataHandler(sample);
            this->dataPtr->srvDiscovery->LivelinessSrvDataHandler(sample);
          }
        }
      }
    }
    catch (const zenoh::ZException &e)
    {
      std::cerr << "gz-transport: synchronous liveliness_get failed ("
                << e.what() << "); falling back to async history replay.\n";
    }

    // Now start continuous discovery subscribers to receive future updates.
    this->dataPtr->msgDiscovery->Start(this->Session(),
      std::bind(&MsgDiscovery::LivelinessMsgDataHandler,
            this->dataPtr->msgDiscovery.get(), std::placeholders::_1));

    this->dataPtr->srvDiscovery->Start(this->Session(),
      std::bind(&SrvDiscovery::LivelinessSrvDataHandler,
            this->dataPtr->srvDiscovery.get(), std::placeholders::_1));
  }
#endif

  // Create the local publish thread.
  this->dataPtr->pubThread = std::thread(&NodeSharedPrivate::PublishThread,
      this->dataPtr.get());

  // Create the local service thread.
  this->dataPtr->srvThread = std::thread(&NodeShared::SrvPublishThread, this);
}

//////////////////////////////////////////////////
NodeShared::~NodeShared()
{
  // Tell the service thread to terminate.
  this->dataPtr->exit = true;

  // Notify the local pubthread and join.
  this->dataPtr->signalNewPub.notify_all();
  this->dataPtr->pubThread.join();

  // Notify the local srvthread and join.
  this->dataPtr->signalNewSrv.notify_all();
  if (this->dataPtr->srvThread.joinable())
    this->dataPtr->srvThread.join();

  // Wait for the service thread before exit.
  if (this->threadReception.joinable())
    this->threadReception.join();

  // Wait for the authentication thread before exit.
  if (this->dataPtr->accessControlThread.joinable())
    this->dataPtr->accessControlThread.join();
}

//////////////////////////////////////////////////
void NodeShared::RunReceptionTask()
{
  while (!this->dataPtr->exit)
  {
    // Poll socket for a reply, with timeout.
    zmq::pollitem_t items[] =
    {
      {static_cast<void*>(*this->dataPtr->subscriber), 0, ZMQ_POLLIN, 0},
      {static_cast<void*>(*this->dataPtr->replier), 0, ZMQ_POLLIN, 0},
      {static_cast<void*>(*this->dataPtr->responseReceiver), 0, ZMQ_POLLIN, 0},
      {static_cast<void*>(*this->dataPtr->subscriberCmdReceiver), 0,
        ZMQ_POLLIN, 0}
    };
    try
    {
      zmq::poll(&items[0], sizeof(items) / sizeof(items[0]),
          std::chrono::milliseconds(NodeSharedPrivate::Timeout));
    }
    catch(...)
    {
      continue;
    }

    //  If we got a reply, process it.
    if (items[0].revents & ZMQ_POLLIN)
      this->RecvMsgUpdate();
    if (items[1].revents & ZMQ_POLLIN)
      this->RecvSrvRequest();
    if (items[2].revents & ZMQ_POLLIN)
      this->RecvSrvResponse();
    if (items[3].revents & ZMQ_POLLIN)
      this->dataPtr->RecvSubscriberCmds();
  }
}

//////////////////////////////////////////////////
bool NodeShared::Publish(
    const std::string &_topic,
    char *_data,
    const size_t _dataSize, DeallocFunc *_ffn,
    const std::string &_msgType)
{
  try
  {
    // Create the messages.
    // Note that we use zero copy for passing the message data (msg2).
    zmq::message_t msg0(_topic.data(), _topic.size()),
                   msg1(this->dataPtr->myAddress.data(),
                        this->dataPtr->myAddress.size()),
                   msg2(_data, _dataSize, _ffn, nullptr),
                   msg3(_msgType.data(), _msgType.size());

    // Send the messages
    std::lock_guard<std::recursive_mutex> lock(this->mutex);

#ifdef GZ_ZMQ_POST_4_3_1
    this->dataPtr->publisher->send(msg0, zmq::send_flags::sndmore);
    this->dataPtr->publisher->send(msg1, zmq::send_flags::sndmore);
    this->dataPtr->publisher->send(msg2, zmq::send_flags::sndmore);
#else
    this->dataPtr->publisher->send(msg0, ZMQ_SNDMORE);
    this->dataPtr->publisher->send(msg1, ZMQ_SNDMORE);
    this->dataPtr->publisher->send(msg2, ZMQ_SNDMORE);
#endif

    if (this->dataPtr->topicStatsEnabled)
    {
      // Create publication metadata.
      PublicationMetadata meta;
      // Send the sequence number, which can be used to detect dropped
      // messages.
      meta.seq = this->dataPtr->topicPubSeq[_topic]++;
      // Send the publication time.
      meta.stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count();
      zmq::message_t msg4(&meta, sizeof(meta));
#ifdef GZ_ZMQ_POST_4_3_1
      this->dataPtr->publisher->send(msg3, zmq::send_flags::sndmore);
      this->dataPtr->publisher->send(msg4, zmq::send_flags::none);
#else
      this->dataPtr->publisher->send(msg3, ZMQ_SNDMORE);
      this->dataPtr->publisher->send(msg4, 0);
#endif
    }
    else
    {
#ifdef GZ_ZMQ_POST_4_3_1
      this->dataPtr->publisher->send(msg3, zmq::send_flags::none);
#else
      this->dataPtr->publisher->send(msg3, 0);
#endif
    }
  }
  catch(const zmq::error_t& ze)
  {
     std::cerr << "NodeShared::Publish() Error: " << ze.what() << std::endl;
     return false;
  }

  return true;
}

//////////////////////////////////////////////////
void NodeShared::RecvMsgUpdate()
{
  zmq::message_t msg(0);
  std::string topic;
  std::string sender;
  std::string data;
  std::string msgType;
  HandlerInfo handlerInfo;

  {
    std::lock_guard<std::recursive_mutex> lock(this->mutex);

    try
    {
#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->subscriber->recv(msg))
#else
      if (!this->dataPtr->subscriber->recv(&msg, 0))
#endif
        return;
      topic = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

      // TODO(caguero): Use this as extra metadata for the subscriber.
#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->subscriber->recv(msg))
#else
      if (!this->dataPtr->subscriber->recv(&msg, 0))
#endif
        return;
      sender = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->subscriber->recv(msg))
#else
      if (!this->dataPtr->subscriber->recv(&msg, 0))
#endif
        return;
      data = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->subscriber->recv(msg))
#else
      if (!this->dataPtr->subscriber->recv(&msg, 0))
#endif
        return;
      msgType = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

      if (this->dataPtr->topicStatsEnabled)
      {
#ifdef GZ_ZMQ_POST_4_3_1
        if (!this->dataPtr->subscriber->recv(msg))
#else
        if (!this->dataPtr->subscriber->recv(&msg, 0))
#endif
          return;
        PublicationMetadata *meta =
          reinterpret_cast<PublicationMetadata *>(msg.data());

        // Update topic statistics.
        if (this->dataPtr->enabledTopicStatistics.find(topic) !=
            this->dataPtr->enabledTopicStatistics.end())
        {
          this->dataPtr->topicStats[topic].Update(sender,
              meta->stamp, meta->seq);
          this->dataPtr->enabledTopicStatistics[topic](
              this->dataPtr->topicStats[topic]);
        }
      }
    }
    catch(const zmq::error_t &_error)
    {
      std::cerr << "Error: " << _error.what() << std::endl;
      return;
    }

    handlerInfo = this->CheckHandlerInfo(topic);
  }

  MessageInfo info;
  info.SetTopicAndPartition(topic);
  info.SetType(msgType);
  this->TriggerCallbacks(info, data, handlerInfo);
}

//////////////////////////////////////////////////
NodeShared::HandlerInfo NodeShared::CheckHandlerInfo(
    const std::string &_topic) const
{
  HandlerInfo info;

  std::lock_guard<std::recursive_mutex> lk(this->mutex);

  info.haveLocal = this->localSubscribers.normal.Handlers(
        _topic, info.localHandlers);

  info.haveRaw = this->localSubscribers.raw.Handlers(
        _topic, info.rawHandlers);

  return info;
}

//////////////////////////////////////////////////
NodeShared::SubscriberInfo NodeShared::CheckSubscriberInfo(
    const std::string &_topic,
    const std::string &_msgType) const
{
  SubscriberInfo info;

  std::lock_guard<std::recursive_mutex> lk(this->mutex);

  info.haveLocal = this->localSubscribers.normal.Handlers(
        _topic, info.localHandlers);

  info.haveRaw = this->localSubscribers.raw.Handlers(
        _topic, info.rawHandlers);

  info.haveRemote = this->remoteSubscribers.HasTopic(
        _topic, _msgType);

  return info;
}

//////////////////////////////////////////////////
void NodeShared::TriggerCallbacks(
    const MessageInfo &_info,
    const std::string &_msgData,
    const HandlerInfo &_handlerInfo)
{
  this->TriggerCallbacks(_info, _msgData.data(), _msgData.size(),
    _handlerInfo);
}

//////////////////////////////////////////////////
void NodeShared::TriggerCallbacks(
    const MessageInfo &_info,
    const char *_msgData,
    std::size_t _msgSize,
    const HandlerInfo &_handlerInfo)
{
  if (!_handlerInfo.haveLocal && !_handlerInfo.haveRaw)
    return;

  if (_handlerInfo.haveRaw)
  {
    for (const auto &node : _handlerInfo.rawHandlers)
    {
      for (const auto &handler : node.second)
      {
        const RawSubscriptionHandlerPtr &rawHandler = handler.second;
        if (rawHandler)
        {
          if (rawHandler->TypeName() == _info.Type() ||
              rawHandler->TypeName() == kGenericMessageType)
          {
            rawHandler->RunRawCallback(_msgData, _msgSize, _info);
          }
        }
        else
          std::cerr << "Raw subscription handler is NULL" << std::endl;
      }
    }
  }

  if (_handlerInfo.haveLocal)
  {
    // This will be instantiated by the first suitable handler that we
    // encounter. If there is no suitable handler, then we can avoid
    // deserializing the message altogether.
    std::shared_ptr<ProtoMsg> msg;

    for (const auto &node : _handlerInfo.localHandlers)
    {
      for (const auto &handler : node.second)
      {
        const ISubscriptionHandlerPtr &localHandler = handler.second;
        if (localHandler)
        {
          if (localHandler->TypeName() == _info.Type() ||
              localHandler->TypeName() == kGenericMessageType)
          {
            if (!msg)
            {
              // If the message has not been deserialized yet, do it now since
              // we have allegedly found a subscriber which should be able to
              // do it.
              msg = localHandler->CreateMsgFromBuffer(
                _msgData, _msgSize, _info.Type());

              if (!msg)
              {
                // If the message could not be created, then none of the
                // handlers in this process will be able to create it, because
                // protobuf has access to all message types that the current
                // process is linked to. If CreateMsgFromBuffer fails, then we
                // may as well quit.
                return;
              }
            }
            localHandler->RunLocalCallback(*msg, _info);
          }
        }
        else
          std::cerr << "Local subscription handler is NULL" << std::endl;
      }
    }
  }
}

//////////////////////////////////////////////////
void NodeShared::RecvSrvRequest()
{
  if (dataPtr->verbose)
    std::cout << "Message received requesting a service call" << std::endl;

  zmq::message_t msg(0);
  std::string topic;
  std::string sender;
  std::string nodeUuid;
  std::string reqUuid;
  std::string req;
  std::string rep;
  std::string resultStr;
  std::string dstId;
  std::string reqType;
  std::string repType;

  IRepHandlerPtr repHandler;
  bool hasHandler;

  {
    std::lock_guard<std::recursive_mutex> lock(this->mutex);

    try
    {
#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->replier->recv(msg))
#else
      if (!this->dataPtr->replier->recv(&msg, 0))
#endif
        return;

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->replier->recv(msg))
#else
      if (!this->dataPtr->replier->recv(&msg, 0))
#endif
        return;
      topic = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->replier->recv(msg))
#else
      if (!this->dataPtr->replier->recv(&msg, 0))
#endif
        return;
      sender = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->replier->recv(msg))
#else
      if (!this->dataPtr->replier->recv(&msg, 0))
#endif
        return;
      dstId = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->replier->recv(msg))
#else
      if (!this->dataPtr->replier->recv(&msg, 0))
#endif
        return;
      nodeUuid = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->replier->recv(msg))
#else
      if (!this->dataPtr->replier->recv(&msg, 0))
#endif
        return;
      reqUuid = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->replier->recv(msg))
#else
      if (!this->dataPtr->replier->recv(&msg, 0))
#endif
        return;
      req = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->replier->recv(msg))
#else
      if (!this->dataPtr->replier->recv(&msg, 0))
#endif
        return;
      reqType = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->replier->recv(msg))
#else
      if (!this->dataPtr->replier->recv(&msg, 0))
#endif
        return;
      repType = std::string(reinterpret_cast<char *>(msg.data()), msg.size());
    }
    catch(const zmq::error_t &_error)
    {
      std::cerr << "NodeShared::RecvSrvRequest() error parsing request: "
                << _error.what() << std::endl;
      return;
    }

    hasHandler =
      this->dataPtr->repliers.FirstHandler(topic, reqType, repType, repHandler);
  }

  // Get the REP handler.
  if (hasHandler)
  {
    // Run the service call and get the results.
    bool result = repHandler->RunCallback(req, rep);

    // If 'reptype' is msgs::Empty", this is a oneway request
    // and we don't send response
    if (repType == msgs::Empty().GetTypeName())
    {
      return;
    }

    if (result)
      resultStr = "1";
    else
      resultStr = "0";

    {
      std::lock_guard<std::recursive_mutex> lock(this->mutex);
      // I am still not connected to this address.
      if (std::find(this->srvConnections.begin(), this->srvConnections.end(),
            sender) == this->srvConnections.end())
      {
        this->dataPtr->replier->connect(sender.c_str());
        this->srvConnections.push_back(sender);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        if (this->dataPtr->verbose)
        {
          std::cout << "\t* Connected to [" << sender
                    << "] for sending a response" << std::endl;
        }
      }
    }

    // Send the reply.
    try
    {
      std::lock_guard<std::recursive_mutex> lock(this->mutex);
      zmq::message_t response;

      response.rebuild(dstId.size());
      memcpy(response.data(), dstId.data(), dstId.size());
#ifdef GZ_ZMQ_POST_4_3_1
      this->dataPtr->replier->send(response, zmq::send_flags::sndmore);
#else
      this->dataPtr->replier->send(response, ZMQ_SNDMORE);
#endif

      response.rebuild(topic.size());
      memcpy(response.data(), topic.data(), topic.size());
#ifdef GZ_ZMQ_POST_4_3_1
      this->dataPtr->replier->send(response, zmq::send_flags::sndmore);
#else
      this->dataPtr->replier->send(response, ZMQ_SNDMORE);
#endif

      response.rebuild(nodeUuid.size());
      memcpy(response.data(), nodeUuid.data(), nodeUuid.size());
#ifdef GZ_ZMQ_POST_4_3_1
      this->dataPtr->replier->send(response, zmq::send_flags::sndmore);
#else
      this->dataPtr->replier->send(response, ZMQ_SNDMORE);
#endif

      response.rebuild(reqUuid.size());
      memcpy(response.data(), reqUuid.data(), reqUuid.size());
#ifdef GZ_ZMQ_POST_4_3_1
      this->dataPtr->replier->send(response, zmq::send_flags::sndmore);
#else
      this->dataPtr->replier->send(response, ZMQ_SNDMORE);
#endif

      response.rebuild(rep.size());
      memcpy(response.data(), rep.data(), rep.size());
#ifdef GZ_ZMQ_POST_4_3_1
      this->dataPtr->replier->send(response, zmq::send_flags::sndmore);
#else
      this->dataPtr->replier->send(response, ZMQ_SNDMORE);
#endif

      response.rebuild(resultStr.size());
      memcpy(response.data(), resultStr.data(), resultStr.size());
#ifdef GZ_ZMQ_POST_4_3_1
      this->dataPtr->replier->send(response, zmq::send_flags::none);
#else
      this->dataPtr->replier->send(response, 0);
#endif
    }
    catch(const zmq::error_t &_error)
    {
      std::cerr << "NodeShared::RecvSrvRequest() error sending response: "
                << _error.what() << std::endl;
      return;
    }
  }
  // else
  //   std::cerr << "I do not have a service call registered for topic ["
  //             << topic << "]\n";
}

//////////////////////////////////////////////////
void NodeShared::RecvSrvResponse()
{
  if (dataPtr->verbose)
    std::cout << "Message received containing a service call REP" << std::endl;

  zmq::message_t msg(0);
  std::string topic;
  std::string nodeUuid;
  std::string reqUuid;
  std::string rep;
  std::string resultStr;
  bool result;

  IReqHandlerPtr reqHandlerPtr;
  bool hasHandler;

  {
    std::lock_guard<std::recursive_mutex> lock(this->mutex);

    try
    {
#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->responseReceiver->recv(msg))
#else
      if (!this->dataPtr->responseReceiver->recv(&msg, 0))
#endif
        return;

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->responseReceiver->recv(msg))
#else
      if (!this->dataPtr->responseReceiver->recv(&msg, 0))
#endif
        return;
      topic = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->responseReceiver->recv(msg))
#else
      if (!this->dataPtr->responseReceiver->recv(&msg, 0))
#endif
        return;
      nodeUuid = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->responseReceiver->recv(msg))
#else
      if (!this->dataPtr->responseReceiver->recv(&msg, 0))
#endif
        return;
      reqUuid = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->responseReceiver->recv(msg))
#else
      if (!this->dataPtr->responseReceiver->recv(&msg, 0))
#endif
        return;
      rep = std::string(reinterpret_cast<char *>(msg.data()), msg.size());

#ifdef GZ_ZMQ_POST_4_3_1
      if (!this->dataPtr->responseReceiver->recv(msg))
#else
      if (!this->dataPtr->responseReceiver->recv(&msg, 0))
#endif
        return;
      resultStr = std::string(reinterpret_cast<char *>(msg.data()), msg.size());
      result = resultStr == "1";
    }
    catch(const zmq::error_t &_error)
    {
      std::cerr << "NodeShared::RecvSrvResponse() error: "
                << _error.what() << std::endl;
      return;
    }

    hasHandler =
      this->dataPtr->requests.Handler(topic, nodeUuid, reqUuid, reqHandlerPtr);
  }

  if (hasHandler)
  {
    // Notify the result.
    reqHandlerPtr->NotifyResult(rep, result);

    // Remove the handler.
    std::lock_guard<std::recursive_mutex> lock(this->mutex);
    {
      if (!this->dataPtr->requests.RemoveHandler(topic, nodeUuid, reqUuid))
      {
        std::cerr << "NodeShare::RecvSrvResponse(): "
                  << "Error removing request handler" << std::endl;
      }
    }
  }
  else
  {
    std::cerr << "Received a service call response but I don't have a handler"
              << " for it" << std::endl;
  }
}

//////////////////////////////////////////////////
void NodeShared::SendPendingRemoteReqs(const std::string &_topic,
  const std::string &_reqType, const std::string &_repType)
{
  std::string responserAddr;
  std::string responserId;
  SrvAddresses_M addresses;
  this->dataPtr->srvDiscovery->Publishers(_topic, addresses);
  if (addresses.empty())
    return;

  // Find a publisher that offers this service with a particular pair of REQ/REP
  // types.
  bool found = false;
  for (auto &proc : addresses)
  {
    auto &v = proc.second;
    for (auto &pub : v)
    {
      if (pub.ReqTypeName() == _reqType && pub.RepTypeName() == _repType)
      {
        found = true;
        responserAddr = pub.Addr();
        responserId = pub.SocketId();
        break;
      }
    }
    if (found)
      break;
  }

  if (!found)
    return;

  if (dataPtr->verbose)
  {
    std::cout << "Found a service call responser at ["
              << responserAddr << "]" << std::endl;
  }

  std::lock_guard<std::recursive_mutex> lock(this->mutex);

  std::string impl = this->GzImplementation();
  if (impl == "zeromq")
  {
    // I am still not connected to this address.
    if (std::find(this->srvConnections.begin(), this->srvConnections.end(),
          responserAddr) == this->srvConnections.end())
    {
      this->dataPtr->requester->connect(responserAddr.c_str());
      this->srvConnections.push_back(responserAddr);
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      if (this->dataPtr->verbose)
      {
        std::cout << "\t* Connected to [" << responserAddr
                  << "] for service requests" << std::endl;
      }
    }
  }

  // Send all the pending REQs.
  IReqHandler_M reqs;
  if (!this->dataPtr->requests.Handlers(_topic, reqs))
    return;

  for (auto &node : reqs)
  {
    for (auto &req : node.second)
    {
      // Check if this service call has been already requested.
      if (req.second->Requested())
        continue;

      // Check that the pending service call has types that match the responser.
      if (req.second->ReqTypeName() != _reqType ||
          req.second->RepTypeName() != _repType)
      {
        continue;
      }

      auto nodeUuid = req.second->NodeUuid();
      auto reqUuid = req.second->HandlerUuid();

      if (impl == "zeromq")
      {
        // Mark the handler as requested.
        req.second->Requested(true);

        std::string data;
        if (!req.second->Serialize(data))
          continue;

        try
        {
          zmq::message_t msg;

          msg.rebuild(responserId.size());
          memcpy(msg.data(), responserId.data(), responserId.size());
#ifdef GZ_ZMQ_POST_4_3_1
          this->dataPtr->requester->send(msg, zmq::send_flags::sndmore);
#else
          this->dataPtr->requester->send(msg, ZMQ_SNDMORE);
#endif

          msg.rebuild(_topic.size());
          memcpy(msg.data(), _topic.data(), _topic.size());
#ifdef GZ_ZMQ_POST_4_3_1
          this->dataPtr->requester->send(msg, zmq::send_flags::sndmore);
#else
          this->dataPtr->requester->send(msg, ZMQ_SNDMORE);
#endif

          msg.rebuild(this->dataPtr->myRequesterAddress.size());
          memcpy(msg.data(), this->dataPtr->myRequesterAddress.data(),
            this->dataPtr->myRequesterAddress.size());
#ifdef GZ_ZMQ_POST_4_3_1
          this->dataPtr->requester->send(msg, zmq::send_flags::sndmore);
#else
          this->dataPtr->requester->send(msg, ZMQ_SNDMORE);
#endif

          std::string myId = this->responseReceiverId.ToString();
          msg.rebuild(myId.size());
          memcpy(msg.data(), myId.data(), myId.size());
#ifdef GZ_ZMQ_POST_4_3_1
          this->dataPtr->requester->send(msg, zmq::send_flags::sndmore);
#else
          this->dataPtr->requester->send(msg, ZMQ_SNDMORE);
#endif

          msg.rebuild(nodeUuid.size());
          memcpy(msg.data(), nodeUuid.data(), nodeUuid.size());
#ifdef GZ_ZMQ_POST_4_3_1
          this->dataPtr->requester->send(msg, zmq::send_flags::sndmore);
#else
          this->dataPtr->requester->send(msg, ZMQ_SNDMORE);
#endif

          msg.rebuild(reqUuid.size());
          memcpy(msg.data(), reqUuid.data(), reqUuid.size());
#ifdef GZ_ZMQ_POST_4_3_1
          this->dataPtr->requester->send(msg, zmq::send_flags::sndmore);
#else
          this->dataPtr->requester->send(msg, ZMQ_SNDMORE);
#endif

          msg.rebuild(data.size());
          memcpy(msg.data(), data.data(), data.size());
#ifdef GZ_ZMQ_POST_4_3_1
          this->dataPtr->requester->send(msg, zmq::send_flags::sndmore);
#else
          this->dataPtr->requester->send(msg, ZMQ_SNDMORE);
#endif

          msg.rebuild(_reqType.size());
          memcpy(msg.data(), _reqType.data(), _reqType.size());
#ifdef GZ_ZMQ_POST_4_3_1
          this->dataPtr->requester->send(msg, zmq::send_flags::sndmore);
#else
          this->dataPtr->requester->send(msg, ZMQ_SNDMORE);
#endif

          msg.rebuild(_repType.size());
          memcpy(msg.data(), _repType.data(), _repType.size());
#ifdef GZ_ZMQ_POST_4_3_1
          this->dataPtr->requester->send(msg, zmq::send_flags::none);
#else
          this->dataPtr->requester->send(msg, 0);
#endif
        }
        catch(const zmq::error_t& /*ze*/)
        {
          // Debug output.
          // std::cerr << "Error connecting [" << ze.what() << "]\n";
        }
      }
#ifdef HAVE_ZENOH
      else if (impl == "zenoh")
      {
        // Mark the handler as requested only when the query was
        // actually fired: a failed declaration or send leaves it
        // pending so the next responder announcement retries it.
        // Once the query is over the handler leaves the storage, whether
        // it was answered or timed out. A synchronous Node::Request
        // removes its own handler as well; the second removal is a no
        // op. NodeShared outlives every query: it is never destroyed
        // (see Instance()) and the Zenoh timeout bounds the callback.
        auto onDone = [this, _topic, nodeUuid, reqUuid]()
        {
          std::lock_guard<std::recursive_mutex> requestsLock(this->mutex);
          this->dataPtr->requests.RemoveHandler(_topic, nodeUuid, reqUuid);
        };
        if (zenohGet(req.second,
              this->GetOrDeclareZenohQuerier(_topic), _topic, onDone))
        {
          req.second->Requested(true);
        }
      }
#endif

      // Remove the handler associated to this service request. We won't
      // receive a response because this is a oneway request.
      if (_repType == msgs::Empty().GetTypeName())
      {
        this->dataPtr->requests.RemoveHandler(_topic, nodeUuid, reqUuid);
      }
    }
  }
}

//////////////////////////////////////////////////
void NodeShared::OnNewConnection(const MessagePublisher &_pub)
{
  std::string impl = this->GzImplementation();
  if (impl != "zeromq")
    return;

  std::string topic = _pub.Topic();
  std::string addr = _pub.Addr();
  std::string procUuid = _pub.PUuid();

  if (this->dataPtr->verbose)
  {
    std::cout << "Connection callback" << std::endl;
    std::cout << _pub;
  }

  // Collect publishers to register while holding the lock,
  // then call Discovery methods outside the lock to avoid deadlocks.
  std::vector<MessagePublisher> publishersToRegister;

  {
    std::lock_guard<std::recursive_mutex> lock(this->mutex);

    // Check if we are interested in this topic.
    if (this->localSubscribers.HasSubscriber(topic) &&
        this->pUuid.compare(procUuid) != 0)
    {
<<<<<<< HEAD
      // Handle security
      this->dataPtr->SecurityOnNewConnection();

      // I am not connected to the process.
      if (!this->connections.HasPublisher(addr) && this->dataPtr->subscriber)
        this->dataPtr->subscriber->connect(addr.c_str());

      // Add a new filter for the topic.
#ifdef GZ_CPPZMQ_POST_4_7_0
      this->dataPtr->subscriber->set(zmq::sockopt::subscribe, topic);
#else
      this->dataPtr->subscriber->setsockopt(ZMQ_SUBSCRIBE,
          topic.data(), topic.size());
#endif
=======
      // ZMQ sockets are not thread safe and the reception thread is polling
      // the subscriber socket, so let that thread connect and subscribe.
      if (!this->connections.HasPublisher(addr))
      {
        this->dataPtr->SendSubscriberCmd(
          NodeSharedPrivate::SubscriberCmd::kConnect, addr);
      }
      this->dataPtr->SendSubscriberCmd(
        NodeSharedPrivate::SubscriberCmd::kSubscribe, topic);
>>>>>>> d6d21ec (Only touch the ZMQ subscriber socket from the reception thread (#1007))

      // Register the new connection with the publisher.
      this->connections.AddPublisher(_pub);

      if (this->dataPtr->verbose)
        std::cout << "\t* Connected to [" << addr << "] for data\n";

      MessagePublisher pub(_pub);
      pub.SetPUuid(this->pUuid);

      // Hack: We use this field to store the PUuid of the topic publisher.
      pub.SetCtrl(_pub.PUuid());

      std::vector<std::string> handlerNodeUuids =
          this->localSubscribers.NodeUuids(topic, _pub.MsgTypeName());
      for (const std::string &nodeUuid : handlerNodeUuids)
      {
        pub.SetNUuid(nodeUuid);
        publishersToRegister.push_back(pub);
      }
    }
  }

  // Send messages to the publisher outside the lock to avoid deadlocks
  // with Discovery::mutex.
  for (const auto &pub : publishersToRegister)
  {
    this->dataPtr->msgDiscovery->Register(pub);
  }
}

//////////////////////////////////////////////////
void NodeShared::OnNewDisconnection(const MessagePublisher &_pub)
{
  std::lock_guard<std::recursive_mutex> lock(this->mutex);

  std::string topic = _pub.Topic();
  std::string procUuid = _pub.PUuid();
  std::string nUuid = _pub.NUuid();

  if (this->dataPtr->verbose)
  {
    std::cout << "New disconnection detected " << std::endl;
    std::cout << "\tProcess UUID: " << procUuid << std::endl;
  }

  // A remote subscriber[s] has been disconnected.
  if (topic != "" && nUuid != "")
  {
    this->remoteSubscribers.DelPublisherByNode(topic, procUuid, nUuid);

    MessagePublisher connection;
    if (!this->connections.Publisher(topic, procUuid, nUuid, connection))
      return;

    // I am no longer connected.
    this->connections.DelPublisherByNode(topic, procUuid, nUuid);
  }
  else
  {
    // Note: We deliberately don't remove the list of remote subscribers
    // for this process. Remote nodes might suffer package delays (due to WiFi
    // or traffic load) and if we remove them, they won't be able to receive
    // data anymore.

    MsgAddresses_M info;
    if (!this->connections.Publishers(topic, info))
      return;

    // Remove all the connections from the process disonnected.
    this->connections.DelPublishersByProc(procUuid);
  }
}

//////////////////////////////////////////////////
void NodeShared::OnNewSrvConnection(const ServicePublisher &_pub)
{
  std::string topic = _pub.Topic();
  std::string reqType = _pub.ReqTypeName();
  std::string repType = _pub.RepTypeName();

  std::lock_guard<std::recursive_mutex> lock(this->mutex);

  if (this->dataPtr->verbose)
  {
    std::cout << "Service call connection callback" << std::endl;
    std::cout << _pub;
  }

  if (this->GzImplementation() == "zeromq")
  {
    std::string addr = _pub.Addr();

    // I am still not connected to this address.
    if (std::find(this->srvConnections.begin(), this->srvConnections.end(),
          addr) == this->srvConnections.end())
    {
      this->dataPtr->requester->connect(addr.c_str());
      this->srvConnections.push_back(addr);
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      if (this->dataPtr->verbose)
      {
        std::cout << "\t* Connected to [" << addr
                  << "] for service requests" << std::endl;
      }
    }
  }

  // Check if there's a pending service request with this specific combination
  // of request and response types.
  IReqHandlerPtr handler;
  if (this->dataPtr->requests.FirstHandler(topic, reqType, repType, handler))
  {
    {
      std::unique_lock<std::mutex> queueLock(this->dataPtr->srvThreadMutex);
      this->dataPtr->srvQueue.push_back(std::move(_pub));
    }

    this->dataPtr->signalNewSrv.notify_one();
  }
}

//////////////////////////////////////////////////
void NodeShared::OnNewSrvDisconnection(const ServicePublisher &_pub)
{
  std::string addr = _pub.Addr();

  std::lock_guard<std::recursive_mutex> lock(this->mutex);

  // Remove the address from the list of connected addresses.
  this->srvConnections.erase(std::remove(std::begin(this->srvConnections),
    std::end(this->srvConnections), addr.c_str()),
    std::end(this->srvConnections));

  if (this->dataPtr->verbose)
  {
    std::cout << "Service call disconnection callback" << std::endl;
    std::cout << _pub;
  }
}

//////////////////////////////////////////////////
void NodeShared::OnNewRegistration(const MessagePublisher &_pub)
{
  // Discard the message if the destination PUUID is not me.
  if (_pub.Ctrl() != this->pUuid)
    return;

  std::string procUuid = _pub.PUuid();
  std::string nodeUuid = _pub.NUuid();

  if (this->dataPtr->verbose)
  {
    std::cout << "Registering a new remote connection" << std::endl;
    std::cout << "\tProc UUID: [" << procUuid << "]" << std::endl;
    std::cout << "\tNode UUID: [" << nodeUuid << "]" << std::endl;
  }

  // Add a remote subscriber.
  std::lock_guard<std::recursive_mutex> lock(this->mutex);
  this->remoteSubscribers.AddPublisher(_pub);
}

//////////////////////////////////////////////////
void NodeShared::OnEndRegistration(const MessagePublisher &_pub)
{
  // Discard the message if the destination PUUID is not me.
  if (!_pub.Ctrl().empty() && _pub.Ctrl() != this->pUuid)
    return;

  std::string topic = _pub.Topic();
  std::string procUuid = _pub.PUuid();
  std::string nodeUuid = _pub.NUuid();

  if (this->dataPtr->verbose)
  {
    std::cout << "Registering the end of a remote connection" << std::endl;
    std::cout << "\tProc UUID: " << procUuid << std::endl;
    std::cout << "\tNode UUID: [" << nodeUuid << "]" << std::endl;
  }

  // Delete a remote subscriber.
  std::lock_guard<std::recursive_mutex> lock(this->mutex);
  this->remoteSubscribers.DelPublisherByNode(topic, procUuid, nodeUuid);
}

//////////////////////////////////////////////////
void NodeShared::OnSubscribers()
{
  // Get the list of local subscribers while holding the lock.
  std::vector<MessagePublisher> pubs;
  {
    std::lock_guard<std::recursive_mutex> lock(this->mutex);
    pubs = this->localSubscribers.Convert(
      this->dataPtr->myAddress, this->pUuid);
  }

  // Reply to the SUBSCRIBERS_REQ with multiple SUBSCRIBERS_REP.
  // Called outside the lock to avoid deadlocks with Discovery::mutex.
  for (auto const &publisher : pubs)
    this->dataPtr->msgDiscovery->SendSubscribersRep(publisher);
}

//////////////////////////////////////////////////
bool NodeShared::InitializeSockets()
{
  try
  {
    // Set the hostname's ip address.
    this->dataPtr->hostAddr = this->dataPtr->msgDiscovery->HostAddr();

    // Publisher socket listening in a random port.
    std::string anyTcpEp = "tcp://" + this->dataPtr->hostAddr + ":*";

    // Initialize security
    this->dataPtr->SecurityInit();

    int lingerVal = 0;
#ifdef GZ_CPPZMQ_POST_4_7_0
    this->dataPtr->publisher->set(zmq::sockopt::linger, lingerVal);
#else
    this->dataPtr->publisher->setsockopt(ZMQ_LINGER,
        &lingerVal, sizeof(lingerVal));
#endif

    // Set the capacity of the buffer for receiving messages.
    int rcvQueueVal = this->dataPtr->NonNegativeEnvVar(
      "GZ_TRANSPORT_RCVHWM", kDefaultRcvHwm);

#ifdef GZ_CPPZMQ_POST_4_7_0
    this->dataPtr->subscriber->set(zmq::sockopt::rcvhwm, rcvQueueVal);
#else
    this->dataPtr->subscriber->setsockopt(ZMQ_RCVHWM,
          &rcvQueueVal, sizeof(rcvQueueVal));
#endif

    // Set the capacity of the buffer for sending messages.
    int sndQueueVal = this->dataPtr->NonNegativeEnvVar(
      "GZ_TRANSPORT_SNDHWM", kDefaultSndHwm);

#ifdef GZ_CPPZMQ_POST_4_7_0
    this->dataPtr->publisher->set(zmq::sockopt::sndhwm, sndQueueVal);

    this->dataPtr->publisher->bind(anyTcpEp.c_str());
    this->dataPtr->myAddress =
        this->dataPtr->publisher->get(zmq::sockopt::last_endpoint);

    // ResponseReceiver socket listening in a random port.
    std::string id = this->responseReceiverId.ToString();
    this->dataPtr->responseReceiver->set(zmq::sockopt::routing_id, id);
    this->dataPtr->responseReceiver->bind(anyTcpEp.c_str());
    this->dataPtr->myRequesterAddress = this->dataPtr->responseReceiver->get(
        zmq::sockopt::last_endpoint);

    // Replier socket listening in a random port.
    id = this->replierId.ToString();
    this->dataPtr->replier->set(zmq::sockopt::routing_id, id);
    int routeOn = 1;
    this->dataPtr->replier->set(zmq::sockopt::linger, lingerVal);
    this->dataPtr->replier->set(zmq::sockopt::router_mandatory, routeOn);
    this->dataPtr->replier->bind(anyTcpEp.c_str());
    this->dataPtr->myReplierAddress =
        this->dataPtr->replier->get(zmq::sockopt::last_endpoint);

    this->dataPtr->requester->set(zmq::sockopt::linger, lingerVal);
    this->dataPtr->requester->set(zmq::sockopt::router_mandatory, routeOn);
<<<<<<< HEAD
#else
    char bindEndPoint[1024];
    this->dataPtr->publisher->setsockopt(ZMQ_SNDHWM,
        &sndQueueVal, sizeof(sndQueueVal));

    this->dataPtr->publisher->bind(anyTcpEp.c_str());
    size_t size = sizeof(bindEndPoint);
    this->dataPtr->publisher->getsockopt(ZMQ_LAST_ENDPOINT,
        &bindEndPoint, &size);
    this->myAddress = bindEndPoint;

    // ResponseReceiver socket listening in a random port.
    std::string id = this->responseReceiverId.ToString();
    this->dataPtr->responseReceiver->setsockopt(ZMQ_IDENTITY,
        id.c_str(), id.size());
    this->dataPtr->responseReceiver->bind(anyTcpEp.c_str());
    this->dataPtr->responseReceiver->getsockopt(ZMQ_LAST_ENDPOINT,
        &bindEndPoint, &size);
    this->myRequesterAddress = bindEndPoint;

    // Replier socket listening in a random port.
    id = this->replierId.ToString();
    this->dataPtr->replier->setsockopt(ZMQ_IDENTITY, id.c_str(), id.size());
    int RouteOn = 1;
    this->dataPtr->replier->setsockopt(ZMQ_LINGER,
        &lingerVal, sizeof(lingerVal));
    this->dataPtr->replier->setsockopt(ZMQ_ROUTER_MANDATORY,
        &RouteOn, sizeof(RouteOn));
    this->dataPtr->replier->bind(anyTcpEp.c_str());
    this->dataPtr->replier->getsockopt(ZMQ_LAST_ENDPOINT, &bindEndPoint, &size);
    this->myReplierAddress = bindEndPoint;

    this->dataPtr->requester->setsockopt(ZMQ_LINGER,
        &lingerVal, sizeof(lingerVal));
    this->dataPtr->requester->setsockopt(ZMQ_ROUTER_MANDATORY, &RouteOn,
      sizeof(RouteOn));
#endif
=======

    // Inproc pair carrying subscriber commands to the reception thread.
    // Unlimited queues, so a sender holding NodeShared::mutex never blocks.
    std::string cmdEp = "inproc://gz-transport-subscriber-" + this->pUuid;
    for (auto *sock : {this->dataPtr->subscriberCmdSender.get(),
                       this->dataPtr->subscriberCmdReceiver.get()})
    {
      sock->set(zmq::sockopt::linger, lingerVal);
      sock->set(zmq::sockopt::sndhwm, 0);
      sock->set(zmq::sockopt::rcvhwm, 0);
    }
    this->dataPtr->subscriberCmdReceiver->bind(cmdEp);
    this->dataPtr->subscriberCmdSender->connect(cmdEp);
>>>>>>> d6d21ec (Only touch the ZMQ subscriber socket from the reception thread (#1007))
  }
  catch(const zmq::error_t& ze)
  {
    std::cerr << "InitializeSockets() Error: " << ze.what() << std::endl;
    std::cerr << "Gazebo Transport has not been correctly initialized"
              << std::endl;
    return false;
  }

  return true;
}

/////////////////////////////////////////////////
bool NodeShared::TopicPublishers(const std::string &_topic,
                                 SrvAddresses_M &_publishers) const
{
  return this->dataPtr->srvDiscovery->Publishers(_topic, _publishers);
}

/////////////////////////////////////////////////
bool NodeShared::DiscoverService(const std::string &_topic) const
{
  return this->dataPtr->srvDiscovery->Discover(_topic);
}

/////////////////////////////////////////////////
bool NodeShared::AdvertisePublisher(const ServicePublisher &_publisher)
{
  return this->dataPtr->srvDiscovery->Advertise(_publisher);
}

/////////////////////////////////////////////////
int NodeShared::RcvHwm()
{
  if (!this->dataPtr->subscriber)
    return -1;

  int rcvHwm;
  try
  {
#ifdef GZ_CPPZMQ_POST_4_7_0
    rcvHwm = this->dataPtr->subscriber->get(zmq::sockopt::rcvhwm);
#else
    size_t rcvHwmSize = sizeof(rcvHwm);
    this->dataPtr->subscriber->getsockopt(ZMQ_RCVHWM, &rcvHwm, &rcvHwmSize);
#endif
  }
  catch (zmq::error_t &_e)
  {
    return -1;
  }

  return rcvHwm;
}

/////////////////////////////////////////////////
int NodeShared::SndHwm()
{
  if (!this->dataPtr->publisher)
    return -1;

  int sndHwm;
  try
  {
#ifdef GZ_CPPZMQ_POST_4_7_0
    sndHwm = this->dataPtr->publisher->get(zmq::sockopt::sndhwm);
#else
    size_t sndHwmSize = sizeof(sndHwm);
    this->dataPtr->publisher->getsockopt(ZMQ_SNDHWM, &sndHwm, &sndHwmSize);
#endif
  }
  catch (zmq::error_t &_e)
  {
    return -1;
  }

  return sndHwm;
}

//////////////////////////////////////////////////
bool NodeShared::HandlerWrapper::HasSubscriber(
    const std::string &_fullyQualifiedTopic,
    const std::string &_msgType) const
{
  std::shared_ptr<ISubscriptionHandler> normalSubscriberPtr;
  std::shared_ptr<RawSubscriptionHandler> rawSubscriberPtr;

  return this->normal.FirstHandler(
            _fullyQualifiedTopic, _msgType, normalSubscriberPtr)
         || this->raw.FirstHandler(
            _fullyQualifiedTopic, _msgType, rawSubscriberPtr);
}

//////////////////////////////////////////////////
bool NodeShared::HandlerWrapper::HasSubscriber(
    const std::string &_fullyQualifiedTopic) const
{
  return this->normal.HasHandlersForTopic(_fullyQualifiedTopic)
      || this->raw.HasHandlersForTopic(_fullyQualifiedTopic);
}

//////////////////////////////////////////////////
bool NodeShared::HandlerWrapper::HasSubscriberForNode(
    const std::string &_fullyQualifiedTopic, const std::string &_nUuid) const
{
  return this->normal.HasHandlersForNode(_fullyQualifiedTopic, _nUuid)
      || this->raw.HasHandlersForNode(_fullyQualifiedTopic, _nUuid);
}

//////////////////////////////////////////////////
template <typename HandlerT>
static void AppendNodeUuids(const HandlerStorage<HandlerT> &_handlerStorage,
                            const std::string &_fullyQualifiedTopic,
                            const std::string &_msgTypeName,
                            std::vector<std::string> &_uuids)
{
  using HandlerTPtr = std::shared_ptr<HandlerT>;
  std::map<std::string, std::map<std::string, HandlerTPtr>> handlers;

  _handlerStorage.Handlers(_fullyQualifiedTopic, handlers);
  for (const auto &collection : handlers)
  {
    for (const auto &collectionEntry : collection.second)
    {
      const HandlerTPtr &handler = collectionEntry.second;
      const std::string &handlerMsgType = handler->TypeName();
      if (handlerMsgType == _msgTypeName
          || handlerMsgType == kGenericMessageType)
      {
        _uuids.push_back(handler->NodeUuid());
      }
    }
  }
}

//////////////////////////////////////////////////
std::vector<std::string> NodeShared::HandlerWrapper::NodeUuids(
    const std::string &_fullyQualifiedTopic,
    const std::string &_msgTypeName) const
{
  std::vector<std::string> uuids;
  AppendNodeUuids(this->normal, _fullyQualifiedTopic, _msgTypeName, uuids);
  AppendNodeUuids(this->raw, _fullyQualifiedTopic, _msgTypeName, uuids);

  return uuids;
}

//////////////////////////////////////////////////
bool NodeShared::HandlerWrapper::RemoveHandlersForNode(
    const std::string &_fullyQualifiedTopic,
    const std::string &_nUuid)
{
  bool removed = false;
  removed |= this->normal.RemoveHandlersForNode(_fullyQualifiedTopic, _nUuid);
  removed |= this->raw.RemoveHandlersForNode(_fullyQualifiedTopic, _nUuid);

  return removed;
}

//////////////////////////////////////////////////
bool NodeShared::HandlerWrapper::RemoveHandler(
    const std::string &_fullyQualifiedTopic,
    const std::string &_nUuid,
    const std::string &_hUuid)
{
  return this->normal.RemoveHandler(_fullyQualifiedTopic, _nUuid, _hUuid)
      || this->raw.RemoveHandler(_fullyQualifiedTopic, _nUuid, _hUuid);
}

//////////////////////////////////////////////////
std::vector<MessagePublisher> NodeShared::HandlerWrapper::Convert(
    const std::string &_addr, const std::string &_pUuid)
{
  std::vector<MessagePublisher> res;

  for (const auto &[topic, handlerCollection] : this->normal.AllHandlers())
  {
    for (const auto &[nUuid, handlerNode] : handlerCollection)
    {
      for (const auto &[hUuid, handler] : handlerNode)
      {
        res.push_back(MessagePublisher(topic, _addr, "", _pUuid, nUuid,
          handler->TypeName(), AdvertiseMessageOptions()));
      }
    }
  }

  for (const auto &[topic, handlerCollection] : this->raw.AllHandlers())
  {
    for (const auto &[nUuid, handlerNode] : handlerCollection)
    {
      for (const auto &[hUuid, handler] : handlerNode)
      {
        res.push_back(MessagePublisher(topic, _addr, "", _pUuid, nUuid,
          handler->TypeName(), AdvertiseMessageOptions()));
      }
    }
  }

  return res;
}

//////////////////////////////////////////////////
void NodeSharedPrivate::SendSubscriberCmd(SubscriberCmd _cmd,
    const std::string &_arg)
{
  try
  {
<<<<<<< HEAD
#ifdef GZ_CPPZMQ_POST_4_7_0
    this->subscriber->set(zmq::sockopt::plain_username, user);
    this->subscriber->set(zmq::sockopt::plain_password, pass);
#else
    this->subscriber->setsockopt(ZMQ_PLAIN_USERNAME, user.c_str(), user.size());
    this->subscriber->setsockopt(ZMQ_PLAIN_PASSWORD, pass.c_str(), pass.size());
#endif
=======
    // Fails only if the sockets were not initialized, in which case there is
    // no reception thread either.
    if (this->subscriberCmdSender->send(zmq::buffer(&_cmd, sizeof(_cmd)),
          zmq::send_flags::sndmore | zmq::send_flags::dontwait) &&
        this->subscriberCmdSender->send(zmq::buffer(_arg),
          zmq::send_flags::dontwait))
    {
      return;
    }
    std::cerr << "Error sending subscriber command: not connected"
              << std::endl;
  }
  catch(const zmq::error_t &_error)
  {
    std::cerr << "Error sending subscriber command: " << _error.what()
              << std::endl;
  }
}

//////////////////////////////////////////////////
void NodeSharedPrivate::RecvSubscriberCmds()
{
  zmq::message_t cmd;
  zmq::message_t arg;
  try
  {
    while (this->subscriberCmdReceiver->recv(cmd, zmq::recv_flags::dontwait))
    {
      if (!this->subscriberCmdReceiver->recv(arg) ||
          cmd.size() != sizeof(SubscriberCmd))
      {
        continue;
      }

      try
      {
        switch (*cmd.data<SubscriberCmd>())
        {
          case SubscriberCmd::kConnect:
            this->subscriber->connect(arg.to_string());
            break;
          case SubscriberCmd::kSubscribe:
            this->subscriber->set(zmq::sockopt::subscribe, arg.to_string());
            break;
          case SubscriberCmd::kUnsubscribe:
            this->subscriber->set(zmq::sockopt::unsubscribe, arg.to_string());
            break;
          default:
            break;
        }
      }
      catch(const zmq::error_t &_error)
      {
        std::cerr << "Error applying subscriber command: " << _error.what()
                  << std::endl;
      }
    }
  }
  catch(const zmq::error_t &_error)
  {
    std::cerr << "Error receiving subscriber command: " << _error.what()
              << std::endl;
>>>>>>> d6d21ec (Only touch the ZMQ subscriber socket from the reception thread (#1007))
  }
}

//////////////////////////////////////////////////
void NodeSharedPrivate::SecurityInit()
{
  // Security is only applicable to zeromq backend.
  if (this->gzImplementation != "zeromq")
    return;

  // Check if a username and password has been set. If so, then
  // setup a PLAIN authentication server.
  std::string user, pass;
  if (userPass(user, pass))
  {
    // Create the access control thread.
    this->accessControlThread = std::thread(
        &NodeSharedPrivate::AccessControlHandler, this);

    int asPlainSecurityServer = static_cast<int>(
        ZmqPlainSecurityServerOptions::ZMQ_PLAIN_SECURITY_SERVER_ENABLED);

#ifdef GZ_CPPZMQ_POST_4_7_0
    this->publisher->set(zmq::sockopt::plain_server, asPlainSecurityServer);
    this->publisher->set(zmq::sockopt::zap_domain, kGzAuthDomain);
<<<<<<< HEAD
#else
    this->publisher->setsockopt(ZMQ_PLAIN_SERVER,
        &asPlainSecurityServer, sizeof(asPlainSecurityServer));
    this->publisher->setsockopt(ZMQ_ZAP_DOMAIN, kGzAuthDomain,
        std::strlen(kGzAuthDomain));
#endif
=======

    // \todo(anyone): This will cause the subscriber to connect only to secure
    // connections. Would be nice if the subscriber could still connect to
    // unsecure connections. This might require an unsecure and secure
    // subscriber.
    // See issue #74
    this->subscriber->set(zmq::sockopt::plain_username, user);
    this->subscriber->set(zmq::sockopt::plain_password, pass);
>>>>>>> d6d21ec (Only touch the ZMQ subscriber socket from the reception thread (#1007))
  }
}

//////////////////////////////////////////////////
// Access control handler for plain security.
// This function is designed to be run in a thread.
void NodeSharedPrivate::AccessControlHandler()
{
  zmq::socket_t *sock = new zmq::socket_t(*this->context, ZMQ_REP);

  try
  {
    // Bind to the zap address
    sock->bind("inproc://zeromq.zap.01");

    // Get the username and password
    std::string user, pass;
    if (!userPass(user, pass))
    {
      std::cerr << "Username and password not set. "
                << "Authentication is disabled\n";
      sock->close();
      delete sock;
      return;
    }

    std::string sequence;
    std::string domain;
    std::string address;
    std::string routingId;
    std::string mechanism;
    std::string givenUsername;
    std::string givenPassword;
    std::string version;

    zmq::pollitem_t items[] =
    {
      {static_cast<void*>(*sock), 0, ZMQ_POLLIN, 0},
    };

    // Process
    while (!this->exit)
    {
      try
      {
        zmq::poll(&items[0], sizeof(items) / sizeof(items[0]),
            std::chrono::milliseconds(NodeSharedPrivate::Timeout));
      }
      catch(...)
      {
        continue;
      }

      if (items[0].revents & ZMQ_POLLIN)
      {
        // Get the version.
        version = receiveHelper(*sock);
        if (version.empty())
          break;

        // Get remaining data
        sequence = receiveHelper(*sock);
        domain = receiveHelper(*sock);
        address = receiveHelper(*sock);
        routingId = receiveHelper(*sock);
        mechanism = receiveHelper(*sock);
        givenUsername = receiveHelper(*sock);
        givenPassword = receiveHelper(*sock);

        // eliminate unused variable warning when debug statements are commented
        (void)routingId;

        // Debug statements
        // std::cout << "Version[" << version << "]\n";
        // std::cout << "Sequence[" << sequence << "]\n";
        // std::cout << "Domain[" << domain << "]\n";
        // std::cout << "Address[" << address << "]\n";
        // std::cout << "Routing Id[" << routingId << "]\n";
        // std::cout << "Mechanism[" << mechanism << "]\n";
        // std::cout << "Username[" << givenUsername << "] [" << user << "]\n";
        // std::cout << "Pass[" << givenPassword << "] [" << pass << "]\n";

        // Check that we received some kind of address. This could be used
        // in the future to only accept connections from specific addresses.
        if (address.empty())
        {
          sendAuthErrorHelper(*sock, "Invalid address");
          continue;
        }

        // Check the version
        if (version != "1.0")
        {
          sendAuthErrorHelper(*sock, "Invalid version");
          continue;
        }

        // Check the mechanism
        if (mechanism != "PLAIN")
        {
          sendAuthErrorHelper(*sock, "Invalid mechanism");
          continue;
        }

        // Check the domain
        if (std::strcmp(domain.c_str(), kGzAuthDomain) != 0)
        {
          sendAuthErrorHelper(*sock, "Invalid domain");
          continue;
        }

#ifdef GZ_ZMQ_POST_4_3_1
        sendHelper(*sock, version, zmq::send_flags::sndmore);
        sendHelper(*sock, sequence, zmq::send_flags::sndmore);
#else
        sendHelper(*sock, version, ZMQ_SNDMORE);
        sendHelper(*sock, sequence, ZMQ_SNDMORE);
#endif

        // Check the username and password
        if (givenUsername == user && givenPassword == pass)
        {
#ifdef GZ_ZMQ_POST_4_3_1
          sendHelper(*sock, "200", zmq::send_flags::sndmore);
          sendHelper(*sock, "OK", zmq::send_flags::sndmore);
          sendHelper(*sock, "anonymous", zmq::send_flags::sndmore);
          sendHelper(*sock, "", zmq::send_flags::none);
#else
          sendHelper(*sock, "200", ZMQ_SNDMORE);
          sendHelper(*sock, "OK", ZMQ_SNDMORE);
          sendHelper(*sock, "anonymous", ZMQ_SNDMORE);
          sendHelper(*sock, "", 0);
#endif
        }
        else
        {
          sendAuthErrorHelper(*sock, "Invalid username or password");
        }
      }
    }
  }
  catch (...)
  {
    // This catch can be triggered when ctrl-c is pressed and the context is
    // deleted. Capture this case, and quit gracefully.
  }

  sock->close();
  delete sock;
}

/////////////////////////////////////////////////
void NodeSharedPrivate::PublishThread()
{
  // Loop until exits
  while (!this->exit)
  {
    std::unique_ptr<PublishMsgDetails> msgDetails = nullptr;
    // Lock the mutex, and acquire the next message to be published.
    {
      std::unique_lock<std::mutex> queueLock(this->pubThreadMutex);

      // Wait for more messages if the queue is empty. Otherwise get the
      // next message and continue.
      if (this->pubQueue.empty())
      {
        auto now = std::chrono::system_clock::now();
        this->signalNewPub.wait_until(queueLock, now + 500ms,
          [&]{return !this->pubQueue.empty() || this->exit;});
      }

      if (this->pubQueue.empty())
        continue;

      // Stop early on exit.
      if (this->exit)
        break;

      // Get the message
      msgDetails = std::move(this->pubQueue.front());
      this->pubQueue.pop_front();
    }

    // Send the message to all the local handlers.
    for (auto &handler : msgDetails->localHandlers)
    {

      // Check here if we want to ignore local publications.
      if (handler->IgnoreLocalMessages() &&
          msgDetails->publisherNodeUUID == handler->NodeUuid())
      {
        continue;
      }

      try
      {
        handler->RunLocalCallback(*(msgDetails->msgCopy.get()),
            msgDetails->info);
      }
      catch (...)
      {
        if (std::string str;
            google::protobuf::TextFormat::PrintToString(
              *(msgDetails->msgCopy), &str))
        {
          std::cerr << "Exception occurred in a local callback "
          << "on topic [" << msgDetails->info.Topic() << "] with message ["
          << str << "]" << std::endl;
        }
        else
        {
          std::cerr << "Exception occurred in a local callback "
          << "on topic [" << msgDetails->info.Topic() << "]. Unable to show msg"
          << std::endl;
        }
      }
    }

    // Send the message to all the raw handlers.
    for (auto &handler : msgDetails->rawHandlers)
    {
      try
      {
        handler->RunRawCallback(msgDetails->sharedBuffer.get(),
            msgDetails->msgSize, msgDetails->info);
      }
      catch (...)
      {
        if (std::string str;
            google::protobuf::TextFormat::PrintToString(
              *(msgDetails->msgCopy), &str))
        {
          std::cerr << "Exception occurred in a local raw callback "
          << "on topic [" << msgDetails->info.Topic() << "] with message ["
          << str << "]" << std::endl;
        }
        else
        {
          std::cerr << "Exception occurred in a local raw callback "
          << "on topic [" << msgDetails->info.Topic() << "]. Unable to show msg"
          << std::endl;
        }
      }
    }
  }
}

/////////////////////////////////////////////////
void NodeShared::SrvPublishThread()
{
  // Loop until exits
  while (!this->dataPtr->exit)
  {
    ServicePublisher nextSrvPublisher;

    // Lock the mutex, and acquire the next publisher to be checked.
    {
      std::unique_lock<std::mutex> queueLock(this->dataPtr->srvThreadMutex);

      // Wait for more srv publishers if the queue is empty. Otherwise get the
      // next publisher and continue.
      if (this->dataPtr->srvQueue.empty())
      {
        auto now = std::chrono::system_clock::now();
        this->dataPtr->signalNewSrv.wait_until(queueLock, now + 500ms,
          [&]{return !this->dataPtr->srvQueue.empty() || this->dataPtr->exit;});
      }

      if (this->dataPtr->srvQueue.empty())
        continue;

      // Stop early on exit.
      if (this->dataPtr->exit)
        break;

      // Get the message
      nextSrvPublisher = std::move(this->dataPtr->srvQueue.front());
      this->dataPtr->srvQueue.pop_front();
    }

    std::string topic = nextSrvPublisher.Topic();
    std::string reqType = nextSrvPublisher.ReqTypeName();
    std::string repType = nextSrvPublisher.RepTypeName();

    this->SendPendingRemoteReqs(topic, reqType, repType);
  }
}

//////////////////////////////////////////////////
std::optional<transport::TopicStatistics> NodeShared::TopicStats(
    const std::string &_topic) const
{
  if (this->dataPtr->topicStats.find(_topic) != this->dataPtr->topicStats.end())
    return this->dataPtr->topicStats.at(_topic);
  return std::nullopt;
}

//////////////////////////////////////////////////
void NodeShared::EnableStats(const std::string &_topic, bool _enable,
    std::function<void(const TopicStatistics &_stats)> _statCb)
{
  if (_enable)
  {
    this->dataPtr->enabledTopicStatistics.insert({_topic, _statCb});
  }
  else
  {
    this->dataPtr->enabledTopicStatistics.erase(_topic);
    // \todo Also cleanup topicStats.
  }
}

/////////////////////////////////////////////////
int NodeSharedPrivate::NonNegativeEnvVar(const std::string &_envVar,
    int _defaultValue) const
{
  int numVal = _defaultValue;
  std::string strVal;
  if (env(_envVar, strVal))
  {
    try
    {
      numVal = std::stoi(strVal);
    }
    catch (std::invalid_argument &)
    {
      std::cerr << "Unable to convert " << _envVar << " value ["
                << strVal << "] to an integer number. Using ["
                << _defaultValue << "] instead." << std::endl;
    }
    catch (std::out_of_range &)
    {
      std::cerr << "Unable to convert " << _envVar << " value ["
                << strVal << "] to an integer number. This number is "
                << "out of range. Using [" << _defaultValue << "] instead."
                << std::endl;
    }
    if (numVal < 0)
    {
      numVal = _defaultValue;
      std::cerr << "Unable to convert " << _envVar << " value ["
                << strVal << "] to a non-negative number. This number is "
                << "negative. Using [" << _defaultValue << "] instead."
                << std::endl;
    }
  }
  return numVal;
}

/////////////////////////////////////////////////
void NodeShared::AddGlobalRelay(const std::string& _relayAddress)
{
  dataPtr->msgDiscovery->AddRelayAddress(_relayAddress);
  dataPtr->srvDiscovery->AddRelayAddress(_relayAddress);
}

/////////////////////////////////////////////////
std::vector<std::string> NodeShared::GlobalRelays() const
{
  // Merge relays from message and service discovery. They should be identical
  // since they're typically build from the same sources.
  //
  // This is confusing - do we want to add different handling here?
  auto msgRelays = dataPtr->msgDiscovery->RelayAddresses();
  std::set<std::string> msgRelaySet(msgRelays.cbegin(), msgRelays.cend());
  auto srvRelays = dataPtr->srvDiscovery->RelayAddresses();
  std::set<std::string> srvRelaySet(srvRelays.cbegin(), srvRelays.cend());
  srvRelaySet.merge(msgRelaySet);

  return std::vector<std::string>(srvRelaySet.cbegin(), srvRelaySet.cend());
}

/////////////////////////////////////////////////
std::string NodeShared::GzImplementation() const
{
  return this->dataPtr->gzImplementation;
}

#ifdef HAVE_ZENOH
/////////////////////////////////////////////////
std::shared_ptr<zenoh::Session> NodeShared::Session()
{
  return this->dataPtr->session;
}

/////////////////////////////////////////////////
void NodeShared::EnsureZenohSubscription(const std::string &_topic)
{
  // Precondition: caller holds this->mutex.
  auto &subscriptions = this->dataPtr->zenohSubscribers;
  if (subscriptions.count(_topic))
    return;

  // The flag lets MaybeRemoveZenohSubscription retire this subscriber
  // before its (deferred) undeclare completes. Capturing 'this' is safe:
  // NodeShared is never destroyed (see Instance()).
  auto active = std::make_shared<std::atomic<bool>>(true);
  auto dataHandler = [this, _topic, active](const zenoh::Sample &_sample)
  {
    if (!active->load(std::memory_order_acquire))
      return;

    auto attachment = _sample.get_attachment();
    if (!attachment.has_value())
    {
      std::cerr << "NodeShared::EnsureZenohSubscription(): "
                << "Unable to find attachment. Ignoring message..."
                << std::endl;
      return;
    }
    auto msgType = attachment->get().as_string();

    MessageInfo info;
    info.SetTopicAndPartition(_topic);
    info.SetType(msgType);

    HandlerInfo handlerInfo = this->CheckHandlerInfo(_topic);

    // SHM-optimized receive: dispatch from a contiguous view into the SHM
    // buffer when available, falling back to a copied string otherwise.
    withPayloadView(_sample.get_payload(),
      [&](const char *_data, std::size_t _size)
      {
        this->TriggerCallbacks(info, _data, _size, handlerInfo);
      });
  };

  ZenohTopicSubscription subscription;
  subscription.active = active;
  subscription.subscriber = std::make_unique<zenoh::Subscriber<void>>(
    this->dataPtr->session->declare_subscriber(_topic, dataHandler,
      zenoh::closures::none));
  subscriptions[_topic] = std::move(subscription);
}

/////////////////////////////////////////////////
void NodeShared::MaybeRemoveZenohSubscription(const std::string &_topic)
{
  // Precondition: caller holds this->mutex.
  if (this->localSubscribers.HasSubscriber(_topic))
    return;

  auto &subscriptions = this->dataPtr->zenohSubscribers;
  auto it = subscriptions.find(_topic);
  if (it == subscriptions.end())
    return;

  ZenohTopicSubscription subscription = std::move(it->second);
  subscriptions.erase(it);

  // Retire the callback first so a sample racing with the undeclare is
  // not dispatched to handlers registered by a later Subscribe() on the
  // same topic.
  subscription.active->store(false, std::memory_order_release);

  // Undeclaring a Zenoh subscriber waits for its in-flight callbacks.
  // Such a callback may be blocked on this->mutex (held by the caller)
  // or may be the very callback that triggered this unsubscribe, so run
  // the undeclare on a detached thread (same pattern as the handler
  // destructors in SubscriptionHandler.cc and RepHandler.cc).
  std::thread([sub = std::move(subscription.subscriber)]() mutable
  {
    sub.reset();
  }).detach();
}

/////////////////////////////////////////////////
std::shared_ptr<zenoh::Querier>
NodeShared::GetOrDeclareZenohQuerier(const std::string &_service)
{
  std::lock_guard<std::mutex> lock(this->dataPtr->querierCacheMutex);
  auto &cache = this->dataPtr->querierCache;
  auto it = cache.find(_service);
  if (it != cache.end())
    return it->second;

  std::shared_ptr<zenoh::Querier> querier;
  try
  {
    zenoh::Session::QuerierOptions opts =
      zenoh::Session::QuerierOptions::create_default();
    // BEST_MATCHING (Zenoh's default) routes the query to the closest
    // matching queryable. For gz-transport's request/reply semantics
    // (single response expected per service call), this avoids the
    // "wait for ALL queryables" problem that target=ALL exposes when
    // a stale or slow peer is in the network.
    opts.target = zenoh::QueryTarget::Z_QUERY_TARGET_BEST_MATCHING;

    querier = std::make_shared<zenoh::Querier>(
      this->Session()->declare_querier(zenoh::KeyExpr(_service),
                                       std::move(opts)));
  }
  catch (const zenoh::ZException &e)
  {
    std::cerr << "gz-transport zenoh: declare_querier failed for ["
              << _service << "]: " << e.what() << "\n";
    return nullptr;
  }

  cache[_service] = querier;
  return querier;
}
#endif

//////////////////////////////////////////////////
bool NodeShared::Unsubscribe(const std::string &_topic,
  const std::string &_nUuid,
  const NodeOptions &_nOpt,
  const std::string &_hUuid)
{
  // Topic remapping.
  std::string topic = _topic;
  _nOpt.TopicRemap(_topic, topic);

  std::string fullyQualifiedTopic;
  if (!TopicUtils::FullyQualifiedName(_nOpt.Partition(),
    _nOpt.NameSpace(), _topic, fullyQualifiedTopic))
  {
    std::cerr << "Topic [" << _topic << "] is not valid." << std::endl;
    return false;
  }

  // Remove handlers from shared pubQueue to avoid invoking callbacks after
  // unsuscribing to the topic
  if ((_hUuid.empty() && !this->RemoveHandlersFromPubQueue(topic, _nUuid)) ||
      (!_hUuid.empty() &&
       !this->RemoveHandlerFromPubQueue(topic, _nUuid, _hUuid)))
  {
    std::cerr << "Error removing subscription handlers from publish queue "
              << "when unsubscribing from Topic [" << _topic << "]"
              <<  std::endl;
  }

  // Flag to track if we need to notify publishers
  bool shouldNotifyPublishers = false;
  std::string localAddress;
  std::string localPUuid;

  {
    std::lock_guard<std::recursive_mutex> lk(this->mutex);

    // Remove the subscribers for the given topic that belong to this node.
    if (_hUuid.empty())
    {
      this->localSubscribers.RemoveHandlersForNode(
            fullyQualifiedTopic, _nUuid);
    }
    else
    {
      this->localSubscribers.RemoveHandler(
            fullyQualifiedTopic, _nUuid, _hUuid);
    }

    // Check if there are still local subscribers in this node. If so then we
    // are done here. Otherwise, let others know that this node is no longer
    // interested in the topic
    if (this->localSubscribers.HasSubscriberForNode(
              fullyQualifiedTopic, _nUuid))
    {
      return true;
    }

    // No more susbcribers so remove the topic from the list of subscribed
    // topics in this node.
    this->RemoveSubscribedTopic(fullyQualifiedTopic, _nUuid);

    // Remove the filter for this topic if I am the last subscriber.
    if (this->GzImplementation() == "zeromq")
    {
      // The reception thread applies it, so messages already queued may
      // still arrive. They are dropped, since there are no handlers left.
      if (!this->localSubscribers.HasSubscriber(fullyQualifiedTopic))
      {
<<<<<<< HEAD
#ifdef GZ_CPPZMQ_POST_4_7_0
        this->dataPtr->subscriber->set(
          zmq::sockopt::unsubscribe, fullyQualifiedTopic);
#else
        this->dataPtr->subscriber->setsockopt(
          ZMQ_UNSUBSCRIBE, fullyQualifiedTopic.data(),
          fullyQualifiedTopic.size());
#endif
=======
        this->dataPtr->SendSubscriberCmd(
          NodeSharedPrivate::SubscriberCmd::kUnsubscribe, fullyQualifiedTopic);
>>>>>>> d6d21ec (Only touch the ZMQ subscriber socket from the reception thread (#1007))
      }
    }
#ifdef HAVE_ZENOH
    else if (this->GzImplementation() == "zenoh")
      this->MaybeRemoveZenohSubscription(fullyQualifiedTopic);
#endif

    // Prepare to notify publishers outside the lock
    shouldNotifyPublishers = true;
    localAddress = this->dataPtr->myAddress;
    localPUuid = this->pUuid;
  }

  // Notify to the publishers that I am no longer interested in the topic.
  // Called outside the lock to avoid deadlocks with Discovery::mutex.
  if (shouldNotifyPublishers)
  {
    MsgAddresses_M addresses;
    this->dataPtr->msgDiscovery->Publishers(
      fullyQualifiedTopic, addresses);

    for (auto &proc : addresses)
    {
      std::string dstPUuid = proc.first;
      MessagePublisher pub(fullyQualifiedTopic, localAddress,
        dstPUuid, localPUuid, _nUuid,
        kGenericMessageType, AdvertiseMessageOptions());

      this->dataPtr->msgDiscovery->Unregister(pub);
    }

    MessagePublisher pub(fullyQualifiedTopic, localAddress,
      "", localPUuid, _nUuid,
      kGenericMessageType, AdvertiseMessageOptions());

    this->dataPtr->msgDiscovery->Unregister(pub);
  }

  return true;
}

//////////////////////////////////////////////////
std::unordered_set<std::string> &NodeShared::TopicsSubscribed(
    const std::string &_nUuid) const
{
  std::lock_guard<std::recursive_mutex> lk(this->mutex);
  return this->dataPtr->topicsSubscribed[_nUuid];
}

//////////////////////////////////////////////////
bool NodeShared::RemoveSubscribedTopic(
    const std::string &_topic,
    const std::string &_nUuid)
{
  std::lock_guard<std::recursive_mutex> lk(this->mutex);
  if (this->dataPtr->topicsSubscribed.find(_nUuid) ==
      this->dataPtr->topicsSubscribed.end())
  {
    return false;
  }
  return this->dataPtr->topicsSubscribed.at(_nUuid).erase(_topic) > 0;
}

//////////////////////////////////////////////////
bool NodeShared::SubscribeHelper(const std::string &_fullyQualifiedTopic,
                                 const std::string &_nUuid)
{
  {
    std::lock_guard<std::recursive_mutex> lk(this->mutex);
    // Add the topic to the list of subscribed topics (if it was not before).
    this->dataPtr->topicsSubscribed[_nUuid].insert(_fullyQualifiedTopic);
  }

  // Discover the list of nodes that publish on the topic.
  std::string impl = this->GzImplementation();
  if (impl == "zeromq")
  {
    return this->dataPtr->msgDiscovery->Discover(_fullyQualifiedTopic);
  }
  return true;
}

//////////////////////////////////////////////////
bool NodeShared::RemoveHandlersFromPubQueue(const std::string &_topic,
                                            const std::string &_nUuid)
{
  // Remove from pubQueue
  std::unique_lock<std::mutex> queueLock(
      this->dataPtr->pubThreadMutex);
  for (auto &msgDetails : this->dataPtr->pubQueue)
  {
    // check if there is a pub queue with message details that has topic
    // which the node unsubscribes to
    if (msgDetails->info.Topic() != _topic)
      continue;

    // remove local handler if it is a handler for this node
    for (auto handlerIt = msgDetails->localHandlers.begin();
         handlerIt != msgDetails->localHandlers.end();)
    {
      if ((*handlerIt)->NodeUuid() == _nUuid)
      {
        msgDetails->localHandlers.erase(handlerIt);
      }
      else
        ++handlerIt;
    }

    // remove raw handler if it is a handler for this node
    for (auto handlerIt = msgDetails->rawHandlers.begin();
         handlerIt != msgDetails->rawHandlers.end();)
    {
      if ((*handlerIt)->NodeUuid() == _nUuid)
        msgDetails->rawHandlers.erase(handlerIt);
      else
        ++handlerIt;
    }
  }

  return true;
}

//////////////////////////////////////////////////
bool NodeShared::RemoveHandlerFromPubQueue(const std::string &_topic,
                                           const std::string &_nUuid,
                                           const std::string &_hUuid)
{
  // Remove from pubQueue
  std::unique_lock<std::mutex> queueLock(
      this->dataPtr->pubThreadMutex);
  for (auto &msgDetails : this->dataPtr->pubQueue)
  {
    // check if there is a pub queue with message details that has topic
    // which the node unsubscribes to
    if (msgDetails->info.Topic() != _topic)
      continue;

    // remove local handler if it is a handler for this node
    for (auto handlerIt = msgDetails->localHandlers.begin();
         handlerIt != msgDetails->localHandlers.end();)
    {
      if ((*handlerIt)->NodeUuid() == _nUuid &&
          _hUuid == (*handlerIt)->HandlerUuid())
      {
        msgDetails->localHandlers.erase(handlerIt);
      }
      else
      {
        ++handlerIt;
      }
    }

    // remove raw handler if it is a handler for this node
    for (auto handlerIt = msgDetails->rawHandlers.begin();
         handlerIt != msgDetails->rawHandlers.end();)
    {
      if ((*handlerIt)->NodeUuid() == _nUuid &&
          _hUuid == (*handlerIt)->HandlerUuid())
      {
        msgDetails->rawHandlers.erase(handlerIt);
      }
      else
      {
        ++handlerIt;
      }
    }
  }
  return true;
}

//////////////////////////////////////////////////
std::string NodeShared::ReplierAddress() const
{
  return this->dataPtr->myReplierAddress;
}

//////////////////////////////////////////////////
std::string NodeShared::MyAddress() const
{
  return this->dataPtr->myAddress;
}

//////////////////////////////////////////////////
HandlerStorage<IReqHandler> &NodeShared::Requests()
{
  return this->dataPtr->requests;
}

//////////////////////////////////////////////////
HandlerStorage<IRepHandler> &NodeShared::Repliers()
{
  return this->dataPtr->repliers;
}
}  // namespace gz::transport
