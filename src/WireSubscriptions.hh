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

#ifndef GZ_TRANSPORT_WIRESUBSCRIPTIONS_HH_
#define GZ_TRANSPORT_WIRESUBSCRIPTIONS_HH_

#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "gz/transport/TransportTypes.hh"
#include "gz/transport/config.hh"

namespace gz::transport
{
  // Inline bracket to help doxygen filtering.
  inline namespace GZ_TRANSPORT_VERSION_NAMESPACE {
  //
  /// \brief Remote subscribers of this process, as reported by the ZeroMQ
  /// XPUB publisher socket.
  ///
  /// A SUB socket sends its subscriptions to the publisher over the data
  /// connection (TCP). ZeroMQ sends them again after a reconnection and the
  /// XPUB socket reports the unsubscriptions of a peer that goes away. This
  /// table therefore follows the real connections and, unlike the
  /// registrations sent through discovery (NEW_CONNECTION), it does not
  /// depend on an unreliable datagram.
  ///
  /// There are two kinds of subscriptions:
  ///   * Plain: the fully qualified topic name. It makes the data flow.
  ///   * Marker: <prefix><topic>\0<message type>\0<process UUID>. It tells
  ///     the publisher which message type a process subscribes to. Fully
  ///     qualified topics start with '@' and the prefix starts with '\0',
  ///     so a marker never matches a data message.
  ///
  /// This class is not thread safe.
  class WireSubscriptions
  {
    /// \brief Prefix of a marker.
    public: static constexpr std::string_view kMarkerPrefix{"\0gz.sub\0", 8};

    /// \brief Build a marker.
    /// \param[in] _topic Fully qualified topic name.
    /// \param[in] _type Message type.
    /// \param[in] _pUuid UUID of the subscriber process.
    /// \return The subscription to set in the SUB socket.
    public: static std::string Marker(const std::string &_topic,
                                      const std::string &_type,
                                      const std::string &_pUuid)
    {
      std::string marker(kMarkerPrefix);
      marker.append(_topic).push_back('\0');
      marker.append(_type).push_back('\0');
      marker.append(_pUuid);
      return marker;
    }

    /// \brief Process a message read from the XPUB socket.
    /// \param[in] _msg The message: one byte (1 = subscribe,
    /// 0 = unsubscribe) followed by the subscription.
    /// \return The UUID of the process, if this is its first marker. The
    /// registrations received from that process through discovery are
    /// redundant from now on.
    public: std::optional<std::string> OnMessage(std::string_view _msg)
    {
      if (_msg.empty())
        return std::nullopt;

      const bool subscribe = _msg[0] == 1;
      _msg.remove_prefix(1);

      if (_msg.substr(0, kMarkerPrefix.size()) != kMarkerPrefix)
      {
        std::string topic(_msg);
        if (subscribe)
          this->plainTopics.insert(topic);
        else
          this->plainTopics.erase(topic);
        return std::nullopt;
      }

      // Marker: <prefix><topic>\0<type>\0<pUuid>.
      _msg.remove_prefix(kMarkerPrefix.size());
      const auto topicEnd = _msg.find('\0');
      if (topicEnd == std::string_view::npos)
        return std::nullopt;
      const auto typeEnd = _msg.find('\0', topicEnd + 1);
      if (typeEnd == std::string_view::npos)
        return std::nullopt;

      const std::string topic(_msg.substr(0, topicEnd));
      const std::string type(
        _msg.substr(topicEnd + 1, typeEnd - topicEnd - 1));
      const std::string pUuid(_msg.substr(typeEnd + 1));

      if (subscribe)
      {
        if (!this->typedTopics[topic][type].insert(pUuid).second)
          return std::nullopt;
        if (++this->processes[pUuid] == 1)
          return pUuid;
        return std::nullopt;
      }

      auto topicIt = this->typedTopics.find(topic);
      if (topicIt == this->typedTopics.end())
        return std::nullopt;
      auto typeIt = topicIt->second.find(type);
      if (typeIt == topicIt->second.end() || typeIt->second.erase(pUuid) == 0)
        return std::nullopt;

      if (typeIt->second.empty())
        topicIt->second.erase(typeIt);
      if (topicIt->second.empty())
        this->typedTopics.erase(topicIt);

      auto procIt = this->processes.find(pUuid);
      if (procIt != this->processes.end() && --procIt->second == 0)
        this->processes.erase(procIt);

      return std::nullopt;
    }

    /// \brief Check if a process that sends markers subscribes to a topic
    /// with a compatible message type.
    /// \param[in] _topic Fully qualified topic name.
    /// \param[in] _type Message type of the publisher.
    /// \return True if there is a subscriber and its data connection is
    /// ready to receive the topic.
    public: bool HasSubscriber(const std::string &_topic,
                               const std::string &_type) const
    {
      // Data only flows once the plain subscription is installed.
      if (!this->HasPlainSubscription(_topic))
        return false;

      auto topicIt = this->typedTopics.find(_topic);
      if (topicIt == this->typedTopics.end())
        return false;

      return topicIt->second.count(_type) > 0 ||
             topicIt->second.count(kGenericMessageType) > 0;
    }

    /// \brief Check if a data connection is ready to receive a topic. A
    /// subscriber that predates the markers only sends this subscription,
    /// which says nothing about its message type.
    /// \param[in] _topic Fully qualified topic name.
    /// \return True if a remote process has a plain subscription.
    public: bool HasPlainSubscription(const std::string &_topic) const
    {
      return this->plainTopics.count(_topic) > 0;
    }

    /// \brief Check if a process sends markers.
    /// \param[in] _pUuid UUID of the process.
    /// \return True if at least one marker of the process is set.
    public: bool HasProcess(const std::string &_pUuid) const
    {
      return this->processes.count(_pUuid) > 0;
    }

    /// \brief Topics with a plain subscription.
    private: std::unordered_set<std::string> plainTopics;

    /// \brief Markers: topic -> message type -> process UUIDs.
    private: std::map<std::string,
        std::map<std::string, std::set<std::string>>> typedTopics;

    /// \brief Number of markers set by each process.
    private: std::unordered_map<std::string, std::size_t> processes;
  };
  }
}

#endif
