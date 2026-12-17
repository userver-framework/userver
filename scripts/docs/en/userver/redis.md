## Valkey/Redis

**Quality:** @ref QUALITY_TIERS "Platinum Tier".

The redis asynchronous driver provides an interface to work with Valkey or Redis
standalone instances, as well as Valkey/Redis Sentinels and Clusters.

Take note that Valkey/Redis is not able to guarantee a strong consistency. It is
possible for Valkey/Redis to lose writes that were acknowledged, and vice versa.

## Main features

* Convenient methods for Valkey/Redis commands returning proper C++ types
* Support for bulk operations (MGET, MSET, etc). Driver splits data into smaller
  chunks if necessary to increase server responsiveness
* Support for different strategies of choosing the most suitable server instance
* Request timeouts management with transparent retries
* TLS connections support
* @ref scripts/docs/en/userver/deadline_propagation.md
* Cluster autotopology


## Valkey/Redis Guarantees

Valkey/Redis is not a reliable database by design. In case of problems on the database
side, partial or complete loss of data is possible. When a master migrates, the
entire cluster may become unavailable for several tens of seconds. The
specific latency value should be determined for each configuration
separately (depending on the size of the database, server location, etc.).

Every command that is sent to the server has the potential to fail. Moreover,
the client may receive error information (for example, a timeout), but the
command on the server may succeed. Therefore, Valkey/Redis commands should be
idempotent. If this is not possible for some reason, then care should be taken
to ensure that incomplete groups of commands/resent commands do not leave the
database in an inconsistent state.

A Valkey/Redis command has a timeout, a number of retries, and a global timeout. If a
response is not received from the server within the timeout, then the same
command is sent to another server in the cluster, and so on either until the
limit on the number of repetitions is reached, or when the global timeout is
reached. These settings can be changed via storages::redis::CommandControl.

@warning For the above reasons, it is recommended to prefer PostgreSQL database
         over Valkey/Redis. However it is fine to use Valkey/Redis as a distributed cache.

## Metrics

| Metric name           | Description                              |
|-----------------------|------------------------------------------|
| redis.instances_count | current number of Redis instances        |
| redis.last_ping_ms    | last measured ping value                 |
| redis.is_ready        | 1 if connected and ready, 0 otherwise    |
| redis.not_ready_ms    | milliseconds since last ready status     |
| redis.reconnects      | reconnect counter                        |
| redis.session-time-ms | milliseconds since connected to instance |
| redis.timings         | query timings                            |
| redis.errors          | counter of failed requests               |

See @ref scripts/docs/en/userver/service_monitor.md for info on how to get the metrics.

## Usage

To use Valkey or Redis you must add the component components::Redis and configure it
according to the documentation. After that you can make requests via
storages::redis::Client:

@snippet redis/src/storages/redis/client_redistest.cpp Sample Redis Client usage

Also see @ref scripts/docs/en/userver/tutorial/redis_service.md for a complete example.


### Optimistic transactions

Valkey 9.2 and newer support optimistic transactions with conditional `EXEC`.
Pass @ref storages::redis::ExecOptions to @ref storages::redis::Transaction::Exec :

@snippet redis/src/storages/redis/optimistic_transaction_test.cpp optimistic transaction sample

See the [Valkey EXEC documentation](https://valkey.io/commands/exec/) for the supported conditions
and the [Valkey transaction documentation](https://valkey.io/topics/transactions/) for their semantics.

If a condition fails, `Exec().Get()` and the subcommand requests throw
@ref storages::redis::TransactionAbortedException. Read the current values again before
constructing a new transaction to retry. Server and transport errors retain their usual exception types.

Conditional transactions run on the master. Keys in commands and conditions
must belong to the same shard, and to the same hash slot in cluster mode.
An empty @ref storages::redis::ExecOptions is equivalent to ordinary `Exec` and works with older
servers. The conditions are consumed during `Exec`, so an initializer list can be passed directly.

To mock conditional transactions, override @ref storages::redis::MockTransactionImplBase::Exec.
Return @ref storages::redis::MockTransactionImplBase::ExecResult::kExecuted to execute the mocked
subrequests, or @ref storages::redis::MockTransactionImplBase::ExecResult::kAborted to report a
transaction abort. The default mock rejects non-empty conditions so that they cannot be silently ignored.

### Timeouts

Request timeout can be set for a single request via storages::redis::CommandControl
argument.

Dynamic option @ref REDIS_DEFAULT_COMMAND_CONTROL can be used to set default
values.

To interrupt a request on the client side, you can use
@ref task_cancellation_intro "cancellation mechanism" to cancel the task
that executes the Redis request:

@snippet redis/src/storages/redis/client_redistest.cpp Sample Redis Cancel request

Valkey/Redis driver does not guarantee that the cancelled request was not executed by the server.

### Retries and retry budgets

The driver retries timeouts, I/O errors, closed connections, and the server errors
`LOADING`, `MASTERDOWN`, `READONLY`, `CLUSTERDOWN`, and `TRYAGAIN` within the command's
attempt limit and overall timeout. Other errors, including server `OOM`, local
out-of-memory errors, protocol errors, invalid commands, and unknown server errors,
are returned without retrying. `NOSCRIPT` is returned to the caller so that it can
load the script before issuing another request.

The dynamic option @ref REDIS_RETRY_BUDGET_SETTINGS controls a separate retry budget
for each connection. It applies to reads, writes, requests with an explicit server
ID, and `MOVED`/`ASK` redirects. The first attempt is allowed regardless of the
remaining budget; further attempts require an available budget on the target
connection. When a redirected request cannot be admitted, the original redirect
error is returned to the caller.

Successful replies replenish the budget, and retryable errors decrease it.
Nonretryable errors and redirects leave the budget unchanged. Disabling the budget
does not enable retries for nonretryable errors. Applications issuing manual
retries must set @ref storages::redis::CommandControl::retry_counter.


### Valkey/Redis Cluster Autotopology

Cluster autotopology makes it possible to do resharding of the cluster
without Secdist changes and service restart.

With this feature entries in the Secdist are now treated not as a list of all
the cluster hosts, but only as input points through which the service discowers
the configuration of the entire cluster. Therefore, it is not recommended
to delete instances that are listed in secdist from the cluster.

The cluster configuration is checked
* at the start of the service
* and periodically
* and if a MOVED response is received from Valkey/Redis

If a change in the cluster topology was detected during the check
(hashslot distribution change, master change, or new replicas discowered),
then the internal representation of the topology is recreated,
the new topology is gets ready (new connections may appear in it),
and after that the active topology is replaced.

### Subscription balancing by server load

Set `subscription_balancing` in a `subscribe_groups` entry or in a `groups` entry with
`enable_subscriptions: true`. For example, the following configuration enables CPU-based
balancing and detailed metrics.

@snippet redis/functional_tests/cluster_auto_topology_pubsub/static_config.yaml subscription balancing

`none` preserves subscription count balancing and creates no load monitoring
connections. `by_cpu_load` measures the Redis main thread CPU usage as the change
in `used_cpu_sys_main_thread + used_cpu_user_main_thread` divided by elapsed time,
expressed as a percentage of one CPU. `by_net_load` uses
`instantaneous_output_kbps`, the total Redis network output rate in KiB/s.
Both strategies collect load measurements in every topology. Only Redis Cluster uses
these measurements to move subscriptions. Sentinel and Redis Standalone keep their
existing subscription count balancing on changes in server availability.
CPU monitoring requires both main thread counters. Missing counters disable load
moves until valid measurements become available.

If you already use `by_cpu_load` or `by_net_load` for monitoring in Redis Cluster,
upgrading enables load-based moves with your existing configuration. To keep
sampling without moving subscriptions based on load, set `migration_probability: 0`
before upgrading. With this setting, only `metrics_level: full` runs the planner
to count balancing sessions and skipped migrations. The client still recovers
subscriptions when the topology changes.
Set `strategy: none` to keep subscription count balancing and stop sampling.

Load monitoring uses the command connections managed by the same topology as
subscriptions and requires permission to execute `INFO CPU` or `INFO STATS`.
The monitor samples all available subscription nodes, including masters that a subscription can explicitly request.
For a subscription-only `subscribe_groups` entry, enabling load monitoring automatically
enables command connections while preserving the subscription database index of zero.
For a shared command and subscription group, the existing command connections are reused.
When compatible `groups` and `subscribe_groups` entries share a topology,
`subscription_balancing` is taken from `subscribe_groups`.

Measurements are smoothed with an exponentially weighted average (new sample
weight 0.2). A subscription is eligible for migration when its source exceeds
`(1 + target_load_deviation_percent / 100)` times the average and a destination
is below `(1 - target_load_deviation_percent / 100)` times the average.
The default target deviation of 2 defines a 98–102% corridor. Equalities at
the source and destination boundaries do not trigger migration.
The average includes all eligible nodes in the balancing pool. Missing, invalid,
or expired measurements prevent load moves within that pool. The client can still
recover subscriptions from a failed node.

`SUBSCRIBE` and `PSUBSCRIBE` can move across the whole Redis Cluster, including
masters. `SSUBSCRIBE` moves only within the shard owning the channel's hash slot.

To require a master, set @ref storages::redis::CommandControl::force_request_to_master
to `true` when calling `Subscribe`, `Psubscribe` or `Ssubscribe` on
@ref storages::redis::SubscribeClient. To apply the same policy to several
subscriptions, pass the same command control to each call. The `subscribe_groups`
and `REDIS_SUBSCRIBER_DEFAULT_COMMAND_CONTROL` schemas do not expose this flag.

Callbacks for the same command and channel or pattern share one subscription
within a group. In Redis Cluster with `by_cpu_load` or `by_net_load`, the first
active callback determines whether the subscription requires a master. If it
omits the flag, the client uses the current subscriber default. Replicas are
allowed by default. An explicit value, including `false`, takes precedence.
When that callback leaves, the client uses the next active callback's setting
and leaves other routing options unchanged.

Load balancing skips master-only subscriptions. Topology recovery runs separately.
If a master disconnects, the client can immediately retry a master-only
`SUBSCRIBE` or `PSUBSCRIBE` on another available master without a topology change.
When a slot moves to another shard, Redis normally sends a `sunsubscribe`
notification. The client resubscribes as soon as it receives the notification.
If the old subscription is still active after the topology has remained unchanged
for one `rebalance_interval`, the client moves it to an eligible server in the
new shard, using its master when required. This gives Redis time to remove the
subscription before the client sends a redundant `SUNSUBSCRIBE` to the old owner.

The client moves each subscription one step at a time. It keeps the old
subscription until the destination acknowledges the request. If the route
changes in the meantime, the client waits for the reply, error or timeout.
It cleans up an obsolete destination before retrying and reuses the original
subscription if it is eligible again. If the destination lost the slot before
acknowledging `SSUBSCRIBE`, the same wait for an automatic `sunsubscribe` applies
to that destination. This protects other channels sharing the connection.

With either load strategy in Redis Cluster, a separate timer checks master-only
subscriptions every 30 seconds. After a failover or a policy change, a subscription
can temporarily remain on a replica. The client moves it to an available master.
Any current master can serve `SUBSCRIBE` or `PSUBSCRIBE`. For `SSUBSCRIBE`, the
client uses the master of the shard owning the slot. If the old master disappears
from the slot map but its connection stays open, the client uses nodes common
to both topologies to identify the shard. If the slot stayed on that shard,
the next master check can restore the subscription without waiting for
`rebalance_interval`. Otherwise the client waits for `sunsubscribe` as described above.
If the master is unavailable, the client retries on a later tick.
This check runs independently of `INFO` sampling,
`rebalance_interval`, migration limits, probability, cooldowns and metric export.

Each node must belong to a single shard. If the topology lists an address in
multiple shards or roles, the client defers new moves, including slot recovery
and periodic master repairs, until it receives a consistent topology.
It still processes replies and resubscribes after disconnects.

Balancing uses an independent session for each pool and each client. The pool's
maximum absolute deviation is `D = 100 * max(abs(load - average_load)) / average_load`.
When all node loads are zero, `D = 0`. A session starts when
`D >= deviation_threshold_percent` and `D > target_load_deviation_percent`,
all samples are valid, at least two nodes are eligible, and `min_load` is met.
By default, balancing starts at 10% deviation and stops at 2%.
Each session has a fixed `release_timeout` (20 minutes by default). Missing samples,
low load or a lack of suitable destinations can prevent moves without pausing the timeout.
The first balancing cycle at or after expiry ends the session without starting new moves.
The next cycle can start a session if the start conditions still hold. Pending moves finish normally.

A topology version change resets sessions and delays load-based moves for at least
one `rebalance_interval`. The client still resubscribes after disconnects and
repairs master-only subscriptions within a shard during that interval.
Recovery does not start or stop balancing sessions.

Migration probability and the shared budget decrease exponentially near balance.
For an excess `e = 100 * max(0, load / average_load - (1 + target_load_deviation_percent / 100))`
percentage points above the upper load boundary, the activity is
`g(e, h) = 1 - exp(-ln(2) * e / h)`. A source's migration probability is
`migration_probability * g(e, migration_probability_half_excess_percent)`.
The budget across all pools and all three subscription commands is
`1 + round((max_migrations_per_cycle - 1) * g(e_max, migration_limit_half_excess_percent))`,
where `e_max` is the largest excess among sources with an eligible subscription past its cooldown
and a receiver below the target range in the same pool.
Both half-excess settings are positive, finite numbers. With the defaults, an
excess of 150 percentage points gives probability 0.25 and a budget of 151.
Probability depends only on the source's own pool. Both excesses are measured relative to the average of their pool,
independently of whether the metric is CPU or network load. A subscription
must remain on its current server for at least `rebalance_interval` before a
load move. Poll and balancing intervals have up to 20% random delay to spread
work across clients.

The default `rebalance_interval` is the greater of 30 seconds and `load_poll_interval`.
Intervals must be positive, `rebalance_interval >= load_poll_interval`, and
`load_max_age >= 2 * load_poll_interval`. The deviation must be finite and satisfy
`0 < target_load_deviation_percent < 100`. The start threshold must be finite
and at least the target. Equality disables the hysteresis gap. `release_timeout`
must be positive. Probability must be in `[0, 1]`.
The existing `REDIS_SUBSCRIPTIONS_REBALANCE_MIN_INTERVAL_SECONDS` dynamic setting
controls subscription count balancing, including in Sentinel and Redis Standalone.
Redis Cluster uses the static `rebalance_interval` for load-based migrations.
Configuration changes require restarting the service.

Initial placement uses the normal command routing. Migration subscribes to the
new server before unsubscribing from the old server and retains the old
subscription if the destination fails. Pub/Sub delivery semantics, including
possible overlap during migration, still apply.

`subscription_balancing.metrics_level` controls the metrics exported per subscription group.
In Redis Cluster, the default `basic` exports one counter, `redis-pubsub.balancing.completed`, starting at zero.
It counts load migrations when the destination acknowledges the subscription.
Topology recovery and master repairs do not affect the migration counters.
Use `full` for all 19 time series during a rollout, or `"off"` to disable their
export. In Sentinel and Redis Standalone, `full` exports only the load monitoring metrics listed below.
The other levels export no balancing metrics in these topologies. With strategy
`none`, the group exports no balancing metrics at any level.

Full statistics include `balancing.attempts`, `balancing.completed`,
`balancing.errors`, and `balancing.skipped` with a `reason` label.
The skip reasons describe which condition prevented a move.

- `inactive` covers idle pools below the start threshold and the cycle that ends a timed-out session.
- `missing_load` means at least one node lacks a valid sample.
- `low_load` means the maximum load in the pool is below `min_load`.
- `no_migration_pair` means an active pool lacks a source or destination outside the target range.
- `probability` counts individual subscriptions skipped by the probability check.

Empty pools and idle pools with only one node normally do not contribute to the
skip counters. If an active session times out after its pool becomes empty,
the client still increments `balancing.skipped{reason=inactive}`.

`balancing.active-pools` reports the current session count,
`balancing.sessions-started` counts session starts, and
`balancing.sessions-stopped{reason=target|timeout}` counts session stops.
Load monitoring aggregates metrics per subscription group. These include `balancing.nodes.total`,
`balancing.nodes.valid`, `balancing.poll-errors`, and `balancing.load` metrics
`min`, `max`, `average`, and `max-age-seconds`. The `min`, `max`, and
`average` load values use fresh samples from available nodes. When no such
samples exist, those three values and `nodes.valid` are zero.
`max-age-seconds` includes stale samples.
The polling error counter is cumulative, including errors from departed nodes.
These metrics are present only for load strategies and have no per-node labels,
so their number and snapshot size do not grow with the cluster size.

To choose migration thresholds, use per-node Redis monitoring graphs for the selected metric (main-thread CPU usage or
outgoing traffic). For each pool of nodes that can host a subscription, compare each node's load
with the mean for that pool. At a stable placement, look for the largest percentage deviation
above or below the mean. The client metrics above aggregate all pools in the subscription group.

A single high-traffic subscription can account for a large share of a node's load. For example,
ten subscriptions with equal traffic on three otherwise idle nodes are closest to balance at
`4 / 3 / 3`. The busiest node is still 20% above the mean, and moving one subscription to a quieter
node just changes which node is busiest. Choose a `target_load_deviation_percent` that this placement
can reach. Set `deviation_threshold_percent` above the largest deviation you normally see there.

----------

@htmlonly <div class="bottom-nav"> @endhtmlonly
⇦ @ref scripts/docs/en/userver/mongodb.md | @ref scripts/docs/en/userver/clickhouse/driver.md ⇨
@htmlonly </div> @endhtmlonly
