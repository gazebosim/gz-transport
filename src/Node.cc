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
#include <gz/msgs/discovery.pb.h>
#include <gz/msgs/statistic.pb.h>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "gz/transport/Helpers.hh"
#include "gz/transport/MessageInfo.hh"
#include "gz/transport/Node.hh"
#include "gz/transport/NodeOptions.hh"
#include "gz/transport/NodeShared.hh"
#include "gz/transport/TopicUtils.hh"
#include "gz/transport/TransportTypes.hh"
#include "gz/transport/Uuid.hh"
#include "gz/transport/WaitHelpers.hh"

#include "NodePrivate.hh"
#include "NodeSharedPrivate.hh"
#include "ShmHelpers.hh"

using namespace gz;
using namespace transport;

namespace gz::transport
{
inline namespace GZ_TRANSPORT_VERSION_NAMESPACE
{
//////////////////////////////////////////////////
int rcvHwm()
{
  return NodeShared::Instance()->RcvHwm();
}

//////////////////////////////////////////////////
int sndHwm()
{
  return NodeShared::Instance()->SndHwm();
}

//////////////////////////////////////////////////
/// \internal
/// \brief Private data for Node::Publisher class.
class Node::PublisherPrivate
{
  /// \brief Default constructor.
  public: PublisherPrivate()
    : shared(NodeShared::Instance())
  {
  }

  /// \brief Constructor
  /// \param[in] _publisher The message publisher.
  public: explicit PublisherPrivate(const MessagePublisher &_publisher)
    : shared(NodeShared::Instance()),
      publisher(_publisher)
  {
  }

#ifdef HAVE_ZENOH
  /// \brief Constructor
  /// \param[in] _publisher The message publisher.
  /// \param[in] _zPub The zenoh publisher.
  /// \param[in] _zToken The zenoh liveliness token.
  public: explicit PublisherPrivate(const MessagePublisher &_publisher,
                                    zenoh::Publisher _zPub,
                                    zenoh::LivelinessToken _zToken)
    : shared(NodeShared::Instance()),
      publisher(_publisher),
      zPub(std::make_unique<zenoh::Publisher>(std::move(_zPub))),
      zToken(std::make_unique<zenoh::LivelinessToken>(std::move(_zToken)))
  {
  }
#endif

  /// \brief Check if this Publisher is ready to send an update based on
  /// publication settings and the clock.
  ///
  /// \return True if it is okay to publish, false otherwise.
  public: bool ThrottledUpdateReady() const
  {
    if (!this->publisher.Options().Throttled())
      return true;

    Timestamp now = std::chrono::steady_clock::now();

    std::lock_guard<std::mutex> lk(this->mutex);
    auto elapsed = now - this->lastCbTimestamp;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
          elapsed).count() >= this->periodNs;
  }

  /// \brief Check if this Publisher is ready to send an update based on
  /// publication settings and the clock.
  ///
  /// This additionally advances the internal timestamp by one period.
  ///
  /// \return True if it is okay to publish, false otherwise.
  public: bool UpdateThrottling()
  {
    if (!this->publisher.Options().Throttled())
      return true;

    if (!this->ThrottledUpdateReady())
      return false;

    // Update the last callback execution.
    std::lock_guard<std::mutex> lk(this->mutex);
    this->lastCbTimestamp = std::chrono::steady_clock::now();
    return true;
  }

  /// \brief Check if this Publisher is valid
  /// \return True if we have a topic to publish to, otherwise false.
  public: bool Valid()
  {
    return !this->publisher.Topic().empty();
  }

  /// \brief Destructor.
  public: virtual ~PublisherPrivate()
  {
    std::lock_guard<std::recursive_mutex> lk(this->shared->mutex);
    // Notify the discovery service to unregister and unadvertise my topic.
    if (!this->shared->dataPtr->msgDiscovery->Unadvertise(
           this->publisher.Topic(), this->publisher.NUuid()))
    {
      std::cerr << "~PublisherPrivate() Error unadvertising topic ["
                << this->publisher.Topic() << "]" << std::endl;
    }
  }

  /// \brief Create a MessageInfo object for this Publisher
  MessageInfo CreateMessageInfo()
  {
    MessageInfo info;

    // Set the topic and the partition at the same time
    info.SetTopicAndPartition(this->publisher.Topic());

    // Set the message type name
    info.SetType(this->publisher.MsgTypeName());

    return info;
  }

  /// \brief Start a publication for the publish thread: the message
  /// information and the local and raw handlers that take this
  /// publisher's message type. The caller adds the message data.
  /// \param[in] _subscribers The subscribers of this publisher's topic.
  /// \param[in] _caller Name of the calling function, for errors.
  /// \return The new publication.
  public: std::unique_ptr<NodeSharedPrivate::PublishMsgDetails>
  LocalPublication(const NodeShared::SubscriberInfo &_subscribers,
                   const char *_caller) const
  {
    std::unique_ptr<NodeSharedPrivate::PublishMsgDetails> details(
      new NodeSharedPrivate::PublishMsgDetails);
    const std::string &msgType = this->publisher.MsgTypeName();
    details->info.SetTopicAndPartition(this->publisher.Topic());
    details->info.SetType(msgType);
    details->info.SetIntraProcess(true);
    details->publisherNodeUUID = this->publisher.NUuid();

    if (_subscribers.haveLocal)
    {
      for (const auto &node : _subscribers.localHandlers)
      {
        for (const auto &handler : node.second)
        {
          if (!handler.second)
          {
            std::cerr << "Node::Publisher::" << _caller << "(): "
                      << "NULL local subscription handler" << std::endl;
            continue;
          }

          if (handler.second->TypeName() != kGenericMessageType &&
              handler.second->TypeName() != msgType)
          {
            continue;
          }

          details->localHandlers.push_back(handler.second);
        }
      }
    }

    if (_subscribers.haveRaw)
    {
      for (const auto &node : _subscribers.rawHandlers)
      {
        for (const auto &handler : node.second)
        {
          const RawSubscriptionHandlerPtr &rawHandler = handler.second;

          if (!rawHandler)
          {
            std::cerr << "Node::Publisher::" << _caller << "(): "
                      << "NULL raw subscription handler" << std::endl;
            continue;
          }

          if (rawHandler->TypeName() != kGenericMessageType &&
              rawHandler->TypeName() != msgType)
          {
            continue;
          }

          details->rawHandlers.push_back(rawHandler);
        }
      }
    }

    return details;
  }

  /// \brief Queue a publication for the publish thread, which runs the
  /// local and raw callbacks asynchronously.
  /// \param[in] _details The publication.
  public: void Enqueue(
    std::unique_ptr<NodeSharedPrivate::PublishMsgDetails> _details) const
  {
    {
      std::unique_lock<std::mutex> queueLock(
          this->shared->dataPtr->pubThreadMutex);
      this->shared->dataPtr->pubQueue.push_back(std::move(_details));
    }

    this->shared->dataPtr->signalNewPub.notify_one();
  }

  /// \brief Send a serialized message to the remote subscribers, if any:
  /// the Zenoh SHM chunk when there is one, the heap buffer otherwise,
  /// whose ownership passes to ZeroMQ or Zenoh.
  /// \param[in] _impl The transport implementation.
  /// \param[in] _haveRemote Whether there are remote subscribers.
  /// \param[in] _msgBuffer The heap buffer, released when sent.
  /// \param[in] _msgSize Size in bytes of the serialized message.
  /// \param[in] _shmChunk The SHM chunk, used if not empty (Zenoh only).
  /// \return False if ZeroMQ could not send it or _impl is unknown.
  public: bool PublishRemote(const std::string &_impl, bool _haveRemote,
                             std::unique_ptr<char[]> &_msgBuffer,
                             std::size_t _msgSize
#ifdef HAVE_ZENOH
                             , ShmChunk &_shmChunk
#endif
                             ) const
  {
    if (_impl == "zeromq")
    {
      if (!_haveRemote)
        return true;
      // ZeroMQ calls the deallocator once the message is sent.
      auto deallocator = [](void *_buffer, void *)
      {
        delete[] reinterpret_cast<char *>(_buffer);
      };
      return this->shared->Publish(this->publisher.Topic(),
        _msgBuffer.release(), _msgSize, deallocator,
        this->publisher.MsgTypeName());
    }
#ifdef HAVE_ZENOH
    if (_impl == "zenoh")
    {
      if (!_haveRemote)
        return true;
      zenoh::Publisher::PutOptions options;
      options.attachment = this->publisher.MsgTypeName();
      if (_shmChunk)
      {
        this->zPub->put(_shmChunk.TakeBytes(), std::move(options));
      }
      else
      {
        auto deleter = [](uint8_t *_buffer) { delete[] _buffer; };
        this->zPub->put(
          zenoh::Bytes(reinterpret_cast<uint8_t *>(_msgBuffer.release()),
                       _msgSize, deleter),
          std::move(options));
      }
      return true;
    }
#endif
    return false;
  }

  /// \brief Pointer to the object shared between all the nodes within the
  /// same process.
  public: NodeShared *shared = nullptr;

  /// \brief The message publisher.
  public: MessagePublisher publisher;

#ifdef HAVE_ZENOH
  /// \brief The zenoh publisher. Destroyed (undeclared) with this
  /// object: publishers run no user callbacks, so the undeclare has
  /// nothing to wait on. The undeclare also emits the liveliness
  /// DELETE that lets remote sessions forget this publisher
  /// immediately.
  public: std::unique_ptr<zenoh::Publisher> zPub;

  /// \brief The liveliness token.
  public: std::unique_ptr<zenoh::LivelinessToken> zToken;
#endif

  /// \brief Timestamp of the last callback executed.
  public: Timestamp lastCbTimestamp;

  /// \brief If throttling is enabled, the minimum period for receiving a
  /// message in nanoseconds.
  public: double periodNs = 0.0;

  /// \brief Mutex to protect the node::publisher from race conditions.
  public: mutable std::mutex mutex;
};

//////////////////////////////////////////////////
/// \internal
/// \brief Private data for Node::Subscriber class.
class Node::SubscriberPrivate
{
  /// \brief Constructor
  public: SubscriberPrivate()
    : shared(NodeShared::Instance())
  {
  }

  /// \brief Check if this subscriber is valid
  /// \return True if topic, node and handler ids are not empty.
  public: bool Valid()
  {
    return !this->topic.empty() && !this->hUuid.empty() &&
           !this->nUuid.empty();
  }

  /// \brief Pointer to the object shared between all the nodes within the
  /// same process.
  public: NodeShared *shared = nullptr;

  /// \brief Topic name
  public: std::string topic;

  /// \brief Node UUID
  public: std::string nUuid;

  /// \brief Node options
  public: NodeOptions nOpts;

  /// \brief Handler UUID
  public: std::string hUuid;
};

//////////////////////////////////////////////////
Node::Subscriber::Subscriber()
  : dataPtr(std::make_shared<SubscriberPrivate>())
{
}

//////////////////////////////////////////////////
Node::Subscriber::Subscriber(const std::string &_topic,
                             const std::string &_nUuid,
                             const NodeOptions &_nOpts,
                             const std::string &_hUuid)
  : dataPtr(std::make_shared<SubscriberPrivate>())
{
  this->dataPtr->topic = _topic;
  this->dataPtr->nUuid = _nUuid;
  this->dataPtr->nOpts = _nOpts;
  this->dataPtr->hUuid = _hUuid;
}

//////////////////////////////////////////////////
Node::Subscriber::~Subscriber()
{
  this->Unsubscribe();
}

//////////////////////////////////////////////////
bool Node::Subscriber::Unsubscribe()
{
  if (!this->Valid())
    return false;

  bool res = this->dataPtr->shared->Unsubscribe(this->dataPtr->topic,
      this->dataPtr->nUuid, this->dataPtr->nOpts, this->dataPtr->hUuid);

  // Invalidate the subscriber
  this->dataPtr->topic.clear();
  this->dataPtr->nUuid.clear();
  this->dataPtr->hUuid.clear();
  this->dataPtr->nOpts = NodeOptions();

  return res;
}

//////////////////////////////////////////////////
Node::Subscriber::operator bool()
{
  return this->Valid();
}

//////////////////////////////////////////////////
Node::Subscriber::operator bool() const
{
  return this->Valid();
}

//////////////////////////////////////////////////
bool Node::Subscriber::Valid() const
{
  return this->dataPtr->Valid();
}

//////////////////////////////////////////////////
Node::Subscriber::Subscriber(Node::Subscriber &&_other)
  : dataPtr(std::make_shared<SubscriberPrivate>())
{
  *this = std::move(_other);
}

//////////////////////////////////////////////////
Node::Subscriber &Node::Subscriber::operator=(Node::Subscriber &&_other)
{
  this->dataPtr->topic = _other.dataPtr->topic;
  this->dataPtr->nUuid = _other.dataPtr->nUuid;
  this->dataPtr->hUuid = _other.dataPtr->hUuid;
  this->dataPtr->nOpts = _other.dataPtr->nOpts;

  // Invalidate the other subscriber so it does not remove
  // the subscription handler when it is destroyed.
  _other.dataPtr->topic.clear();
  _other.dataPtr->nUuid.clear();
  _other.dataPtr->hUuid.clear();
  _other.dataPtr->nOpts = NodeOptions();

  return *this;
}

//////////////////////////////////////////////////
Node::Publisher::Publisher()
  : dataPtr(std::make_shared<PublisherPrivate>())
{
}

//////////////////////////////////////////////////
Node::Publisher::Publisher(const MessagePublisher &_publisher)
  : dataPtr(std::make_shared<PublisherPrivate>(_publisher))
{
  if (this->dataPtr->publisher.Options().Throttled())
  {
    this->dataPtr->periodNs =
      1e9 / this->dataPtr->publisher.Options().MsgsPerSec();
  }
}

#ifdef HAVE_ZENOH
//////////////////////////////////////////////////
Node::Publisher::Publisher(const MessagePublisher &_publisher,
                           zenoh::Publisher &&_zPub,
                           zenoh::LivelinessToken &&_zToken)
  : dataPtr(std::make_shared<PublisherPrivate>(
    _publisher, std::move(_zPub), std::move(_zToken)))
{
  if (this->dataPtr->publisher.Options().Throttled())
  {
    this->dataPtr->periodNs =
      1e9 / this->dataPtr->publisher.Options().MsgsPerSec();
  }
}
#endif

//////////////////////////////////////////////////
Node::Publisher::~Publisher()
{
}

//////////////////////////////////////////////////
Node::Publisher::operator bool()
{
  return this->Valid();
}

//////////////////////////////////////////////////
Node::Publisher::operator bool() const
{
  return this->Valid();
}

//////////////////////////////////////////////////
bool Node::Publisher::Valid() const
{
  return this->dataPtr->Valid();
}

//////////////////////////////////////////////////
bool Node::Publisher::HasConnections() const
{
  auto &publisher = this->dataPtr->publisher;
  const std::string &topic = publisher.Topic();
  const std::string &msgType = publisher.MsgTypeName();

  auto *shared = this->dataPtr->shared;
  shared->dataPtr->UpdateRemoteSubscribers(*shared);
  std::lock_guard<std::recursive_mutex> lk(shared->mutex);

  return this->Valid() &&
    (shared->localSubscribers.HasSubscriber(topic, msgType) ||
     shared->dataPtr->HasRemoteSubscriber(topic, msgType,
       shared->remoteSubscribers));
}

//////////////////////////////////////////////////
bool Node::Publisher::Publish(const ProtoMsg &_msg)
{
  if (!this->Valid())
    return false;

  const std::string &publisherMsgType = this->dataPtr->publisher.MsgTypeName();

  // Check that the msg type matches the topic type previously advertised.
  if (publisherMsgType != _msg.GetTypeName())
  {
    std::cerr << "Node::Publisher::Publish() Type mismatch.\n"
              << "\t* Type advertised: "
              << this->dataPtr->publisher.MsgTypeName()
              << "\n\t* Type published: " << _msg.GetTypeName() << std::endl;
    return false;
  }

  // Check the publication throttling option.
  if (!this->UpdateThrottling())
    return true;

  const std::string &publisherTopic = this->dataPtr->publisher.Topic();

  auto *shared = this->dataPtr->shared;
  shared->dataPtr->UpdateRemoteSubscribers(*shared);
  const NodeShared::SubscriberInfo &subscribers =
      shared->CheckSubscriberInfo(publisherTopic, publisherMsgType);

  // The serialized message size and buffer.
#if GOOGLE_PROTOBUF_VERSION >= 3004000
  const std::size_t msgSize = static_cast<std::size_t>(_msg.ByteSizeLong());
#else
  const std::size_t msgSize = static_cast<std::size_t>(_msg.ByteSize());
#endif

  // Get the transport implementation once for use throughout.
  std::string impl = this->dataPtr->shared->GzImplementation();

  // Serialized data source — points into either the SHM buffer (zero-copy)
  // or a heap buffer (fallback). Both paths below set this so that local/raw
  // subscriber handling can use a single code path.
  std::unique_ptr<char[]> msgBuffer;
  const char *serializedData = nullptr;

#ifdef HAVE_ZENOH
  // Direct-to-SHM serialization: allocate a SHM buffer and serialize into
  // it, skipping the intermediate heap buffer entirely. This eliminates
  // one malloc + one memcpy compared to the heap path. Only attempted when
  // the message actually leaves through Zenoh (remote subscribers);
  // local/raw-only publications serialize to heap.
  ShmChunk shmChunk;
  if (impl == "zenoh" && subscribers.haveRemote)
  {
    shmChunk = allocShmChunk(
      this->dataPtr->shared->dataPtr->zenohShm, msgSize);
    if (shmChunk && _msg.SerializeToArray(shmChunk.Data(), msgSize))
      serializedData = reinterpret_cast<const char *>(shmChunk.Data());
    else
      shmChunk = ShmChunk();
  }
#endif

  // Heap fallback: SHM not available, disabled, or not using zenoh.
  if (!serializedData && (subscribers.haveRaw || subscribers.haveRemote))
  {
    // Note: default-initialized on purpose; make_unique would zero the
    // buffer before it is overwritten by the serializer.
    msgBuffer.reset(new char[msgSize]);
    if (!_msg.SerializeToArray(msgBuffer.get(), msgSize))
    {
      std::cerr << "Node::Publisher::Publish(): Error serializing data"
                << std::endl;
      return false;
    }
    serializedData = msgBuffer.get();
  }

  // Local and raw subscribers.
  if (subscribers.haveLocal || subscribers.haveRaw)
  {
    std::unique_ptr<NodeSharedPrivate::PublishMsgDetails> pubMsgDetails =
      this->dataPtr->LocalPublication(subscribers, "Publish");

    pubMsgDetails->msgCopy.reset(_msg.New());
    pubMsgDetails->msgCopy->CopyFrom(_msg);

    if (!pubMsgDetails->rawHandlers.empty())
    {
      pubMsgDetails->msgSize = msgSize;
      pubMsgDetails->sharedBuffer.reset(new char[msgSize]);
      memcpy(pubMsgDetails->sharedBuffer.get(), serializedData, msgSize);
    }

    this->dataPtr->Enqueue(std::move(pubMsgDetails));
  }

  // Handle remote subscribers (the type was checked above).
  return this->dataPtr->PublishRemote(impl, subscribers.haveRemote,
                                      msgBuffer, msgSize
#ifdef HAVE_ZENOH
                                      , shmChunk
#endif
                                      );
}

//////////////////////////////////////////////////
bool Node::Publisher::PublishRaw(
    const std::string &_msgData,
    const std::string &_msgType)
{
  if (!this->Valid())
    return false;

  const std::string &publisherMsgType = this->dataPtr->publisher.MsgTypeName();

  if (publisherMsgType != _msgType && publisherMsgType != kGenericMessageType)
  {
    std::cerr << "Node::Publisher::PublishRaw() type mismatch.\n"
              << "\t* Type advertised: "
              << this->dataPtr->publisher.MsgTypeName()
              << "\n\t* Type published: " << _msgType << std::endl;
    return false;
  }

  if (!this->UpdateThrottling())
    return true;

  const std::string &topic = this->dataPtr->publisher.Topic();

  auto *shared = this->dataPtr->shared;
  shared->dataPtr->UpdateRemoteSubscribers(*shared);
  const NodeShared::SubscriberInfo &subscribers =
      shared->CheckSubscriberInfo(topic, _msgType);

  MessageInfo info;
  info.SetTopicAndPartition(topic);
  info.SetType(_msgType);
  info.SetIntraProcess(true);

  // Trigger local subscribers.
  this->dataPtr->shared->TriggerCallbacks(info, _msgData, subscribers);

  // Remote subscribers. Note that the data is already presumed to be
  // serialized, so we just pass it along for publication.
  if (subscribers.haveRemote)
  {
    std::string impl = this->dataPtr->shared->GzImplementation();
    if (impl == "zeromq")
    {
      const std::size_t msgSize = _msgData.size();
      char *msgBuffer = static_cast<char *>(new char[msgSize]);
      memcpy(msgBuffer, _msgData.c_str(), msgSize);

      auto myDeallocator = [](void *_buffer, void * /*_hint*/)
      {
        delete[] reinterpret_cast<char*>(_buffer);
      };

      if (!this->dataPtr->shared->Publish(
            this->dataPtr->publisher.Topic(),
            msgBuffer, msgSize, myDeallocator, _msgType))
      {
        return false;
      }
    }
#ifdef HAVE_ZENOH
    else if (impl == "zenoh")
    {
      zenoh::Publisher::PutOptions options;
      options.attachment = this->dataPtr->publisher.MsgTypeName();
      this->dataPtr->zPub->put(_msgData, std::move(options));
    }
#endif
    else
      return false;
  }

  return true;
}

//////////////////////////////////////////////////
bool Node::Publisher::PublishInPlace(
    std::size_t _msgSize,
    const std::function<bool(char *_buffer)> &_serialize)
{
  if (!this->Valid())
    return false;

  const std::string &msgType = this->dataPtr->publisher.MsgTypeName();
  if (msgType == kGenericMessageType)
  {
    std::cerr << "Node::Publisher::PublishInPlace(): in-place serialization "
              << "needs a publisher advertised with a message type"
              << std::endl;
    return false;
  }

  if (!this->UpdateThrottling())
    return true;

  const std::string &topic = this->dataPtr->publisher.Topic();
  const NodeShared::SubscriberInfo &subscribers =
      this->dataPtr->shared->CheckSubscriberInfo(topic, msgType);
  if (!subscribers.haveLocal && !subscribers.haveRaw &&
      !subscribers.haveRemote)
  {
    return true;
  }

  const std::string impl = this->dataPtr->shared->GzImplementation();

  // The outgoing buffer: SHM when Zenoh can deliver the payload through it,
  // a heap buffer whose ownership passes to the transport otherwise.
  char *buffer = nullptr;
  std::unique_ptr<char[]> msgBuffer;
#ifdef HAVE_ZENOH
  ShmChunk shmChunk;
  if (impl == "zenoh" && subscribers.haveRemote)
  {
    shmChunk = allocShmChunk(
      this->dataPtr->shared->dataPtr->zenohShm, _msgSize);
    buffer = reinterpret_cast<char *>(shmChunk.Data());
  }
#endif
  if (!buffer)
  {
    // Default-initialized on purpose: _serialize overwrites it.
    msgBuffer.reset(new char[_msgSize]);
    buffer = msgBuffer.get();
  }

  if (!_serialize(buffer))
    return false;

  // Local and raw subscribers, as in Publish(): their callbacks run on the
  // publish thread, never in the caller's (which may hold a lock a callback
  // takes), in publication order with Publish(). They need data of their
  // own: a copy of the buffer for the raw ones, the message parsed from it
  // for the others. Remote subscribers keep the zero-copy path below.
  if (subscribers.haveLocal || subscribers.haveRaw)
  {
    std::unique_ptr<NodeSharedPrivate::PublishMsgDetails> pubMsgDetails =
      this->dataPtr->LocalPublication(subscribers, "PublishInPlace");

    if (!pubMsgDetails->localHandlers.empty())
    {
      // Protobuf knows every type linked into this process: if one handler
      // can't parse the message, none can.
      pubMsgDetails->msgCopy = pubMsgDetails->localHandlers.front()->
        CreateMsgFromBuffer(buffer, _msgSize, msgType);
      if (!pubMsgDetails->msgCopy)
      {
        std::cerr << "Node::Publisher::PublishInPlace(): cannot create a "
                  << "[" << msgType << "] message for the local "
                  << "subscribers of [" << topic << "]" << std::endl;
        pubMsgDetails->localHandlers.clear();
      }
    }

    if (!pubMsgDetails->rawHandlers.empty())
    {
      pubMsgDetails->msgSize = _msgSize;
      if (!subscribers.haveRemote)
      {
        // Nobody else needs the heap buffer (SHM is used only for remote
        // subscribers): hand it over instead of copying it.
        pubMsgDetails->sharedBuffer = std::move(msgBuffer);
      }
      else
      {
        pubMsgDetails->sharedBuffer.reset(new char[_msgSize]);
        memcpy(pubMsgDetails->sharedBuffer.get(), buffer, _msgSize);
      }
    }

    if (!pubMsgDetails->localHandlers.empty() ||
        !pubMsgDetails->rawHandlers.empty())
    {
      this->dataPtr->Enqueue(std::move(pubMsgDetails));
    }
  }

  if (!subscribers.haveRemote)
    return true;

  return this->dataPtr->PublishRemote(impl, subscribers.haveRemote,
                                      msgBuffer, _msgSize
#ifdef HAVE_ZENOH
                                      , shmChunk
#endif
                                      );
}

//////////////////////////////////////////////////
bool Node::Publisher::ThrottledUpdateReady() const
{
  return this->dataPtr->ThrottledUpdateReady();
}

//////////////////////////////////////////////////
bool Node::Publisher::UpdateThrottling()
{
  return this->dataPtr->UpdateThrottling();
}

//////////////////////////////////////////////////
Node::Node(const NodeOptions &_options)
  : dataPtr(new NodePrivate())
{
  // Generate the node UUID.
  Uuid uuid;
  this->dataPtr->nUuid = uuid.ToString();

  // Save the options.
  this->dataPtr->options = _options;
}

//////////////////////////////////////////////////
Node::Node():
  Node(gz::transport::NodeOptions())
{
}

//////////////////////////////////////////////////
Node::~Node()
{
  // Unsubscribe from all the topics.
  auto subsTopics = this->SubscribedTopics();
  for (auto const &topic : subsTopics)
    this->Unsubscribe(topic);

  // The list of subscribed topics should be empty.
  assert(this->SubscribedTopics().empty());

  // Unadvertise all my services.
  auto advServices = this->AdvertisedServices();
  for (auto const &service : advServices)
  {
    if (!this->UnadvertiseSrv(service))
    {
      std::cerr << "Node::~Node(): Error unadvertising service ["
                << service << "]" << std::endl;
    }
  }

  // The list of advertised services should be empty.
  assert(this->AdvertisedServices().empty());
}

//////////////////////////////////////////////////
std::vector<std::string> Node::AdvertisedTopics() const
{
  std::vector<std::string> v;
  std::unordered_set<std::string> result;
  std::vector<MessagePublisher> pubs;

  {
    std::lock_guard<std::recursive_mutex> lk(this->dataPtr->shared->mutex);

    auto pUUID = this->dataPtr->shared->pUuid;
    auto &info = this->dataPtr->shared->dataPtr->msgDiscovery->Info();
    info.PublishersByNode(pUUID, this->NodeUuid(), pubs);
  }

  // Copy the topics to a std::set for removing duplications.
  for (auto const &pub : pubs)
    result.insert(pub.Topic());

  // Remove the partition information and convert to std::vector.
  for (auto topic : result)
  {
    topic.erase(0, topic.find_last_of("@") + 1);
    v.push_back(topic);
  }

  return v;
}

//////////////////////////////////////////////////
std::vector<std::string> Node::SubscribedTopics() const
{
  std::vector<std::string> v;

  std::lock_guard<std::recursive_mutex> lk(this->dataPtr->shared->mutex);

  // I'm a real subscriber if I have interest in a topic and I know a publisher.
  for (auto topic : this->TopicsSubscribed())
  {
    // Remove the partition information from the topic.
    topic.erase(0, topic.find_last_of("@") + 1);
    v.push_back(topic);
  }

  return v;
}

//////////////////////////////////////////////////
bool Node::Unsubscribe(const std::string &_topic)
{
  return this->dataPtr->shared->Unsubscribe(
      _topic, this->dataPtr->nUuid, this->Options());
}

//////////////////////////////////////////////////
std::vector<std::string> Node::AdvertisedServices() const
{
  std::vector<std::string> v;

  std::lock_guard<std::recursive_mutex> lk(this->dataPtr->shared->mutex);

  for (auto service : this->dataPtr->srvsAdvertised)
  {
    // Remove the partition information from the service name.
    service.erase(0, service.find_last_of("@") + 1);
    v.push_back(service);
  }

  return v;
}

//////////////////////////////////////////////////
bool Node::UnadvertiseSrv(const std::string &_topic)
{
  // Topic remapping.
  std::string topic = _topic;
  this->Options().TopicRemap(_topic, topic);

  std::string fullyQualifiedTopic;
  if (!TopicUtils::FullyQualifiedName(this->Options().Partition(),
    this->Options().NameSpace(), _topic, fullyQualifiedTopic))
  {
    std::cerr << "Service [" << _topic << "] is not valid." << std::endl;
    return false;
  }

  std::lock_guard<std::recursive_mutex> lk(this->dataPtr->shared->mutex);

  // Remove the topic from the list of advertised topics in this node.
  this->dataPtr->srvsAdvertised.erase(fullyQualifiedTopic);

  // Remove all the REP handlers for this node.
  this->dataPtr->shared->Repliers().RemoveHandlersForNode(
    fullyQualifiedTopic, this->dataPtr->nUuid);

  // Notify the discovery service to unregister and unadvertise my services.
  if (!this->dataPtr->shared->dataPtr->srvDiscovery->Unadvertise(
        fullyQualifiedTopic, this->dataPtr->nUuid))
  {
    return false;
  }

  return true;
}

//////////////////////////////////////////////////
void Node::TopicList(std::vector<std::string> &_topics) const
{
  std::vector<std::string> allTopics;
  _topics.clear();

  this->dataPtr->shared->dataPtr->msgDiscovery->TopicList(allTopics);

  // Add the topics subscribed within this process. They are not part of the
  // discovery information because a process discards its own discovery
  // messages.
  {
    std::lock_guard<std::recursive_mutex> lock(this->dataPtr->shared->mutex);
    for (const auto &pub : this->dataPtr->shared->localSubscribers.Convert(
        this->dataPtr->shared->dataPtr->myAddress,
        this->dataPtr->shared->pUuid))
    {
      if (std::find(allTopics.begin(), allTopics.end(), pub.Topic()) ==
          allTopics.end())
      {
        allTopics.push_back(pub.Topic());
      }
    }
  }

  for (const auto &fullyQualifiedTopic : allTopics)
  {
    std::string partition;
    std::string topic;
    TopicUtils::DecomposeFullyQualifiedTopic(
          fullyQualifiedTopic, partition, topic);

    // Remove the front '/'
    if (!partition.empty())
      partition.erase(partition.begin());

    // Discard if the partition name does not match this node's partition.
    if (partition != this->Options().Partition())
      continue;

    _topics.push_back(topic);
  }
}

//////////////////////////////////////////////////
void Node::ServiceList(std::vector<std::string> &_services) const
{
  std::vector<std::string> allServices;
  _services.clear();

  this->dataPtr->shared->dataPtr->srvDiscovery->TopicList(allServices);

  for (auto &service : allServices)
  {
    // Get the partition name.
    std::string partition = service.substr(1, service.find_last_of("@") - 1);
    // Remove the front '/'
    if (!partition.empty())
      partition.erase(partition.begin());

    // Discard if the partition name does not match this node's partition.
    if (partition != this->Options().Partition())
      continue;

    // Remove the partition part from the service.
    service.erase(0, service.find_last_of("@") + 1);

    _services.push_back(service);
  }
}

//////////////////////////////////////////////////
bool Node::SubscribeRaw(
    const std::string &_topic,
    const RawCallback &_callback,
    const std::string &_msgType,
    const SubscribeOptions &_opts)
{
  // Topic remapping.
  std::string topic = _topic;
  this->Options().TopicRemap(_topic, topic);

  FullyQualifiedTopic fullyQualifiedTopic(this->dataPtr->options.Partition(),
                                          this->dataPtr->options.NameSpace(),
                                          topic);
  if (!fullyQualifiedTopic.FullTopic())
  {
    std::cerr << "Topic [" << _topic << "] is not valid." << std::endl;
    return false;
  }

  const std::shared_ptr<RawSubscriptionHandler> handlerPtr =
      std::make_shared<RawSubscriptionHandler>(
        this->Shared()->pUuid, this->dataPtr->nUuid, _msgType, _opts);

  // Insert the callback into the handler.
  std::string impl = this->Shared()->GzImplementation();
  if (impl == "zeromq")
  {
    handlerPtr->SetCallback(_callback);
  }
#ifdef HAVE_ZENOH
  else if (impl == "zenoh")
  {
    handlerPtr->SetCallback(std::move(_callback),
      this->Shared()->Session(), fullyQualifiedTopic);
  }
#endif
  else
    return false;

  std::lock_guard<std::recursive_mutex> lk(this->dataPtr->shared->mutex);

  this->dataPtr->shared->localSubscribers.raw.AddHandler(
        *fullyQualifiedTopic.FullTopic(), this->dataPtr->nUuid, handlerPtr);

#ifdef HAVE_ZENOH
  // Precondition: caller holds this->mutex (acquired above).
  // Must be called under lock to prevent TOCTOU race where concurrent
  // Subscribe() calls for the same topic could create duplicate subscribers.
  if (impl == "zenoh")
    this->Shared()->EnsureZenohSubscription(*fullyQualifiedTopic.FullTopic());
#endif

  return this->SubscribeHelper(*fullyQualifiedTopic.FullTopic());
}

//////////////////////////////////////////////////
const NodeOptions &Node::Options() const
{
  return this->dataPtr->options;
}

//////////////////////////////////////////////////
std::optional<TopicStatistics> Node::TopicStats(
    const std::string &_topic) const
{
  std::string fullyQualifiedTopic;
  std::string topic = _topic;
  this->Options().TopicRemap(_topic, topic);

  if (!TopicUtils::FullyQualifiedName(this->Options().Partition(),
    this->Options().NameSpace(), topic, fullyQualifiedTopic))
  {
    return std::nullopt;
  }


  return this->dataPtr->shared->TopicStats(fullyQualifiedTopic);
}

//////////////////////////////////////////////////
bool Node::EnableStats(const std::string &_topic, bool _enable,
    const std::string &_publicationTopic, uint64_t _publicationRate)
{
  std::string fullyQualifiedTopic;
  std::string topic = _topic;
  this->Options().TopicRemap(_topic, topic);

  if (!TopicUtils::FullyQualifiedName(this->Options().Partition(),
    this->Options().NameSpace(), topic, fullyQualifiedTopic))
  {
    return false;
  }

  AdvertiseMessageOptions opts;
  opts.SetMsgsPerSec(_publicationRate);
  this->dataPtr->statPub = this->Advertise(_publicationTopic,
      "gz.msgs.Metric", opts);

  // Callback used to publish a statistics message.
  // cppcheck-suppress unreadVariable
  std::function<void(const TopicStatistics &_stats)> statCb =
    [this](const TopicStatistics &_stats) mutable
    {
      if (this->dataPtr->statPub.ThrottledUpdateReady())
      {
        msgs::Metric msg;
        _stats.FillMessage(msg);
        this->dataPtr->statPub.Publish(msg);
      }
    };

  this->dataPtr->shared->EnableStats(fullyQualifiedTopic, _enable,
      statCb);

  return true;
}

//////////////////////////////////////////////////
NodeShared *Node::Shared() const
{
  return this->dataPtr->shared;
}

//////////////////////////////////////////////////
const std::string &Node::NodeUuid() const
{
  return this->dataPtr->nUuid;
}

//////////////////////////////////////////////////
std::unordered_set<std::string> &Node::TopicsSubscribed() const
{
  return this->dataPtr->shared->TopicsSubscribed(this->dataPtr->nUuid);
}

//////////////////////////////////////////////////
std::unordered_set<std::string> &Node::SrvsAdvertised() const
{
  return this->dataPtr->srvsAdvertised;
}

//////////////////////////////////////////////////
bool Node::TopicInfoHelper(const std::string &_topic,
                           std::vector<MessagePublisher> &_publishers,
                           std::vector<MessagePublisher> &_subscribers) const
{
  // Construct a topic name with the partition and namespace
  std::string fullyQualifiedTopic;
  if (!TopicUtils::FullyQualifiedName(this->Options().Partition(),
    this->Options().NameSpace(), _topic, fullyQualifiedTopic))
  {
    return false;
  }

  // Helper function to do some conversion.
  auto convert = [](MsgAddresses_M &_input,
                    std::vector<MessagePublisher> &_output)
  {
    _output.clear();

    // Copy the publishers.
    for (MsgAddresses_M::iterator iter = _input.begin();
           iter != _input.end(); ++iter)
    {
      for (std::vector<MessagePublisher>::iterator pubIter =
             iter->second.begin(); pubIter != iter->second.end(); ++pubIter)
      {
        // Add the publisher if it doesn't already exist.
        if (std::find(_output.begin(), _output.end(), *pubIter) ==
            _output.end())
        {
          _output.push_back(*pubIter);
        }
      }
    }
  };

  std::lock_guard<std::recursive_mutex> lk(this->dataPtr->shared->mutex);

  // Get all the publishers on the given topics.
  MsgAddresses_M pubs;
  if (this->dataPtr->shared->dataPtr->msgDiscovery->Publishers(
        fullyQualifiedTopic, pubs))
  {
    convert(pubs, _publishers);
  }

  // Get all the remote subscribers on the given topics.
  MsgAddresses_M subs;
  if (this->dataPtr->shared->dataPtr->msgDiscovery->RemoteSubscribers(
        fullyQualifiedTopic, subs))
  {
    convert(subs, _subscribers);
  }

  // Add the subscribers within this process. They are not part of the
  // discovery information because a process discards its own discovery
  // messages.
  for (const auto &pub : this->dataPtr->shared->localSubscribers.Convert(
      this->dataPtr->shared->dataPtr->myAddress,
      this->dataPtr->shared->pUuid))
  {
    if (pub.Topic() == fullyQualifiedTopic &&
        std::find(_subscribers.begin(), _subscribers.end(), pub) ==
        _subscribers.end())
    {
      _subscribers.push_back(pub);
    }
  }

  return true;
}

//////////////////////////////////////////////////
bool Node::TopicInfo(const std::string &_topic,
                     std::vector<MessagePublisher> &_publishers,
                     std::vector<MessagePublisher> &_subscribers) const
{
  // We trigger a topic list to update the list of remote subscribers.
  std::vector<std::string> allTopics;
  this->dataPtr->shared->dataPtr->msgDiscovery->TopicList(allTopics);

  return this->TopicInfoHelper(_topic, _publishers, _subscribers);
}

//////////////////////////////////////////////////
bool Node::AllTopicInfo(std::vector<gz::transport::TopicInfo> &_topicInfo) const
{
  std::vector<std::string> allTopics;
  this->TopicList(allTopics);

  for (const auto &topic : allTopics)
  {
    gz::transport::TopicInfo info;
    if (this->TopicInfoHelper(topic, info.publishers, info.subscribers))
    {
      info.topicName = topic;
      _topicInfo.push_back(std::move(info));
    }
    else
    {
      return false;
    }
  }
  return true;
}

//////////////////////////////////////////////////
bool Node::ServiceInfo(const std::string &_service,
                       std::vector<ServicePublisher> &_publishers) const
{
  this->dataPtr->shared->dataPtr->srvDiscovery->WaitForInit();

  // Construct a topic name with the partition and namespace
  std::string fullyQualifiedTopic;
  if (!TopicUtils::FullyQualifiedName(this->Options().Partition(),
    this->Options().NameSpace(), _service, fullyQualifiedTopic))
  {
    return false;
  }

  std::lock_guard<std::recursive_mutex> lk(this->dataPtr->shared->mutex);

  // Get all the publishers on the given service.
  SrvAddresses_M pubs;
  if (!this->dataPtr->shared->dataPtr->srvDiscovery->Publishers(
        fullyQualifiedTopic, pubs))
  {
    return false;
  }

  _publishers.clear();

  // Copy the publishers.
  for (SrvAddresses_M::iterator iter = pubs.begin(); iter != pubs.end(); ++iter)
  {
    for (std::vector<ServicePublisher>::iterator pubIter = iter->second.begin();
         pubIter != iter->second.end(); ++pubIter)
    {
      // Add the publisher if it doesn't already exist.
      if (std::find(_publishers.begin(), _publishers.end(), *pubIter) ==
          _publishers.end())
      {
        _publishers.push_back(*pubIter);
      }
    }
  }

  return true;
}

//////////////////////////////////////////////////
Node::ServiceTypeResolution Node::ResolveServiceTypes(
    const std::string &_service, std::string &_reqType,
    std::string &_repType, const unsigned int _timeoutMs) const
{
  const bool resolveReq = _reqType.empty();
  const bool resolveRep = _repType.empty();
  if (!resolveReq && !resolveRep)
    return ServiceTypeResolution::kResolved;

  std::string fullyQualifiedTopic;
  if (!TopicUtils::FullyQualifiedName(this->Options().Partition(),
        this->Options().NameSpace(), _service, fullyQualifiedTopic))
  {
    return ServiceTypeResolution::kInvalidService;
  }

  // A type that the caller pinned down selects which providers the
  // remaining type is resolved from, so that an explicit type can
  // disambiguate a service offered with more than one signature.
  auto compatible = [&](const ServicePublisher &_pub)
  {
    return (resolveReq || _pub.ReqTypeName() == _reqType) &&
           (resolveRep || _pub.RepTypeName() == _repType);
  };

  // Poll discovery until a compatible provider appears or the timeout
  // expires.
  std::vector<ServicePublisher> publishers;
  bool anyProvider = false;
  if (!waitUntil([&]{
        std::vector<ServicePublisher> allPublishers;
        this->ServiceInfo(_service, allPublishers);
        anyProvider = !allPublishers.empty();

        publishers.clear();
        std::copy_if(allPublishers.begin(), allPublishers.end(),
            std::back_inserter(publishers), compatible);
        return !publishers.empty();
      },
      std::chrono::milliseconds(_timeoutMs), std::chrono::milliseconds(100)))
  {
    // Distinguish "nobody is there" from "somebody is there, but not with
    // the types you asked for": only the latter is worth telling the user
    // to fix their types over.
    return anyProvider ? ServiceTypeResolution::kIncompatibleTypes
                       : ServiceTypeResolution::kNoProviders;
  }

  const std::string reqType = publishers.front().ReqTypeName();
  const std::string repType = publishers.front().RepTypeName();

  for (const ServicePublisher &pub : publishers)
  {
    if ((resolveReq && pub.ReqTypeName() != reqType) ||
        (resolveRep && pub.RepTypeName() != repType))
    {
      return ServiceTypeResolution::kAmbiguousTypes;
    }
  }

  if (resolveReq)
    _reqType = reqType;
  if (resolveRep)
    _repType = repType;

  return ServiceTypeResolution::kResolved;
}

/////////////////////////////////////////////////
Node::Publisher Node::Advertise(const std::string &_topic,
    const std::string &_msgTypeName, const AdvertiseMessageOptions &_options)
{
  // Topic remapping.
  std::string topic = _topic;
  this->Options().TopicRemap(_topic, topic);

  std::string fullyQualifiedTopic;
  if (!TopicUtils::FullyQualifiedName(this->Options().Partition(),
        this->Options().NameSpace(), topic, fullyQualifiedTopic))
  {
    std::cerr << "Topic [" << topic << "] is not valid." << std::endl;
    return Publisher();
  }

  std::string partition;
  std::string topicWithoutPartition;
  if (!TopicUtils::DecomposeFullyQualifiedTopic(fullyQualifiedTopic,
        partition, topicWithoutPartition))
  {
    std::cerr << "Topic [" << fullyQualifiedTopic << "] is not valid."
              << std::endl;
    return Publisher();
  }

  std::lock_guard<std::recursive_mutex> lk(this->Shared()->mutex);

  auto currentTopics = this->AdvertisedTopics();

  if (std::find(currentTopics.begin(), currentTopics.end(),
        topicWithoutPartition) != currentTopics.end())
  {
    std::cerr << "Topic [" << topic << "] already advertised. You cannot"
      << " advertise the same topic twice on the same node."
      << " If you want to advertise the same topic with different"
      << " types, use separate nodes" << std::endl;
    return Publisher();
  }

  // Notify the discovery service to register and advertise my topic.
  MessagePublisher publisher(fullyQualifiedTopic,
      this->Shared()->MyAddress(),
      // this->Shared()->myControlAddress,
      "unused",
      this->Shared()->pUuid, this->NodeUuid(), _msgTypeName, _options);

  std::string impl = this->dataPtr->shared->GzImplementation();
  if (impl == "zeromq")
  {
    if (!this->Shared()->dataPtr->msgDiscovery->Advertise(publisher))
    {
      std::cerr << "Node::Advertise(): Error advertising topic ["
        << topic
        << "]. Did you forget to start the discovery service?"
        << std::endl;
      return Publisher();
    }

    return Publisher(publisher);
  }
#ifdef HAVE_ZENOH
  else if (impl == "zenoh")
  {
    // Subscribers in this process are served directly by Publish(): the
    // transport must only deliver to other sessions, otherwise every
    // local subscriber would get each message twice (once from Publish()
    // and once looped back by Zenoh) and SubscribeOptions::
    // IgnoreLocalMessages() could not be honored.
    zenoh::Session::PublisherOptions pubOpts =
      zenoh::Session::PublisherOptions::create_default();
    pubOpts.allowed_destination = zenoh::Locality::Z_LOCALITY_REMOTE;
    auto zPub = this->Shared()->dataPtr->session->declare_publisher(
      zenoh::KeyExpr(fullyQualifiedTopic), std::move(pubOpts));

    std::string token = TopicUtils::CreateLivelinessToken(
      fullyQualifiedTopic, this->Shared()->pUuid, this->NodeUuid(), "MP",
      _msgTypeName);

    if (token.empty())
      return Publisher();

    auto zToken =
      this->Shared()->dataPtr->session->liveliness_declare_token(token);

    return Publisher(publisher, std::move(zPub), std::move(zToken));
  }
#endif
  else
    return Publisher();
}

/////////////////////////////////////////////////
bool Node::SubscribeHelper(const std::string &_fullyQualifiedTopic)
{
  if (!this->dataPtr->shared->SubscribeHelper(_fullyQualifiedTopic,
                                              this->dataPtr->nUuid))
  {
    std::cerr << "Node::Subscribe(): Error discovering topic ["
              << _fullyQualifiedTopic
              << "]. Did you forget to start the discovery service?"
              << std::endl;
  }
  return true;
}

/////////////////////////////////////////////////
bool Node::RequestRaw(const std::string &_topic,
    const std::string &_request, const std::string &_requestType,
    const std::string &_responseType, unsigned int _timeout,
    std::string &_response, bool &_result)
{
  std::unique_ptr<google::protobuf::Message> req =
    msgs::Factory::New(_requestType);
  if (!req)
  {
    std::cerr << "Unable to create request of type[" << _requestType << "].\n";
    return false;
  }
  if (!req->ParseFromString(_request))
  {
    std::cerr << "Unable to parse from request string[" << _request << "].\n";
    return false;
  }

  std::unique_ptr<google::protobuf::Message> res =
    msgs::Factory::New(_responseType);
  if (!res)
  {
    std::cerr << "Unable to create response of type["
      << _responseType << "].\n";
    return false;
  }

  bool executed = this->Request(_topic, *req, _timeout, *res, _result);
  return executed && res->SerializeToString(&_response);
}

/////////////////////////////////////////////////
void Node::AddGlobalRelay(const std::string& _relayAddress) {
  Shared()->AddGlobalRelay(_relayAddress);
}

/////////////////////////////////////////////////
std::vector<std::string> Node::GlobalRelays() const {
  return Shared()->GlobalRelays();
}
}  // namespace GZ_TRANSPORT_VERSION_NAMESPACE
}  // namespace gz::transport
