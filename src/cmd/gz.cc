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

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4251)
#endif
#include <google/protobuf/descriptor.h>
#include <google/protobuf/message.h>
#include <google/protobuf/text_format.h>
#include <google/protobuf/util/json_util.h>
#include <gz/msgs/empty.pb.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <gz/msgs/Factory.hh>

#include "gz.hh"
#include "gz/transport/config.hh"
#include "gz/transport/Helpers.hh"
#include "gz/transport/Node.hh"
#include "gz/transport/WaitHelpers.hh"

// Windows headers included via Node.hh define GetMessage as GetMessageA,
// which collides with google::protobuf::Reflection::GetMessage.
#ifdef GetMessage
#undef GetMessage
#endif

namespace gz::transport
{
namespace
{
/// \brief Text printed when the selected field is not set.
constexpr const char *kUnsetField = "<unset>";

//////////////////////////////////////////////////
/// \brief Split a dot-separated field path into field names.
/// \param[in] _path Field path, e.g. "position.x".
/// \return The field names, or an empty vector if the path or any of its
/// names is empty.
std::vector<std::string> splitFieldPath(const std::string &_path)
{
  std::vector<std::string> names;
  std::size_t begin = 0;
  while (true)
  {
    const std::size_t end = _path.find('.', begin);
    names.push_back(_path.substr(begin, end - begin));
    if (names.back().empty())
      return {};
    if (end == std::string::npos)
      return names;
    begin = end + 1;
  }
}

//////////////////////////////////////////////////
/// \brief Resolve field names against a message type. Only the type is
/// inspected, so an invalid path is reported even when a message along the
/// path is not set.
/// \param[in] _type Message type where the path starts.
/// \param[in] _names Field names, from the outermost to the innermost.
/// \param[out] _fields Descriptors of the fields along the path.
/// \param[out] _error Reason of the failure.
/// \return True if the path leads to a field that can be printed.
bool resolveFieldPath(const google::protobuf::Descriptor *_type,
  const std::vector<std::string> &_names,
  std::vector<const google::protobuf::FieldDescriptor *> &_fields,
  std::string &_error)
{
  using google::protobuf::FieldDescriptor;

  const google::protobuf::Descriptor *type = _type;
  for (std::size_t i = 0; i < _names.size(); ++i)
  {
    const std::string &name = _names[i];
    const FieldDescriptor *field = type->FindFieldByName(name);
    if (!field)
    {
      _error = "Message type [" + std::string(type->full_name()) +
        "] has no field [" + name + "]";
      return false;
    }

    if (field->is_repeated())
    {
      _error = std::string(field->is_map() ? "Map" : "Repeated") +
        " field [" + name + "] is not supported";
      return false;
    }

    const bool isLast = i + 1 == _names.size();
    const bool isMessage =
      field->cpp_type() == FieldDescriptor::CPPTYPE_MESSAGE;
    if (!isLast && !isMessage)
    {
      _error = "Field [" + name + "] is not a message, so it has no field [" +
        _names[i + 1] + "]";
      return false;
    }

    if (isLast && isMessage)
    {
      _error = "Field [" + name + "] is a message of type [" +
        std::string(field->message_type()->full_name()) +
        "]. Select one of its fields";
      return false;
    }

    if (field->type() == FieldDescriptor::TYPE_BYTES)
    {
      _error = "Field [" + name + "] has unsupported type [bytes]";
      return false;
    }

    _fields.push_back(field);
    type = field->message_type();
  }
  return true;
}

//////////////////////////////////////////////////
/// \brief Escape the characters that would split a string over several lines.
/// Backslashes are escaped too, so that the result is not ambiguous.
/// \param[in] _str Input string.
/// \return The string in a single line.
std::string escapeLineBreaks(const std::string &_str)
{
  std::string result;
  for (const char c : _str)
  {
    switch (c)
    {
      case '\n':
        result += "\\n";
        break;
      case '\r':
        result += "\\r";
        break;
      case '\\':
        result += "\\\\";
        break;
      default:
        result += c;
    }
  }
  return result;
}

//////////////////////////////////////////////////
/// \brief Get the text of a singular scalar or enum field.
/// \param[in] _msg Message that directly contains the field.
/// \param[in] _field Field descriptor, accepted by resolveFieldPath().
/// \return Value of the field in a single line.
std::string fieldValueToString(const google::protobuf::Message &_msg,
  const google::protobuf::FieldDescriptor *_field)
{
  using google::protobuf::FieldDescriptor;

  const google::protobuf::Reflection *reflection = _msg.GetReflection();
  switch (_field->cpp_type())
  {
    case FieldDescriptor::CPPTYPE_INT32:
      return std::to_string(reflection->GetInt32(_msg, _field));
    case FieldDescriptor::CPPTYPE_INT64:
      return std::to_string(reflection->GetInt64(_msg, _field));
    case FieldDescriptor::CPPTYPE_UINT32:
      return std::to_string(reflection->GetUInt32(_msg, _field));
    case FieldDescriptor::CPPTYPE_UINT64:
      return std::to_string(reflection->GetUInt64(_msg, _field));
    case FieldDescriptor::CPPTYPE_BOOL:
      return reflection->GetBool(_msg, _field) ? "true" : "false";
    case FieldDescriptor::CPPTYPE_STRING:
      return escapeLineBreaks(reflection->GetString(_msg, _field));
    case FieldDescriptor::CPPTYPE_ENUM:
    {
      // Proto3 enums are open: print the number if the value has no name.
      const int number = reflection->GetEnumValue(_msg, _field);
      const auto *value = _field->enum_type()->FindValueByNumber(number);
      return value ? std::string(value->name()) : std::to_string(number);
    }
    case FieldDescriptor::CPPTYPE_FLOAT:
    case FieldDescriptor::CPPTYPE_DOUBLE:
    default:
    {
      // Protobuf picks the getter and the shortest text that preserves the
      // value, so numbers look the same as when echoing the entire message.
      std::string text;
      google::protobuf::TextFormat::PrintFieldValueToString(
        _msg, _field, -1, &text);
      return text;
    }
  }
}

//////////////////////////////////////////////////
/// \brief Get the text of the field selected by a path.
/// \param[in] _msg Message where the path starts.
/// \param[in] _names Field names, from the outermost to the innermost.
/// \param[out] _text Value of the field, or kUnsetField if it is not set.
/// \param[out] _error Reason of the failure.
/// \return True if the path is valid for this message.
bool selectField(const google::protobuf::Message &_msg,
  const std::vector<std::string> &_names, std::string &_text,
  std::string &_error)
{
  std::vector<const google::protobuf::FieldDescriptor *> fields;
  if (!resolveFieldPath(_msg.GetDescriptor(), _names, fields, _error))
    return false;

  const google::protobuf::Message *msg = &_msg;
  for (const auto *field : fields)
  {
    const google::protobuf::Reflection *reflection = msg->GetReflection();

    // Fields without presence (e.g. plain proto3 scalars) cannot be told
    // apart from their default value, so their value is always printed.
    if (field->has_presence() && !reflection->HasField(*msg, field))
    {
      _text = kUnsetField;
      return true;
    }

    if (field == fields.back())
      _text = fieldValueToString(*msg, field);
    else
      msg = &reflection->GetMessage(*msg, field);
  }
  return true;
}
}  // namespace

//////////////////////////////////////////////////
extern "C" void cmdTopicList()
{
  Node node;

  std::vector<std::string> topics;
  node.TopicList(topics);

  for (auto const &topic : topics)
    std::cout << topic << std::endl;
}

//////////////////////////////////////////////////
extern "C" void cmdTopicInfo(const char *_topic)
{
  if (!_topic || std::string(_topic).empty())
  {
    std::cerr << "Invalid topic. Topic must not be empty.\n";
    return;
  }

  // Get the publishers on the requested topic
  std::vector<MessagePublisher> publishers;
  std::vector<MessagePublisher> subscribers;
  Node node;
  node.TopicInfo(_topic, publishers, subscribers);

  if (!publishers.empty())
  {
    std::cout << "Publishers [Address, Message Type]:\n";

    // List the publishers
    for (std::vector<MessagePublisher>::iterator iter = publishers.begin();
        iter != publishers.end(); ++iter)
    {
      std::cout << "  " << (*iter).Addr() << ", "
                << (*iter).MsgTypeName() << std::endl;
    }
  }
  else
  {
    std::cout << "No publishers on topic [" << _topic << "]\n";
  }

  // Get the subscribers on the requested topic
  if (!subscribers.empty())
  {
    std::cout << "Subscribers [Address, Message Type]:\n";

    // List the subscribers
    for (std::vector<MessagePublisher>::iterator iter = subscribers.begin();
        iter != subscribers.end(); ++iter)
    {
      std::cout << "  " << (*iter).Addr() << ", "
                << (*iter).MsgTypeName() << std::endl;
    }
  }
  else
  {
    std::cout << "No subscribers on topic [" << _topic << "]\n";
  }
}

//////////////////////////////////////////////////
extern "C" void cmdServiceList()
{
  Node node;

  std::vector<std::string> services;
  node.ServiceList(services);

  for (auto const &service : services)
    std::cout << service << std::endl;
}

//////////////////////////////////////////////////
extern "C" void cmdServiceInfo(const char *_service)
{
  if (!_service || std::string(_service).empty())
  {
    std::cerr << "Invalid service. Service must not be empty.\n";
    return;
  }

  Node node;

  // Get the publishers on the requested topic
  std::vector<ServicePublisher> publishers;
  node.ServiceInfo(_service, publishers);

  if (!publishers.empty())
  {
    std::cout << "Service providers [Address, Request Message Type, "
              << "Response Message Type]:\n";

    /// List the publishers
    for (std::vector<ServicePublisher>::iterator iter = publishers.begin();
        iter != publishers.end(); ++iter)
    {
      std::cout << "  " << (*iter).Addr() << ", "
        << (*iter).ReqTypeName() << ", " << (*iter).RepTypeName()
        << std::endl;
    }
  }
  else
  {
    std::cout << "No service providers on service [" << _service << "]\n";
  }
}

//////////////////////////////////////////////////
extern "C" void cmdTopicPub(const char *_topic,
  const char *_msgType, const char *_msgData)
{
  if (!_topic)
  {
    std::cerr << "Topic name is null\n";
    return;
  }

  if (!_msgType)
  {
    std::cerr << "Message type is null\n";
    return;
  }

  if (!_msgData)
  {
    std::cerr << "Message data is null\n";
    return;
  }

  // Create the message, and populate the field with _msgData
  auto msg = msgs::Factory::New(_msgType, _msgData);
  if (msg)
  {
    // Create the node and advertise the topic
    Node node;
    auto pub = node.Advertise(_topic, std::string(msg->GetTypeName()));

    // Publish the message
    if (pub)
    {
      // Wait for subscribers to be discovered before publishing. After the
      // timeout the message is published anyway, preserving the fire and
      // forget behavior when nobody is listening (see issue #47).
      waitUntil([&pub]{return pub.HasConnections();},
                std::chrono::milliseconds(3000),
                std::chrono::milliseconds(50));

      // Give new connections a moment to be fully established.
      std::this_thread::sleep_for(std::chrono::milliseconds(100));

      pub.Publish(*msg);

      // Give the middleware a chance to deliver the message before
      // destroying the node and closing the sockets, which do not linger.
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    else
    {
      std::cerr << "Unable to publish on topic[" << _topic << "] "
        << "with message type[" << _msgType << "].\n";
    }
  }
  else
  {
    std::cerr << "Unable to create message of type[" << _msgType << "] "
      << "with data[" << _msgData << "].\n";
  }
}

//////////////////////////////////////////////////
extern "C" void cmdServiceReq(const char *_service,
  const char *_reqType, const char *_repType, const int _timeout,
  const char *_reqData, const int _verbose)
{
  if (!_service)
  {
    std::cerr << "Service name is null\n";
    return;
  }

  std::string reqType = _reqType ? _reqType : "";
  std::string repType = _repType ? _repType : "";
  Node node;

  // Service providers advertise canonical protobuf names ("gz.msgs.Empty"),
  // but the factory also accepts the underscore spelling ("gz_msgs.Empty").
  // Normalize up front so that every later comparison, both against the
  // advertised types and against gz.msgs.Empty, sees the canonical name.
  // Names the factory does not recognize are left alone; they are reported
  // below, when the message is created.
  auto canonicalType = [](const std::string &_type) -> std::string
  {
    if (auto msg = msgs::Factory::New(_type))
      return std::string(msg->GetTypeName());
    return _type;
  };

  if (!reqType.empty())
    reqType = canonicalType(reqType);
  if (!repType.empty())
    repType = canonicalType(repType);

  const bool inferReq = reqType.empty();
  const bool inferRep = repType.empty();
  if (inferReq || inferRep)
  {
    const unsigned int timeoutMs =
      _timeout > 0 ? static_cast<unsigned int>(_timeout) : 0u;

    switch (node.ResolveServiceTypes(_service, reqType, repType, timeoutMs))
    {
      case Node::ServiceTypeResolution::kInvalidService:
        std::cerr << "Service [" << _service << "] is not valid.\n";
        return;
      case Node::ServiceTypeResolution::kNoProviders:
        std::cerr << "No service providers on service [" << _service
          << "] after waiting " << timeoutMs << " ms.\n"
          << "Use --reqtype and --reptype to request without discovery.\n";
        return;
      case Node::ServiceTypeResolution::kAmbiguousTypes:
      {
        std::vector<ServicePublisher> publishers;
        node.ServiceInfo(_service, publishers);

        std::cerr << "Ambiguous service types for service [" << _service
          << "]:\n";
        std::vector<std::pair<std::string, std::string>> uniqueTypes;
        for (const ServicePublisher &pub : publishers)
        {
          auto types = std::make_pair(pub.ReqTypeName(), pub.RepTypeName());
          if (std::find(uniqueTypes.begin(), uniqueTypes.end(), types) !=
              uniqueTypes.end())
          {
            continue;
          }
          uniqueTypes.push_back(types);
          std::cerr << "  request=" << types.first
            << ", response=" << types.second << "\n";
        }
        std::cerr << "Use --reqtype and --reptype to specify explicitly.\n";
        // Only suggest --oneway when it has not been given already: with an
        // explicit response type the ambiguity is on the request type, which
        // --oneway cannot settle.
        if (inferRep &&
            std::any_of(uniqueTypes.begin(), uniqueTypes.end(),
              [](const auto &_types)
              {
                return _types.second == "gz.msgs.Empty";
              }))
        {
          std::cerr << "Use --oneway to select the one-way provider.\n";
        }
        return;
      }
      case Node::ServiceTypeResolution::kIncompatibleTypes:
        // The resolver is only consulted when at least one type is missing,
        // so exactly one type was given here and it is the one that no
        // provider offers.
        std::cerr << "No provider on service [" << _service << "] offers "
          << (inferReq ? "response" : "request") << " type ["
          << (inferReq ? repType : reqType) << "].\n";
        return;
      case Node::ServiceTypeResolution::kResolved:
      default:
        break;
    }

    // Let the user know which types were inferred without polluting stdout.
    if (_verbose)
    {
      std::cerr << "Inferred types:";
      if (inferReq)
        std::cerr << " request=" << reqType;
      if (inferRep)
        std::cerr << (inferReq ? ", response=" : " response=") << repType;
      std::cerr << "\n";
    }
  }

  if (!_reqData)
  {
    std::cerr << "Request data is null\n";
    return;
  }

  // Create the request, and populate the field with _reqData
  auto req = msgs::Factory::New(reqType, _reqData);
  if (!req)
  {
    std::cerr << "Unable to create request of type[" << reqType << "] "
              << "with data[" << _reqData << "].\n";
    return;
  }

  // Create the response.
  auto rep = msgs::Factory::New(repType);
  if (!rep)
  {
    std::cerr << "Unable to create response of type[" << repType << "].\n";
    return;
  }

  bool result;

  // Match how the core decides that a request is one-way
  // (see NodeShared::SendPendingRemoteReqs).
  if (rep->GetTypeName() == msgs::Empty().GetTypeName())
  {
    // One-way service. No response is ever sent, so the return value and
    // `result` carry no information and the wait below can only expire.
    // It is kept, and deliberately not tied to _timeout, purely to give
    // ZeroMQ a window to flush the request before this process exits: the
    // requester socket is created with linger set to 0, so returning
    // immediately would discard anything still queued.
    //
    // With explicit types this is best effort by design: discovery is not
    // consulted (Node::ServiceInfo() would block until discovery is
    // initialized), so a request that no provider can serve is dropped
    // silently. When a type is inferred, ResolveServiceTypes() above has
    // already checked that a compatible provider exists.
    node.Request(_service, *req, 1000, *rep, result);
  }
  else
  {
    // Two-way service.
    bool executed = node.Request(_service, *req, _timeout, *rep, result);
    if (executed)
    {
      if (result)
      {
        if (std::string str;
            google::protobuf::TextFormat::PrintToString(*rep, &str))
        {
          std::cout << str << std::endl;
        }
        else
          std::cerr << "Error printing message" << std::endl;
      }
      else
        std::cout << "Service call failed" << std::endl;
    }
    else
      std::cerr << "Service call timed out" << std::endl;
  }
}

//////////////////////////////////////////////////
extern "C" int cmdTopicEcho(const char *_topic,
  const double _duration, int _count, MsgOutputFormat _outputFormat,
  const char *_field)
{
  if (!_topic || std::string(_topic).empty())
  {
    std::cerr << "Invalid topic. Topic must not be empty.\n";
    return 0;
  }

  std::vector<std::string> fieldNames;
  if (_field)
  {
    fieldNames = splitFieldPath(_field);
    if (fieldNames.empty())
    {
      std::cerr << "Invalid field path [" << _field
        << "]. Field names must not be empty.\n";
      return 1;
    }
  }

  std::mutex mutex;
  std::condition_variable condition;
  int count = 0;

  // Reasons why _field is not valid. Each one is printed only once.
  std::set<std::string> fieldErrors;

  std::function<void(const ProtoMsg&)> cb = [&](const ProtoMsg &_msg)
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (_field)
    {
      std::string text;
      std::string error;
      if (selectField(_msg, fieldNames, text, error))
        std::cout << text << std::endl;
      else if (fieldErrors.insert(error).second)
      {
        std::cerr << "Invalid field path [" << _field << "]. " << error
          << ".\n";
      }
      ++count;
      condition.notify_one();
      return;
    }

    switch (_outputFormat)
    {
      case MsgOutputFormat::kDefault:
      case MsgOutputFormat::kDebugString:
        if (std::string str;
            google::protobuf::TextFormat::PrintToString(_msg, &str))
        {
          std::cout << str << std::endl;
        }
        else
          std::cerr << "Error printing message" << std::endl;
        break;
      case MsgOutputFormat::kJSON:
        {
          std::string jsonStr;
          auto status =
              google::protobuf::util::MessageToJsonString(_msg, &jsonStr);
          if (status.ok())
          {
            std::cout << jsonStr << std::endl;
          }
          else
          {
            std::cerr << status;
          }
        }
        break;
      default:
        std::cerr << "Invalid output format selected.\n";
        return;
    }
    ++count;
    condition.notify_one();
  };

  auto exitCode = [&]
  {
    std::lock_guard<std::mutex> lock(mutex);
    return fieldErrors.empty() ? 0 : 1;
  };

  Node node;
  if (!node.Subscribe(_topic, cb))
    return 0;

  if (_duration >= 0)
  {
    std::this_thread::sleep_for(std::chrono::milliseconds(
      static_cast<int64_t>(_duration * 1000)));
    return exitCode();
  }

  // Wait forever if _count <= 0. Otherwise wait for a specific number of
  // messages.
  if (_count <= 0)
  {
    waitForShutdown();
  }
  else
  {
    while (count < _count)
    {
      std::unique_lock<std::mutex> lock(mutex);
      condition.wait(lock, [&]{return count >= _count;});
    }
  }
  return exitCode();
}

//////////////////////////////////////////////////
namespace
{
using google::protobuf::Descriptor;
using google::protobuf::FieldDescriptor;

/// \brief Reflection handles for header.stamp in one message type.
struct StampFields
{
  const FieldDescriptor *header;
  const FieldDescriptor *stamp;
  const FieldDescriptor *sec;
  const FieldDescriptor *nsec;
};

/// \brief Find a singular field by name and C++ type. A message field must
/// also have the given type name. Names are compared rather than
/// descriptors because dynamically loaded types live in their own pool.
/// \param[in] _type Message descriptor to search.
/// \param[in] _name Field name to look up.
/// \param[in] _cppType Expected protobuf C++ field type.
/// \param[in] _messageType Expected full message type name when `_cppType`
/// is CPPTYPE_MESSAGE, or nullptr to skip the message type check.
/// \return Matching field descriptor, or nullptr if none matches.
const FieldDescriptor *singularField(const Descriptor *_type,
    const char *_name, FieldDescriptor::CppType _cppType,
    const char *_messageType = nullptr)
{
  const auto *field = _type->FindFieldByName(_name);
  if (!field || field->is_repeated() || field->cpp_type() != _cppType ||
      (_messageType &&
       (!field->message_type() ||
        field->message_type()->full_name() != _messageType)))
  {
    return nullptr;
  }
  return field;
}

/// \brief Resolve a gz.msgs.Header header with a gz.msgs.Time stamp.
/// \param[in] _type Message descriptor to inspect.
/// \return Reflection handles for header.stamp, or std::nullopt if `_type`
/// has no matching header.stamp field.
std::optional<StampFields> stampFields(const Descriptor *_type)
{
  const auto *header = singularField(_type, "header",
      FieldDescriptor::CPPTYPE_MESSAGE, "gz.msgs.Header");
  const auto *stamp = !header ? nullptr : singularField(
      header->message_type(), "stamp", FieldDescriptor::CPPTYPE_MESSAGE,
      "gz.msgs.Time");
  if (!stamp)
    return std::nullopt;

  const auto *time = stamp->message_type();
  const auto *sec =
      singularField(time, "sec", FieldDescriptor::CPPTYPE_INT64);
  const auto *nsec =
      singularField(time, "nsec", FieldDescriptor::CPPTYPE_INT32);
  if (!sec || !nsec)
    return std::nullopt;
  return StampFields{header, stamp, sec, nsec};
}

/// \brief Read a present header.stamp in nanoseconds. A present zero stamp
/// is valid, for example at the start of a simulation.
/// \param[in] _msg Message to read header.stamp from.
/// \param[in] _fields Reflection handles for `_msg`.
/// \return Stamp time in nanoseconds, or std::nullopt if the stamp is
/// missing, invalid, or out of int64_t nanosecond range.
std::optional<int64_t> headerTime(const ProtoMsg &_msg,
                                  const StampFields &_fields)
{
  // An unset header reads as the default instance, which has no stamp.
  const auto &header = _msg.GetReflection()->GetMessage(_msg, _fields.header);
  if (!header.GetReflection()->HasField(header, _fields.stamp))
    return std::nullopt;

  const auto &stamp =
      header.GetReflection()->GetMessage(header, _fields.stamp);
  int64_t s = stamp.GetReflection()->GetInt64(stamp, _fields.sec);
  int32_t ns = stamp.GetReflection()->GetInt32(stamp, _fields.nsec);
  constexpr int32_t billion = 1000000000;
  if (ns <= -billion || ns >= billion || (s > 0 && ns < 0))
    return std::nullopt;

  // gz::msgs::Set splits negative durations towards zero. Accept both
  // (0, -50000000) and (-1, 950000000) for -50 ms. Keeping the parts
  // the same sign also makes the product safe at INT64_MIN.
  if (s < 0 && ns > 0)
  {
    ++s;
    ns -= billion;
  }
  if ((s < 0 && s < (INT64_MIN - ns) / billion) ||
      (s > 0 && s > (INT64_MAX - ns) / billion))
  {
    return std::nullopt;
  }
  return s * billion + ns;
}
}  // namespace

//////////////////////////////////////////////////
void printFrequencyReport(const FrequencySamples &_samples, bool _useHeader,
                          std::ostream &_out)
{
  // Subtract before converting to double to keep short intervals at large
  // epochs. The magnitude can exceed INT64_MAX, even for valid stamps.
  const auto elapsedNs = [](int64_t _from, int64_t _to)
  {
    const auto [lo, hi] = std::minmax(_from, _to);
    const auto ns = static_cast<uint64_t>(hi) - static_cast<uint64_t>(lo);
    return _to < _from ? -static_cast<double>(ns) : static_cast<double>(ns);
  };

  // The intervals sum to the difference between the endpoints. A coarse
  // or adjusted arrival clock can give zero elapsed time.
  std::array<double, kFrequencySamples - 1> intervals;
  const double meanNs = elapsedNs(_samples.front(), _samples.back()) /
      static_cast<double>(intervals.size());
  const double rate = _samples.front() == _samples.back() ?
      std::numeric_limits<double>::infinity() : 1e9 / meanNs;
  double squares = 0.0;
  for (size_t i = 0; i < intervals.size(); ++i)
  {
    const double ns = elapsedNs(_samples[i], _samples[i + 1]);
    intervals[i] = ns / 1e9;
    const double delta = ns - meanNs;
    squares += delta * delta;
  }
  const auto [shortest, longest] =
      std::minmax_element(intervals.begin(), intervals.end());

  _out << "\n\n";
  if (_useHeader)
    _out << "time source: header.stamp\n";
  for (size_t i = 0; i < intervals.size(); ++i)
    _out << "interval [" << i << "]:    " << intervals[i] << "s\n";
  _out << "average rate: " << rate << "\n"
       << "min: " << *shortest << "s max: " << *longest
       << "s std dev: "
       << std::sqrt(squares / static_cast<double>(intervals.size())) / 1e9
       << "s window: " << intervals.size() << std::endl;
}

//////////////////////////////////////////////////
std::function<void(const ProtoMsg &)> topicFrequencyCallback(
    bool _useHeader, std::ostream &_out, std::ostream &_err)
{
  enum Warning : uint32_t
  {
    kNoField = 1u << 0,
    kInvalid = 1u << 1,
    kRepeated = 1u << 2,
    kDecreasing = 1u << 3,
  };

  struct Window
  {
    std::mutex mutex;
    FrequencySamples samples;
    size_t count{0};
    uint32_t warned{0};
  };

  auto window = std::make_shared<Window>();
  return [window, _useHeader, &_out, &_err](const ProtoMsg &_msg)
  {
    std::lock_guard<std::mutex> lock(window->mutex);
    auto &samples = window->samples;
    auto &count = window->count;
    if (_useHeader)
    {
      const auto shouldWarn = [&window](Warning _flag)
      {
        if (window->warned & _flag)
          return false;
        window->warned |= _flag;
        return true;
      };
      const auto fields = stampFields(_msg.GetDescriptor());
      const auto stamp = fields ? headerTime(_msg, *fields) : std::nullopt;
      if (!stamp)
      {
        // Warn once per issue, and never fall back to arrival time.
        if (!fields)
        {
          if (shouldWarn(kNoField))
          {
            _err << _msg.GetTypeName() << " has no header.stamp field. "
                 << "Use --time-source arrival for this topic.\n";
          }
        }
        else if (shouldWarn(kInvalid))
        {
          _err << "Missing or invalid header.stamp on "
               << _msg.GetTypeName() << ". Restarting frequency window.\n";
        }
        count = 0;
        return;
      }
      if (count > 0 && *stamp == samples[count - 1])
      {
        if (shouldWarn(kRepeated))
        {
          _err << "Repeated header.stamp on " << _msg.GetTypeName()
               << ". Skipping duplicate stamps.\n";
        }
        return;
      }
      if (count > 0 && *stamp < samples[count - 1])
      {
        if (shouldWarn(kDecreasing))
        {
          _err << "Decreasing header.stamp on " << _msg.GetTypeName()
               << ". Restarting frequency window.\n";
        }
        count = 0;
      }
      samples[count++] = *stamp;
      if (count < samples.size())
        return;
    }
    else if (count < samples.size())
    {
      // Arrival time keeps its original cadence: sample eleven messages and
      // report on the twelfth.
      const auto now = std::chrono::system_clock::now().time_since_epoch();
      samples[count++] =
          std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
      return;
    }

    printFrequencyReport(samples, _useHeader, _out);

    // Header time measures across reports from the last stamp.
    samples.front() = samples.back();
    count = _useHeader ? 1 : 0;
  };
}

//////////////////////////////////////////////////
extern "C" void cmdTopicFrequency(const char *_topic, bool _useHeader)
{
  if (!_topic || std::string(_topic).empty())
  {
    std::cerr << "Invalid topic. Topic must not be empty.\n";
    return;
  }

  auto cb = topicFrequencyCallback(_useHeader, std::cout, std::cerr);
  Node node;
  if (!node.Subscribe(_topic, cb))
    return;

  waitForShutdown();
}

//////////////////////////////////////////////////
extern "C" const char *gzVersion()
{
  return GZ_TRANSPORT_VERSION_FULL;
}
}  // namespace gz::transport
