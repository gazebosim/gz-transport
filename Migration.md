# Note on deprecations

A tick-tock release cycle allows easy migration to new software versions.
Obsolete code is marked as deprecated for one major release.
Deprecated code produces compile-time warnings. These warning serve as
notification to users that their code should be upgraded. The next major
release will remove the deprecated code.

## Gazebo Transport 15.X to 16.X

### Modifications

1. On the Zenoh implementation, the asynchronous `Node::Request`
   overload (callback based) now sends the query asynchronously, like
   the ZeroMQ implementation always did. Earlier Zenoh versions of
   gz-transport blocked inside the request call until the reply
   arrived, so code that relied on the callback having run by the
   time `Request` returned must now wait for the callback (as the API
   always documented).

1. `gz service --req` no longer interprets an omitted `--reptype` as a
   one-way request, nor an omitted `--reqtype` as a `gz.msgs.Empty` request.
   Omitted types are now resolved from the advertised service provider,
   waiting up to `--timeout` ms for a provider to appear. In particular:
    * `gz service -s /foo --reqtype T --req '...'` used to fire a one-way
      request; it now performs a two-way request and prints the response.
      Use the new `--oneway` flag (or `--reptype gz.msgs.Empty`) to keep the
      old behavior.
    * Type inference needs a live provider to learn the types from: the
      request is only sent once a provider appears (waiting up to `--timeout`
      ms). In particular, a one-way request with inferred types now fails if
      nobody advertises the service, whereas explicit `--reqtype`/`--reptype`
      (or `--oneway --reqtype T`) still send without waiting for discovery.
    * A type given explicitly also selects which providers the other,
      inferred type is read from, so `--oneway` (or `--reptype`) can now
      disambiguate a service offered with more than one signature. If the
      service is advertised but no provider offers the given type, the
      command reports it (while resolving the other type) instead of
      sending a request that nobody can answer.

1. On the ZeroMQ implementation, a publisher learns about the subscribers in
   other processes from the data connection (TCP) instead of only from a
   discovery datagram. Between processes that both run 16.X:
    * A subscription no longer stays silent forever when its discovery
      registration is lost.
    * `Node::Publisher::HasConnections()` turns true only once the subscriber
      can receive data, so the first message published after it turns true
      is delivered. It stays false for a subscriber that fails
      authentication.
    * `HasConnections()` turns false when the subscriber process exits, or
      about 15 seconds (on Linux) after its host stops answering on an idle
      connection. Before, it stayed true.

   With a process on an older version, a lost registration still leaves the
   subscription silent, as before.
   * [GitHub issue 985](https://github.com/gazebosim/gz-transport/issues/985)
   * [GitHub issue 73](https://github.com/gazebosim/gz-transport/issues/73)

### Moved

1. Wait helper functions consolidated into `WaitHelpers.hh` / `WaitHelpers.cc`:
    * `waitForShutdown()` moved from `Node.hh` / `Node.cc` to `WaitHelpers.hh` / `WaitHelpers.cc`. `Node.hh` re-exports via `#include "gz/transport/WaitHelpers.hh"`, so no code changes are required for existing users of `waitForShutdown()`.
    * `waitUntil()`, `waitForService()`, `waitForTopic()` moved from `Helpers.hh` / `Helpers.cc` to `WaitHelpers.hh` / `WaitHelpers.cc`. Code using these functions must now `#include "gz/transport/WaitHelpers.hh"` directly.

### Modifications

1. The queue used to deliver messages to local (intraprocess) subscribers
   is now bounded per topic. When a topic has `GZ_TRANSPORT_LOCAL_HWM`
   messages queued (1000 by default), publishing a new message drops the
   oldest queued message of that topic instead of letting the queue grow
   without limit. Previously the queue was unbounded, so a subscriber
   processing messages slower than the publication rate would make the
   process run out of memory. Set the `GZ_TRANSPORT_LOCAL_HWM` environment
   variable to tune the capacity, or to 0 to restore the previous unbounded
   behavior. The new `localHwm()` function returns the current capacity.
   * [GitHub issue 926](https://github.com/gazebosim/gz-transport/issues/926)

### Deprecations

1. The `gzTransportPublish` function in `CIface.h` has been deprecated because
   it is not binary-safe (truncates data at null bytes). Use `gzTransportPublishRaw`
   instead, which takes an explicit size parameter:
   ```c
   // Deprecated (not binary-safe):
   int gzTransportPublish(GzTransportNode *_node, const char *_topic,
                         const void *_data, const char *_msgType);

   // Use this instead:
   int gzTransportPublishRaw(GzTransportNode *_node, const char *_topic,
                            const void *_data, size_t _size, const char *_msgType);
   ```
   * [GitHub issue 773](https://github.com/gazebosim/gz-transport/issues/773)

1. `ISubscriptionHandler::CreateGenericZenohSubscriber()` has been renamed to
   `CreateLivelinessToken()`. The old name is kept as a deprecated forwarding
   function and will be removed in a future release.

### Removed

1. Removed zeromq from public header and CMake target. Specifically,
    * Removed `zmq.hpp` include header in `include/gz/transport/Helpers.hh`,
    * Made the `CPPZMQ::CPPCMQ` target in `src/CMakeLists.txt` `PRIVATE`.

## Gazebo Transport 14.X to 15.X

### Removed

1. The `Discovery.hh` file is no longer installed.
    * [GitHub pull request 630](https://github.com/gazebosim/gz-transport/pull/630)

1. The following function in `Node.hh` has been removed:
  ```cpp
  bool TopicInfo(const std::string &_topic,
                 std::vector<MessagePublisher> &_publishers) const;
  ```
  and was replaced with:
  ```cpp
  bool TopicInfo(const std::string &_topic,
                 std::vector<MessagePublisher> &_publishers,
                 std::vector<MessagePublisher> &_subscribers) const;
  ```

1. The following functions in `CIface.h` have been removed:
  ```cpp
  const auto ignTransportNodeCreate(...);
  const auto ignTransportNodeDestroy(...);
  const auto ignTransportAdvertise(...);
  const auto ignTransportPublish(...);
  const auto ignTransportSubscribe(...);
  const auto ignTransportSubscribeOptions(...);
  const auto ignTransportSubscribeNonConst(...);
  const auto ignTransportUnsubscribe(...);
  const auto ignTransportWaitForShutdown(...);
  ```
  and were replaced with:
  ```cpp
  const auto gzTransportNodeCreate(...);
  const auto gzTransportNodeDestroy(...);
  const auto gzTransportAdvertise(...);
  const auto gzTransportPublish(...);
  const auto gzTransportSubscribe(...);
  const auto gzTransportSubscribeOptions(...);
  const auto gzTransportSubscribeNonConst(...);
  const auto gzTransportUnsubscribe(...);
  const auto gzTransportWaitForShutdown(...);
  ```

### Breaking Changes

1. The `RepHandler.hh::IRepHandler` constructor now
   requires two parameters (process UUID, and  node UUID). The new signature is:
   ```cpp
   IRepHandler(
     const std::string &_pUuid,
     const std::string &_nUuid);
   ```
   * [GitHub pull request 657](https://github.com/gazebosim/gz-transport/pull/657)

1. The `SubscriptionHandler.hh::SubscriptionHandlerBase` constructor now
   requires a new parameter (process UUID). The new signature is:
   ```cpp
   SubscriptionHandlerBase(
     const std::string &_pUuid,
     const std::string &_nUuid,
     const SubscribeOptions &_opts = SubscribeOptions());
   ```
   * [GitHub pull request 630](https://github.com/gazebosim/gz-transport/pull/630)

1. All variants of the `bool Node::Subscribe` functions are combined into
   one `bool Subscribe(Args && ...args)` function that forwards arguments to
   various `Node::SubscribeImpl` private helper functions. All existing
   `Node::Subscribe` calls should continue to work without code changes.
   One exception is when the subscribe callback function is an overloaded
   function, e.g.
   ```cpp
   void cb(const msgs::StringMsg_V &_msg);
   void cb(const msgs::StringMsg_V &_res, const bool _result);
   ...
   bool res = node.Subscribe(topic, cb);
   ```
   This will now result in a compile error. The fix is to use unique callback
   function names, eg.
   ```cpp
   void topicCb(const msgs::StringMsg_V &_msg);
   void serviceCb(const msgs::StringMsg_V &_res, const bool _result);
   ...
   bool res = node.Subscribe(topic, topicCb);
   ```

2. The `parameters` registry no longer replaces `gz.msgs` message namespaces
   with `gz_msgs`.

## Gazebo Transport 11.X to 12.X

### Deprecated

1. The `ignition` namespace is deprecated and will be removed in future versions.  Use `gz` instead.
1. Header files under `ignition/...` are deprecated and will be removed in future versions.
     Use `gz/...` instead.
1. The following `IGN_` prefixed environment variables are deprecated and will be removed in future versions.
     Use the `GZ_` prefixed versions instead!
     1. `IGN_TRANSPORT_USERNAME` -> `GZ_TRANSPORT_USERNAME`

     1. `IGN_TRANSPORT_PASSWORD` -> `GZ_TRANSPORT_PASSWORD`
     1. `IGN_PARTITION` -> `GZ_PARTITION`
     1. `IGN_IP` -> `GZ_IP`
     1. `IGN_TRANSPORT_TOPIC_STATISTICS` -> `GZ_TRANSPORT_TOPIC_STATISTICS`
     1. `IGN_DISCOVERY_MSG_PORT` -> `GZ_DISCOVERY_MSG_PORT`
     1. `IGN_DISCOVERY_MULTICAST_IP` -> `GZ_DISCOVERY_MULTICAST_IP`
     1. `IGN_DISCOVERY_SRV_PORT` -> `GZ_DISCOVERY_SRV_PORT`
     1. `IGN_RELAY` -> `GZ_RELAY`
     1. `IGN_TRANSPORT_LOG_SQL_PATH` -> `GZ_TRANSPORT_LOG_SQL_PATH`
     1. `IGN_TRANSPORT_RCVHWM` -> `GZ_TRANSPORT_RCVHWM`
     1. `IGN_TRANSPORT_SNDHWM` -> `GZ_TRANSPORT_SNDHWM`
     1. `IGN_VERBOSE` -> `GZ_VERBOSE`
1. The following `IGN_` prefixed macros are deprecated and will be removed in future versions.
   Additionally, they will only be available when including the corresponding `ignition/...` header.
   Use the `GZ_` prefix instead.
     1. `IGN_ZMQ_POST_4_3_1`
     1. `IGN_CPPZMQ_POST_4_7_0`
     1. `ign_strcat`, `ign_strcpy`, `ign_sprintf`, `ign_strdup`
1. The `IgnTransportNode` class is deprecated and will be removed in future versions. Use `GzTransportNode` instead.
     Similarly, the `Ign` prefixed members of that class will be removed in future versions. Use the `Gz` prefixed members instead.

### Breaking Changes

1. The project name has been changed to use the `gz-` prefix, you **must** use the `gz` prefix!
  * This also means that any generated code that use the project name (e.g. CMake variables, in-source macros) would have to be migrated.
  * Some non-exhaustive examples of this include:
    * `GZ_<PROJECT>_<VISIBLE/HIDDEN>`
    * CMake `-config` files
    * Paths that depend on the project name

## Gazebo Transport 9.X to 10.X

### Addition

1. Dependency on `cli` component of `gz-utils`.
    * [GitHub pull request 229](https://github.com/gazebosim/gz-transport/pull/229)

## Gazebo Transport 8.X to 9.X

### Removed

1. Remove deprecations before 9.x.x release
    * [GitHub pull request 175](https://github.com/gazebosim/gz-transport/pull/175)

## Gazebo Transport 7.X to 8.X

### Deprecated

1. NodeShared::TriggerSubscriberCallbacks
    * [BitBucket pull request 404](https://osrf-migration.github.io/ignition-gh-pages/#!/ignitionrobotics/ign-transport/pull-requests/404)

1. The discovery wire protocol changed to use gz::msgs::Discovery
   instead of C-structs. The Packet.hh header file is deprecated, which
   contained the Header, SubscriptionMsg, and AdvertiseMessage classes. The
   version of the wire protocol has bumped from 9 to 10. This means Gazebo
   Transport 8+ will not work with Gazebo Transport 7 and below.
    * [BitBucket pull request 403](https://osrf-migration.github.io/ignition-gh-pages/#!/ignitionrobotics/ign-transport/pull-requests/403)

## Gazebo Transport 6.X to 7.X

### Removed

1. The `gz.hh` file is not longer installed.
    * [BitBucket pull request 367](https://osrf-migration.github.io/ignition-gh-pages/#!/ignitionrobotics/ign-transport/pull-requests/367)

## Gazebo Transport 4.X to 5.X

## Gazebo Transport 3.X to 4.X

1. Service responder callbacks passed to `Node::Advertise` should now return
   a boolean value instead of taking in a boolean output parameter. The existing
   functions have been deprecated.
    * [BitBucket pull request 260](https://osrf-migration.github.io/ignition-gh-pages/#!/ignitionrobotics/ign-transport/pull-requests/260)
    * [BitBucket pull request 228](https://osrf-migration.github.io/ignition-gh-pages/#!/ignitionrobotics/ign-transport/pull-requests/228)
