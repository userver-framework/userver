#pragma once

#include <userver/utest/utest.hpp>

#include <userver/storages/redis/transaction.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis {

/// @brief Base class for mocking individual commands in a Redis transaction.
class MockTransactionImplBase {
public:
    /// The result to report when the mock EXEC request is retrieved.
    enum class ExecResult {
        kExecuted,  ///< Execute the mocked subcommands.
        kAborted,   ///< Report a transaction abort.
    };

    virtual ~MockTransactionImplBase() = default;

    // redis commands:

    /// Selects the result reported when the mock EXEC request is retrieved.
    /// @returns @ref ExecResult::kExecuted to execute mocked subcommands, or @ref ExecResult::kAborted to make the EXEC
    /// request and subcommand requests throw @ref TransactionAbortedException.
    /// The default implementation returns @ref ExecResult::kExecuted for empty options and terminates the process
    /// otherwise.
    /// Override this method to mock conditional transactions.
    virtual ExecResult Exec(ExecOptions options);

    virtual RequestAppend Append(std::string key, std::string value);

    virtual RequestBitop Bitop(BitOperation op, std::string dest_key, std::vector<std::string> src_keys);
    virtual RequestDbsize Dbsize(size_t shard);

    virtual RequestDecr Decr(std::string key);

    virtual RequestDel Del(std::string key);

    virtual RequestDel Del(std::vector<std::string> keys);

    virtual RequestUnlink Unlink(std::string key);

    virtual RequestUnlink Unlink(std::vector<std::string> keys);

    virtual RequestExists Exists(std::string key);

    virtual RequestExists Exists(std::vector<std::string> keys);

    virtual RequestExpire Expire(std::string key, std::chrono::seconds ttl);

    virtual RequestExpire Expire(std::string key, std::chrono::seconds ttl, ExpireOptions options);

    virtual RequestGeoadd Geoadd(std::string key, GeoaddArg point_member);

    virtual RequestGeoadd Geoadd(std::string key, std::vector<GeoaddArg> point_members);

    virtual RequestGeopos Geopos(std::string key, std::vector<std::string> members);

    virtual RequestGeoradius Georadius(
        std::string key,
        Longitude lon,
        Latitude lat,
        double radius,
        const GeoradiusOptions& georadius_options
    );

    virtual RequestGeosearch Geosearch(
        std::string key,
        std::string member,
        double radius,
        const GeosearchOptions& geosearch_options
    );

    virtual RequestGeosearch Geosearch(
        std::string key,
        std::string member,
        BoxWidth width,
        BoxHeight height,
        const GeosearchOptions& geosearch_options
    );

    virtual RequestGeosearch Geosearch(
        std::string key,
        Longitude lon,
        Latitude lat,
        double radius,
        const GeosearchOptions& geosearch_options
    );

    virtual RequestGeosearch Geosearch(
        std::string key,
        Longitude lon,
        Latitude lat,
        BoxWidth width,
        BoxHeight height,
        const GeosearchOptions& geosearch_options
    );

    virtual RequestGet Get(std::string key);

    virtual RequestGetdel Getdel(std::string key);

    virtual RequestGetset Getset(std::string key, std::string value);

    virtual RequestHdel Hdel(std::string key, std::string field);

    virtual RequestHdel Hdel(std::string key, std::vector<std::string> fields);

    virtual RequestHexists Hexists(std::string key, std::string field);

    virtual RequestHget Hget(std::string key, std::string field);

    virtual RequestHgetall Hgetall(std::string key);

    virtual RequestHincrby Hincrby(std::string key, std::string field, int64_t increment);

    virtual RequestHincrbyfloat Hincrbyfloat(std::string key, std::string field, double increment);

    virtual RequestHkeys Hkeys(std::string key);

    virtual RequestHlen Hlen(std::string key);

    virtual RequestHmget Hmget(std::string key, std::vector<std::string> fields);

    virtual RequestHmset Hmset(std::string key, std::vector<std::pair<std::string, std::string>> field_values);

    virtual RequestHset Hset(std::string key, std::string field, std::string value);

    virtual RequestHsetnx Hsetnx(std::string key, std::string field, std::string value);

    virtual RequestHvals Hvals(std::string key);

    virtual RequestIncr Incr(std::string key);

    virtual RequestKeys Keys(std::string keys_pattern, size_t shard);

    virtual RequestLindex Lindex(std::string key, int64_t index);

    virtual RequestLlen Llen(std::string key);

    virtual RequestLpop Lpop(std::string key);

    virtual RequestLpush Lpush(std::string key, std::string value);

    virtual RequestLpush Lpush(std::string key, std::vector<std::string> values);

    virtual RequestLpushx Lpushx(std::string key, std::string element);

    virtual RequestLrange Lrange(std::string key, int64_t start, int64_t stop);

    virtual RequestLrem Lrem(std::string key, int64_t count, std::string element);

    virtual RequestLtrim Ltrim(std::string key, int64_t start, int64_t stop);

    virtual RequestMget Mget(std::vector<std::string> keys);

    virtual RequestMset Mset(std::vector<std::pair<std::string, std::string>> key_values);

    virtual RequestMsetex Msetex(std::vector<std::pair<std::string, std::string>> key_values);

    virtual RequestMsetex Msetex(std::vector<std::pair<std::string, std::string>> key_values, MsetexOptions options);

    virtual RequestPersist Persist(std::string key);

    virtual RequestPexpire Pexpire(std::string key, std::chrono::milliseconds ttl);

    virtual RequestPing Ping(size_t shard);

    virtual RequestPingMessage PingMessage(size_t shard, std::string message);

    virtual RequestRename Rename(std::string key, std::string new_key);

    virtual RequestRpop Rpop(std::string key);

    virtual RequestRpush Rpush(std::string key, std::string value);

    virtual RequestRpush Rpush(std::string key, std::vector<std::string> values);

    virtual RequestRpushx Rpushx(std::string key, std::string element);

    virtual RequestSadd Sadd(std::string key, std::string member);

    virtual RequestSadd Sadd(std::string key, std::vector<std::string> members);

    virtual RequestScard Scard(std::string key);

    virtual RequestSet Set(std::string key, std::string value);

    virtual RequestSet Set(std::string key, std::string value, std::chrono::milliseconds ttl);

    virtual RequestSetIfExist SetIfExist(std::string key, std::string value);

    virtual RequestSetIfExist SetIfExist(std::string key, std::string value, std::chrono::milliseconds ttl);

    virtual RequestSetIfNotExist SetIfNotExist(std::string key, std::string value);

    virtual RequestSetIfNotExist SetIfNotExist(std::string key, std::string value, std::chrono::milliseconds ttl);

    virtual RequestSetIfNotExistOrGet SetIfNotExistOrGet(std::string key, std::string value);

    virtual RequestSetIfNotExistOrGet SetIfNotExistOrGet(
        std::string key,
        std::string value,
        std::chrono::milliseconds ttl
    );

    virtual RequestSetex Setex(std::string key, std::chrono::seconds seconds, std::string value);

    virtual RequestSetAndGetPrevious SetAndGetPrevious(
        std::string key,
        std::string value,
        std::chrono::milliseconds ttl
    );

    virtual RequestSismember Sismember(std::string key, std::string member);

    virtual RequestSmembers Smembers(std::string key);

    virtual RequestSrandmember Srandmember(std::string key);

    virtual RequestSrandmembers Srandmembers(std::string key, int64_t count);

    virtual RequestSrem Srem(std::string key, std::string member);

    virtual RequestSrem Srem(std::string key, std::vector<std::string> members);

    virtual RequestStrlen Strlen(std::string key);

    virtual RequestTime Time(size_t shard);

    virtual RequestTtl Ttl(std::string key);

    virtual RequestType Type(std::string key);

    virtual RequestZadd Zadd(std::string key, double score, std::string member);

    virtual RequestZadd Zadd(std::string key, double score, std::string member, const ZaddOptions& options);

    virtual RequestZadd Zadd(std::string key, std::vector<std::pair<double, std::string>> scored_members);

    virtual RequestZadd Zadd(
        std::string key,
        std::vector<std::pair<double, std::string>> scored_members,
        const ZaddOptions& options
    );

    virtual RequestZaddIncr ZaddIncr(std::string key, double score, std::string member);

    virtual RequestZaddIncrExisting ZaddIncrExisting(std::string key, double score, std::string member);

    virtual RequestZcard Zcard(std::string key);

    virtual RequestZcount Zcount(std::string key, double min, double max);

    virtual RequestZrange Zrange(std::string key, int64_t start, int64_t stop);

    virtual RequestZrangeWithScores ZrangeWithScores(std::string key, int64_t start, int64_t stop);

    virtual RequestZrangebyscore Zrangebyscore(std::string key, double min, double max);

    virtual RequestZrangebyscore Zrangebyscore(std::string key, std::string min, std::string max);

    virtual RequestZrangebyscore Zrangebyscore(
        std::string key,
        double min,
        double max,
        const RangeOptions& range_options
    );

    virtual RequestZrangebyscore Zrangebyscore(
        std::string key,
        std::string min,
        std::string max,
        const RangeOptions& range_options
    );

    virtual RequestZrangebyscoreWithScores ZrangebyscoreWithScores(std::string key, double min, double max);

    virtual RequestZrangebyscoreWithScores ZrangebyscoreWithScores(std::string key, std::string min, std::string max);

    virtual RequestZrangebyscoreWithScores ZrangebyscoreWithScores(
        std::string key,
        double min,
        double max,
        const RangeOptions& range_options
    );

    virtual RequestZrangebyscoreWithScores ZrangebyscoreWithScores(
        std::string key,
        std::string min,
        std::string max,
        const RangeOptions& range_options
    );

    virtual RequestZrem Zrem(std::string key, std::string member);

    virtual RequestZrem Zrem(std::string key, std::vector<std::string> members);

    virtual RequestZremrangebyrank Zremrangebyrank(std::string key, int64_t start, int64_t stop);

    virtual RequestZremrangebyscore Zremrangebyscore(std::string key, double min, double max);

    virtual RequestZremrangebyscore Zremrangebyscore(std::string key, std::string min, std::string max);

    virtual RequestZscore Zscore(std::string key, std::string member);

    virtual RequestHexpire Hexpire(std::string key, std::chrono::seconds ttl, std::vector<std::string> fields);

    virtual RequestHexpire Hexpire(
        std::string key,
        std::chrono::seconds ttl,
        ExpireOptions options,
        std::vector<std::string> fields
    );

    virtual RequestHexpire Hpexpire(std::string key, std::chrono::milliseconds ttl, std::vector<std::string> fields);

    virtual RequestHexpire Hpexpire(
        std::string key,
        std::chrono::milliseconds ttl,
        ExpireOptions options,
        std::vector<std::string> fields
    );

    virtual RequestHexpire Hexpireat(
        std::string key,
        std::chrono::system_clock::time_point deadline,
        std::vector<std::string> fields
    );

    virtual RequestHexpire Hexpireat(
        std::string key,
        std::chrono::system_clock::time_point deadline,
        ExpireOptions options,
        std::vector<std::string> fields
    );

    virtual RequestHexpire Hpexpireat(
        std::string key,
        std::chrono::system_clock::time_point deadline,
        std::vector<std::string> fields
    );

    virtual RequestHexpire Hpexpireat(
        std::string key,
        std::chrono::system_clock::time_point deadline,
        ExpireOptions options,
        std::vector<std::string> fields
    );

    virtual RequestHexpiretime Hexpiretime(std::string key, std::vector<std::string> fields);

    virtual RequestHpexpiretime Hpexpiretime(std::string key, std::vector<std::string> fields);

    virtual RequestHttl Httl(std::string key, std::vector<std::string> fields);

    virtual RequestHpttl Hpttl(std::string key, std::vector<std::string> fields);

    virtual RequestHpersist Hpersist(std::string key, std::vector<std::string> fields);

    virtual RequestHgetex Hgetex(std::string key, std::vector<std::string> fields);

    virtual RequestHgetex Hgetex(std::string key, HgetexOptions options, std::vector<std::string> fields);

    virtual RequestHsetex Hsetex(std::string key, std::vector<HsetexFieldValue> field_values);

    virtual RequestHsetex Hsetex(std::string key, HsetexOptions options, std::vector<HsetexFieldValue> field_values);

    virtual RequestJsonSet JsonSet(std::string key, std::string path, formats::json::Value value);

    virtual RequestJsonSetIfNotExist JsonSetIfNotExist(std::string key, std::string path, formats::json::Value value);

    virtual RequestJsonSetIfExist JsonSetIfExist(std::string key, std::string path, formats::json::Value value);

    virtual RequestJsonGet JsonGet(std::string key);

    virtual RequestJsonGet JsonGet(std::string key, std::string path);

    virtual RequestJsonGet JsonGet(std::string key, std::vector<std::string> paths);

    virtual RequestJsonMget JsonMget(std::vector<std::string> keys, std::string path);

    virtual RequestJsonMset JsonMset(std::vector<JsonKeyPathValue> key_path_values);

    virtual RequestGenericCommon GenericCommon(std::string command, std::vector<std::string> args, size_t key_index);

    // end of redis commands
};

}  // namespace storages::redis

USERVER_NAMESPACE_END
