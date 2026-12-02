# Roadmap and Changelog

We keep an eye on all the issues and feature requests at the
[github.com/userver-framework](https://github.com/userver-framework), at the
[English-speaking](https://t.me/userver_en) and
[Russian-speaking](https://t.me/userver_ru) Telegram support chats. All the
good ideas are discussed, big and important ones go to the Roadmap. We also
have our in-house feature requests, those could be also found in Roadmap.

Important or interesting features go to the changelog as they get implemented.
Note that there's also a @ref scripts/docs/en/userver/security_changelog.md.

Changelog news also go to the [userver framework news channel](https://t.me/userver_news).


## Roadmap

* 👨‍💻 Optimize compile times and reduce build dependencies.
* 👨‍💻 Optimize CPU usage.
* 👨‍💻 Improve safety.
* 👨‍💻 WASM support.


## Changelog

### Release v3.3

#### Cool features

* Added @ref engine::PulseEvent for one-shot notifications to current subscribers. A subscription can participate in
  @ref engine::WaitAny. Sending a pulse before subscribing leaves no pending signal. <!-- ce91b058 -->
* Added resource-scope overloads for @ref concurrent::AsyncEventSource::AddListener and
  @ref os_signals::Processor::AddListener.
  * Migration: Pass `context.Scopes()` or the subscriber's resource scope storage to `AddListener`; remove the stored
    subscription handle and explicit `Unsubscribe` calls after migrating its ownership. <!-- 74bc661b -->
* Removed the legacy JSON metrics API, including `utils::statistics::Storage::RegisterExtender`, `PercentileToJson`
  and the Solomon JSON metadata helpers.
  * Migration: Export metrics through @ref utils::statistics::Writer. Register the writer callback with
    @ref utils::statistics::Storage::RegisterWriter and put labels on the metrics as they are written. <!-- fb4f3b5d -->

#### Breaking changes

**Build and testing**

* Migrated built-in testsuite configuration patches to @ref pytest_userver.config.patch, changing their execution
  order relative to legacy `USERVER_CONFIG_HOOKS`.
  * Migration:
    * Moved built-in configuration patches to fixture markers; migrate custom patches that depend on the built-in HTTP
      client settings, logging, or other patches to @ref pytest_userver.config.patch. Import `pytest_userver.config`,
      put the decorator below `@pytest.fixture(scope='session')`, and remove the migrated fixture name from
      `USERVER_CONFIG_HOOKS`.
    * Replaced list-based ordering with @ref fixture_markers_ordering for migrated patches; define dependent fixtures
      in their required execution order within a conftest covering the affected tests. Legacy hooks still run before
      all marked patches, while `uservice_oneshot(config_hooks=...)` hooks run last.
    * For overrides of built-in patches, remove their names from legacy hook lists without repeating the decorator.
      Overrides keep the original marked fixture's position. Registering a fixture through
      both mechanisms applies it twice. <!-- 01c7faff -->
* Removed `testsuite::RegisterCache`, its `testsuite::CacheResetRegistration` handle, and
  `testsuite::RegisterCacheScope`. <!-- afd110f4 --> <!-- 4c1ac93e -->
  * Migration: Use @ref testsuite::RegisterCacheResetter for both APIs. Call
    `testsuite::RegisterCacheResetter(context, this, &MyCache::ResetCache)` at the end of the component constructor,
    after all `FindComponent` calls. Existing `RegisterCacheScope` calls keep the same arguments. When migrating from
    `RegisterCache`, remove the stored handle and explicit `Unregister()` calls. The resetter follows the component
    lifetime.

**Core and utilities**

* Removed the default constructor of @ref utils::ResourceScopeStorage. <!-- c5a67916 -->
  * Migration: Use @ref utils::WithResourceScopes or @ref utils::MakeWithResourceScopes for application objects.
    For unique ownership, use the new @ref utils::MakeUniqueWithResourceScopes factory. <!-- 51733895 -->
* Made Base64URL support unconditional, removed the `USERVER_FEATURE_CRYPTOPP_BASE64_URL` CMake option, and set the
  minimum Crypto++ version to 5.6.3.
  * Migration: Remove `USERVER_FEATURE_CRYPTOPP_BASE64_URL` from your CMake configuration. If you use an older version
    of Crypto++, upgrade to 5.6.3 or later. <!-- f1f9d802 -->
* Deprecated the constructors of @ref dynamic_config::Key and @ref dynamic_config::ConfigDefault that implicitly omit
  schema hashes in open-source builds.
  * Migration: Use a generated @ref dynamic_config::Key or supply the generated schema hash to a handwritten key. For
    a config source that supports items without schema hashes, append `dynamic_config::NoSchemaHash{}` to the
    constructor arguments. Make this choice separately for each @ref dynamic_config::ConfigDefault in a composite key. <!-- b3fd3a87 -->
* Removed the Boost.Filesystem dependency from userver-universal and userver-core. Changed filesystem and dump APIs to
  use standard permission enums, retaining template adapters for Boost permission arguments.
* Changed @ref fs::blocking::GetFileType to return `std::filesystem::file_type` and rejected symlink paths in
  @ref fs::blocking::Chmod and @ref fs::Chmod. <!-- 114d7529 -->
* Removed deprecated `k`-prefixed concepts from the `meta` namespace.
  * Migration: Drop the `k` prefix for `kIsInteger`, `kIsRange`, `kIsMap`, `kIsOptional`, `kIsSizable` and
    `kIsReservable`. Replace `kIsVector` with @ref meta::IsVectorLike. For @ref meta::IsInstantiationOf and
    @ref meta::IsCvInstantiationOf, pass the type first and the template second. <!-- 8d26d101 -->
* Removed `meta::IsDetected`, `utils::void_t` and the `<userver/utils/void_t.hpp>` header.
  * Migration: Replace `IsDetected` with a C++20 `requires` expression. For `void_t`-based constraints, use a
    `requires` clause or `std::void_t` from `<type_traits>`. <!-- 395905b3 -->
* @ref utils::OptionalRef does not support constructiion from `boost::optional` any more. <!-- f98ff9c9 -->

**Databases and messaging**

* Fixed @ref storages::mysql::Component accepting plaintext connections with `use_secure_connection` enabled. The
  driver now requires TLS by default.
  * Migration: Enable TLS on the MySQL server. Deployments that intentionally use plaintext must set
    `use_secure_connection: false`. <!-- 4bafcaf7 -->
* Added optional queue arguments to @ref urabbitmq::Client::DeclareQueue and exposed the broker’s queue name, message
  count and consumer count through @ref urabbitmq::QueueDeclareResponse. Many thanks to
  [Alexander Aparin](https://github.com/alex-aparin) for the PR!
  * Migration: Custom @ref urabbitmq::IAdminInterface implementations must return @ref urabbitmq::QueueDeclareResponse
    from each `DeclareQueue` overload and implement the new overload accepting queue arguments. Callers may ignore the
    returned value. <!-- fef72686 -->
* Made @ref ydb::TopicProducer move-only and added @ref ydb::TopicProducerSettings::CloseTimeout to control how long
  destruction waits for pending acknowledgments. The default is zero.
  * Migration: Create a producer with @ref ydb::TopicClient::CreateProducer. Move it to transfer ownership or pass a
    reference to share access. <!-- 1ccfdca1 -->

**Formats and code generation**

* Changed @ref utils::encoding::TskvReadRecord to pass string views to callbacks and added
  @ref utils::encoding::TskvReadRecordSelected for reading selected fields without decoding the rest.
  * Migration: Accept `std::string_view` in the callback and copy values to `std::string` if they must outlive it.
    Avoid calling either reader recursively from its callback on the same thread. <!-- fbea3b92 -->
* Removed generic parsing and JSON serialization support for `boost::variant`.
  * Migration:
    * Removed the Boost.Variant adapters; replace `boost::variant` with `std::variant` and `boost::apply_visitor` with
      `std::visit`. Use `std::get` for reference access and `std::get_if` for pointer access.
    * Removed the Boost.Variant adapter headers; replace their includes with @ref userver/formats/parse/variant.hpp
      for parsing and @ref userver/formats/serialize/variant.hpp together with
      @ref userver/formats/json/value_builder.hpp for JSON serialization. <!-- e14ae9ce -->

**HTTP and gRPC**

* Changed the HTTP client to reject embedded credentials in request and redirect URLs by default.
  * Migration: Supply credentials with @ref clients::http::Request::http_auth_type. Integrations that require URL
    credentials can opt in with `allow-url-userinfo: true` or @ref clients::http::Request::SetUrlUserinfoAllowed. <!-- 0be17050 -->
* Removed `server::request::ResponseBase` and moved HTTP response operations into @ref server::http::HttpResponse.
  * Migration: Use @ref server::http::HttpResponse in HTTP response helpers and include
    `<userver/server/http/http_response.hpp>`. Get the response from @ref server::http::HttpRequest::GetHttpResponse. <!-- 1f51148a -->
* Changed the default value of @ref ugrpc::client::ClientFactorySettings::credentials to `nullptr`.
  * Migration: Default client credentials became nullable. Code that reads
    @ref ugrpc::client::ClientFactorySettings::credentials directly should use
    @ref ugrpc::client::GetClientCredentials to resolve the effective credentials, or explicitly assign
    `grpc::InsecureChannelCredentials()` when a non-null member value is required. <!-- 86141834 -->
* Changed unary gRPC clients to report local request serialization failures as
  @ref ugrpc::client::RpcSerializationError before starting the RPC.
  * Migration: Catch @ref ugrpc::client::RpcSerializationError or its base @ref ugrpc::client::RpcError when handling
    these failures. Access the unary client context and metadata only after success or
    @ref ugrpc::client::ErrorWithStatus. <!-- 5077ba2c -->
* Removed the legacy gRPC JSON conversion functions and `<userver/ugrpc/proto_json.hpp>`.
  * Migration: Include @ref userver/protobuf/json/convert.hpp and use @ref protobuf::json::MessageToJson,
    @ref protobuf::json::JsonToMessage, @ref protobuf::json::MessageToJsonString or
    @ref protobuf::json::JsonStringToMessage for the corresponding conversion. The same header provides JSON parsing
    and serialization overloads for protobuf messages. <!-- 56002b0f -->
* Disabled the `X-YaTaxi-Ratelimited-By` response header by default so rate-limited responses no longer disclose the
  server hostname.
  * Migration: Set `allow-set-response-ratelimited-by: true` on the server component if clients rely on this header.
    Migrate calls to the deprecated `server::http::SetThrottleReason` wrapper to
    @ref server::http::HttpResponse::SetThrottleReason. <!-- 852313cf -->
* Changed HTTP server CORS configuration to reject wildcard origins when credentials are enabled.
  Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for the CORS fix!
  * Migration: List each trusted origin in `allowed-origins` when `allow-credentials` is `true`, or disable
    credentials to retain a wildcard origin. <!-- f029a75e -->

**Metrics, logging and tracing**

* Removed excess transitive includes from @ref userver/utils/statistics/writer.hpp,
  @ref userver/utils/statistics/storage.hpp, and @ref userver/utils/statistics/metrics_storage.hpp.
  * Migration:
    * Removed incidental dependencies from the statistics headers; add direct includes for the APIs your code uses,
      such as `<fmt/format.h>`, `<userver/utils/function_ref.hpp>`, `<userver/utils/statistics/request.hpp>`,
      `<userver/engine/shared_mutex.hpp>`, and standard library headers.
    * Removed the transitive inclusion of @ref userver/utils/statistics/metric_tag.hpp from
      @ref userver/utils/statistics/metrics_storage.hpp; include @ref userver/utils/statistics/metric_tag.hpp directly
      when using @ref utils::statistics::MetricTag. <!-- e4c0e979 -->
* Removed `utils::statistics::Storage::VisitMetrics` and moved the free @ref utils::statistics::VisitMetrics function
  and @ref utils::statistics::WriterFuncRef to @ref userver/utils/statistics/visit.hpp. <!-- 087d6d93 --> <!-- 5d156eea -->
  * Migration: Include `<userver/utils/statistics/visit.hpp>` where you use either symbol. Replace
    `storage.VisitMetrics(builder, request)` with `utils::statistics::VisitMetrics(storage, builder, request)`.
* Removed `utils::statistics::Entry`, its header and the overload of @ref utils::statistics::Storage::RegisterWriter
  that returned an `Entry`. Also removed the `RegisterWriterScope` overload that took both
  @ref utils::ResourceScopeStorage and @ref utils::statistics::Storage.
  * Migration: Call @ref utils::statistics::Storage::RegisterWriter with the resource scopes as the first argument.
    In a component constructor, pass `context.Scopes()` or call @ref utils::statistics::RegisterWriterScope with the
    component context. Remove registration holder fields, explicit `Unregister()` calls, and includes of
    `userver/utils/statistics/entry.hpp`. Include `userver/utils/statistics/fwd.hpp` when only forward declarations
    are needed. For non-component objects, accept scopes in the constructor and use @ref utils::WithResourceScopes or
    @ref utils::MakeWithResourceScopes to manage their lifetime. <!-- cede17da --> <!-- 50f4fe78 -->
* Removed `utils::statistics::MetricsStorage::RegisterIn` and made the constructor taking allowed metric paths
  explicit.
  * Migration: Pass @ref utils::statistics::MetricsStorage directly to @ref utils::statistics::Snapshot in tests. To
    register a metrics collection in a running service, use @ref utils::statistics::MakeBoundMetricsStorage or
    @ref utils::statistics::Storage::RegisterWriter. <!-- f4cc3522 -->
* Changed @ref utils::statistics::Snapshot to remove required prefixes and labels when collecting metrics by default.
  Queries now return views tied to the snapshot, and duplicate metric identities or label names are rejected. Added
  @ref utils::statistics::Snapshot::FromJson and @ref utils::statistics::Snapshot::FromLayeredJson to build snapshots
  from exported metrics.
  * Migration: Query using the remaining path and labels, or set `SnapshotBuildOptions::sliced` to `false` and use the
    original paths and labels. Keep the snapshot alive while using its query results. <!-- 992f104c -->
* Removed legacy GAUGE duplicates of cache, TaskProcessor, HTTP server, congestion-control, and distributed-lock
  counters. Existing @ref utils::statistics::Rate metrics with the `.v2` suffix were retained.
  * Migration:
    * Replaced the unversioned GAUGE counter names; select the existing RATE names with the `.v2` suffix for:
      * LRU caches: `cache.hits`, `cache.misses`, `cache.stale`, `cache.background-updates`.
      * Cache updates: `cache.<scope>.update.attempts_count`, `cache.<scope>.update.no_changes_count`,
        `cache.<scope>.update.failures_count`, `cache.<scope>.documents.read_count`,
        `cache.<scope>.documents.parse_failures`, where `<scope>` is `full`, `incremental`, or `any`.
      * TaskProcessor tasks: `engine.task-processors.tasks.created`, `engine.task-processors.tasks.finished`,
        `engine.task-processors.tasks.cancelled`, `engine.task-processors.tasks.cancelled_overload`.
      * TaskProcessor context switches: `engine.task-processors.context_switch.slow`,
        `engine.task-processors.context_switch.spurious_wakeups`, `engine.task-processors.context_switch.overloaded`,
        `engine.task-processors.context_switch.no_overloaded`.
      * HTTP server: `server.connections.opened`, `server.connections.closed`, `server.requests.processed`.
      * Congestion control: `congestion-control.rps.states.overloaded-no-pressure`,
        `congestion-control.rps.states.overloaded-under-pressure`, `mongo.congestion-control.enabled-seconds`.
      * Distributed locks: `distlock.successes`, `distlock.task-failures`.
    * In Solomon queries, remove `derivative`, `non_negative_derivative`, or `diff` previously applied to these GAUGE
      counters. Use `rate_to_delta` when an alert needs event counts instead of a per-second rate.
    * In Prometheus queries, use the normalized names ending in `_v2`; keep `rate()` and `increase()` when computing
      counter rates and deltas. <!-- d39386e5 -->

#### Features

**Build and testing**

* Added GDB pretty-printers for @ref utils::FastPimpl and @ref formats::yaml::Value. <!-- c6e5d3ee -->
* Added automatic MySQL endpoint substitution from `mysql_conninfo` for the default local secdist endpoint in
  @ref pytest_userver.plugins.mysql. <!-- 0127e272 -->
* Added automatically discovered pytest fixture markers. Use @ref pytest_userver.config.patch for configuration
  patches and @ref pytest_userver.service.dependency for fixtures that must run before service startup. Use
  @ref pytest_userver.fixture_markers.mark and @ref pytest_userver.fixture_markers.get_infos to attach and discover
  your own typed metadata. Fixture overrides inherit markers automatically. <!-- 504c9c8e --> <!-- ee6d6024 -->

**Core and utilities**

* Added `wait-for-dynamic-configs` to @ref cache::LruCacheComponent. Set it to `false` to start the cache with static
  settings and apply @ref USERVER_LRU_CACHES when the first dynamic config arrives. <!-- dd48c2a9 -->
* Renamed the resource-scope overloads of @ref concurrent::AsyncEventChannel::DoUpdateAndListenScoped to
  @ref concurrent::AsyncEventChannel::DoUpdateAndListen; retained deprecated forwarding wrappers for CMake builds. <!-- f2ca2561 -->
* Added @ref concurrent::CollectInParallel to run asynchronous work with a concurrency limit and collect results in
  input order. Callers can choose whether to stop on the first error. <!-- 302d71df -->
* Added @ref engine::io::Socket::SendNoblock and @ref engine::io::Socket::RecvNoblock for immediate socket I/O,
  including scatter/gather overloads. They return `std::nullopt` when an operation would block. <!-- 5505fe37 -->
* @ref utils::statistics::RecentPeriod now resets counters via ADL-found `ResetMetric` when available <!-- 8a5427bf -->
* Added @ref crypto::jwt::MakeToken to sign claims or serialized JSON payloads,
  @ref crypto::jwt::UnverifiedParseJoseHeader to read the JOSE header for key selection, and
  @ref crypto::jwt::Verify to verify signatures and validate claims. The serialized-payload overload accepts an
  optional key ID. Many thanks to [Dmitry Rempel](https://github.com/DimaTomsk) for the original JWT implementation! <!-- edcd196d -->
* Added `additional-request-params` to @ref components::DynamicConfigClient to send backend-specific JSON fields with
  dynamic config requests. <!-- c3e1f6d8 -->
* Added `fallback-config-urls` support to the dynamic config client: on network errors, timeouts, or 5xx responses
  from `config-url`, the client now tries fallback URLs in order. 4xx responses and cancellations are not retried on
  fallbacks. <!-- 248c2ab4 -->
* Added `component_manager.default_task_processor_settings` to share defaults across task processors. Individual task
  processors can override these settings. <!-- 4bc5f3e7 -->
* Added an explicit return type template parameter to @ref utils::Visit. The call
  `utils::Visit<R>(variant, handlers...)` converts handler results to `R`, and `utils::Visit<void>(...)` discards them. <!-- 268308fa -->
* Added `transform`, `and_then` and `or_else` to @ref utils::OptionalRef for chaining operations on optional
  references. <!-- 95b19d7d -->
* Fixed @ref crypto::CmsVerifier accepting signatures from certificates other than the pinned signer certificate. Many
  thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR! <!-- e9570120 -->

**Databases and messaging**

* Updated the bundled clickhouse-cpp client to 2.6.2; added ZSTD support so connections keep working with recent
  ClickHouse servers that default `network_compression_method` to ZSTD. <!-- 61101506 -->
* ClickHouse secdist secrets now support `port_client` as a fallback for `port`, allow omitting `dbname` (defaulting
  to `default`), and can be overridden with the `dbname` static option of @ref components::ClickHouse. <!-- 6b259777 -->
* Added fallback execution for PostgreSQL distributed locks. When the preferred hosts in `run_on_hosts` stop acquiring
  a lock, another host can run the task after repeated checks and a shared idle period.
  * Migration: Deploy the updated driver on all lock participants before configuring a common nonempty `run_on_hosts`
    list. Fallback tasks should check @ref storages::postgres::DistLockComponentBase::IsCancelAdvised during long
    operations. <!-- 1c68852d -->
* Added @ref storages::mongo::options::BatchSize to MongoDB aggregation operations to control how many documents the
  server returns per cursor batch. <!-- 445e9eb2 -->
* Added @ref formats::json::RawString support for PostgreSQL JSON and JSONB parameters and results. Reading a JSONB
  column without building a DOM improved mean requests per second by 4.4% in the `async-db` benchmark. <!-- 6f09c1cf -->
* Added `rtt_threshold` for PostgreSQL host selection. Default and round-robin selection prefer hosts within the
  configured latency window of the fastest eligible host (20 ms by default). Slower hosts remain available as a
  fallback. <!-- c3ef3006 -->
* Changed PostgreSQL pipeline handling to recognize statements such as `VACUUM` from the server’s transaction-state
  error. When no user transaction is active, the driver can retry the statement outside the pipeline. <!-- 5951c952 -->
* Added an opt-in topology refresh for Redis Sentinel clients when the primary is unavailable. <!-- 43355a5f -->
* @ref components::Redis supports shared topology for commands and subscriptions via `enable_subscriptions` or
  compatible `groups` and `subscribe_groups` entries with matching `db` and `config_name`. <!-- 58ebed4d -->
* Improved Redis driver retries: enforced retry budgets for cluster writes, forced-server reads, and `MOVED`/`ASK`
  redirects, and introduced shared reply classification so that only transport failures and temporary Redis errors
  (`LOADING`, `MASTERDOWN`, `READONLY`, `CLUSTERDOWN`, `TRYAGAIN`) are retried; errors like `OOM`, `NOSCRIPT`, and
  invalid-command errors are now returned immediately. Documented retry behavior in
  @ref scripts/docs/en/userver/redis.md. <!-- 5c6bb161 -->
* Added support for Valkey 9.2 optimistic (conditional) transactions: @ref storages::redis::Transaction::Exec now
  accepts @ref storages::redis::ExecOptions with `IFEQ`, `IFNE`, `NX` and `XX` conditions, and failed conditions throw
  @ref storages::redis::TransactionAbortedException from the EXEC request and all queued subcommand requests. <!-- a82d0f1f -->
* Added a standalone `userver-s3-cli` executable to the userver-s3api library, providing AWS-style `get-object` and
  `put-object` commands (including ETag preconditions via `--if-match` and `--if-none-match '*'`), V2/V4 credential
  signing, JSON output and HTTP error codes. The target is opt-in via CMake
  (`cmake --build build --target userver-s3-cli`). <!-- 72ae7554 -->
* Added @ref s3api::Client::PutObjectConditional to create a JSON object only if it is absent or replace it only if
  its ETag matches. An overload accepts user metadata. <!-- f1bbff0d -->
* Added local write statistics export for @ref ydb::TopicProducer. <!-- 5c31496f -->
* Added named DDL queries to @ref ydb::TableClient::ExecuteSchemeQuery. A @ref ydb::Query can now select per-query
  command settings and logging. <!-- 20f108ce -->
* Added @ref ydb::FederatedTopicClient::CreateWriteSession for writing to federated YDB topics. <!-- b1a2f88b -->
* Added @ref ydb::TableClient::GetSnapshot to keep a sequence of database operations on the same connection when
  routing changes. <!-- f2a5adf0 -->
* Fixed the `bit`/`bit varying` binary parser in @ref storages::postgres to reject negative and overflowing bit-length
  prefixes and avoid signed overflow. Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for the
  PR! <!-- de9273cf -->
* Fixed a null-pointer dereference in @ref storages::redis by type-checking pub/sub reply elements before typed access
  in `Sentinel` subscribe handlers. Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR! <!-- 497f7b15 -->
* Fixed int64 overflow detection when reading PostgreSQL `numeric` values into `decimal64::Decimal`, throwing
  `NumericOverflow` instead of wrapping. Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for
  the PR! <!-- 3e80bc71 -->

**Formats and code generation**

* Added opt-in fallback for string enums in Chaotic and Chaotic OpenAPI via `x-usrv-with-fallback` and its alias
  `x-taxi-with-fallback`. Unknown strings are parsed as the first enum value. <!-- b4a70eed -->
* Added gzip and Zstandard compression for outgoing request bodies in generated Chaotic OpenAPI clients. Select an
  encoding with `CommandControl::ContentEncoding`. <!-- 02791197 -->
* Added @ref formats::yaml::MakeObject and @ref formats::yaml::MakeArray for building YAML values inline. <!-- b578f827 -->
* Fixed @ref compression::zstd::Decompress to read all concatenated frames and enforce the output size limit across
  frames. Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR! <!-- e72cfdf6 -->
* Updated @ref formats::json::Value::IsUInt64 to reject negative integral-valued doubles such as `-1.0`.
  Reading them with `As<std::uint64_t>()` now throws @ref formats::json::TypeMismatchException. Thanks to
  [netliomax25-code](https://github.com/netliomax25-code) for [reporting the issue and proposing a fix](https://github.com/userver-framework/userver/pull/1380). <!-- ff78d233 -->

**HTTP and gRPC**

* Added @ref server::request::RequestContext::GetInitialDynamicConfig() to publicly expose the dynamic config snapshot
  captured at the start of request processing. <!-- c5984754 -->
* Added typed data tags to @ref server::request::RequestContext. Use @ref server::request::StorageContext tags with
  the data accessors to store and retrieve values by type. The previous string-keyed and untyped accessors are
  deprecated. <!-- aa11e39d -->
* Added opt-in protobuf arenas for typed gRPC server calls. Set `use-protobuf-arena` on a service or in
  `grpc-server.service-defaults` to allocate requests and proto-struct responses on the call arena. <!-- ea0f7036 -->
* Enabled support for zstd-compressed responses by default in @ref ugrpc::client::ClientFactoryComponent when
  available in gRPC. <!-- 97f1aad1 -->
* Exposed serialized request and response sizes to gRPC middleware through @ref ugrpc::client::MiddlewareCallContext
  for unary clients and @ref ugrpc::server::MiddlewareCallContext for unary and streaming servers. <!-- 9126c132 -->
* Added an optional gRPC callback backend for typed and generic server RPCs. Set `use-callback-api: true` on the gRPC
  server to enable it. Handlers and middleware continue to run in userver coroutine tasks. In Linux builds that include
  the experimental EventEngine, also set `event-engine: {enabled: true}` to run socket I/O and timers on a userver
  task processor. Configure it via @ref ugrpc::server::ServerConfig::event_engine
  (@ref ugrpc::server::EventEngineConfig). <!-- 726d3cdb -->
* Added @ref clients::http::Request::SetExpectedStatusCodes to mark HTTP statuses such as `404` as expected. Expected
  responses no longer set the outgoing span’s error tag or count as failures in @ref clients::http::Response::IsError
  and retry-budget accounting. Chaotic OpenAPI clients can configure expected statuses with
  `x-usrv-expected-status-codes`. <!-- 095ef97a -->
* Added @ref clients::http::MiddlewareBase::HookOnRequestFinished and request method and URL template accessors for
  HTTP client middleware. <!-- c311b56b -->
* Added per-handler controls for HTTP request and response body logs in @ref USERVER_HTTP_SERVER_LOGS.
  * Size limits can be changed at runtime. Bodies are truncated only once. Thanks to
    [rjazhenka1](https://github.com/rjazhenka1) for proposing the truncation fix. <!-- 5aed0126 -->
  * Streaming JSON masking supports separate request and response policies with `list_mode` set to `whitelist`
    or `blacklist`. Handwritten handlers
    can use @ref server::handlers::MaskJsonRequestBodyForLogging and @ref server::handlers::MaskJsonResponseBodyForLogging.
    For handlers serving multiple logical routes, @ref server::handlers::JsonBodyLoggingOptions can select a masking
    policy by name. The underlying @ref formats::json::MaskJson and @ref formats::json::MaskingRules are also available
    for direct use. <!-- c28bbb26 --> <!-- 978d5d23 -->
* Added `prepend` to @ref server::middlewares::PipelineBuilder and @ref server::middlewares::HandlerPipelineBuilder so
  a server or handler can run middleware ahead of the default pipeline. <!-- 4575cfe0 -->
* Fixed concurrent access to the HTTP congestion-control activation timestamp. <!-- 444c4a30 -->
* Fixed overflow when @ref ugrpc::ToDuration or @ref ugrpc::ToTimePoint converts very large negative protobuf
  durations or timestamps. Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR! <!-- c9ddf563 -->
* Fixed Digest authentication to check the `uri` directive against the request target. Many thanks to
  [netliomax25-code](https://github.com/netliomax25-code) for the PR! <!-- fe838a08 -->
* Fixed @ref ugrpc::IsValid accepting out-of-range days in `google::type::Date`. Many thanks to
  [netliomax25-code](https://github.com/netliomax25-code) for the PR! <!-- ac488e28 -->

**Metrics, logging and tracing**

* Added @ref server::request::SetClientMetricsShard and @ref server::request::ClientMetricsShardScope to record
  additional HTTP client timing, error and status metrics under an application-defined path and labels. Child tasks
  inherit the setting. <!-- 14833441 -->
* Added @ref USERVER_TELEMETRY_SETTINGS to configure minimum log levels and sampling rates per logger, with a separate
  process-wide trace sampling rate. <!-- 988b5f78 -->
* Made standalone metrics such as @ref utils::statistics::RelaxedCounter, @ref utils::statistics::Percentile and
  @ref utils::statistics::RecentPeriod available from `userver::universal`, together with metric writers for JSON,
  Prometheus, Graphite and Solomon output. <!-- 174d1968 -->
* Added `always-log-request-span` for HTTP handlers and `always-log-call-spans` for gRPC services to record root spans
  even when their log level is filtered. Trace sampling and @ref USERVER_NO_LOG_SPANS still apply. <!-- 7271c4ff -->
* Preserved trace context in logs and outgoing headers when a span is filtered by its log level. <!-- 51ba0541 -->
* Added `span-log-level` to @ref components::Logging so spans can be recorded at a different minimum level from
  ordinary log messages. <!-- b525d995 -->
* Added `trace_sampled` to logs written in an active @ref tracing::Span and to span completion records. Logs outside a
  span omit the field. <!-- 2748af49 -->

#### Optimizations

**Build and testing**

* Changed Chaotic to generate a single C++ translation unit for each dynamic config variable. <!-- a4a7f7f5 -->
* Changed `userver_testsuite_add` to share a Python virtual environment among test suites with the same requirements.
  In a 13-service project with identical requirements across 17 suites, the number of virtual environments fell
  from 17 to 1 and their disk usage per build directory fell from 1.8 GB to 75 MB. Many thanks to
  [Sergei Fedorov](https://github.com/zmij) for the PR! <!-- d500732e -->
* Removed redundant includes from public headers. Preprocessed output for 516 translation units fell by 38.7 MB
  (2.45%), and a cold release build of the test service took 872 s instead of 888 s. <!-- 285119a4 -->
* Improved performance of @ref pytest_userver.fixture_markers.get_infos by avoiding repeated signature inspection.
  In a downstream workload of 608 test cases, median test-runner CPU time fell from 60.79 s to 49.68 s
  (18.3%). <!-- c9113799 -->
* Removed the direct Boost.Random dependency and reduced preprocessing time for `USERVER_DEFINE_STRUCT_SUBSET` macros
  by 15–104× in the measured cases. <!-- cc1d5139 -->

**Core and utilities**

* Accelerated Base64 encoding and decoding with SIMD. On an Apple M4 Pro (NEON64), encoding a 512-byte payload
  took 33 ns instead of 3,976 ns (about 120× faster), and decoding its padded representation took 114 ns instead of
  2,744 ns (about 24× faster). Both figures are median CPU times per call over five runs of a release build.
  @ref crypto::base64::Base64Decode and @ref crypto::base64::Base64UrlDecode now reject malformed input.
  * Migration: Handle @ref crypto::CryptoException at the decode call when accepting untrusted input. Use the matching
    Base64 alphabet and correct malformed stored encodings. Optional padding and embedded line breaks remain
    supported. <!-- 8ff918b4 -->
* Improved concurrent updates of @ref rcu::Variable by coalescing contended heavy memory barriers on an event thread
  and suspending waiting coroutines instead of blocking task processor threads. <!-- 350bb183 -->
* Reduced the overhead of creating optional timers with @ref tracing::ScopeTime by reusing the current span.
  In a four-worker HTTP/1 benchmark of `/hello`, this saved a median of 257 userspace instructions per request
  (0.88%) across 16 paired runs. <!-- 73500bb1 -->
* Reduced the cost of recording @ref tracing::ScopeTime laps. Spans with up to six laps now store them without
  allocating memory for the lap entries. <!-- 58bf0aff -->
* Reduced memory retained by @ref concurrent::BackgroundTaskStorage after bursts of detached tasks. <!-- 34dab0d9 -->
* Removed unused locking from event-loop processing. <!-- 66adc349 -->
* Optimized @ref engine::Yield() to suspend through an immediately notified awaitable with an unreachable deadline;
  tasks that only yield no longer start a ContextTimer or schedule its EV-loop finalizer. <!-- b8b5eabc -->
* Made @ref engine::TaskBase::BlockingWait non-allocating and `noexcept`. <!-- 22477beb -->
* Sped up @ref utils::text::utf8::GetCodePointsCount. The counter used 17.1% less CPU time on 1,000 short ASCII
  strings sampled from request logs. A separate HTTP benchmark parsed request bodies and checked 192 string lengths
  per request. CPU time for that work fell by 33.7% and client latency fell by 6.0%. <!-- d4efc416 -->
* Improved @ref utils::encoding::EncodeTskv performance by avoiding redundant zero-initialization of output buffers. <!-- b642faca -->
* Inlined the iteration check in @ref utils::CpuRelax::Relax so CPU-intensive loops avoid a function call between
  yields. <!-- 7f5e2e53 -->

**Databases and messaging**

* Reduced CPU usage while a Kafka consumer waits for the broker to finish shutdown by replacing a busy poll with an
  event wait. <!-- 8aa068ac -->
* Improved incremental updates in @ref components::PostgreCache by skipping the cache copy when a query returns no
  rows. In a local benchmark with one million cached rows and 1,000-row portal fetches, an empty update fell from 230
  ms to 0.55 ms. <!-- ad5152fe -->
* Reduced PostgreSQL statement preparation from up to three network round trips to one in pipeline mode by batching
  statement eviction, preparation and description. <!-- c347e1a2 -->
* Improved connection pool replenishment in @ref storages::postgres::Cluster after connection rotation. <!-- bf974a96 -->
* Improved Redis client command construction performance: multi-key commands (MGET, HMSET, DEL with multiple keys)
  with rvalue vectors of four or more elements are approximately twice as fast, lvalue-based commands are 20-70%
  faster due to an accurate `reserve`, and ZADD is 6-17% faster. <!-- 26a94261 -->
* Saved one RPC in @ref ydb::TableClient::RetryTx by opening the transaction with the first query. Callbacks that
  execute no queries no longer open a transaction. <!-- 6a997c01 -->

**Formats and code generation**

* Optimized generated chaotic JSON parsers: structures containing only an untyped extra object now parse the whole
  object at once instead of rebuilding temporary JSON values per property, measurably reducing parse CPU time for
  opaque payloads. <!-- c9296f50 -->
* Improved container serialization, parsing and cross-format conversion through @ref formats::json::ValueBuilder,
  @ref formats::json::Value::As and @ref formats::json::Value::ConvertTo. Added direct insertion of `std::optional`
  and `std::variant` values while preserving custom serializers. <!-- 8c4c39ef -->
* Sped up parsing of `std::variant` and Chaotic `oneOf` without a discriminator by skipping alternatives that
  @ref formats::parse::MayParseAs rules out. <!-- d6ad36ab -->
* Reused the cached element and its document owner in @ref formats::json::Value iterators. This skips one reference
  count decrement on advance and one increment on the next dereference when the cache is populated. <!-- bb056c4f -->
* Avoided repeated key lookups when converting wide BSON or YAML objects to JSON by appending members directly to
  @ref formats::json::ValueBuilder. The same optimization made the `Parse` and `Convert` overloads from
  @ref formats::json::Value to @ref formats::bson::Value run in linear time. <!-- e02ca683 --> <!-- 6146d5c7 -->
* Added direct @ref formats::json::ValueBuilder::PushBack overloads for strings, numbers, null and JSON values.
  Appending 1,024 integers avoided 1,024 allocations and took 45 μs in the benchmark, down from 94 μs. <!-- 557c4447 -->
* Reduced temporary allocations in @ref formats::json::ValueBuilder. Across 18 direct-insertion benchmarks,
  @ref formats::json::ValueBuilder::EmplaceNocheck used 25.8%–53.0% less CPU time. Character overloads are deprecated;
  cast a character to an integer when storing its numeric value. <!-- 853fadc7 -->

**HTTP and gRPC**

* Reduced protobuf request serialization in typed unary gRPC from once per attempt to once per call. After the
  cancellation check, the client serializes the request into a `ByteBuffer` that it reuses across retries. Typed and
  generic unary calls now share a single `GenericStub`, and the client distinguishes valid empty messages from
  trailers-only responses. <!-- f5922ac2 -->
* Reduced the cost of gRPC server response logging. The server computes protobuf sizes and error details only for
  entries it writes. For unary RPCs, it sends the response before formatting it for the log. <!-- e9b12d0f --> <!-- b75f0aa3 -->
* Improved @ref grpc_protovalidate::ValidateMessage performance by caching validation rules and skipping message
  subtrees without constraints. <!-- 88cd836c -->

**Metrics, logging and tracing**

* Skipped building OTLP protobuf records for log lines and spans whose configured sink excludes OTLP. <!-- 2e8f2a33 -->
* Skipped formatting HTTP response bodies, headers and URLs when the trace span is unsampled or the log entry is
  filtered out. The gRPC client also skips formatting warnings for failed or interrupted calls when the warning is
  filtered out. <!-- c4c62f57 -->

#### Build

* Updated the service template so installing a service built with a local userver checkout no longer installs userver
  alongside it. <!-- 0e87ffce -->
* Fixed `NEED_CPM` flag leaking to following packages, which forced the CPM-provided versions of c-ares and nghttp2
  over system ones. Many thanks to [licensedslacker](https://github.com/licensedslacker) for the PR! <!-- fb13c635 -->
* Fixed CMake component exports and Debian development packages so services can build against an installed userver. <!-- 8c3ef97a -->
* Removed direct dependencies on Boost.Multiprecision, Boost.Regex and Boost.Thread from `userver-core`, and on
  Boost.Algorithm, Boost.LexicalCast, Boost.NumericConversion and Boost.Regex from `userver-universal`. <!-- 38e9716d --> <!-- ddb5f777 -->
  * Migration: Removed incidental Boost.Multiprecision and Boost.Math dependencies from `userver-core`; declare
    explicit dependencies in projects that use these libraries. <!-- 88618d1a -->
* Updated the default YDB C++ SDK version to 3.25.0. <!-- ca365db5 -->

#### Documentation

* Added a @ref scripts/docs/en/userver/resource_scopes.md "guide to resource scopes" for callbacks and background tasks.
  It explains when a listener registered with @ref utils::ResourceScopeStorage may borrow dependencies from its owner.
  The dependencies must outlive the listener, and its subscription must end before the owner is destroyed. <!-- add95a85 --> <!-- 64fa4874 -->
* Consolidated guidance and examples for writing and testing userver metrics. <!-- 783f5476 -->
* Document custom metrics formats with @ref utils::statistics::VisitMetrics and clarify the GAUGE semantics of
  @ref utils::statistics::RelaxedCounter. <!-- f53f7680 -->

### Release v3.2

Cool features:

* Improved async logging performance under load in @ref components::Logging by batching notifications to the writer
  task between periodic flushes, which cuts most of the `futex_wake` syscalls. For
  example, grpc load-testing service, with server logs enabled, `fs-task-processor` CPU usage dropped from ~5% to ~0.5%.
* Added recommended @ref utils::ResourceScopeStorage overloads for @ref dynamic_config::Source::UpdateAndListen and
  @ref utils::statistics::Storage::RegisterWriter — safer than keeping subscription handles as class fields. Pass
  `context.Scopes()` (or @ref components::GetResourceScopes); manual lifetime via `RegisterWriter` `Entry` and
  `RegisterWriterScope` is deprecated.
* Extended testsuite @ref pytest_userver.metrics.MetricsSnapshot with `sliced`, `common_prefix`/`common_labels`, and
  `from_layered_dict` for compact metric assertions (see @ref scripts/docs/en/userver/testsuite_metrics_testing.md);
  @ref pytest_userver.client.ClientMonitor.metrics also accepts `sliced`.
* Named PostgreSQL queries no longer log full statement text (see @ref storages::Query).
* Added @ref postgres_transaction_poolin_balancer "transaction pooling with a PostgreSQL balancer" via
  @ref storages::postgres::PoolerMode `pooler-mode` option for @ref components::Postgres.
* @ref server::handlers::Jemalloc now supports binary-free heap profiling via `jeprof`.
* Added @ref scripts/docs/en/userver/libraries/sqs.md.
* @ref formats::json::RawString can pass JSON without creating a DOM representation.


Breaking Change:

* Added @ref server::request::RequestContext as a mandatory third `Handler` attribute in
  @ref scripts/docs/en/userver/chaotic_handlers.md "chaotic-openapi". Many thanks to [Lemit](https://github.com/lemito)
  for the PR!
  * Migration: Update all handlers to include `RequestContext` as the third argument when calling the `Handler`
    template. The sample service in `samples/chaotic_openapi_service` provides a reference implementation showing the
    correct usage.

* Renamed `CloseAndWaitDebug` to @ref concurrent::BackgroundTaskStorage::WaitAndDisposeSlow to mark that the method is
  ready for production, but creating a simple container like `std::vector<Task>` in handlers is much more performant
  than creating and destroying an instance of `BackgroundTaskStorage` in a handler.
  * Migration: Update your code to use the new method name `WaitAndDisposeSlow` instead of `CloseAndWaitDebug`. The
    method signature and behavior remain unchanged.

* Removed the `GetThreadCount()` API from UTEST macros and tests. Use @ref engine::current_task::GetWorkerCount()
  instead.
  * Migration: Replace all calls to `GetThreadCount()` with `engine::current_task::GetWorkerCount()`.

* Removed legacy `dynamic_config::Snapshot::Get` method, use `operator[]` instead.
  * Migration: Replace all calls to `dynamic_config::Snapshot::Get` with `operator[]`.

* @ref engine::SingleConsumerEvent::WaitUntil now returns @ref engine::FutureStatus instead of `bool`, allowing to
  distinguish failure reason precisely.
  * Migration: Update code that calls `SingleConsumerEvent::WaitUntil` to check the return value. The method now returns
    `engine::FutureStatus` which can be `kReady`, `kCancelled`, or `kTimeout`.

* Monotonic counter metrics in `postgresql`, `mysql`, `clickhouse`, `kafka`, `rabbitmq`, `redis`, core `dist_lock`,
  `congestion_control` and the `websocket` handler are now reported as `RATE` instead of `GAUGE`
  (see @ref scripts/docs/en/userver/metrics.md); a few metrics keep their legacy `GAUGE` value and additionally
  report a new `.v2` `RATE` metric until dashboards/alerts are migrated.
  * Migration: If your dashboards or alerts rely on the legacy GAUGE values, update them to use the new `.v2` RATE
    metrics or adjust the query logic accordingly.

* New @ref storages::postgres::DistLockComponentBase constructor that enables automatic distlock startup and shutdown.
  * Migration: Remove `AutostartDistlock()` and `StopDistlock()` calls from derived class constructors. If manual
    control is still needed, pass `DisableAutostartAtBase{}` to the `DistLockComponentBase` constructor.

* Dropped support for libpq versions prior to `14.0`.

* Removed legacy `monitor_client.get_metric` and `monitor_client.get_metrics` methods from testsuite.
  * Migration: Rewrite tests with @ref pytest_userver.client.ClientMonitor.metrics,
    `MetricsSnapshot`, and `metrics_diff()` — see @ref scripts/docs/en/userver/testsuite_metrics_testing.md.

* Changed @ref ydb::TopicProducer `Write` behavior from potentially blocking to immediately failing when the buffer is
  overloaded.
  * Migration: Update your code to handle `EWriteStatus::Timeout` when writing to YDB `TopicProducer`. Ensure proper
    error handling for timeout conditions in your application logic. Do not retry this error: buffering data beyond the
    configured limit while the producer is overloaded will lead to OOM.

Features:

* chaotic
  * Added HTTP digest authentication to chaotic clients and handlers (see
    @ref scripts/docs/en/userver/chaotic_handlers.md and @ref scripts/docs/en/userver/chaotic_clients.md).
  * Added support for response headers in HTTP handlers generated by
    @ref scripts/docs/en/userver/chaotic_handlers.md "Chaotic OpenAPI".
  * Fixed compilation error when using `oneOf` with discriminator and `x-usrv-cpp-indirect: true` on variant references
    in @ref scripts/docs/en/userver/chaotic.md "Chaotic". Many thanks to [Tnirpps](https://github.com/Tnirpps) for the PR!

* core & universal
  * Allowed to mark any @ref engine::TaskInheritedVariable as @ref engine::TaskInheritedVariablePriority::kBackground,
    which means that it spills even into @ref utils::AsyncBackground tasks. Previously, only baggage inherited variable
    had this quality. Added @ref engine::TaskLocalVariable::GetOrEmplace, which allows to perform essentially
    non-default initialization of variables, and more.
  * Changed @ref engine::WaitAnyContext::Wait, `WaitUntil` and `WaitFor` to return
    `utils::expected<std::uint64_t, engine::WaitAnyError>` (@ref engine::WaitAnyError) instead of
    `std::optional<std::uint64_t>`, distinguishing cancellation, timeout and empty-context cases.
  * Added @ref formats::json::ToPythonCompatibleStableString for stable JSON serialization compatible with Python
    `json.dumps`.
  * Added support for @ref engine::SharedTask as an @ref engine::Awaitable, making it usable with
    @ref engine::MakeWaitAny and related utilities.
  * Added `Reserve` to @ref formats::json::ValueBuilder
  * Added detection of the best default for `USERVER_DISABLE_PHDR_CACHE`. The option is now set to ON when sanitizers
    are enabled or when GCC ≥ 12 (or Clang ≥ 15) and the runtime unwinder supports `_dl_find_object`.
  * Allowed streaming of static files via @ref server::handlers::HttpHandlerStatic to reduce memory consumption when
    serving large files. Many thanks to [Alexey Mednyy](https://github.com/swex) for the PR!
  * Added @ref clients::http::WebSocketResponse::MakeWebSocketConnectionWithConfig
    for WebSocket client connections, allowing customization of
    parameters like `max_remote_payload`. Many thanks to [seriouscoder43](https://github.com/seriouscoder43) for the PR!
  * Added @ref components::State::GetUnhealthyComponents to allow applying a custom service-wide fallback logic if some
    specific subset of components is failing.
  * Fixed idle HTTP/2 connections to be closed on `keepalive_timeout`. Many thanks to [SSE4](https://github.com/SSE4)
    for the PR!
  * Fixed WebSocket client to use the peer address for remote connection detection. Many thanks to
    [seriouscoder43](https://github.com/seriouscoder43) for the PR!
  * Converted `SystemStatisticsCollector` to use PIMPL to avoid internal header inclusion. Many thanks to
    [seriouscoder43](https://github.com/seriouscoder43) for the PR!
  * Validated address size in `CidrNetworkFromInetNetwork`. Many thanks to
    [netliomax25-code](https://github.com/netliomax25-code) for the PR!
  * Added adaptive AIMD (Additive Increase Multiplicative Decrease) limiter in @ref utils::AimdLimiter.
  * Added unchecked access operators @ref utils::expected::operator* and @ref utils::expected::operator-> for direct
    access to the contained value, and implemented comparison operators including `operator==`.
  * Fixed initialization of default values in @ref utils::FindOrDefault. Many thanks to
    [Artyom Kolpakov](https://github.com/ddvamp) for the PR!
  * Fixed incorrect initializer-list constructor of @ref utils::AtomicFlags. Many thanks to
    [Artyom Kolpakov](https://github.com/ddvamp) for the PR!
  * Made `enumerate` function consistent with respect to `const` in @ref utils::enumerate. Many thanks to
    [Artyom Kolpakov](https://github.com/ddvamp) for the PR!
  * Throw if `TimestampToString` produced a year that is not in `[1583, 9999]` range. Many thanks to
    [netliomax25-code](https://github.com/netliomax25-code) for the initial fix.
  * Different loggers that write to the same file now do not "tear" logs.

* dist_lock
  * Added @ref dist_lock::DistLockStrategyBase::Prolong to distributed lock strategy for cheaper TTL refresh.

* grpc
  * Added `use-constant-dynamic-configs` option to @ref ugrpc::client::ClientFactoryComponent, allowing gRPC clients
    that do not block on @ref components::DynamicConfig startup —useful e.g. for a client that itself delivers dynamic
    config updates to the service, avoiding a bootstrap cycle.
  * Added @ref ugrpc::ToStringView for `grpc::StatusCode` next to `ToString`.
  * @ref ugrpc::client::SpecialCaseCompletionType::kNetworkError is now retried by default. This fixes (or at least
    masks) cases where flaky infrastructure for a specific host sends unparseable responses.

* http2
  * Added support for handling HTTP/2 GOAWAY frames, including proper handling of follow-up PING frames after a client
    sends a GOAWAY frame.
  * Added validation of client HTTP/2 stream IDs to prevent protocol violations. If a client sends a stream with an ID
    less than or equal to the highest used ID, the server responds with a GOAWAY frame.
  * Added validation to ensure HTTP/2 request URLs are fully parsed before sending headers. This prevents sending
    incomplete or malformed requests when headers are shuffled.

* kafka
  * Fixed a Use-After-Free in Kafka Producer API during task cancellation. Many thanks to
    [Dmitry Isaikin](https://github.com/disaykin) for the PR!

* mongo
  * Added @ref storages::mongo::operations::Bulk write path for MongoDB storage driver, allowing a single bulk write
    instead of multiple ones.
  * Added database-level @ref storages::mongo::Pool::Aggregate API for MongoDB (e.g. pipelines starting with
    `$documents`).
  * Added `autostart` configuration option for @ref storages::mongo::DistLockComponentBase distributed locks.
  * Preserved max replication lag setting for MongoDB read operations.
  * Added @ref storages::mongo::options::MaxServerTime for update, delete, insert, and `ReplaceOne` operations (see
    @ref scripts/docs/en/userver/mongodb.md).
  * Added runtime query override support in @ref components::MongoCache.
  * Added MongoDB operator constants and replaced raw literals with constant references for improved code clarity and
    consistency.
  * Added aggregation pipeline support to @ref storages::mongo::Collection::UpdateOne and `UpdateMany` in MongoDB
    storages.
  * Split acquire and prolong operations in @ref storages::mongo::DistLockStrategy, adding the
    @ref dist_lock::DistLockStrategyBase::Prolong "Prolong" method.
  * Avoided deprecated `bson_append_array_begin` in libbson 2.3.0+ by using `bson_append_array_unsafe_begin` instead.
    Many thanks to [Georgij Tsarin](https://github.com/crystarm) for the PR!

* ODBC
  * @ref scripts/docs/en/userver/odbc.md "ODBC": pass query parameters separately from SQL text, configure operation timeouts
    via command control, reload DSNs through secdist, and rely on documented schemas and metrics. Many thanks to
    [Andrey Balabekyan](https://github.com/V0S7ER) for the PR!

* PostgreSQL
  * Enabled connection rate limiting for PostgreSQL by default.
  * PostgreSQL now always pipelines when possible, reducing round-trips.
  * Added accounting for topology connections in PostgreSQL connection limit calculation
    (see @ref scripts/docs/en/userver/pg/connlimit_mode_auto.md).
  * Enabled connection pipeline mode unconditionally for PostgreSQL connections.
  * Updated PostgreSQL connection settings: enabled `pg-connecting-rate-limit` for all services and increased
    `recent_errors_threshold` default to 30.
  * Fixed `POSTGRES_CONNECTION_POOL_SETTINGS` resetting static `connecting_limit` and `connecting_interval_ms` when
    those fields are omitted from the dynamic config.
  * Removed experimental dynamic config `POSTGRES_DEADLINE_PROPAGATION_VERSION`. Use
    @ref USERVER_DEADLINE_PROPAGATION_ENABLED instead.
  * Startup logic changed for @ref POSTGRES_CONNLIMIT_MODE_AUTO_ENABLED to improve start times on services with
    multiple instances.

* prometheus
  * Fixed escaping of backslash and newline characters in Prometheus label values. Many thanks to
    [netliomax25-code](https://github.com/netliomax25-code) for the PR!

* protobuf
  * Added @ref protobuf::json::ParseOptions::nonportable_raw_any and
    @ref protobuf::json::PrintOptions::nonportable_raw_any that allow to pack arbitrary unknown
    `protobuf::Any` into JSON without looking up the payload descriptor in the descriptor pool.

* redis
  * Fixed Redis command timeout handling: command callbacks are now released on timeout, preventing stale topology
    update contexts and ensuring proper failover detection.
  * Fixed dynamic Redis linkage issue.
  * Added @ref storages::redis::Client::Getdel, which atomically gets a key value and deletes the key.
  * Added Redis health check configuration options via @ref storages::redis::HealthCheckParams, including
    `required`, `max_failed_shards`, and `max_disconnect_time`.
  * Guarded against empty array replies in the Redis `OnPsubscribeReply` handler to prevent out-of-bounds access. Many
    thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR!
  * Added a check to ensure the Redis GEORADIUS/GEOSEARCH reply member is a string before attempting to read it. Many
    thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR!
  * Switched to `utils::FromString<double>` for parsing floating-point Redis reply values to avoid locale-dependent
    issues and reject trailing junk. Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR!
  * Removed experimental dynamic config `REDIS_DEADLINE_PROPAGATION_VERSION`. Use
    @ref USERVER_DEADLINE_PROPAGATION_ENABLED instead.
  * Added @ref storages::redis::Client::Msetex for atomic multi-set with TTL.

* rocks
  * Added the `storages::rocks::Client` RocksDB backend with `storages::rocks::Map` support, transactions, snapshots,
    and streaming cursors.
  * Added `storages::rocks::Client::CreateSnapshot` for RocksDB checkpoints and point-in-time recovery. Many thanks
    to [Kirill](https://github.com/Shuba-Buba) for the PR!

* s3api
  * Added @ref s3api::authenticators::SignatureV4 support (see @ref scripts/docs/en/userver/libraries/s3api.md).

* testing
  * Added automatic ctest `RESOURCE_LOCK` assignment for test targets, enabling parallel test execution without
    database races.
  * Extended testsuite @ref pytest_userver.metrics.MetricsSnapshot with `sliced`, `common_prefix`/`common_labels`, and
    `from_layered_dict` for compact metric assertions (see @ref scripts/docs/en/userver/testsuite_metrics_testing.md);
    @ref pytest_userver.client.ClientMonitor.metrics also accepts `sliced`.
  * Fixed YDB test startup scripts to handle database creation and added a timeout for YDB startup. Many thanks to
    [Lemit](https://github.com/lemito) for the PR!

* websocket
  * Applied control frame length limit to ping and pong frames. Many thanks to
    [netliomax25-code](https://github.com/netliomax25-code) for the PR!
  * Fixed WebSocket handling via @ref engine::io::PrefixedRw for bytes buffered by libcurl after the HTTP upgrade.

* YDB
  * Added support for source builds of the ydb-cpp-sdk (see @ref scripts/docs/en/userver/build/options.md). Many thanks
    to [Ermoshkin Artem](https://github.com/Shfdis) for the PR!
  * Extended @ref ydb::CoordinationSession::CreateSemaphore and @ref ydb::CoordinationSession::DeleteSemaphore with
    metadata and force deletion. Many thanks to [Ilya Repin](https://github.com/Ilya-Repin) for the PR!
  * Use YDB C++ SDK Debian packages on Ubuntu 24.04 (see @ref scripts/docs/en/userver/build/options.md).
  * Added a static configuration option to defer Query API session creation after a get-session timeout (see
    @ref scripts/docs/en/userver/tutorial/ydb_service.md).
  * Added @ref ydb::TopicSimpleWriteSession, a simple write session for writing messages to YDB topics without handling
    acknowledgements (see @ref scripts/docs/en/userver/tutorial/ydb_topic_writer_service.md).
  * Added @ref scripts/docs/en/userver/tutorial/ydb_service.md with sample code, tests, and documentation.
  * Fixed implementation of using installed instance of ydb-cpp-sdk for `storages::ydb::Cluster`. Many
    thanks to [Vasily Sviridov](https://github.com/vasily-sviridov) for the PR!

Optimizations:

* Optimized HTTP response body handling by allowing direct use of `std::shared_ptr<const std::string>` in
  @ref server::http::HttpResponse instead of copying data, improving performance by up to 32% RPS.
* Skip log message construction when logging is disabled in gRPC. Up to x2239 speedup in gRPC usage
* Optimized logging to use bulk writes via `struct iovec` arrays, achieving up to ~10× sink throughput improvement
  compared to single-message writes. ~2% improved CPU efficiency for the whole container
* Optimized HTTP request handling and streaming by improving response header and body management, leading to better
  performance (e.g., increased RPS from 111382 to 120256).
* Reduced `ResponseBase` size from 160 bytes to 128 bytes by removing atomic operations and `StripedCounter`
  operations on hot path of request. Up to 5% improved RPS for small handlers.
* Added @ref server_side_middleware_pipeline "minimal-server-middleware-pipeline-builder" with only exceptions handling,
  improved handler logging efficiency by moving logging to lambda, and tuned benchmark service resulting in up to
  64.9% performance improvement on pipelined benchmarks.
* Optimized @ref concurrent::LazyValue with @ref engine::MultiConsumerEvent internally.
* Lowered ALPN log level to debug as it's called frequently (every handshake). Many thanks to
  [SSE4](https://github.com/SSE4) for the PR!
* Optimized PostgreSQL distlock prolongation via @ref storages::postgres::DistLockStrategy::Prolong, reducing database
  round trips.
* Reused string buffer in `ProtoMessageVisitor` to reduce allocations and improve performance.
* Refactored Redis parsing to avoid copying GeoPoint additional information. Many thanks to
  [Mikhail Sychev](https://github.com/mishasychev) for the PR!
* `task-processor-queue: work-stealing-task-queue` was optimized. Latency is now 15-20% smaller and
  TaskProcessor::ProcessTasks is 3% smaller on flamegraphs.
* Removed the `POSTGRES_OMIT_DESCRIBE_IN_EXECUTE` experiment and turned it on. PostgreSQL now always avoids sending
  excessive D(escribe) messages. This gives +1% mean RPS, ~+2% best RPS
  for `samples/benchmark_service/bench.sh async-db DATABASE_MAX_CONN=64` and saves ut to 50% of network bandwidth.
* Parse typed JSON in a single RapidJSON SAX pass. 8%-18% speedup in JSON SAX parsing
* @ref formats::bson::ValueBuilder now avoids allocation for existing keys.
* Optimized DOM maps parsing by caching the `end()` iterator. Gives a 30%-46% speedup.

Build:
* Fixed typo in service_template config. Many thanks to [Desfirit](https://github.com/Desfirit) for the PR!
* Added support for building without Boost in the ubuntu-minimal CI workflow. Many thanks to
  [Vasiliy Kulikov](https://github.com/segoon) for the PR!
* Added `typing-extensions >= 4.4.0` requirement to the testsuite. Many thanks to
  [Georgij Tsarin](https://github.com/crystarm) for the PR!
* Added missing build dependencies for Debian 13 (trixie) to fix a build issue with the `boost_context` component.
  Many thanks to Anton Artyushin for the PR!
* Marked `fmt::formatter<>::parse` as constexpr in protobuf code and adjusted test exclusion list. Many thanks to
  [oigolovanova](https://github.com/oigolovanova) for the PR!
* Made `fmt::formatter::parse()` methods constexpr to fix compile errors with new fmt library versions. Many thanks to
  [Ivan Skriabin](https://github.com/Malevrovich) for the PR!
* Added optional support for using `uv` instead of `venv + pip` to create Python virtual environments, speeding up the
  CMake Configure step.

Documentation:
* Documentation was ported to Doxygen 1.17. jQuery and a bunch of other helper libraries were removed, images are now
  SVG by default.
* Testsuite docs for fixtures are now embedded into the userver docs leading to a more generic and useful
  documentation.
* Clarified the license attribution for the Decimal64 library in the third-party documentation. Many thanks to
  [Georgij Tsarin](https://github.com/crystarm) for the PR!
* Fixed Doxygen documentation in multiple components and handlers. Many thanks to
  [Ivan Skriabin](https://github.com/Malevrovich) for the PR!
* Added benchmarking sample service using HttpArena for performance testing. Added script for quick benchmarking and
  flame graph building.
* Fixed a typo in "implementation". Many thanks to [Vaibhav Srivastava](https://github.com/vaibhav8a) for the PR!



### Release v3.1

Breaking Change:

* Renamed `testsuite::RegisterCacheScoped` to `testsuite::RegisterCacheScope`.
  * Migration: Replace `RegisterCacheScoped` with `RegisterCacheScope`.

* Removed `concurrent::AsyncEventSubscriberScope::Scoped`.
  * Migration: Store the subscriber scope as a class member and call `Unsubscribe` in the destructor.

* Changed `X-Request-Deadline` header format from ISO timestamp to Unix epoch microseconds.
  * Migration: Update clients to send deadlines as `uint64_t` microseconds since Unix epoch instead of ISO strings.

* Renamed @ref engine::AsyncNoSpan to @ref engine::AsyncNoTracing.
  * Migration: Update all references from `AsyncNoSpan` to `AsyncNoTracing`.

* Removed obscure overloads of `engine::Async` and @ref utils::Async variants.
  * Migration: Use @ref utils::TaskBuilder for complex task settings instead of the removed overloads.

* Changed @ref ugrpc::tests::Service constructor signature.
  * Migration: Pass server config, middlewares, and client settings through @ref ugrpc::tests::ServiceConfigs instead of direct constructor parameters.

* Replaced `utils::void_t` with C++20 requires constraints in PostgreSQL type traits.
  * Migration: Update custom type trait specializations to use requires clauses instead of `std::enable_if` conditions.

* Raised minimum GCC version from 11.1 to 11.2 and minimum Clang version from 14 to 16 to enable C++20 heterogeneous lookup in hash containers.
  * Migration: Update your GCC compiler to version 11.2 or newer and Clang to version 16 or newer.

* Changed YDB topic API: `GetNativeTopicReadSession/GetNativeTopicWriteSession` now return references instead of `std::shared_ptr`.
  * Migration: Remove dereference operator `(*)` or `->` when calling methods on the returned native session objects.

* Added a second stage to graceful shutdown for server http and ugrpc: after failing health checks, listeners are now closed to stop accepting new connections while allowing in-flight requests to complete.
  * Migration: replace deprecated `graceful_shutdown_interval` with `graceful_shutdown_continue_accepting_requests_interval` and `graceful_shutdown_pending_requests_completion_interval`; the old option is currently only a fallback and will be removed in the future.

* Refactored meta utilities: replaced `meta::DetectedType` and `meta::DetectedOr` with C++20 template constraints and type aliases; replaced `meta::IsVector` with `meta::IsVectorLike` and removed `meta::IsIterator` (use `std::input_or_output_iterator` instead); removed transitive `<vector>` include from @ref userver/utils/meta.hpp. These changes improve compile times and reduce header dependencies.
  * Migration: Replace `meta::DetectedType` with plain type aliases and C++20 `requires` constraints; replace `meta::DetectedOr` with template specialization using `std::type_identity`; replace `meta::IsVector` with `meta::IsVectorLike`; replace `meta::IsIterator` with `std::input_or_output_iterator`; add `#include <vector>` if you were relying on the transitive include from `userver/utils/meta.hpp`.

* Switched from `date` library to C++20 `std::chrono` for date/time operations, reducing preprocessed file size by ~641KB and include count by 162 for @ref userver/utils/datetime/cpp_20_calendar.hpp.
  * Migration: Replace `date::make_time` with `std::chrono::hh_mm_ss`; replace `date::` with `std::chrono::`; replace `using namespace utils::datetime::date::literals` and `using namespace date::literals` with `using namespace std::literals::chrono_literals;`; if your standard library does not support `std::chrono::parse`, use `utils::datetime::UtcStringtime` from userver; if your standard library does not support `std::chrono::format`, use `utils::datetime::UtcTimestring` from userver.

* Changed the return type of `ugrpc::server::ContextBase::GetServerContext` from `grpc::ServerContext&` to `grpc::ServerContextBase&` to allow future internal implementation changes (e.g., using grpc++ Callback API).
  * Migration: Update any code that stores the return value of `GetServerContext()` or passes it to functions to use `grpc::ServerContextBase&` instead of `grpc::ServerContext&`.

Features:

* chaotic OpenAPI generator:
  * (experimental) Added comprehensive OpenAPI code generation for server-side HTTP handlers and corresponding `config.yaml`. Support with multiple content types, request body parsing, logging customization, and URL masking for sensitive parameters

* odbc
  * Improved ODBC driver support including connection pooling, transactions, deadlines, and component configuration. Many thanks to [Andrey Balabekyan](https://github.com/V0S7ER) for the PR!

* ScyllaDB
  * Added ScyllaDB driver: asynchronous C++ driver for ScyllaDB and Apache Cassandra with full CQL support, typed operations, and lightweight transactions. Many thanks to [Uzhanin Egor](https://github.com/gearonixx) for the PR!

* chaotic
  * Improved support for `allOf` schemas with additionalProperties in chaotic serialization
  * Added support for JSON Schema `const` keyword in chaotic code generation
  * Added support for `any` type in chaotic schema generator, allowing arbitrary JSON values without type constraints.
  * Added JSON stream writer generation for chaotic schemas, improving serialization performance
  * Added support for `uniqueItems` validation in chaotic array schemas for `integer`, `string`, and `boolean` types
  * Added support for emoji characters in enum and field names by escaping them as Unicode code points. Many thanks to [Halfdarkangel](https://github.com/Halfdarkangel) for the PR!

* universal
  * Added @ref utils::SlotMap - a minimalistic slot-map container with stable indexes and O(1) operations

* engine
  * Added @ref engine::AwaitableToken and the @ref engine::Awaitable concept for integration with @ref engine::WaitAny, @ref engine::WaitAnyContext and @ref engine::WaitAllChecked.
  * Replaced `TryGetContextAccessor()` hooks with `GetAwaitableToken()`. This API is now stable, you can create your own awaitables by implementing `GetAwaitableToken()`.
  * Added @ref clients::http::ResponseFuture::IsReady.
  * Added @ref utils::AsyncHideSpan for spawning tasks without extra tracing spans while keeping logs linked; use @ref engine::AsyncNoTracing only to detach tracing or for log-free tasks.
  * Added @ref engine::WaitAnyContext::Append overload with explicit id support for better task management with @ref utils::SlotMap
  * Made @ref engine::SingleConsumerEvent awaitable via @ref engine::WaitAny (NoAutoReset mode only)


* grpc
  * Added validation for proto2 required fields before sending responses, providing better error messages
  * Added absolute timepoint propagation support for gRPC client-side deadline propagation
  * gRPC server now processes calls in subtasks, enabling Congestion Control to properly handle service overload
  * Added graceful shutdown headers to trailing metadata for streaming calls when shutdown starts after initial metadata has been sent
  * grpc.Mockserver now properly manages mock lifecycle with scope-based ownership, enabling nested and overlapping mock scopes for complex testing scenarios

* protobuf
  * Added CMake support for protobuf libraries and exposed ProtoJSON conversion utilities

* kafka
  * Kafka consumer now automatically recreates itself after fatal librdkafka errors (configurable via `restart_after_failure_delay`)

* logging
  * @ref tracing::Span::SetLocalLogLevel now overrides the global log level in both directions - can raise the threshold (suppress logs) or lower it (enable debug logs even if the global level is higher)

* mongo
  * Added `OperationError` getter to @ref storages::mongo::WriteResult for better error handling with `SuppressServerExceptions` option

* PostgreSQL
  * Added `connecting_interval_ms` option to @ref components::Postgres connection pool for throttling connection attempts
  * Added PostgreSQL support for `std::span` types as array formatters
  * Added DTO codegen to `userver_add_sql_library`: passing the `DTO_DIALECT postgresql`
    argument now generates a typed C++ client from your migrations and queries. You get `struct`s / `enum class`es, an
    abstract `PgClient` interface, a `ClusterPgClient` running over a @ref storages::postgres::Cluster,
    and a gmock-based `MockPgClient` for unit tests. Added the `samples/postgres_dto_service` example service demonstrating the generated client end to end. See @ref scripts/docs/en/userver/sql_files.md for more info.
  * Added the `userver::postgresql-utest` testing library for writing `UTEST`-based PostgreSQL tests
    against a real database.


* redis
  * Added support for Redis hash field expiration commands (`HEXPIRE`, `HPEXPIRE`, ...)
  * Added `SetAndGetPrevious` method to Redis client and transaction interfaces for atomic set-with-TTL operations that return the previous value
  * Added support for suppressing per-channel Redis Pub/Sub metrics to reduce metrics volume when using many channels
  * Added Redis JSON module support with `json.set`, `json.get`, `json.mset`, and `json.mget` commands
  * Added Redis `CLUSTER SHARDS` topology discovery support, including failed hosts in shard metadata to better distinguish connection issues from cluster-reported node failures.
  * Added support for Redis ACL authentication (Redis 6+) with username/password credentials
  * Added support for multiple channels in Redis subscribe commands (`Subscribe`, `Psubscribe`, `Ssubscribe`)
  * Added support for parsing all Redis command control configuration fields including `account_in_statistics`, `force_shard_idx`, `chunk_size`, `force_retries_to_master_on_nil_reply`, and `retry_counter`

* crypto
  * Added @ref crypto::PublicKey::LoadFromPrivateKey method to derive public keys from private keys. Many thanks to [Georgij Tsarin](https://github.com/crystarm) for the PR!

* http2
  * Added full HTTP/2 over TLS support with ALPN negotiation. Many thanks to [SSE4](https://github.com/SSE4) for the PR!
  * Added concurrent HTTP/2.0 stream execution

* cookie
  * Added validation Path/Domain/SameSite to block header injection. Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR!

* OpenTelemetry
  * Added support for OpenTelemetry trace sampling flags. When `otel-trace-sampling-enabled` is true, spans will respect the W3C trace-context sampled flag (unsampled spans are not written to tracing systems). Added @ref tracing::Span::IsSampled and @ref tracing::Span::SetSampled methods for manual control.

* ydb
  * Added a static configuration option to defer Query API session creation after a get-session timeout
  * Added support for YDB tuple type serialization with `std::tuple` support
  * Added @ref ydb::TopicWriteSession support to YDB client for coroutine-friendly topic writing. Many thanks to [Vasily Sviridov](https://github.com/vasily-sviridov) for the PR!
  * Added deadline support for YDB topic producer flush operations
  * Added @ref ydb::TopicProducer wrapper for YDB topic message publishing
  * Added TCP and gRPC keepalive configuration options to YDB driver
  * Added YDB database routing via dynamic config for blue-green deployments and live migrations
  * Added @ref ydb::TopicWriter and @ref ydb::TopicWriterComponent that implement writing data to YDB topics with round-robin balancing between topic partitions. Many thanks to Leonid Lazarev for the PR!
  * Added cmake target userver::ydb-utest with gtest mocks for @ref ydb::TopicWriter. Many thanks to Leonid Lazarev for the PR!

Optimizations:
  * Reduced binary size across universal and related libraries by moving some definitions out of headers, reducing template/codegen bloat, and tuning debug-info generation, saving approximately 0.3–1% in tested binaries.
  * Optimized gRPC server to parse and serialize messages from raw `grpc::ByteBuffer`, allowing congestion control to reject calls before parsing unary request payloads.
  * Optimized various utility functions to use string views instead of strings, reducing unnecessary string copies.
  * Improved compilation times for @ref utils::TaskBuilder by reducing unnecessary lambda-call code generation and template instantiation overhead, without changing the public API.
  * Optimized chaotic generated headers by reducing heavy transitive includes, improving compilation time for small dynamic-config users by up to ~5% and reducing preprocessed file size.
  * Performed mass code cleanup for C++20, using concepts, ranges, comparisons and other features. This slightly improved build times and made the code more readable.
  * Shaved ~15 ns off each coroutine sleep operation by removing a cmpxchg16b in `WaitListLight::Remove` on hot path and removing extra `intrusive_ptr` increments in `TaskContext::Schedule` and `Wakeup`
  * Optimized @ref engine::SingleConsumerEvent::WaitForEventUntil by ~20 ns by removing extra attempts at resetting the signal
  * Shaved another ~3 ns (without LTO) or ~4-5 ns (with LTO) off each coroutine sleep operation by removing diagnostic checks from hot paths in `Sleep`
  * Shaved about 10 ns off each coroutine sleep operation by removing 2 extra locked operations
  * PostgreSQL: Connection rate limiting now only activates when there are recent connection errors, improving connection pool performance under normal conditions

Fixes:

* chaotic
  * Fixed chrono milliseconds conversion in chaotic. Many thanks to [Fedor Shatokhin](https://github.com/FedShat) for the PR!
  * Fixed chaotic bash wrapper to respect the CMake `libdir` path variable. Many thanks to [Halfdarkangel](https://github.com/Halfdarkangel) for the PR!

* crypto
  * Fixed OpenSSL error queue handling to prevent error misattribution, and fixed malformed certificate chains loaded from strings to be reported as regular errors instead of invariant violations. Many thanks to [seriouscoder43](https://github.com/seriouscoder43) for the PR!

* PostgreSQL
  * Fixed incorrect `std::forward` usage in PostgreSQL code. Many thanks to [Artyom Kolpakov](https://github.com/ddvamp) for the PR!

* s3api
  * Fixed `ListBucketContentsParsed` handling for truncated bucket listings. Many thanks to [Merzlikin Matvey](https://github.com/Merzlikin-Matvey) for the PR!

* universal
  * Fixed address-taking utilities to use `std::addressof` in `FindTransparentOrNullptr`, `FindOrNullptr`, `utils::Required`, and `utils::OptionalRef`, improving correctness for types with overloaded `operator&`. Many thanks to [Artyom Kolpakov](https://github.com/ddvamp) for the PR!
  * Fixed `GenerateFixedArray` support for generators returning `const&`. Many thanks to [Artyom Kolpakov](https://github.com/ddvamp) for the PR!
  * Made comparison operators of `utils::CachedHash` consistent. Many thanks to [Artyom Kolpakov](https://github.com/ddvamp) for the PR!
  * Fixed random generator initialization in C++23 and @ref utils::ForwardLike to behave same as std::forward_like. Many thanks to [Emil Goncharov](https://github.com/emikg777) for the PR!

* WebSocket
  * Fixed potential `size_t` overflow in WebSocket frame length checks. Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR!

* http
  * Fixed out-of-bounds read in upgrade detection. Many thanks to [netliomax25-code](https://github.com/netliomax25-code) for the PR!

Build:

  * Fixed userver build without `USERVER_FEATURE_UBOOST_CORO`. Many thanks to [Halfdarkangel](https://github.com/Halfdarkangel) for the PR!
  * Added Debian Trixie build support for system Abseil package using its own `string_view`. Many thanks to [SSE4](https://github.com/SSE4) for the PR!
  * Added Debian Trixie build support by using `libgrpc++1.51t64` instead of unavailable `libgrpc++1`. Many thanks to [SSE4](https://github.com/SSE4) for the PR!
  * Enabled ClickHouse support by default and updated the required `clickhouse-cpp` version to `>= 2.6.0`. Many thanks to [Vasily Sviridov](https://github.com/vasily-sviridov) for the PR!
  * Upgraded llhttp to 9.4.1. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Added CMake support for mongo-c-driver 2.x.x. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Upgraded `get_cpm.cmake` to 0.42.1. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Update fmtlib include directives. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Added chaotioc integration tests with boost >=1.91. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!

Documentation:

  * Removed duplicate documentation entries. Many thanks to [Alexander Ermakov](https://github.com/ermakov0) for the PR!
  * Adjusted `RateCounter` description in documentation. Many thanks to [Artyom Kolpakov](https://github.com/ddvamp) for the PR!
  * Removed incorrect `deprecated` tag from documentation. Many thanks to [Artyom Kolpakov](https://github.com/ddvamp) for the PR!

### Release v3.0

Big new features since the v2.0:

* @ref scripts/docs/en/userver/chaotic.md "chaotic" - codegen parsers and serializers by JSON schema
* @ref scripts/docs/en/userver/libraries/easy.md
* Improved Kafka driver is now widely used and has @ref QUALITY_TIERS "Platinum Tier".
* @ref opentelemetry "OpenTelemetry Protocol (OTLP) support".
* Logging format customization, including JSON logging.
* Numerous build improvements, including MacOS, Gentoo, Arch, Alpine. Improved Conan support.
* @ref scripts/docs/en/userver/sqlite/sqlite_driver.md
* Web interface for the [uservice-dynconf](https://github.com/userver-framework/uservice-dynconf)
* HTTP 2.0 basic server support
* Dropped C++17 support.
* Improved documentation, added more samples and descriptions.
* Numerous optimizations.

Binary Ubuntu 24.04 and Ubuntu 22.04 amd64 packages could be found at
[userver Releases](https://github.com/userver-framework/userver/releases).

Detailed diff against v2.16 could be found below.

### v3.0-rc

* **Support of C++17 is removed**.
* Updated moodycamel to 1.0.5. Many thanks to [Vasily Sviridov](https://github.com/vasily-sviridov) for the PRs.
* Supported @ref ydb::TableClient::RetryTx handle for execution lambda in a transaction with automatic retries.
* @ref scripts/docs/en/userver/libraries/multi_index_lru.md is now optimized and ready to use. Many thanks to
  [hzhdlrp](https://github.com/hzhdlrp) for the contributions!
* Added heartbeat and message headers support for RabbitMQ. Many thanks to [Savochkin Denis](https://github.com/sav-da).
* Added URL encoding for S3 object keys. Many thanks to [Tnirpps](https://github.com/Tnirpps) for the PR!
* Fixed `-Wc99-extensions` warning in PostgreSQL driver. Many thanks to
  [Dmitry Kopturov](https://github.com/IsThisLoss).
* Added the @ref kafka::Producer::Send() method for synchronous batch message delivery to a specified Kafka topic.
  Implementation spawns only one coroutine for the entire message batch increasing the efficiency of the driver.
  Driver now attempts to handle `librdkafka` local queue overflow errors within the configured `delivery.timeout.ms`
  limit. Many thanks to [Dmitry Isaikin](https://github.com/disaykin) for the PR!
* @ref utils::statistics::MonotonicByLabelStorage used for metrics in HTTP client, leading to an order of magnitude
  faster insertion of new metrics.
* Added `[[lifetimebound]]` annotations. More lifetime errors in user code is now detected at compile time.
* Modernized the code, replacing multiple of `std::enable_if` with C++20 concepts. Some of the very rarely used
  template variables were replaced with concepts without the `k` prefix. User code usually not affected, but here's a
  migration hint for the unfortunate ones:
  ```
  find . -type f -name '*pp' | xargs sed -i \
      -e 's/kIsMappedToArray/IsMappedToArray/g' \
      -e 's/kIsMappedToUserType/IsMappedToUserType/g' \
      -e 's/io::traits::kHasParser/io::traits::HasParser/g' \
    	-e 's/io::traits::HasFormatter/io::traits::HasFormatter/g' \
      -e 's/kCanReserve/CanReserve/g' \
      -e 's/kCanResize/CanResize/g' \
      -e 's/kCanClear/CanClear/g' \
      -e 's/traits::kIsFixedSizeContainer/meta::kIsFixedSizeContainer/g' \
  ```
* HTTP: @ref scripts/docs/en/userver/deadline_propagation.md "Deadline propagation" support for an absolute
  deadline timepoint via the `X-Request-Deadline` header in addition to `X-YaTaxi-Client-TimeoutMs`.


### Release v2.16

* **Support of C++17 is deprecated and will be removed in one on the next releases**. C++20 is the default for
  userver for quite some time. Use C++20 or even a more modern C++.
* New readiness notification flow for tasks, futures, events and other awaitable objects. It provides a lightweight and
  efficient framework for more efficient implementation of waiting objects/methods like @ref engine::WaitAny,
  @ref engine::io::FdPoller, @ref engine::TaskBase::BlockingWait .
* Ydb: @ref ydb::Transaction and `ydb::TableClient::ExecuteDataQuery` switched from Table Client to Query Client API.
* Multicast support for sockets. See @ref engine::io::IpMreq .
  Many thanks to [Dmitry Borchuk](https://github.com/dmitryborchuk) for the contribution!
* SAX parsing in Chaotic codegen. See @ref scripts/docs/en/userver/chaotic.md .
* HttpClient: New Websocket client. See @ref scripts/docs/en/userver/tutorial/websocket_client.md .
* gRPC: Retry limiter. See @ref ugrpc::client::RetryLimiter .

* Separate log for components loading that simplifies components loading issues debugging.
  See `components_manager.boot-log-path` in @ref components::ManagerControllerComponent .
* Redis: Valkey and Redis dynamic client component. See @ref components::DynamicRedis .
* @ref components::StatisticsStorage allows filtering of metrics by @ref utils::statistics::MetricTag .
* Automatic conversions between structs and JSON in `easy` library. See @ref scripts/docs/en/userver/libraries/easy.md .
* Resource scopes separated from the component system. See @ref utils::ResourceScopeStorage .
* New @ref multi_index_lru::ExpirableContainer container. Many thanks to [hzhdlrp](https://github.com/hzhdlrp)
  for the contribution!
* Kafka: Added `group_instance_id` option to @ref kafka::ConsumerComponent .
* gRPC: Perform retry on the next channel.
* Ydb: New transaction modes support. See `ydb::TransactionMode`.
* Ydb: New AsContainer() method in cursor. See @ref ydb::Cursor::AsContainer .
* Redis: New @ref storages::redis::Client::EvalReadOnly and @ref storages::redis::Client::EvalShaReadOnly functions.
* Per-handler metrics in HTTP server. See `SetHandlerMetricsShard` in @ref server::request::RequestContext .
* gRPC: Extended gRPC client completion statuses. See @ref ugrpc::client::SpecialCaseCompletionType .
* `operator==` for proto structs.
* Userver can listen on a socket passed via `execve`. See `listen-socket-fd` parameter description in
  @ref components::Server .
* New `contains_no_update` method in @ref multi_index_lru::Container and benchmarks cleanup.
  Many thanks to [hzhdlrp](https://github.com/hzhdlrp) for the contribution!
* New @ref net::blocking::ConnectTcpByName method to connect to a remote endpoint via a host name and a port.
* Converters between proto structs and binary data. See @ref userver/proto-structs/convert.hpp .
* Converters between proto structs and JSON. See @ref userver/proto-structs/json.hpp .
* Converters between proto structs enums and strings.
* @ref websocket::WebSocketConnection support for waiting primitives (like @ref engine::MakeWaitAny ).
* Added @ref engine::io::Sockaddr::MakeIPSocketAddress, @ref engine::io::Sockaddr::MakeInaddrAny and
  @ref engine::io::Sockaddr::MakeIPv4InaddrAny functions.
  Many thanks to [Dmitry Borchuk](https://github.com/dmitryborchuk) for the contribution!

* Optimizations and fixes
  * New @ref engine::WaitAnyContext (@ref engine::MakeWaitAny ) and @ref engine::WaitAllChecked waiting primitives
    optimized for usage in loops.
  * Kafka: Reuse consumer after a user exception.
  * Redis: Optimized statistics storage - removed most of per-shard and per-instance statistics that are rarely used
    to save memory, CPU and network bandwidth.
  * Prevent an unnecessary copy inside the `ServerImpl::WriteTotalHandlerStatistics` function.
    Many thanks to [gabrielyanabraham](https://github.com/gabrielyanabraham) for the PR!
  * Optimized @ref engine::TaskBase::BlockingWait .
  * Kafka: Deprecated @ref engine::WaitAny replaced with @ref engine::MakeWaitAny .
    Many thanks to [Dmitry Isaikin](https://github.com/disaykin) for the PR!
  * Fixed @ref yaml_config::YamlConfig mode when accessing an array by index.
    Many thanks to [Fedor Shatokhin](https://github.com/FedShat) for the contribution!
  * Fixed compilation error with modern `libfmt` versions. Many thanks to
    [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Fixed -flto=auto support for GCC. Many thanks to [Konstantin Goncharik](https://github.com/botanegg)
    for the PR!
  * Fixed broken `journal_mode` and `synchronous` options definitions in @ref components::SQLite .
    Many thanks to [Alexey Mednyy](https://github.com/swex) for the PR!
  * Fixed a compile warning in @ref utils::PeriodicTask .
    Many thanks to [Evgeny Proydakov](https://github.com/proydakov) for the PR!
  * HttpClient: Fixed socket type equality check. Many thanks to [Konstantin Goncharik](https://github.com/botanegg)
    for the PR!
  * Ydb: Fixed compilation error with modern `libfmt` versions.
    Many thanks to [Vasily Sviridov](https://github.com/vasily-sviridov) for the PR!

* Build and testing
  * Updated Google benchmark to 1.9.5. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Userver dev container. See @ref scripts/docs/en/userver/build/userver.md .
  * New `component_manager.coro_pool.unoptimized_stack_size_multiplier` option to automatically increase stack size
    in unoptimized builds. See @ref components::ManagerControllerComponent .
  * gRPC: @ref pytest_userver.grpc._client.PreCallClientInterceptor accessible from testsuite.
  * New @ref utils::StartPeriodicTask method that allows deterministic testing of periodic tasks in testsuite.
  * Upgraded CPM.cmake to 0.42.1. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!

* Documentation
  * Better documentation and benchmark for LRU caches.
  * Markdown documentation for cmake files.
  * Postgres: Updated connections limit documentation. See @ref scripts/docs/en/userver/pg/connlimit_mode_auto.md .
  * Extra samples for metrics unit testing.
  * Updated @ref engine::SingleUseEvent and @ref engine::SingleConsumerEvent documentation.
  * gRPC: @ref ugrpc::RichStatus documentation. See @ref scripts/docs/en/userver/grpc/rich_status.md .
  * Added missing include to the [README](https://github.com/userver-framework/userver/blob/develop/README.md). Many thanks to [Aleksey Belov](https://github.com/belov-aleksey) for the PR!
  * Updated Gentoo build docs. Many thanks to [halfdarkangel](https://github.com/halfdarkangel) for the contribution!
  * Detailed description of Congestion Control logic. See @ref scripts/docs/en/userver/congestion_control.md .
  * Kafka: Added `pool_timeout` to kafka-consumer config in @ref samples/kafka_service/static_config.yaml .
    Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!


### Release v2.15

* **Support of C++17 is deprecated and will be removed in one on the next releases**. C++20 is the default for
  userver for quite some time. Use C++20 or even a more modern C++.
* Deadlock detector is now enabled by default in testsuite runs. The behavior can be changed by overriding the
  @ref pytest_userver.plugins.config.userver_deadlock_detector_mode() fixture.
* Redis driver internals were rewritten to remove duplicate code in `Sentinel`/`ClusterImpl`, simplify inheritance and
  reduce binary size.
* New `pull-pin-task-queue` experimental scheduler where each task gets pinned to a thread-specific
  queue and is executed only in that thread. See static config option 'task-processor-queue' of the
  @ref components::ManagerControllerComponent for more info.
* Drastically reduced memory usage by @ref components::Redis statistics/metrics in case of network topology changes or
  multiple Valkey/Redis nodes going down.
* Stacktrace capturing via `boost::stacktrace` / `std::stacktrace` in Boost.Context became more than x50 faster on
  LLVM version of `libunwind`. Other unwinding libraries could have also gained profit.
* gRPC now clamps status codes outside the valid `[0, 16]` range to `UNKNOWN`.
* More docs for the @ref USERVER_LOG_DYNAMIC_DEBUG, logging macros and @ref engine::SharedMutex.
* Documented the metrics testing and creation. See @ref scripts/docs/en/userver/metrics.md
* Added `use_secure_connection` static config option for @ref storages::mysql::Component.
  Many thanks to [Yury Bogomolov](https://github.com/ybogo) for the PR.
* Workaround `+=` use for `std::atomic<double>` for llvm-17/libc++. Many thanks to
  [Alexander Chernov](https://github.com/blackav) for the PR.
* Added missing `<ctime>` include. Many thanks to [Alexander Chernov](https://github.com/blackav) for the PR.
* Added missing `<iterator>` include. Many thanks to [Alexander Chernov](https://github.com/blackav) for the PR.
* Added missing `<fmt/ranges.h>` include. Many thanks to [Taras Litvinenko](https://github.com/xensmo) for the PR.
* Fixed flapping YDB tests. Many thanks to [Bulat Gayazov](https://github.com/Gazizonoki) for the PR!


### Release v2.14

* Added a @ref ugrpc::RichStatus builder for creating rich gRPC error statuses with
  structured details following Google's error model
* Added a @ref utils::statistics::RegisterWriterScope for safe and easy registration of statistics.
* No more need to call `CacheUpdateTrait::StartPeriodicUpdates()` from your caching components.
* Implemented a @ref scripts/docs/en/userver/libraries/multi_index_lru.md, thanks to
  [hzhdlrp](https://github.com/hzhdlrp).
* Statement name is now logged when using @ref storages::postgres::Portal.
* Monitor port is now opened before all the components and handlers are started, leading to more control and
  information on service start.
* @ref storages::postgres::DistLockComponentBase now can be configured at runtime via @ref POSTGRES_DISTLOCK_SETTINGS.
* Added @ref utils::TaskBuilder
* ‎@ref scripts/docs/en/userver/libraries/s3api.md now has @ref QUALITY_TIERS "Platinum Tier".
* Kafka is now more accurate in computing message time spent in @ref kafka::ConsumerComponent queue.
* @ref utils::statistics::RecentPeriod now does not lose precision under heavy contention.
* Added functionality to @ref scripts/docs/en/userver/dump_coroutines.md
* Added DeadlockDetector that can be enabled via `coro_pool.deadlock_detector` option
  in @ref components::ManagerControllerComponent.
* Added @ref storages::mongo::Transaction
* Added @ref server::middlewares::Cors
* Added @ref utils::FromStringNoThrow
* Fixed unnecessary lock in TaskContext destructor when there are no plugins. Many thanks to
  [Ivan Trofimov](https://github.com/itrofimow) for the PR
* @ref formats::yaml::Value now checks for key uniqueness in mappings.
* @ref scripts/docs/en/userver/gdb_debugging.md "Stack monitor usage" is now automatically disabled under GDB.
* Disabled phdr cache if ASAN is enabled. Many thanks to
  [Yury Bogomolov](https://github.com/ybogo) for the PR
* Allowed using mapped enums in @ref storages::postgres::ParameterStore. Many thanks to Aleksey Popov for the patch and
  help!
* Fixed error in [uservice-dynconf](https://github.com/userver-framework/uservice-dynconf) schema. Many thanks to
  [Repin Daniil](https://github.com/Repin-Daniil) for the PR!
* @ref components::ComponentContext::Scopes() now can be used to register some resource that will be
  called after the component is successfully created (including all
  class descendants) and destroyed right before calling the destructor of the most derived component. This is a low
  level feature, more high level functions for caches, distlocks and subscriptions will appear soon.

* Build
  * The oldest supported Python is now Python 3.10.
  * Build fixes for PostgreSQL >= 17 on Ubuntu. Many thanks to [Pavel Sidorovich](https://github.com/RayeS2070)
    for the initial PR!
  * Chaotic golden tests now use clang-format on both sides of the diff to avoid failures dues to clang-format version
    changes. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * The correct stable version of devcontainer is now presumed by `userver-create-service` script, resulting in stable
    work of the service on older containers.
  * Added `rdkafka_mock.h` header to workaround uncommon header location in some of the build environments.
    Many thanks to [Vitalii](https://github.com/beryll1um) for the PR!
  * Removed USERVER_HTTP_PROXY dynamic config
  * Multiple updates to CI packet versions, build processes and docker container creation.

* Documentation and diagnostics
  * Tables with static configuration options are now build from component schemas. As a result the options description
    became more accurate.
  * Added @ref pytest_userver.plugins.service.service_start_timeout "service_start_timeout" fixture into testsuite.
    Many thanks to [DmitriyH](https://github.com/DmitriyH) for the PR!
  * Added multipart methods support for testsuite @ref pytest_userver.plugins.s3api._s3_mock_storage "s3api plugin".
  * @ref utils::FromString() now reports if input sequence of chars to convert contains '\0' character.
  * Improved diagnostics for PostgreSQL composite types related errors, including nested composite types.
  * Fixed typo in third party. Many thanks to [shuric80](https://github.com/shuric80) for the PR!
  * Fixed typo in Docker badge link for upastebin. Many thanks to [Гуща Иван](https://github.com/Ivan160927777)
    for the PR!
  * A lot of updates for different sections of documentation, including @ref utils::FixedArray,
    @ref scripts/docs/en/userver/deadline_propagation.md, @ref clients::http::Request,
    @ref scripts/docs/en/userver/gdb_debugging.md, @ref scripts/docs/en/userver/long_transactions.md,
    @ref scripts/docs/en/userver/mongodb.md, @ref scripts/docs/en/userver/congestion_control.md


Plugins are renamed to middlewares and @ref components::HttpClient was split into @ref components::HttpClient
  and @ref components::HttpClientCore.

#### Migration guide from v2.13 to v2.14

1. Instead of `.Append<components::HttpClient>()` use `.AppendComponentList(clients::http::ComponentList())` in
   your component list (see @ref clients::http::ComponentList "docs").
2. For classes inherited from @ref tracing::TracingManagerBase :
   1. Change `clients::http::PluginRequest` in @ref tracing::TracingManagerBase::FillRequestWithTracingContext()
      parameters to @ref clients::http::MiddlewareRequest
3. For classes inherited from `clients::http::Plugin`:
   1. Replace `#include <userver/clients/http/plugin.hpp>` with `#include <userver/clients/http/middlewares/base.hpp>`
   2. Change base class to @ref clients::http::MiddlewareBase
   3. Change clients::http::PluginRequest in methods parameters to @ref clients::http::MiddlewareRequest
   4. Stop passing middleware name to  base class constructor
   5. Empty methods implementations (or `return true;` for @ref clients::http::MiddlewareBase::HookOnRetry()) may be omitted

   For example:

   ```
   # diff
   -#include <userver/clients/http/plugin.hpp>
   +#include <userver/clients/http/middlewares/base.hpp>
   ...

   -class MyPlugin : public clients::http::Plugin {
   +class MyMiddleware : public clients::http::MiddlewareBase {
   public:
   ...
   -    MyPlugin() : clients::http::Plugin("my-plugin") {}
   +    MyMiddleware() : clients::http::MiddlewareBase() {}

   -    void HookPerformRequest(clients::http::PluginRequest& request) override { do_something(request); }
   +    void HookPerformRequest(clients::http::MiddlewareRequest& request) override { do_something(request); };

   -    void HookCreateSpan(clients::http::PluginRequest&, tracing::Span&) override {}
   -    void HookOnCompleted(clients::http::PluginRequest&, clients::http::Response&) override {}
   -    void HookOnError(clients::http::PluginRequest&, std::error_code) override {}
   -    bool HookOnRetry(clients::http::PluginRequest&) override { return true; }
   ...
   };
   ```
4. For plugin components inherited from `clients::http::plugin::ComponentBase`:
   1. Replace `#include <userver/clients/http/plugin_component.hpp>` with `#include <userver/clients/http/middlewares/component.hpp>`
   2. Change base class to @ref clients::http::middlewares::ComponentBase
   3. Component name is not required to have prefix `http-client-plugin-` anymore, `http-client-` prefix is suggested instead
   4. Rename `GetPlugin` method to `GetMiddleware`, change its return type to `clients::http::MiddlewareBase`
   5. Use @ref dynamic\_config::Source::UpdateAndListen() to subscribe on dynamic config updates
   6. Pass middleware index to base class constructor, instead of setting it in config file

   For example:

   ```
   # diff
   -#include <userver/clients/http/plugin_component.hpp>
   +#include <userver/clients/http/middlewares/component.hpp>
   ...

   -class SomeComponentName : public clients::http::plugin::ComponentBase {
   +class SomeComponentName : public clients::http::middlewares::ComponentBase {
   public:
   -    static constexpr std::string_view kName = "http-client-plugin-my-plugin-name";
   +    static constexpr std::string_view kName = "http-client-my-middleware-name";

   -    SomeComponentName(const components::ComponentConfig& config, const components::ComponentContext& context)
   -        : ComponentBase(config, context),
   -          plugin_(std::make_unique<Plugin>()),
   +    SomeComponentName(const components::ComponentConfig& config, const components::ComponentContext& context)
   +        : ComponentBase(config, context, clients::http::middlewares::MiddlewareIndex{1234}),
   +          middleware_(std::make_unique<Middleware>()),
   {
       auto& config_component = context.FindComponent<components::DynamicConfig>();
       subscriber_scope_ =
   -        components::DynamicConfig::NoblockSubscriber{config_component}
   -            .GetEventSource()
   -            .AddListener(this, kName, &Component::OnConfigUpdate);
   +        config_component
   +            .GetSource()
   +            .UpdateAndListen(this, kName, &Component::OnConfigUpdate);
   }
   ...
   -    clients::http::Plugin& GetPlugin() override { return *plugin_; }
   +    clients::http::MiddlewareBase& GetMiddleware() override { return *middleware_; }

   private:
   -    std::unique_ptr<clients::http::Plugin> plugin_;
   +    std::unique_ptr<clients::http::MiddlewareBase> middleware_;
   };
   ```
5. Rename `http-client:` to `http-client-core:` in static config.
6. If you are using or customized plugins/middlewares:
   1. In every @ref components::HttpClient config, rename `plugins` to `middlewares`
   2. Update middleware component names to current `Component::kName`
   3. Use full middleware components names as keys and `{enabled: true}` as values in `middlewares` for every @ref components::HttpClient config
   4. Move middlewares that you want to use for all @ref components::HttpClient instances from `http-client.middlewares` to `http-client-middleware-pipeline.middlewares`
   5. Set `dynamic-config-http-client.middlewares.<middleware name>.enabled` to `false` for all middlewares that are subscribed to dynamic configs updates

   For example:

   ```
   # diff
   components_manager:
       components:
   -        http-client-plugin-common-plugin-name:
   +        http-client-common-middleware-name:
               ...
   -        http-client-plugin-plugin-with-dynamic-config:
   +        http-client-middleware-with-dynamic-config:
               ...

   -        http-client:
   +        http-client-core:
                fs-task-processor: fs-task-processor
   -            plugins:
   -                common-plugin-name: 1
   -                with-dynamic-config: 2
   +        http-client-middleware-pipeline:
   +            middlewares:
   +                http-client-common-middleware-name:
   +                    enabled: true
   +                http-client-middleware-with-dynamic-config:
   +                    enabled: true
   +        dynamic-config-http-client:
   +            middlewares:
   +                http-client-middleware-with-dynamic-config:
   +                    enabled: false
   ```
7. Remove calls to `CacheUpdateTrait::StopPeriodicUpdates()`. Remove calls to `CacheUpdateTrait::StartPeriodicUpdates()`
   or replace them with @ref cache::CacheUpdateTrait::EarlyStartPeriodicUpdates if early update is required.


### Release v2.13

* Recursive subscriptions on dynamic configs now work without deadlocks.
* Added virtual method @ref server::handlers::HttpHandlerBase::GetUrlForLogging() for custom URL logging.
* Support parsing of HTTP keys without `=`, i.e. `/endpoint?key1&key2`. Many thanks to
  [Norlin](https://github.com/mistergad) for the PR!
* Dots in tag keys of logs and spans are now not changed to underscores. HTTP client/server spans are now written
  according to OTel conventions.
* Added support for ReplyTo, CorrelationId, Expiration fields. Many thanks to
  [Alexander Aparin](https://github.com/alex-aparin) for the PR!
* @ref s3api::Client now supports multipart upload.
* Redis now understands the `GEOPOS` and `EXPIRE` commands via @ref storages::redis::Client member function `Geopos()`
  and `Expire()`.
* Thread Sanitizer suppression file `cmake/tsan.suppressions.txt` is now installed and used in internal CI TSan tests
  for universal, core and gRPC.
* @ref logging::LogExtra::Value now supports `bool` values. Many thanks to
  [Maxim Drugov](https://github.com/crystalixxx) for the PR!
* YDB `topic_client` is now exposed in testsuite's @ref pytest_userver.plugins.ydb.client.YdbClient "YdbClient".
* Removed `MONGO_DEADLINE_PROPAGATION_ENABLED_V2` dynamic config. Many thanks to [Spar](https://github.com/GitSparTV)
  for vibe-coding the PR at Zero Cost Conf!
* @ref yaml_config::YamlConfig now treats `#env` values as string.

* Optimizations
  * TSKV based formatters are now constructed 3 times faster leading to about 1% overall improvement for CPU
    consumption of some services.
  * Trace data extraction and processing is now 10 times faster.
  * Optimized @ref logging::LogExtra efficiency with `std::initializer_list` to avoid memory allocations.
  * @ref fs::blocking::CFile now does not lock internal mutex when works with files. Up to 0.2% improvement in logging
    and ~40% improvement for dumping caches of integers.
  * Reuse `SSL_CTX` for TLS/SSL connections. As a result memory consumption drastically reduced for TLS/SSL server with.
    Many thanks to [DenisRazinkin](https://github.com/DenisRazinkin) for the awesome PR!

* Build
  * Fix compiling with `fmt` >= 12. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Improved compatibility of response body for aws sdk clients. Many thanks to
    [Alexander Aparin](https://github.com/alex-aparin) for the PR!
  * Support libpq patching with pq >= 18. MAny thanks to [Vladislav Nepogodin](https://github.com/vnepogodin) for
    the PR!
  * `api-common-protos` are now used from the main branch of the upstream, rather than from `1.50` version.
    Many thanks to [Alexey Medvedev](https://github.com/Reavolt) for the PR!
  * Support for compiler GCC-9 and below was dropped.
  * Fix issue with pip call ignored args specified in USERVER_PIP_OPTIONS. Many thanks to
    [Komar Dmitry](https://github.com/KomarDL) for the PR!
  * Fix building with CPM downloaded abseil-cpp. Many thanks to [Konstantin Goncharik](https://github.com/botanegg)
    for the PR!
  * Added support for Protobuf v6 (30.x). Many thanks to
    [Vasily Sviridov](https://github.com/vasily-sviridov) for the PR!
  * Third-party date/date.h was updated. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Fixed missing namespace for @ref scripts/docs/en/userver/codegen_overview.md "userver_embed_file".
    Many thanks to [Sergei Fedorov](https://github.com/zmij) for the PR!
  * Packaged installed via CPM are now printed at the end of configure stage.
  * Boost, c-ares, libev, libnghttp2, yaml-cpp, openssl now can be downloaded via CPM.
  * Added more tests for gRPC in subdirectories. Many thanks to [Aleksey Ignatiev](https://github.com/ae-ignatiev)
    for providing test samples.
  * Added CI runs on Arch. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Added CI runs on Debian.

* Documentation and diagnostics
  * Use SFINAE for @ref utils::MakeSharedRef() and @ref utils::MakeUniqueRef() to simplify diagnostics. Many thanks
    to [Pantus Raman](https://github.com/NiskashY) for the PR!
  * Improved deadlock detection for @ref engine::Mutex.
  * Set span level=debug for annoying ping queries. Many thanks to [j4niwzis](https://github.com/j4niwzis) for the PR!
  * Clarified ownership of buckets in @ref utils::statistics::Histogram.
  * Added mirrors to the videos at @ref scripts/docs/en/userver/publications.md.
  * Redis now provides much more information in logs.
  * Added troubleshooting info on `SIGUSR1` to @ref scripts/docs/en/userver/faq.md .


### Release v2.12

* Added infrastructure to detect IO-bound operations in transactions. See `enable_trx_tracker` static config option into
  @ref components::ManagerControllerComponent and @ref userver/utils/trx_tracker.hpp. The detection is turned on by
  default and is used in HTTP clients and gRPC for PostgreSQL transactions.
* Added support for separate logs and traces endpoints into OpenTelemetry. See `logs-endpoint` and `tracing-endpoint`
  static config options of the @ref otlp::LoggerComponent.
* Implemented non blocking receive for engine::io::TlsWrapper. Many thanks to
  [Denis Razinkin](https://github.com/DenisRazinkin) for the PR!
* Added @ref websocket::WebSocketConnection now has `SendPing()` and `NotAnsweredSequentialPingsCount()`
  functions for initiating pings on server side.
* Created [userver mirror repo at SourceCraft](https://sourcecraft.dev/userver/repos).

* Kafka now supports SSL authentication. Many thanks to [Timur Yalymov](https://github.com/tyalymov) for the PR!
* Fixed UB in WebSockets. Many thanks to [Denis Razinkin](https://github.com/DenisRazinkin) for the PR!
* Chaotic now handles `x-usrv-cpp-container: std::unordered_set` with `format: uuid`;
  `x-usrv-cpp-type: userver::utils::StrongTypedef<my::CustomString, std::string>`; `std::intXX_t`
* Crypto part of the `userver::universal` now supports work with multiple `std::string_views`. Thanks to
  [Dmitry Sorokin](https://github.com/sorydima) for vibe-coding the initial version of PR.
* Google Benchmark ASLR-disabling feature enabled if supported. Many thanks to
  [Konstantin Goncharik](https://github.com/botanegg) for the PR!
* Simplified third-party types usage in chaotic. `userver_target_generate_chaotic` CMake function now has
  a `LINK_TARGETS` parameter to provide targets with paths to chaotic serializers. For example with
  `LINK_TARGETS userver::postgresql` chaotic would find the
  userver/postgresql/include/userver/chaotic/io/userver/storages/postgres/time_point_tz.hpp header with
  @ref storages::postgres::TimePointTz converters.

* gRPC and Protobuf
  * Implemented retries. See @ref scripts/docs/en/userver/grpc/timeouts_retries.md for more info.
  * @ref ugrpc::client::ClientFactoryComponent now can be customized via `ssl-credentials-options`. Many thanks to
    [aklyuchev86](https://github.com/aklyuchev86) for the PR!
  * @ref decimal64::Decimal::FromStringPermissive() now understands format with exponent, which makes it compatible
    with Protobuf well-known Decimal types.

* Database drivers
  * Implemented @ref storages::redis::Client::GenericCommand() for execution of custom commands.
  * Redis now supports `sentinel_password` @ref storages::secdist::Secdist option for authorization on sentinels with
    password along with `password` authorization on shards. Many thanks to [Tikhon Sergienko](https://github.com/tysion)
    for the PR!
  * Implemented @ref storages::mongo::Collection::Distinct() command.
  * Implemented @ref storages::clickhouse::ParameterStore. Many thanks to [Alexey Medvedev](https://github.com/Reavolt)
    for the PR!
  * `update-period` for @ref components::Secdist is now set to `10s`. As a result all the databases now automatically
    recreate connections on connection data change in SecDist.
  * Implemented parsing of C++ `enum` into PostgreSQL text for `enums` with `Parse()` and `ToString()` functions. See
    @ref scripts/docs/en/userver/pg/user_types.md for more info.

* Optimizations
  * @ref concurrent::BackgroundTaskStorage was optimized with striped counters. Detaching a task now takes ~6% of
    the whole CPU usage of the detaching benchmark (before the optimizations it was ~46%).
  * @ref storages::Query now avoids dynamic initialization when constructed from @ref storages::Query::NameLiteral.
    As a result variables generated with CMake `userver_add_sql_library` function are now not affected by initialization
    order fiasco issues and can be safely used in any static or global variable. Dynamic memory allocations are
    now avoided for the above cases.
  * @ref utils::zstring_view now used for Kafka topic names avoiding temporary string constructions.

* Build
  * The oldest supported Python is now Python 3.9.
  * Protobuf 6.x.y is now supported. Thanks to [halfdarkangel](https://github.com/halfdarkangel) for the PR!
  * Supported by-component installation in CPack. See `USERVER_INSTALL_MULTIPACKAGE` CMake option for a way to enable
    the feature.
  * Optimized compilation time for the @ref userver/utils/periodic_task.hpp header by removing inclusion of 7
    heavy headers.
  * Improved build times by disabling modules scan. Many thanks to [Konstantin Goncharik](https://github.com/botanegg)
    for the PR!
  * Builds are now tested on Fedora.
  * Bumped Kafka version to 4.0 in CI checks. Many thanks to [MichaelKab](https://github.com/MichaelKab) for PR!

* Documentation and Diagnostics:
  * Version change widget was rewritten to avoid versions hard-code. Many thanks to
    [Lone-Marshal](https://github.com/Lone-Marshal) for the PR!
  * Added docs on @ref scripts/docs/en/userver/distro_maintainers.md roles.
  * Added more information on metadata usage into @ref scripts/docs/en/userver/grpc/grpc.md
  * `USERVER_GTEST_ENABLE_STACK_USAGE_MONITOR` environment variable name was changed
    to `USERVER_ENABLE_STACK_USAGE_MONITOR`. `USERVER_ENABLE_STACK_USAGE_MONITOR` is now usable not only in unit-tests,
    but in all the userver based applications and services.
  * Redis driver now does much more logging on cluster topology change to ease the cluster issues debugging.
  * Dynamic config pages with description are now generated from schemes.


### Release v2.11

* Added support for TLS in RedisCluster mode. Many thanks to [Danilkormilin](https://github.com/Danilkormilin) for the PR!
* Added ascetic web interface for the [uservice-dynconf](https://github.com/userver-framework/uservice-dynconf).
* @ref server::handlers::HttpHandlerStatic now can serve static files from non-root URL paths. Many thanks to
  [Konstantin Goncharik](https://github.com/botanegg) for the PR!
* Added retry budget plugin for HTTP clients @ref clients::http::middlewares::retry_budget::Component.
* @ref server::handlers::HttpHandlerStatic now has `directory-file` static config option that returns file in directory
  requests. It is set to "index.html" by default, so that `http://localhost/` requests return the `index.html`. Option
  `not-found-file` allows customizing 404 pages.
* Added @ref userver/utils/move_only_function.hpp "utils::move_only_function".
* Added seek functionality to @ref kafka::ConsumerScope. Many thanks to
  [Mikhail Romaneev](https://github.com/melonaerial) for the PR!
* Add a static config option `message_key_log_format` to @ref kafka::ConsumerComponent to log message key in hex.
  Many thanks to [Mikhail Romaneev](https://github.com/melonaerial) for the PR!
* @ref utils::statistics::HistogramView now provides total sum to comply with Prometheus format. Many thanks to
  [DmitriyH](https://github.com/DmitriyH) for the PR!
* Added @ref UTEST_P_DEATH and @ref UEXPECT_DEBUG_DEATH macro to `userver::utest`.
* Renamed `utils::NullTerminatedView` to @ref utils::zstring_view to match C++29 targeted proposal P3655R1.
* Added Get/Set batch size for @ref storages::mongo::Cursor. Many thanks to
  [Konstantin Goncharik](https://github.com/botanegg) for the PR!
* Added @ref engine::GetQueueSize(). Many thanks to [Emil Rakhimov](https://github.com/RakhimovEmil) for the PR!
* Fixed `std::int64_t` narrowing to `std::int32_t` in Kafka. Many thanks to
  [Mikhail Romaneev](https://github.com/melonaerial) for the PR!
* Chaotic now validates array type before parsing to `chaotic::Array`. Many thanks to
  [Konstantin Goncharik](https://github.com/botanegg) for the PR!
* Allow dynamic selection of response streaming. Many thanks to [Sergei Fedorov](https://github.com/zmij)
  for the PR!
* Added support for @ref storages::mongo::options::Hint for @ref storages::mongo::operations::Delete,
  @ref storages::mongo::bulk_ops::Update and @ref  storages::mongo::bulk_ops::Delete.
* @ref storages::Query now used in ClickHouse, MySQL and SQLite drivers, making it possible to directly use result of
  generation @ref scripts/docs/en/userver/sql_files.md "external SQL/YQL files". storages::Query::Statement() and
  storages::Query::GetName() are now deprecated and will be removed soon.

* gRPC:
  * gRPC clients now have @ref ugrpc::client::Reader, @ref ugrpc::client::Writer and @ref ugrpc::client::ReaderWriter
    names to match `ugrpc::server` names.
  * Fixed data race in bidirectional stream client.
  * Optimized clients and server for cases when logging for handler or client is disabled.
  * Multiple optimizations for the gRPC logging. Up to 150 times faster logging in edge cases.

* Other Optimizations:
  * @ref utils::zstring_view is now used throughout the userver to avoid temporary `std::string` constructions. Affected
    components include PostgreSQL driver, HTTP clients, Chaotic, universal and Kafka.
  * URL utils for schema, query and fragment extraction now have overloads that return `std::string_view` and avoid
    dynamic memory allocations.
  * Properly make date header for @ref scripts/docs/en/userver/libraries/s3api.md. This avoids rare cases of
    CPU-intensive thread blocking. Many thanks to [Daniil Shvalov](https://github.com/danilshvalov) for the PR.
  * Size of @ref storages::redis::ReplyData dropped down to 32 bytes from 64 bytes, leading to less memory usage for
    responses with long arrays.
  * Optimized hex logging in Kafka. Many thanks to [Mikhail Romaneev](https://github.com/melonaerial) for the PR!

* Documentation and Diagnostics:
  * [RealMedium sample](https://github.com/userver-framework/realmedium_sample) was modernized and cleaned up. Now it
    can be used as a sample. Many thanks to [Liiizak](https://github.com/Liiizak) for multiple PRs!
  * Updated build instructions. Many thanks to [h1laryz](https://github.com/h1laryz) for the PR!
  * Clarified @ref http::ContentType parsing errors.
  * More clarifications on @ref engine::Task interruptions for @ref userver_concurrency "concurrency primitives".
  * `tools/*` became samples and were moved into `samples/`. Tests were added.
  * "task_processor" and "fs_task_processor" static options now have proper defaults.
    See @ref scripts/docs/en/userver/task_processors_guide.md
  * Documented log sinks and formats more thoroughly. See @ref scripts/docs/en/userver/logging.md.
  * Simplified @ref storages::redis::Client `*scan` commands usage, added samples and more descriptions.
  * More docs and samples (and functions) for the userver/http/url.hpp.
  * ODBC driver foundation gained an improved error handling and connection pool. Many thanks to
    [Alexey](https://github.com/Olex1313) for the PR!
  * Added @ref scripts/docs/en/userver/grpc/server_middleware_implementation.md,
    @ref scripts/docs/en/userver/grpc/client_middleware_implementation.md and
    @ref scripts/docs/en/userver/tutorial/static_content.md documentation pages.
  * Updated @ref scripts/docs/en/userver/dynamic_config.md with info on how to use kill switches in
    @ref scripts/docs/en/userver/functional_testing.md.

* Build:
  * `CMAKE_CXX_STANDARD` was set to `20` by default. C++17 still supported.
  * Added preliminary CMake configure support on Windows. Many thanks to [Alex](https://github.com/leha-bot) for
    the PR.
  * Added cmake-format config and formatted the CMake files. Many thanks to [Dzmitry Ivaniuk](https://github.com/idzm)
    for the PR!
  * Added `with_redis_tls` flag for support Redis TLS in Conan. Many thanks to
    [Mikhail Romaneev](https://github.com/melonaerial) for the PR!
  * `userver_testsuite_add` CMake function now works is used in subdirectory of a project. Many thanks to
    [DmitriyH](https://github.com/DmitriyH) for the PR!


### Release v2.10

* Initial implementation of @ref scripts/docs/en/userver/sqlite/sqlite_driver.md. Many thanks to
  [Turulin Zakhar](https://github.com/zahartd) for the implementation, tests and for the documentation.
* GDB pretty printers now can list all the tasks via `utask list` and can apply commands to all or selected
  tasks. For example `utask apply all bt` prints the backtraces of all the tasks, `utask apply some_task_name bt`
  prints the backtrace of the task with name `some_task_name`. See
  @ref scripts/docs/en/userver/gdb_debugging.md for more info. Many thanks to
  [Maxim Belov](https://github.com/UNEXPECTEDsemicolon) for the brilliant implementation.
* Merged a foundation for the ODBC driver. Many thanks to [Alexey](https://github.com/Olex1313) for the PR!
* Redis driver now can ignore ping times to different instances to do a fair round-robin. See `consider_ping` field
  in storages::redis::CommandControl.
* Dropped gRPC `[(userver.field).secret = true];`. Use `[debug_redact = true];` instead.
* Statically assert that a destructor of an object in utils::FastPimpl is `noexcept`. Many thanks to
  [Шаблов Анатолий Владимирович](https://github.com/AnatoliiShablov) for the PR!

* Optimizations:
  * Reduced memory allocations while generating strings for ID in tracing::Span. About a 150ns speedup on average on
    tracing::Span construction.
  * Removed unused code and class members in Redis internals, reducing runtime memory usage and binary code size.
  * Replaced `std::unique_lock` with `std::lock_guard` where possible to simplify optimization work for the compiler.


### Release v2.9

* Logging now supports `fmt` formatting in macro `LOG_INFO("User {} logged in from {}", user_id, ip_address);` and
  lambda formatting. See @ref scripts/docs/en/userver/logging.md for more info.
* PostgreSQL driver now can disable all the statements logging via static config option `statement-log-mode`
* ClickHouse driver now supports doubles in the queries.
* YDB now can be used with GCC compiler, not only Clang. YDB still requires C++20 support
* components::Redis in sentinel mode now supports selection of database index via `database_index` in secdist config.
  Many thanks to [Tikhon Sergienko](https://github.com/tysion) for the PR!
* PostgreSQL cache (shadow replicas) traits now support `kOrderBy`. With `DISTINCT ON` expression in `kQuery` it allows
  to store only slices of data. Many thanks to [Dmitry Kopturov](https://github.com/IsThisLoss) for the PR!
* Added a `userver-create-service` script for @ref quick_start_for_beginners "creation of a new service". Github
  service templates are now deprecated.
* Notify on state change when it actually happens in Redis Standalone. Many thanks to
  [Nikolay Pervushin](https://github.com/Greenvi4) for the PR!
* Modernized testsuite code, including removal of `event_loop` usages and usage of asyncio-socket.
* Hidden `thread_id` and `task_id` for `INFO`+ logger levels to make the logs shorter.
* Stack usage monitor now could be disabled in test via `USERVER_GTEST_ENABLE_STACK_USAGE_MONITOR=0`
  environment variable.

* gRPC
  * Added support for `debug_redact` and added a recommendation to use `[debug_redact = true];` instead
    of `[(userver.field).secret = true];`
  * Significant speed up logging of large requests and response messages. Note that request/response logs are by
    default enabled with global `DEBUG` logging level; the behavior could be overridden by middlewares static configs
    of ugrpc::client::middlewares::log::Component and ugrpc::server::middlewares::log::Component.
  * Server and client logging tags are now consistent.
  * More improvements, docs and samples for middlewares. See @ref scripts/docs/en/userver/grpc/grpc.md for more info.

* Build:
  * Fixed floating point escaping compilation in ClickHouse driver. Many thanks to
    [Ksenia-C](https://github.com/Ksenia-C) for the PR!
  * Fix compilation errors for curl 8.13. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Fix compilation errors for fmt 11. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PR!
  * Added `USERVER_ENABLE_DEBUG_INFO_COMPRESSION` build option, that was later changed to
    `USERVER_DEBUG_INFO_COMPRESSION`. Many thanks to [Konstantin Goncharik](https://github.com/botanegg) for the PRs!
    Compression detection algorithm was improved to check the linker compression support.
  * Added Debian-12 dependencies and build instructions.
  * Export only files that are not ignored by git for Conan sources. Many thanks to
    [c0rt](https://github.com/c0rt) for the PR!

* Documentation and Diagnostics:
  * Added @ref scripts/docs/en/userver/codegen_overview.md, @ref scripts/docs/en/userver/sql_files.md,
    @ref scripts/docs/en/userver/stack.md documentation.
  * Fixed a typo in MacOS build dependencies. Thanks to [Alexey](https://github.com/Olex1313) for the PR!
  * Fixed formatting of CancellableSemaphore::GetCapacity(). Thanks to
    [Sergey Prikhodko](https://github.com/mhth-fn) for the PR!
  * Fixed uncountable amount of issues with doxygen markup.
  * Structures and parsers for userver dynamic configs are now generated by chaotic from schemas.
  * More docs for utest::HttpServerMock.
  * Reworked Kafka metrics and added @ref scripts/docs/en/userver/kafka.md "docs about them".
  * Added docs and samples for Eval* functions of Redis driver.


### Release v2.8

* `sharding_strategy` of the components::Redis now supports `RedisStandalone` configuration, that may be useful for
  tests or unimportant caches. Many thanks to [Aleksey Ignatiev](https://github.com/ae-ignatiev) for the PR!
* kafka::Producer now has the API for sending Kafka headers. Many thanks
  to [Mikhail Romaneev](https://github.com/melonaerial) for the PR and to [Fedor Lobanov](https://github.com/fslobanov)
  for the fix!
* kafka::ConsumerScope now has the API for receiving Kafka headers.
* Add span events to OpenTelemetry via tracing::Span::AddEvent(). Many thanks
  to [Dudnik Pavel](https://github.com/nepridumalnik) for the PR.
* Added logging::JsonString to explicitly describe in type system that a string contains loggable JSON. Many thanks
  to [akhoroshev](https://github.com/akhoroshev) for the PR!
* Deadline Propagation for PostgreSQL is now enabled by default and can be controlled via `deadline-propagation-enabled`
  static option of the components::Postgres.
* Testsuite now supports @ref uservice_oneshot "`@@pytest.mark.uservice_oneshot`".
* utils::regex now always uses a faster and safer Re2 instead of boost::regex.
* Dynamic config `USERVER_HANDLER_STREAM_API_ENABLED` is not used any more.
* server::handlers::HttpHandlerStatic now has a `expires` static config option.
* kafka::ProducerComponent and kafka::ConsumerComponent now support 'SASL_PLAINTEXT'
  security protocol. Many thanks to [Mikhail Romaneev](https://github.com/melonaerial) for the PR!
* Implemented OneOf discriminator mapping to integer and generation of fmt::formatters for enums in chaotic.
* Load `kRoundRobin` load distribution in PostgreSQL is now uniform

* gRPC
  * Retries are now supported and controlled via dynamic config. See ugrpc::client::Qos for more info.
  * Clients and servers now use the same configuration approach for middlewares, allowing granular overrides
    of settings.

* Optimizations
  * Postgres driver now uses `moodycamel` queue instead of boost::lockfree. Up to 2 times faster retrieval of
    connection from pool.
  * utils::TrivialBiMap is used in more cases, leading to faster runtime search and minor decrease in binaries size.
  * Multiple std::string constants were replaced with `constinit` types, leading to faster startup times and
    smaller binaries.
  * Avoid `url` copies in clients::http::Request

* Documentation and Diagnostics:
  * Fixed typo at @ref scripts/docs/en/userver/build/dependencies.md. Many thanks
    to [Konstantin Goncharik](https://github.com/botanegg) for the PR.
  * More docs on @ref scripts/docs/en/userver/sql_files.md
  * Improved parse failure messages for @ref scripts/docs/en/userver/dynamic_config.md
  * Improved diagnostics for corrupted tracing::Span
  * Erroneous attempt to log function address is now captured at build time.

* Testing
  * Easy grpc mock registration in testsuite.
  * Daemon-scoped fixtures implemented via `@pytest.mark.uservice_oneshot`.

* Build
  * Debug symbols of userver libraries are now compressed with `zstd` if the toolset supports it, leading to
    smaller binaries size.
  * Docker images now use `zstd` compression too.
  * Dropped CI testing on Ubuntu 20.04 which lifetime almost ended.
  * Improved build type matching for installed userver. Many thanks
    to [Aleksey Ignatiev](https://github.com/ae-ignatiev) for the PR!


### Release v2.7

* Logging in JSON format was implemented. See static option `format` at components::Logging.
* utils::regex now uses `Re2` under the hood, leading to at least x2 faster regular expression matching and guaranteed
  absence of backtracking. Updating is highly recommended.
* Mongo connection state checking algorithms was adjusted to work well on small RPS.
* Conan packages now support all the userver features. Conan package build now reuses the CMake install targets and
  CMake config files.
* Full feature support for MacOS, including testing and Conan package build and usage on that platform.
* Added support for TLS certificate chains. See `tls.cert` static option at components::Server. Many thanks to
  [aklyuchev](https://github.com/aklyuchev) for the PR!
* Chaotic exceptions now do not depend on JSON. Thanks to [Artyom](https://github.com/Lookingforcommit) for the PR!

* gRPC
  * Out-the-box cache dump support for Protobuf messages.
    @ref dump_serialization_guide "Implementing serialization (Write / Read)" for more info.
  * Removed deprecated `*Sync` methods.

* Optimizations
  * Speed up configuration reads on creating new PostgreSQL connections.
  * utils::PeriodicTask now calls RCU Read two times less on each iteration.

* Build
  * Fixed build with `USERVER_FEATURE_JEMALLOC=ON`. Many thanks to [Aleksey Ignatiev](https://github.com/ae-ignatiev)
    for the PR!
  * Service templates [service_template](https://github.com/userver-framework/service_template),
    [pg_service_template](https://github.com/userver-framework/pg_service_template),
    [pg_grpc_service_template](https://github.com/userver-framework/pg_grpc_service_template),
    [mongo_grpc_service_template](https://github.com/userver-framework/mongo_grpc_service_template) now use
    @ref service_templates_presets "cmake presets" and @ref devcontainers "devcontainers" for out-of-the-box support
    of VSCode and Clion IDEs.
  * Started the work on Ubuntu 24.04 images.
  * Added `ubuntu-22.04-userver-pg-dev` image with all the tools for development. Planning to switch to Ubuntu-24.04 and
    leave only 2 containers: with build dependencies to build userver, and with prebuild userver.
  * Added missing fmt11 headers. Thanks to [Pavel Sidorovich](https://github.com/RayeS2070) for the PR!
  * Added `USERVER_USE_STATIC_LIBS` to link third-party libraries statically.
  * Support `pacman` epoch in CMake version detection. Many thanks to [Konstantin Goncharik](https://github.com/botanegg)
    for the PR.

* Documentation
  * Significant update of the @ref scripts/docs/en/userver/build/build.md
  * More docs for tracing::Span::SetLogLevel() and tracing::Span::SetLocalLogLevel()
  * Fixed secdist example at components::Mongo. Thank to [Nikita Puteev](https://github.com/Malfak) for the PR!
  * Highlight the functionality of formats::common::Item in each supported format.
  * Add info about full static linkage. Thanks to [Nikita](https://github.com/root-kidik) for the PR!
  * Better `runtests` documentation at @ref scripts/docs/en/userver/functional_testing.md
  * Documentation and samples for storages::postgres::io::Codegen{}.


### Release v2.6

* storages::secdist::Secdist is now automatically reloaded for Mongo, Redis and PostgreSQL databases if the secdist file
  was changed. Now changing the connection parameters in file does not require service restart.
* Public parts of the Redis driver were moved out from `impl/` directory and placed into `storages::redis::` namespace.
  If you were relying on the old paths, see `./scripts/migrate_from_legacy_redis_ns.sh` script to ease migration.
* Shortened testsuite logs were made more functional by providing HTTP URL info.
* Removed old gRPC interface for server handlers as was promised in previous release notes.
* gRPC client interfaces were changed to be more user friendly. For example, for `HelloWorld` method in protobuf we
  generate the old `HelloWorld` function along with the new `AsyncHelloWorld` and `SyncHelloWorld` functions.
  `AsyncHelloWorld` returns a `ugrpc::client::ResponseFuture` that can be used to retrieve the request result later
  in code. `SyncHelloWorld` retrieves the response from the future and returns the response itself.
  Consider replacing:
  * `HelloWorld(x).Finish()` with `SyncHelloWorld(x)`
  * `auto res = HelloWorld(x); /* a lot of code */; res.Finish();` with
    `auto res = AsyncHelloWorld(x); /* a lot of code*/; res.Get();`
  In next release we will remove the old `HelloWorld` and will rename `SyncHelloWorld` into `HelloWorld`.
* Added @ref scripts/docs/en/userver/libraries/easy.md. Now the service can be created in a few code lines:
  ```cpp
  int main(int argc, char* argv[]) {
    easy::HttpWith<>(argc, argv)
        .DefaultContentType(http::content_type::kTextPlain)
        .Route("/hello", [](const server::http::HttpRequest& /*req*/) {
            return "Hello world";  // Just return the string as a response body
        });
  }
  ```
* Added `userver_embed_file` CMake function to embed files into the binary.
  See @ref scripts/docs/en/userver/tutorial/hello_service.md for an example.
* Queries now @ref scripts/docs/en/userver/sql_files.md "can be moved to a separate files".
* Added graceful shutdown functionality. See `graceful_shutdown_interval` in components::ManagerControllerComponent.
* server::http::HttpRequestBuilder now can be used to create server::http::HttpRequest in unit tests.
* Kafka driver now has kafka::ConsumerScope::GetPartitionIds() and kafka::ConsumerScope::GetOffsetRange() functions.
  Many thanks to [Kirill](https://github.com/KVolodin) for the PR!
* @ref opentelemetry "OpenTelemetry" now sends `span_kind` information.

* Added `user`, `password`, and `secure_connection_cert` parameters support for the YDB secdist. Thanks to
  [Попов Алексей](https://github.com/popov-aa) for the PR!
* @ref POSTGRES_TOPOLOGY_SETTINGS now has `disabled_replicas` option to disable some of the replicas.
* Fixed Kafka logs being written into STDERR in edge cases. Thanks to [Dudnik Pavel](https://github.com/nepridumalnik)
  for the PR!
* Added unbounded queue variants concurrent::UnboundedNonFifoMpscQueue, concurrent::UnboundedSpmcQueue,
  and concurrent::UnboundedSpscQueue. Those queues are usually x2 faster than the bounded variants.
* `GT` and `LT` flags support in Redis `ZADD`. Thanks to [Nikolay Pervushin](https://github.com/Greenvi4) for the PR!
* Reduced condition in OTLP, thanks to [Dudnik Pavel](https://github.com/nepridumalnik).

* Build:
  * Simplified Profile Guided Optimization (PGO) gathering and usage due to new `USERVER_PGO_GENERATE` and
    `USERVER_PGO_USE` CMake options. See @ref scripts/docs/en/userver/build/build.md for more info.
  * MacOS now can build the userver as a Conan package.
  * Build flags were reorganized to use a new `USERVER_BUILD_ALL_LIBRARIES` CMake option.
    See @ref scripts/docs/en/userver/build/options.md for more info.
  * Source directory now can contain spaces.
  * Correctly set grpc-reflection found flag. Thanks to [Nikita](https://github.com/rtkid-nik) for the PR!
  * Fixed `USERVER_CHAOTIC_FORMAT` option for CMake build. Thanks to [Konstantin Goncharik](https://github.com/botanegg)
    for the PR.
  * Optimized reconfiguration in CMake giving up to 60% time save (6-20 seconds).

* Documentation and diagnostics:
  * More information on Mongo heartbeat in logs.
  * Added docs about tag name of tracing::ScopeTime.
  * Improved PostgreSQL diagnostic messages for server response parsing errors due to C++ and DB types mismatch.
  * Better samples and docs for utils::statistics::Writer.
  * Added direct database access to testsuite samples.
  * Updated the @ref concurrent_queues "Concurrent Queues" docs.
  * Log formats message was amended. Thanks to [tkhanipov](https://github.com/tkhanipov) for the PR!


### Release v2.5

* Added @ref scripts/docs/en/userver/libraries/s3api.md "S3 API client s3api::Client". Many thanks to
  [v-for-vandal](https://github.com/v-for-vandal) for the work!
* Added @ref scripts/docs/en/userver/libraries/grpc-reflection.md "gRPC reflection library". Many thanks to
  [v-for-vandal](https://github.com/v-for-vandal) for the work!
* Added @ref kill_switches "Kill Switch" functionality. Many thanks to
  [Aksenov Anton](https://github.com/Dangerio) for the work!
* @ref scripts/docs/en/userver/congestion_control.md "Congestion Control" turned on by default.
* Initial work towards embedding GDB pretty-printers to userver binaries.
* Mongo now has the full functionality for diagnostics out-of-the box, without mongo-c library patches.
* Simplified contributing by removing the annoying bot that checks for explicit agreement to CLA. Creating an issue or
  sending a PR already means agreement with CLA. Added notes to PR and Issue creation to highlight that.
* Basic support for HTTP/2 body streaming.
* Kafka support in testsuite implemented. See Functional tests section at
  @ref scripts/docs/en/userver/tutorial/kafka_service.md tutorial.

* gRPC:
  * Safe new interface for gRPC server handlers. **Old interface will be removed in next release.**
  * Added support for TLS in gRPC.
  * Added ugrpc::server::middlewares::field_mask::Component for masking and trimming messages. Many thanks to
    [TTPO100AJIEX](https://github.com/TTPO100AJIEX) for the work!
  * gRPC clients now allow configuring channels count for particular methods via `dedicated-channel-counts` static
    config option.

* Optimizations:
  * concurrent::MpscQueue was optimized, leading to x2-x3 better performance.
  * rcu::Variable deleter now can be chosen at compile time, leading to smaller size of rcu::Variable if no asynchronous
    deletion required.
  * Multiple optimizations for gRPC logging and message visitations via ugrpc::VisitFieldsRecursive().  Many thanks to
    [TTPO100AJIEX](https://github.com/TTPO100AJIEX) for the work!

* Build:
  * Added `userver_module()` CMake function to simplify configuration of new drivers that are being added to userver.
  * Added missing `fmt/ranges.h` includes. Thanks to [Vasilii Kuziakin](https://github.com/Basiliuss) and to
    [SidorovichPavel](https://github.com/SidorovichPavel) for the PRs!
  * Proper use of `PROTOBUF_PROTOC` in CMake. Thanks to [Nikita](https://github.com/rtkid-nik) for the PR!
  * Added support for builds in paths that contain whitespaces and other special symbols.
  * Added CI build tests for Ubuntu 24.04 and MacOS.
  * Switched to Conan v2. Many thanks to [Anton](https://github.com/xakod) for the PR! Also use modern versions of
    third party libraries in Conan.

* Documentation and diagnostics:
  * A whole new build dedicated section was added to the docs instead of the old "Configure, Build and Install" page.
  * Improved schemes validation messages, including config validation messages because no schema is written.
  * Disambiguated diagnostic messages for component system.
  * Better log messages for the dist locks.
  * Better docs for gRPC middlewares and gRPC logs at @ref scripts/docs/en/userver/grpc/grpc.md.
  * Added topology and heartbeats logs and metrics for Mongo.
  * Clarified docs on PostgreSQL data types with timezones. See @ref scripts/docs/en/userver/pg/types.md.
  * Added @ref scripts/docs/en/userver/tutorial/kafka_service.md tutorial.
  * @ref scripts/docs/en/userver/log_level_running_service.md, @ref scripts/docs/en/userver/congestion_control.md
    documentation rewrite.


### Release v2.4

* Added @ref USERVER_LOG_REQUEST_HEADERS_WHITELIST to control the HTTP headers
  to log.
* OpenTelemetry protocol (OTLP) now can optionally do only logging or only
  tracing. Thanks to [TertiumOrganum1](https://github.com/TertiumOrganum1) for
  the PR!
* The framework now accepts OTLP headers for tracing by default and puts those
  headers for new requests.
* PostgreSQL span names are now a little bit more informative. Thanks to
  [TertiumOrganum1](https://github.com/TertiumOrganum1) for the PR!
* Kafka now has a `client.id` static option. Many thanks to
  [Nikolay Pervushin](https://github.com/Greenvi4) for the PR.
* PostgreSQL type errors become more informative. Thanks to
  [farmovit](https://github.com/farmovit) for the report!

* Optimizations:
  * HTTP/2 server implementation now does not copy data to send, saving CPU
    and RAM.
  * HTTP/2 now relies on open-addressing unordered map from nghttp2, leading to
    faster stream lookup.
  * Kafka consumer now does not block a task processor thread, allowing
    multiple consumers to share the same OS thread. Consume cycle now can be
    treated as an asynchronous non-blocking event loop.
  * Kafka producer delivery acknowledgments processing is now done in parallel,
    leading to better scalability. Also it does not block the OS thread when
    waiting for new delivery acknowledgments.
  * Internals of all the Sockets became smaller in size, saving some RAM.

* gRPC:
  * gRPC in testsuite now automatically calls
    @ref pytest_userver.client.Client.update_server_state update_server_state.
    The behavior now matches HTTP.
  * gRPC server now supports unix-sockets via `unix-socket-path` static config
    option.
  * gRPC clients now log requests/responses via the
    ugrpc::client::middlewares::log::Component middleware. Improved gRPC
    client and server metrics.
  * New component ugrpc::client::CommonComponent with common options for all the
    gRPC clients.

* Build, Install and CI:
  * OTLP build is now supported in Conan. Thanks to
    [Amina Ramazanova](https://github.com/konataa) for the PR!
  * Chaotic now exposes less headers, leading to faster build times.
  * Fixed compilation on modern Boost.UUID. Thanks to
    [Alexander Botev](https://github.com/MrSteelRat) for the PR!
  * Added `dependabot` to CI and updated the dependencies. Thanks to
    [Dzmitry Ivaniuk](https://github.com/idzm) for the PR!
  * Added missing `#include`. Thanks to [Nikita](https://github.com/rtkid-nik)
    for the PR!
  * Removed outdated defines in the core. Thanks to
    [Sergey Kazmin](https://github.com/yerseg) for the PR!
  * Install now does not put third party headers into the top level include
    directory. Multiple unused files are now not installed.
  * Started the work to enable builds in directories with whitespace in names.

* Documentation:
  * More docs for gRPC middlewares at @ref scripts/docs/en/userver/grpc/grpc.md
    and @ref scripts/docs/en/userver/tutorial/grpc_middleware_service.md.
  * More docs for otlp::LoggerComponent. Thanks to
    [TertiumOrganum1](https://github.com/TertiumOrganum1) for the PR!
  * Set proper `Content-Type` in samples.


### Release v2.3

* Initial HTTP 2.0 server support is now implemented. Use
  `handler-defaults.http_version` static config option of components::Server to
  enable.
* Logger for OpenTelemetry protocol was implemented. Could be enabled via
  `USERVER_FEATURE_OTLP` CMake option. See @ref opentelemetry "the docs" for
  more info.
* Client address in handler now could be retrieved via
  server::http::HttpRequest::GetRemoteAddress(). Many thanks to
  [Daniil Shvalov](https://github.com/danilshvalov) for the PR.
* The scheduler implementation now could be adjusted for each task_processor
  via `task-processor-queue` static option. A more efficient
  `work-stealing-task-queue` was introduced. Many thanks to
  [Egor Bocharov](https://github.com/egor-bystepdev) for the PR!
* Added storages::postgres::TimePointWithoutTz for more explicit declaration of
  intent. Direct work with std::chrono::system_clock is now deprecated in
  PostgreSQL driver.
* Validation of static config schemas now understands `minItems` and `maxItems`
  for arrays. Many thanks to [eparoshin](https://github.com/eparoshin) for the
  PR.
* Websockets now have case insensitive check of headers. Thanks to
  [Alexander Enaldiev](https://github.com/Turim) for the PR!
* Added engine::io::Socket::ReadNoblock() function to check if there's a
  pending data and read it if any. server::websocket::WebSocketConnection now
  has a TryRecv() function to receive a message if its first bytes already came.
  Thanks to [Alexander Enaldiev](https://github.com/Turim) for the PR!
* `#env`, `#file` and `#fallback` now could be used in `config_vars` file.
  See yaml_config::YamlConfig for more info. Thanks to
  [Artyom Samuylik](https://github.com/Matrix-On) for the PR.
* gRPC
  * Sensitive data now could be hidden in logs via applying a
    `[(userver.field).secret = true]` option to a protobuf field in schema.
  * Generic server now could be implemented via
    ugrpc::server::GenericServiceBase. Generic client
    ugrpc::client::GenericClient was also implemented. The functionality of
    generic client/server is useful for writing gRPC proxies.
  * gRPC server now shows aggregated `grpc.server.total` metrics
  * More samples and docs.
* Optimizations:
  * IO events are now uniformly distributed between ev threads. This leads
    to better performance on high loads in default configurations. Even number
    of ev threads now works as good as odd number of threads.
  * IO watchers now always start asynchronously, leading to x2 less CPU
    consumption for each start+stop operation. As a result ev threads of HTTP
    client and Redis driver now use less CPU.
  * Timer events with reachable deadlines now are deferred if that does not
    affect latencies. This gives ~5% RPS improvement for `service_template`.
* Build
  * `Find*.cmake` files are not generated any more, leading to simpler code base
    and faster configure times.
  * Fixed incorrect handling of dots in chaotic paths. Thanks to
    [Alexander Chernov](https://github.com/blackav) for the PR!
  * MacOS build options are now part of the CMake files, leading to less
    boilerplate while compiling for that platform. Many thanks to
    [Daniil Shvalov](https://github.com/danilshvalov) for the PR.
  * Kafka driver is now enabled in Conan. Many thanks to
    [Aleksandr Gusev](https://github.com/ALumad) for the PR.
  * Conan related build fixes. Thanks to [Alex](https://github.com/leha-bot) for
    the PR.


### Release v2.2

* Added @ref scripts/docs/en/userver/chaotic.md "codegen parsers and serializers by JSON schema"
* Improved the ability to unit test of gRPC clients and servers, Redis and
  Mongo databases, logs. Samples and docs were improved.
* Implemented feedback forms and likes/dislikes for each documentation page.
  **Feedback would be appreciated!**
  Many thanks to [Fedor Alekseev](https://github.com/atlz253) for the PR and to
  [MariaGrinchenko](https://github.com/MariaGrinchenko) for the buttons design!
* Added @ref scripts/docs/en/userver/ydb.md "docs on YDB".
* Mobile header view and docs layout was improved. Many thanks to
  [Fedor Alekseev](https://github.com/atlz253) for the PRs.
* engine::subprocess::ProcessStarter::Exec now can lookup binaries via
  `PATH` variable.
* Fixed gRPC generation for nested namespaces with repetitions. Many thanks to
  [nfrmtk](https://github.com/nfrmtk) for the PR!
* Handle both websocket and plain HTTP requests for the same path. Many thanks
  to [Hovard Smith](https://github.com/w15eacre) for the PR!
* Support setting client + CA certs in RabbitMQ. Many thanks to
  [Alexey Dyumin](https://github.com/dyumin) for  the PR!
* yaml_config::YamlConfig now can read files via `#file`. Now the static
  config of the service could refer to other files.
* Added support of bit operations to Redis.
* PostgreSQL driver now works with AWS Aurora.
* Added quick start for beginners to @ref scripts/docs/en/userver/build/build.md.
  Many thanks to [Fedor Alekseev](https://github.com/atlz253) for the PR.
* Improved path to sources trimming for Conan builds. Many thanks to
  [Kirill](https://github.com/KVolodin) for the PR!
* Multiple minor improvements to build, packaging, docs and testing.

### Release v2.1 (May 2024)

* Coroutines stack usage is now shown in the
  `engine.coro-pool.stack-usage.max-usage-percent` metric. Improved
  stack-overflow diagnostics.
* HTTP server and HTTP client now support ZSTD decompression. Thanks
  to [Илья Оплачкин](https://github.com/IoplachkinI)
  and [VScdr](https://github.com/VS-CDR) for the PR!
* Added redis::MakeBulkHedgedRedisRequestAsync() and
  redis::MakeBulkHedgedRedisRequest().
* OpenTelemetry parent span-id is now passed through AMQP headers along with
  trace-id. Thanks to [TertiumOrganum1](https://github.com/TertiumOrganum1) for
  the PR!
* ugrpc::server::MiddlewareBase now has CallRequestHook and CallResponseHook
  for intercepting requests and responses.
* components::LoggableComponentBase was renamed to components::ComponentBase.
  components::RawComponentBase was published.
* Multiple improvements for logging in testsuite.
* gRPC metrics are now not written for methods that were not used at runtime.
* Mongo pools now can be adjusted at runtime via dynamic config
  @ref MONGO_CONNECTION_POOL_SETTINGS. Congestion Control for individual Mongo
  databases now could be controlled via
  @ref MONGO_CONGESTION_CONTROL_DATABASES_SETTINGS. Congestion Control is now
  enabled by default.
* Reduced contention in coro::Pool and added some tests and benchmarks. Many
  thanks to [Egor Bocharov](https://github.com/egor-bystepdev) for the PRs!
* Added urabbitmq::ConsumerComponentBase::Process() accepting the whole
  urabbitmq::ConsumedMessage. Thanks to
  [TertiumOrganum1](https://github.com/TertiumOrganum1) for the PR!
* `human_logs.py` now supports more options and has more examples and docs
  embedded. Thanks to
  [TertiumOrganum1](https://github.com/TertiumOrganum1) for the PR!
* server::http::HttpStatus and client::http::Status are now aliases to
  http::StatusCode. Many thanks to
  [SidorovichPavel](https://github.com/SidorovichPavel) for the PR!

* Docs and build:
  * `find_package(userver)` now implicitly calls `userver_setup_environment()`,
    includes all the helper CMake userver scripts, making the configuration simpler.
    Added diagnostics and fix-it hints for some of the CMake missuses.
  * In docs `Ctrl+k` hotkey now focuses on `Search` input. Many thanks to
    [Fedor Alekseev](https://github.com/atlz253) for the PR!
  * ODR-violations are now avoided if the userver is built with different standard
    version than the service.
  * Each sample is now usable as a root project.
  * Each driver now has a @ref QUALITY_TIERS "Quality Tier".
  * Fixed minimal version requirements for Pythons gRPC modules. Thanks to
    [Nikita](https://github.com/root-kidik) for the PR!
  * Reduced build times by avoiding inclusion of heavy headers.
  * Added an example on PostgreSQL `bytea` usage. Thanks to
  [TertiumOrganum1](https://github.com/TertiumOrganum1) for the PR!
  * Multiple improvements for docs, build and CI scripts.

### Release v2.0

Big new features since the v1.0.0:

* Simplified dynamic configs and embedded defaults into the code.
* Added PostgreSQL connection pools auto-configuration.
* Added YDB driver and basic Kafka driver.
* LISTEN/NOTIFY support for PostgreSQL
* New landing page for the website
* Significantly reduced network data transmission for PostgreSQL
* Supported `install` in CMake and CPack packaging.
* Implemented middlewares for HTTP server, most of the HTTP server functionality
  was moved to middlewares.
* Improved documentation, added more samples and descriptions.
* Numerous optimizations and build improvements.

Detailed descriptions could be found below.

Binary Ubuntu 22.04 amd64 package could be found at
[userver Releases](https://github.com/userver-framework/userver/releases).


### May 2024 (v2.0-rc)

* Kafka driver is now documented, compiles and works. Thanks to
  [Fedor](https://github.com/fdr896) for the work!
* Added utils::numeric_cast for safe casting of integers of different width.
* The userver framework is now
  [available at Yandex Cloud Marketplace](https://yandex.cloud/en/marketplace/products/yc/userver).
* YDB driver now can be built on modern Clang compilers in C++20 and above
  modes.
* Redis now allows you to subscribe to master instances.
* Improved logging of failures in testsuite.

* Optimizations:
  * rcu::Variable was optimized to use asymmetric fences and
    concurrent::StripedCounter. x1000 performance improvement for some edge
    cases, x3 improvement for the generic use case.
  * Internal `TaskCounter` now uses concurrent::StripedCounter to reduce
    contention on atomics on each async task construction and destruction.
  * Adjusted the default spinning count in scheduler to better fit modern
    hardware and typical loads.
  * ~5% faster tasks queue overload detection logic. Many thanks to
    [Egor Bocharov](https://github.com/egor-bystepdev) for the PR!

* Docs, tests and build
  * Fixed build of utils/rand.hpp related source files. Thanks to
    [Nikita](https://github.com/root-kidik) for the PR!
  * Improved logic of Telegram support chats URL selection. Many thanks to
    [Mingaripov Niyaz](https://github.com/mnink275) for the PR!
  * Fixed multiple `@snippet` links in docs. Many thanks to
    [Mingaripov Niyaz](https://github.com/mnink275) for the PR!
  * Fixed flaky `ThreadLocal.SafeThreadLocalWorks` test. Many thanks to
    [Egor Bocharov](https://github.com/egor-bystepdev) for the PR!


### Older releases

* @ref scripts/docs/en/userver/roadmap_and_changelog_v1.md "v1 and before"

----------

@htmlonly <div class="bottom-nav"> @endhtmlonly
⇦ @ref scripts/docs/en/userver/development/releases.md | @ref scripts/docs/en/userver/distro_maintainers.md ⇨
@htmlonly </div> @endhtmlonly

