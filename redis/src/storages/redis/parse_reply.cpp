#include <userver/storages/redis/parse_reply.hpp>

#include <userver/formats/json/serialize.hpp>
#include <userver/formats/json/value.hpp>
#include <userver/storages/redis/reply.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/from_string.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::redis {
namespace {

const std::string kOk{"OK"};
const std::string kPong{"PONG"};

std::string ExtractStringElem(
    ReplyData& array_data,
    ReplyData& elem,
    size_t elem_idx,
    const std::string& request_description
) {
    if (!elem.IsString()) {
        throw ParseReplyException(
            "Unexpected redis reply type to '" + request_description + "' request: " + "array[" +
            std::to_string(elem_idx) + "]: expected " + ReplyData::TypeToString(ReplyData::Type::kString) +
            ", got type=" + elem.GetTypeString() + " elem=" + elem.ToDebugString() +
            " array=" + array_data.ToDebugString()
        );
    }
    return std::move(elem.GetString());
}

ReplyData::MovableKeyValues GetKeyValues(ReplyData& array_data, const std::string& request_description) {
    try {
        return array_data.GetMovableKeyValues();
    } catch (const std::exception& ex) {
        throw ParseReplyException("Can't parse response to '" + request_description + "' request: " + ex.what());
    }
}

Point ParsePointArray(const redis::ReplyData& elem, const std::string& request_description) {
    const auto& array = elem.GetArray();
    const size_t size = array.size();
    if (size != 2) {
        throw ParseReplyException(
            "Unexpected reply to '" + request_description + "'. Expected 2 elements in array, got " +
            std::to_string(size)
        );
    }
    if (!array[0].IsString() || !array[1].IsString()) {
        throw ParseReplyException(
            "Unexpected reply to '" + request_description + "'. Expected 2 elements of type: [" +
            ReplyData::TypeToString(ReplyData::Type::kString) + "," +
            ReplyData::TypeToString(ReplyData::Type::kString) + "], got: " + elem.ToDebugString()
        );
    }
    const auto parse_coordinate = [&](const std::string& value) {
        const auto parsed = utils::FromStringNoThrow<double>(value);
        if (!parsed) {
            throw ParseReplyException(utils::StrCat(
                "Unexpected reply to '",
                request_description,
                "'. Parse sub_elements ",
                elem.ToDebugString(),
                " made error converting '",
                value,
                "': ",
                utils::ToString(parsed.error())
            ));
        }
        return *parsed;
    };
    return {parse_coordinate(array[0].GetString()), parse_coordinate(array[1].GetString())};
}

}  // namespace

namespace impl {

ReplyData&& ExtractData(ReplyPtr& reply) { return std::move(reply->data); }

bool IsNil(const ReplyData& reply_data) { return reply_data.IsNil(); }

void ExpectIsOk(const ReplyPtr& reply, const std::string& request_description) {
    reply->ExpectIsOk(request_description);
}

void ExpectArray(const ReplyData& reply_data, const std::string& request_description) {
    reply_data.ExpectArray(request_description);
}

const std::string& RequestDescription(const ReplyPtr& reply, const std::string& request_description) {
    return reply->GetRequestDescription(request_description);
}

}  // namespace impl

std::vector<std::string>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<std::string>>) {
    auto& array = array_data.GetArray();
    std::vector<std::string> result;
    result.reserve(array.size());

    for (size_t elem_idx = 0; elem_idx < array.size(); ++elem_idx) {
        result.emplace_back(ExtractStringElem(array_data, array[elem_idx], elem_idx, request_description));
    }
    return result;
}

std::vector<int64_t>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<int64_t>>) {
    const auto& array = array_data.GetArray();
    std::vector<int64_t> result;
    result.reserve(array.size());

    for (size_t elem_idx = 0; elem_idx < array.size(); ++elem_idx) {
        const auto& elem = array[elem_idx];
        if (!elem.IsInt()) {
            throw ParseReplyException(
                "Unexpected redis reply type to '" + request_description + "' request: " + "array[" +
                std::to_string(elem_idx) + "]: expected " + ReplyData::TypeToString(ReplyData::Type::kInteger) +
                ", got type=" + elem.GetTypeString() + " elem=" + elem.ToDebugString()
            );
        }
        result.emplace_back(elem.GetInt());
    }
    return result;
}

std::
    vector<std::optional<std::string>>
    ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<std::optional<std::string>>>) {
    auto& array = array_data.GetArray();
    std::vector<std::optional<std::string>> result;
    result.reserve(array.size());

    for (size_t elem_idx = 0; elem_idx < array.size(); ++elem_idx) {
        auto& elem = array[elem_idx];
        if (elem.IsNil()) {
            result.emplace_back(std::nullopt);
            continue;
        }
        result.emplace_back(ExtractStringElem(array_data, elem, elem_idx, request_description));
    }
    return result;
}

std::vector<std::pair<std::string, std::string>>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<std::pair<std::string, std::string>>>) {
    auto key_values = GetKeyValues(array_data, request_description);

    std::vector<std::pair<std::string, std::string>> result;

    result.reserve(key_values.size());

    for (auto elem : key_values) {
        result.emplace_back(std::move(elem.Key()), std::move(elem.Value()));
    }
    return result;
}

std::vector<MemberScore>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<MemberScore>>) {
    auto key_values = GetKeyValues(array_data, request_description);

    std::vector<MemberScore> result;

    result.reserve(key_values.size());

    for (auto elem : key_values) {
        auto& member_elem = elem.Key();
        const auto& score_elem = elem.Value();
        const auto score = utils::FromStringNoThrow<double>(score_elem);
        if (!score) {
            throw ParseReplyException(utils::StrCat(
                "Can't parse response to '",
                request_description,
                "' request: can't parse score from '",
                score_elem,
                "' array=",
                array_data.ToDebugString(),
                ": ",
                utils::ToString(score.error())
            ));
        }

        result.emplace_back(std::move(member_elem), *score);
    }
    return result;
}

std::vector<GeoPoint> ParseReplyDataArray(ReplyData&& array_data, [[maybe_unused]] const std::string& request_description, To<std::vector<GeoPoint>>) {
    auto& array = array_data.GetArray();
    std::vector<GeoPoint> result;
    result.reserve(array.size());

    for (auto& elem : array) {
        GeoPoint geo_point;
        if (elem.IsString()) {
            geo_point.member = std::move(elem.GetString());
        } else if (elem.IsArray()) {
            auto& additional_infos = elem.GetArray();
            if (additional_infos.empty()) {
                throw ParseReplyException(
                    "Can't parse value from reply to '" + request_description + ", additional_info item is empty array"
                );
            }
            if (!additional_infos[0].IsString()) {
                throw ParseReplyException(
                    "Can't parse value from reply to '" + request_description + "', expected " +
                    ReplyData::TypeToString(ReplyData::Type::kString) +
                    " as the first additional_info element, got type: " + additional_infos[0].GetTypeString() +
                    " elem=" + additional_infos[0].ToDebugString()
                );
            }
            geo_point.member = std::move(additional_infos[0].GetString());

            for (size_t i = 1; i < additional_infos.size(); ++i) {
                const auto& sub_elem = additional_infos[i];
                if (sub_elem.IsInt()) {
                    geo_point.hash = sub_elem.GetInt();
                } else if (sub_elem.IsString()) {
                    const auto& value = sub_elem.GetString();
                    const auto parsed = utils::FromStringNoThrow<double>(value);
                    if (!parsed) {
                        throw ParseReplyException(utils::StrCat(
                            "Unexpected reply to '",
                            request_description,
                            "'. Parse sub_elem '",
                            sub_elem.ToDebugString(),
                            "' made error: ",
                            utils::ToString(parsed.error())
                        ));
                    }
                    geo_point.dist = *parsed;
                } else if (sub_elem.IsArray()) {
                    geo_point.point = ParsePointArray(sub_elem, request_description);
                } else {
                    throw ParseReplyException(
                        "Can't parse value from reply to '" + request_description + ", expected subarray types: [" +
                        ReplyData::TypeToString(ReplyData::Type::kString) + "," +
                        ReplyData::TypeToString(ReplyData::Type::kInteger) + "," +
                        ReplyData::TypeToString(ReplyData::Type::kArray) + "," +
                        "], got type: " + sub_elem.GetTypeString() + " elem=" + sub_elem.ToDebugString()
                    );
                }
            }
        } else {
            throw ParseReplyException(
                "Can't parse value from reply to '" + request_description + "', expected one of [" +
                ReplyData::TypeToString(ReplyData::Type::kString) + ", " +
                ReplyData::TypeToString(ReplyData::Type::kArray) + "], got type: " + elem.GetTypeString() +
                " elem: " + elem.ToDebugString()
            );
        }
        result.push_back(std::move(geo_point));
    }
    return result;
}

std::
    vector<std::optional<Point>>
    ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<std::optional<Point>>>) {
    auto&& array = std::move(array_data).GetArray();
    std::vector<std::optional<Point>> result;
    result.reserve(array.size());

    for (auto&& elem : array) {
        if (elem.IsNil()) {
            result.emplace_back(std::nullopt);
            continue;
        }
        result.emplace_back(ParsePointArray(std::move(elem), request_description));
    }
    return result;
}

std::string Parse(ReplyData&& reply_data, const std::string& request_description, To<std::string>) {
    reply_data.ExpectString(request_description);
    return std::move(reply_data.GetString());
}

double Parse(ReplyData&& reply_data, const std::string& request_description, To<double>) {
    reply_data.ExpectString(request_description);
    const auto& value = reply_data.GetString();
    const auto parsed = utils::FromStringNoThrow<double>(value);
    if (!parsed) {
        throw ParseReplyException(utils::StrCat(
            "Can't parse value from reply to '",
            request_description,
            "' request (",
            reply_data.ToDebugString(),
            "): ",
            utils::ToString(parsed.error())
        ));
    }
    return *parsed;
}

size_t Parse(ReplyData&& reply_data, const std::string& request_description, To<size_t>) {
    reply_data.ExpectInt(request_description);
    return reply_data.GetInt();
}

bool Parse(ReplyData&& reply_data, const std::string& request_description, To<size_t, bool>) {
    reply_data.ExpectInt(request_description);
    return !!reply_data.GetInt();
}

int64_t Parse(ReplyData&& reply_data, const std::string& request_description, To<int64_t>) {
    reply_data.ExpectInt(request_description);
    return reply_data.GetInt();
}

std::chrono::system_clock::time_point
Parse(ReplyData&& reply_data, const std::string& request_description, To<std::chrono::system_clock::time_point>) {
    reply_data.ExpectArray(request_description);
    auto&& result = reply_data.GetArray();
    if (result.size() != 2) {
        throw ParseReplyException(
            "Unexpected reply to '" + request_description + "'. Expected 2 elements in array, got " +
            std::to_string(result.size())
        );
    }
    for (auto&& i : result) {
        i.ExpectString(request_description);
    }
    return std::chrono::system_clock::time_point(
        std::chrono::seconds(utils::FromString<int64_t>(result[0].GetString())) +
        std::chrono::microseconds(utils::FromString<int64_t>(result[1].GetString()))
    );
}

HsetReply Parse(ReplyData&& reply_data, const std::string& request_description, To<HsetReply>) {
    reply_data.ExpectInt(request_description);
    auto result = reply_data.GetInt();
    if (result < 0 || result > 1) {
        throw ParseReplyException(
            "Unexpected reply to '" + request_description + "' request: " + std::to_string(result)
        );
    }
    return result ? HsetReply::kCreated : HsetReply::kUpdated;
}

PersistReply Parse(ReplyData&& reply_data, const std::string& request_description, To<PersistReply>) {
    reply_data.ExpectInt(request_description);
    auto value = reply_data.GetInt();
    switch (value) {
        case 0:
            return PersistReply::kKeyOrTimeoutNotFound;
        case 1:
            return PersistReply::kTimeoutRemoved;
        default:
            throw ParseReplyException(
                "Unexpected reply to '" + request_description + "' request: " + std::to_string(value)
            );
    }
}

HexpireReply Parse(ReplyData&& reply_data, const std::string& request_description, To<HexpireReply>) {
    reply_data.ExpectInt(request_description);
    const auto value = reply_data.GetInt();
    switch (value) {
        case -2:
            return HexpireReply::kFieldDoesNotExist;
        case 0:
            return HexpireReply::kConditionNotMet;
        case 1:
            return HexpireReply::kExpirationUpdated;
        case 2:
            return HexpireReply::kFieldDeleted;
        default:
            throw ParseReplyException(
                "Unexpected reply to '" + request_description + "' request: " + std::to_string(value)
            );
    }
}

HpersistReply Parse(ReplyData&& reply_data, const std::string& request_description, To<HpersistReply>) {
    reply_data.ExpectInt(request_description);
    const auto value = reply_data.GetInt();
    switch (value) {
        case -2:
            return HpersistReply::kFieldDoesNotExist;
        case -1:
            return HpersistReply::kFieldHasNoExpiration;
        case 1:
            return HpersistReply::kExpirationRemoved;
        default:
            throw ParseReplyException(
                "Unexpected reply to '" + request_description + "' request: " + std::to_string(value)
            );
    }
}

std::vector<HexpireReply>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<HexpireReply>>) {
    auto& array = array_data.GetArray();
    std::vector<HexpireReply> result;
    result.reserve(array.size());
    for (auto& elem : array) {
        result.emplace_back(Parse(std::move(elem), request_description, To<HexpireReply>{}));
    }
    return result;
}

std::vector<HpersistReply>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<HpersistReply>>) {
    auto& array = array_data.GetArray();
    std::vector<HpersistReply> result;
    result.reserve(array.size());
    for (auto& elem : array) {
        result.emplace_back(Parse(std::move(elem), request_description, To<HpersistReply>{}));
    }
    return result;
}

std::vector<TtlReply>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<TtlReply>>) {
    auto& array = array_data.GetArray();
    std::vector<TtlReply> result;
    result.reserve(array.size());
    for (auto& elem : array) {
        result.emplace_back(TtlReply::Parse(std::move(elem), request_description));
    }
    return result;
}

std::vector<PttlReply>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<PttlReply>>) {
    auto& array = array_data.GetArray();
    std::vector<PttlReply> result;
    result.reserve(array.size());
    for (auto& elem : array) {
        result.emplace_back(PttlReply::Parse(std::move(elem), request_description));
    }
    return result;
}

std::vector<HexpiretimeReply>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<HexpiretimeReply>>) {
    auto& array = array_data.GetArray();
    std::vector<HexpiretimeReply> result;
    result.reserve(array.size());
    for (auto& elem : array) {
        result.emplace_back(HexpiretimeReply::Parse(std::move(elem), request_description));
    }
    return result;
}

std::vector<HpexpiretimeReply>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<HpexpiretimeReply>>) {
    auto& array = array_data.GetArray();
    std::vector<HpexpiretimeReply> result;
    result.reserve(array.size());
    for (auto& elem : array) {
        result.emplace_back(HpexpiretimeReply::Parse(std::move(elem), request_description));
    }
    return result;
}

HsetexReply Parse(ReplyData&& reply_data, const std::string& request_description, To<HsetexReply>) {
    reply_data.ExpectInt(request_description);
    const auto value = reply_data.GetInt();
    switch (value) {
        case 0:
            return HsetexReply::kConditionNotMet;
        case 1:
            return HsetexReply::kFieldsSet;
        default:
            throw ParseReplyException(
                "Unexpected reply to '" + request_description + "' request: " + std::to_string(value)
            );
    }
}

MsetexReply Parse(ReplyData&& reply_data, const std::string& request_description, To<MsetexReply>) {
    reply_data.ExpectInt(request_description);
    const auto value = reply_data.GetInt();
    switch (value) {
        case 0:
            return MsetexReply::kConditionNotMet;
        case 1:
            return MsetexReply::kKeysSet;
        default:
            throw ParseReplyException(
                "Unexpected reply to '" + request_description + "' request: " + std::to_string(value)
            );
    }
}

KeyType Parse(ReplyData&& reply_data, const std::string& request_description, To<KeyType>) {
    reply_data.ExpectStatus(request_description);
    const auto& status = reply_data.GetStatus();
    try {
        return ParseKeyType(status);
    } catch (const std::exception& ex) {
        throw ParseReplyException("Unexpected redis reply to '" + request_description + "' request. " + ex.what());
    }
}

void Parse(ReplyData&& reply_data, const std::string& request_description, To<StatusOk, void>) {
    reply_data.ExpectStatusEqualTo(kOk, request_description);
}

bool Parse(ReplyData&& reply_data, const std::string& request_description, To<std::optional<StatusOk>, bool>) {
    if (reply_data.IsNil()) {
        return false;
    }
    reply_data.ExpectStatusEqualTo(kOk, request_description);
    return true;
}

void Parse(ReplyData&& reply_data, const std::string& request_description, To<StatusPong, void>) {
    reply_data.ExpectStatusEqualTo(kPong, request_description);
}

SetReply Parse(ReplyData&& reply_data, const std::string& request_description, To<SetReply>) {
    if (reply_data.IsNil()) {
        return SetReply::kNotSet;
    }
    reply_data.ExpectStatusEqualTo(kOk, request_description);
    return SetReply::kSet;
}

std::unordered_set<std::string>
Parse(ReplyData&& reply_data, const std::string& request_description, To<std::unordered_set<std::string>>) {
    reply_data.ExpectArray(request_description);

    auto& array = reply_data.GetArray();
    std::unordered_set<std::string> result;
    result.reserve(array.size());

    for (size_t elem_idx = 0; elem_idx < array.size(); ++elem_idx) {
        result.emplace(ExtractStringElem(reply_data, array[elem_idx], elem_idx, request_description));
    }
    return result;
}

std::unordered_map<std::string, std::string>
Parse(ReplyData&& reply_data, const std::string& request_description, To<std::unordered_map<std::string, std::string>>) {
    reply_data.ExpectArray(request_description);

    auto key_values = GetKeyValues(reply_data, request_description);

    std::unordered_map<std::string, std::string> result;

    result.reserve(key_values.size());

    for (auto elem : key_values) {
        result[std::move(elem.Key())] = std::move(elem.Value());
    }
    return result;
}

Point Parse(ReplyData&& reply_data, const std::string& request_description, To<Point>) {
    reply_data.ExpectArray(request_description);
    return ParsePointArray(reply_data, request_description);
}

ReplyData Parse(ReplyData&& reply_data, const std::string&, To<ReplyData>) { return std::move(reply_data); }

formats::json::Value Parse(ReplyData&& reply_data, const std::string& request_description, To<formats::json::Value>) {
    reply_data.ExpectString(request_description);
    try {
        return formats::json::FromString(reply_data.GetString());
    } catch (const std::exception& ex) {
        throw ParseReplyException(
            "Can't parse JSON value from reply to '" + request_description + "' request (" +
            reply_data.ToDebugString() + "): " + ex.what()
        );
    }
}

std::vector<std::optional<formats::json::Value>>
ParseReplyDataArray(ReplyData&& array_data, const std::string& request_description, To<std::vector<std::optional<formats::json::Value>>>) {
    auto& array = array_data.GetArray();
    std::vector<std::optional<formats::json::Value>> result;
    result.reserve(array.size());

    for (size_t elem_idx = 0; elem_idx < array.size(); ++elem_idx) {
        auto& elem = array[elem_idx];
        if (elem.IsNil()) {
            result.emplace_back(std::nullopt);
            continue;
        }
        if (!elem.IsString()) {
            throw ParseReplyException(
                "Unexpected redis reply type to '" + request_description + "' request: " + "array[" +
                std::to_string(elem_idx) + "]: expected " + ReplyData::TypeToString(ReplyData::Type::kString) +
                ", got type=" + elem.GetTypeString() + " elem=" + elem.ToDebugString()
            );
        }
        try {
            result.emplace_back(formats::json::FromString(elem.GetString()));
        } catch (const std::exception& ex) {
            throw ParseReplyException(
                "Can't parse JSON value from reply to '" + request_description + "' request, array[" +
                std::to_string(elem_idx) + "] (" + elem.ToDebugString() + "): " + ex.what()
            );
        }
    }
    return result;
}

}  // namespace storages::redis

USERVER_NAMESPACE_END
