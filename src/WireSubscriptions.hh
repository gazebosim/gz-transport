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

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>

#include "gz/transport/TransportTypes.hh"
#include "gz/transport/config.hh"

namespace gz::transport
{
  // Inline bracket to help doxygen filtering.
  inline namespace GZ_TRANSPORT_VERSION_NAMESPACE {
  //
  /// \brief Remote subscribers, as reported by the XPUB publisher socket.
  ///
  /// SUB sockets send their subscriptions over TCP, so this table follows
  /// the real connections, unlike the discovery datagrams. Two kinds:
  ///   * Plain: the fully qualified topic. It makes the data flow.
  ///   * Marker: <prefix><topic>\0<type>\0<process UUID>. It never matches
  ///     data, since topics start with '@' and the prefix with '\0'.
  ///
  /// Not thread safe.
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

    /// \brief A process that set its first marker on a topic.
    public: struct FirstMarker
    {
      /// \brief Fully qualified topic name.
      std::string topic;

      /// \brief UUID of the process.
      std::string pUuid;
    };

    /// \brief Process a message read from the XPUB socket.
    /// \param[in] _msg 1 (subscribe) or 0 (unsubscribe), then the
    /// subscription.
    /// \return The topic and process on the first marker of a process on a
    /// topic.
    public: std::optional<FirstMarker> OnMessage(std::string_view _msg)
    {
      if (_msg.empty())
        return std::nullopt;

      const bool subscribe = _msg[0] == 1;
      _msg.remove_prefix(1);

      if (_msg.substr(0, kMarkerPrefix.size()) != kMarkerPrefix)
      {
        // A set is enough because XPUB only reports the first subscription
        // and the last unsubscription of a topic across all peers. It would
        // not be with ZMQ_XPUB_VERBOSE or ZMQ_XPUB_VERBOSER.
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
        const bool first = !this->HasMarker(topic, pUuid);
        if (!this->typedTopics[topic][type].insert(pUuid).second || !first)
          return std::nullopt;
        return FirstMarker{topic, pUuid};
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

      return std::nullopt;
    }

    /// \brief Check for a subscriber with markers and a compatible type.
    /// \param[in] _topic Fully qualified topic name.
    /// \param[in] _type Message type of the publisher.
    /// \return True if there is one and its plain subscription is set.
    public: bool HasSubscriber(const std::string &_topic,
                               const std::string &_type) const
    {
      if (!this->HasPlainSubscription(_topic))
        return false;

      auto topicIt = this->typedTopics.find(_topic);
      if (topicIt == this->typedTopics.end())
        return false;

      return topicIt->second.count(_type) > 0 ||
             topicIt->second.count(kGenericMessageType) > 0;
    }

    /// \brief Check if a remote process can receive a topic.
    /// \param[in] _topic Fully qualified topic name.
    /// \return True if a remote process has a plain subscription.
    public: bool HasPlainSubscription(const std::string &_topic) const
    {
      return this->plainTopics.count(_topic) > 0;
    }

    /// \brief Check if a process has a marker on a topic.
    /// \param[in] _topic Fully qualified topic name.
    /// \param[in] _pUuid UUID of the process.
    /// \return True if it has at least one.
    public: bool HasMarker(const std::string &_topic,
                           const std::string &_pUuid) const
    {
      auto topicIt = this->typedTopics.find(_topic);
      if (topicIt == this->typedTopics.end())
        return false;

      for (const auto &type : topicIt->second)
      {
        if (type.second.count(_pUuid) > 0)
          return true;
      }
      return false;
    }

    /// \brief Topics with a plain subscription.
    private: std::unordered_set<std::string> plainTopics;

    /// \brief Markers: topic -> message type -> process UUIDs.
    private: std::map<std::string,
        std::map<std::string, std::set<std::string>>> typedTopics;
  };
  }
}

#endif
