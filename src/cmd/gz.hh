/*
 * Copyright 2024 CogniPilot Foundation
 * Copyright 2024 Open Source Robotics Foundation
 * Copyright 2024 Rudis Laboratories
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

#ifndef GZ_TRANSPORT_GZ_HH_
#define GZ_TRANSPORT_GZ_HH_

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iosfwd>
#include <string>

#include "gz/transport/Export.hh"
#include "gz/transport/TransportTypes.hh"

/// \brief External hook to execute 'gz topic -i' from the command line.
/// \param[in] _topic Topic name.
extern "C" void cmdTopicInfo(const char *_topic);

/// \brief External hook to execute 'gz service -i' from the command line.
/// \param[in] _service Service name.
extern "C" void cmdServiceInfo(const char *_service);

/// \brief External hook to execute 'gz topic -l' from the command line.
extern "C" void cmdTopicList();

/// \brief External hook to execute 'gz service -l' from the command line.
extern "C" void cmdServiceList();

/// \brief External hook to execute 'gz topic -p' from the command line.
/// \param[in] _topic Topic name.
/// \param[in] _msgType Message type.
/// \param[in] _msgData The format expected is the same used by
/// google::protobuf::TextFormat::PrintToString().
/// E.g.: cmdTopicPub("/foo", "gz.msgs.StringMsg",
///                   "'data:\"Custom data\"');
extern "C" void cmdTopicPub(const char *_topic,
                            const char *_msgType,
                            const char *_msgData);

/// \brief External hook to execute 'gz service -r' from the command line.
/// \param[in] _service Service name.
/// \param[in] _reqType Message type used in the request. May be null, in which
///                     case the type is resolved from the advertised service
///                     provider (see Node::ResolveServiceTypes()). When given,
///                     it also selects which providers the other type is
///                     resolved from. Both the canonical ("gz.msgs.Empty")
///                     and the underscore ("gz_msgs.Empty") spellings are
///                     accepted.
/// \param[in] _repType Message type used in the response. May be null, in
///                     which case the type is resolved from the advertised
///                     service provider. When given, it also selects which
///                     providers the other type is resolved from. If
///                     "gz.msgs.Empty" is used or resolved, the request will
///                     be one-way and _timeout will be ignored.
/// \param[in] _timeout The request will timeout after '_timeout' ms. When
///                     types are being resolved, this value also bounds how
///                     long to wait for a service provider to appear.
/// \param[in] _reqData Input data sent in the request.
/// The format expected is the same used by
/// google::protobuf::TextFormat::PrintToString().
/// E.g.: cmdServiceReq("/bar", "gz.msgs.StringMsg",
///                     "gz.msgs.StringMsg", 1000,
///                     "'data:\"Custom data\"');
/// \param[in] _verbose When not zero, show extra information, e.g. the
///                     types resolved from discovery.
extern "C" void cmdServiceReq(const char *_service,
                              const char *_reqType,
                              const char *_repType,
                              const int _timeout,
                              const char *_reqData,
                              const int _verbose = 0);

extern "C" {
  /// \brief Enum used for specifying the message output format for functions
  /// like cmdTopicEcho.
  enum class MsgOutputFormat {
    // Default. Currently, this is google::protobuf::TextFormat::PrintToString()
    // output format.
    kDefault,

    // Output format used in google::protobuf::TextFormat::PrintToString()..
    kDebugString,

    // JSON output.
    kJSON
  };
}

/// \brief External hook to execute 'gz topic -e' from the command line.
/// The _duration parameter overrides the _count parameter.
/// \param[in] _topic Topic name.
/// \param[in] _duration Duration (seconds) to run. A value <= 0 indicates
/// no time limit. The _duration parameter overrides the _count parameter.
/// \param[in] _count Number of messages to echo and then stop. A value <= 0
/// indicates no limit. The _duration parameter overrides the _count
/// parameter.
/// \param[in] _outputFormat Message output format. Ignored when _field is
/// given.
/// \param[in] _field Dot-separated path of the only field to print, e.g.
/// "width" or "position.x". It must end in a singular numeric, boolean, enum
/// or string field, and each field before the last one must be a singular
/// message. One line is printed per message: the value of the field, or
/// "<unset>" when the field, or a message containing it, tracks presence and
/// is not set. Null prints the entire message.
/// \return Non-zero if _field is not valid. An empty field name is reported
/// without waiting for messages. A path that is not valid for the type of a
/// received message is reported on the first of those messages, regardless of
/// _duration and _count. Zero otherwise: other errors are only printed.
extern "C" int cmdTopicEcho(const char *_topic, const double _duration,
                            int _count, MsgOutputFormat _outputFormat,
                            const char *_field = nullptr);

namespace gz::transport
{
  /// \brief Create a callback that prints one field of each message in its
  /// own line. The path is resolved once per message type. The caller must
  /// keep `_out`, `_err` and the descriptors of the received messages alive
  /// for the lifetime of the returned callback and any copy of it.
  /// \param[in] _field Path of the field. See cmdTopicEcho().
  /// \param[out] _out Field values.
  /// \param[out] _err Diagnostics.
  /// \return Callback that returns false, after printing the reason, if the
  /// path is not valid for the type of the message. The callback is empty if
  /// the path has an empty field name.
  std::function<bool(const ProtoMsg &)> topicFieldCallback(
      const std::string &_field, std::ostream &_out, std::ostream &_err);

  /// \brief Number of samples in one frequency report, giving ten intervals.
  constexpr std::size_t kFrequencySamples = 11;

  /// \brief Sample times, in nanoseconds, for one frequency report.
  using FrequencySamples = std::array<int64_t, kFrequencySamples>;

  /// \brief Write one frequency report: each interval, the average rate,
  /// and the min, max and standard deviation of the intervals.
  /// \param[in] _samples Sample times in nanoseconds. Must be non-decreasing
  /// when `_useHeader` is true.
  /// \param[in] _useHeader True if the samples are header stamps.
  /// \param[out] _out Stream that receives the report.
  void printFrequencyReport(const FrequencySamples &_samples,
                            bool _useHeader, std::ostream &_out);

  /// \brief Create a frequency subscriber with independent sampling state.
  /// The caller must keep `_out` and `_err` alive for the lifetime of the
  /// returned callback and any subscription holding a copy of it.
  /// \param[in] _useHeader Use header.stamp instead of arrival time.
  /// \param[out] _out Frequency reports.
  /// \param[out] _err Diagnostics.
  /// \return Callback that tracks intervals and writes periodic reports.
  std::function<void(const ProtoMsg &)> topicFrequencyCallback(
      bool _useHeader, std::ostream &_out, std::ostream &_err);
}  // namespace gz::transport

/// \brief External hook to execute 'gz topic -f' from the command line.
/// \param[in] _topic Topic name.
/// \param[in] _useHeader Measure intervals using header.stamp.
extern "C" void cmdTopicFrequency(const char *_topic, bool _useHeader = false);

/// \brief External hook to read the library version.
/// \return C-string representing the version. Ex.: 0.1.2
extern "C" const char *gzVersion();

#endif
