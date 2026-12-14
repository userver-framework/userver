#include <userver/formats/json/masking.hpp>

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rapidjson/memorystream.h>
#include <rapidjson/reader.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <boost/container/small_vector.hpp>

#include <userver/formats/json/serialize.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/impl/transparent_hash.hpp>
#include <userver/utils/text_light.hpp>

USERVER_NAMESPACE_BEGIN

namespace formats::json {
namespace {

constexpr char kDefaultMaskingStub[] = "...";

struct Node final {
    utils::impl::TransparentMap<std::string, std::size_t> children;
    std::optional<std::size_t> wildcard;
    bool terminal{false};
};

enum class Action { kCopy, kTraverse, kMask };

enum class Container { kObject, kArray };

struct State final {
    const Node* node;
    Action action;
};

class BoundedWriter final {
public:
    struct Options final {
        std::size_t limit;
        std::string_view stub;
        std::string_view object_stub;
        std::string_view array_stub;
    };

    BoundedWriter(rapidjson::StringBuffer& output, Options options)
        : output_(output),
          writer_(output),
          options_(options)
    {}

    bool Null() { return writer_.Null() && !IsLimitReached(); }
    bool Bool(bool value) { return writer_.Bool(value) && !IsLimitReached(); }
    bool String(const char* value, rapidjson::SizeType length, bool) {
        return writer_.String(value, GetStringLengthForBudget(value, length)) && !IsLimitReached();
    }
    bool Key(const char* value, rapidjson::SizeType length, bool) {
        return writer_.Key(value, GetStringLengthForBudget(value, length)) && !IsLimitReached();
    }
    bool RawNumber(const char* value, rapidjson::SizeType length, bool) {
        const auto size = static_cast<rapidjson::SizeType>(std::min<std::size_t>(length, RemainingBytes()));
        return writer_.RawValue(value, size, rapidjson::kNumberType) && !IsLimitReached();
    }
    bool StartObject() { return writer_.StartObject() && !IsLimitReached(); }
    bool StartArray() { return writer_.StartArray() && !IsLimitReached(); }
    bool EndObject(rapidjson::SizeType) { return writer_.EndObject() && !IsLimitReached(); }
    bool EndArray(rapidjson::SizeType) { return writer_.EndArray() && !IsLimitReached(); }

    bool Masked(std::optional<Container> kind) {
        auto stub = options_.stub;
        if (kind) {
            switch (*kind) {
                case Container::kObject:
                    stub = options_.object_stub;
                    break;
                case Container::kArray:
                    stub = options_.array_stub;
                    break;
            }
        }

        const auto* data = stub.empty() ? "" : stub.data();
        return writer_.String(data, GetStringLengthForBudget(data, stub.size())) && !IsLimitReached();
    }

    bool IsLimitReached() const { return output_.GetSize() >= options_.limit; }

private:
    std::size_t RemainingBytes() const { return options_.limit - std::min(options_.limit, output_.GetSize()); }

    rapidjson::SizeType GetStringLengthForBudget(const char* value, std::size_t length) const {
        const auto remaining = RemainingBytes();
        if (length <= remaining) {
            return static_cast<rapidjson::SizeType>(length);
        }

        auto prefix = std::string_view{value, remaining};
        utils::text::utf8::TrimViewTruncatedEnding(prefix);
        const auto prefix_length =
            prefix.size() == remaining
                ? remaining
                : prefix.size() + utils::text::utf8::CodePointLengthByFirstByte(value[prefix.size()]);
        return static_cast<rapidjson::SizeType>(prefix_length);
    }

    rapidjson::StringBuffer& output_;
    rapidjson::Writer<rapidjson::StringBuffer> writer_;
    const Options options_;
};

template <typename Output>
class MaskingHandler final : public rapidjson::BaseReaderHandler<rapidjson::UTF8<>, MaskingHandler<Output>> {
public:
    MaskingHandler(const std::vector<Node>& nodes, MaskingListMode mode, Output& output)
        : nodes_(nodes),
          mode_(mode),
          output_(output),
          pending_(Select(&nodes.front()))
    {}

    bool Null() {
        return Scalar([this] { return output_.Null(); });
    }
    bool Bool(bool value) {
        return Scalar([this, value] { return output_.Bool(value); });
    }
    bool String(const char* value, rapidjson::SizeType length, bool copy) {
        return Scalar([this, value, length, copy] { return output_.String(value, length, copy); });
    }
    bool RawNumber(const char* value, rapidjson::SizeType length, bool copy) {
        return Scalar([this, value, length, copy] { return output_.RawNumber(value, length, copy); });
    }

    // Forward the original kind even when this policy masks the same value again.
    bool Masked(std::optional<Container> kind) { return IsInsideMaskedContainer() || output_.Masked(kind); }

    bool Key(const char* value, rapidjson::SizeType length, bool copy) {
        const auto state = stack_.back().state;
        if (state.action == Action::kMask) {
            return true;
        }

        if (!output_.Key(value, length, copy)) {
            return false;
        }

        if (state.action == Action::kCopy) {
            pending_ = state;
        } else {
            const auto found = state.node->children.find(std::string_view{value, length});
            const auto
                child = found != state.node->children.end() ? std::optional{found->second} : state.node->wildcard;
            pending_ = Select(child ? &nodes_[*child] : nullptr);
        }

        return true;
    }

    bool StartObject() { return StartContainer(Container::kObject); }

    bool StartArray() { return StartContainer(Container::kArray); }

    bool EndObject(rapidjson::SizeType count) { return EndContainer(Container::kObject, count); }

    bool EndArray(rapidjson::SizeType count) { return EndContainer(Container::kArray, count); }

private:
    struct Frame final {
        State state;
        Container kind;
    };

    State Select(const Node* node) const {
        if (node && !node->terminal && node->children.empty() && !node->wildcard) {
            node = nullptr;
        }

        if (node && !node->terminal) {
            return {node, Action::kTraverse};
        }

        const bool selected = node && node->terminal;
        const bool mask = mode_ == MaskingListMode::kBlacklist ? selected : !selected;
        return {node, mask ? Action::kMask : Action::kCopy};
    }

    State Current() const {
        if (!stack_.empty() && (stack_.back().kind == Container::kArray || stack_.back().state.action == Action::kMask))
        {
            return stack_.back().state;
        }

        return pending_;
    }

    bool IsInsideMaskedContainer() const { return !stack_.empty() && stack_.back().state.action == Action::kMask; }

    template <typename Write>
    bool Scalar(Write write) {
        if (IsInsideMaskedContainer()) {
            return true;
        }

        const auto state = Current();
        if (state.action == Action::kMask ||
            (state.action == Action::kTraverse && mode_ == MaskingListMode::kWhitelist))
        {
            return output_.Masked(std::nullopt);
        }

        return write();
    }

    bool StartContainer(Container kind) {
        const bool is_array = kind == Container::kArray;
        if (stack_.size() >= kDepthParseLimit) {
            return false;
        }

        const auto state = Current();

        if (!IsInsideMaskedContainer()) {
            bool written = false;
            if (state.action == Action::kMask) {
                written = output_.Masked(kind);
            } else if (is_array) {
                written = output_.StartArray();
            } else {
                written = output_.StartObject();
            }

            if (!written) {
                return false;
            }
        }

        stack_.push_back({state, kind});
        return true;
    }

    bool EndContainer(Container kind, rapidjson::SizeType count) {
        const bool is_array = kind == Container::kArray;
        UASSERT(!stack_.empty());
        const auto state = stack_.back().state;
        stack_.pop_back();

        if (state.action != Action::kMask) {
            return is_array ? output_.EndArray(count) : output_.EndObject(count);
        }

        return true;
    }

    const std::vector<Node>& nodes_;
    const MaskingListMode mode_;
    Output& output_;
    State pending_;
    boost::container::small_vector<Frame, 16> stack_;
};

}  // namespace

struct MaskingRules::Impl final {
    std::vector<Node> nodes{1};
    MaskingListMode mode;
    bool has_stub_override;
    std::string stub;
    std::string object_stub;
    std::string array_stub;

    Impl(const std::vector<MaskingPath>& paths, MaskingOptions options)
        : mode(options.mode),
          has_stub_override(options.stub.has_value()),
          stub(std::move(options.stub).value_or(kDefaultMaskingStub))
    {
        if (!utils::text::IsUtf8(stub)) {
            throw std::invalid_argument("JSON masking placeholder is not valid UTF-8");
        }

        object_stub = fmt::format("{{{}}}", stub);
        array_stub = fmt::format("[{}]", stub);

        for (const auto& path : paths) {
            std::size_t index = 0;
            for (const auto& segment : path) {
                if (nodes[index].terminal) {
                    break;
                }
                std::optional<std::size_t> child;
                if (segment == "*") {
                    child = nodes[index].wildcard;
                    if (!child) {
                        nodes[index].wildcard = child = nodes.size();
                    }
                } else {
                    child = nodes[index].children.try_emplace(segment, nodes.size()).first->second;
                }
                if (*child == nodes.size()) {
                    nodes.emplace_back();
                }
                index = *child;
            }
            nodes[index].terminal = true;
        }
    }

    static MaskedJson Mask(
        std::string_view input,
        const Impl* first_rules,
        const Impl& last_rules,
        const Impl& stub_source,
        std::size_t log_limit
    );
};

MaskingRules::MaskingRules(const std::vector<MaskingPath>& paths, MaskingOptions options)
    : impl_(std::make_shared<const Impl>(paths, std::move(options)))
{}

MaskedJson MaskingRules::Impl::Mask(
    std::string_view input,
    const Impl* first_rules,
    const Impl& last_rules,
    const Impl& stub_source,
    std::size_t log_limit
) {
    if (log_limit == 0) {
        return {{}, MaskingStatus::kLimitReached};
    }

    rapidjson::StringBuffer output;
    BoundedWriter writer{
        output,
        {.limit = log_limit,
         .stub = stub_source.stub,
         .object_stub = stub_source.object_stub,
         .array_stub = stub_source.array_stub}
    };
    MaskingHandler last_handler{last_rules.nodes, last_rules.mode, writer};
    rapidjson::MemoryStream stream(input.data(), input.size());
    rapidjson::Reader reader;
    constexpr auto kFlags =
        rapidjson::kParseIterativeFlag | rapidjson::kParseValidateEncodingFlag | rapidjson::kParseNumbersAsStringsFlag;

    auto parse = [first_rules, &last_handler, &reader, &stream] {
        if (first_rules) {
            MaskingHandler first_handler{first_rules->nodes, first_rules->mode, last_handler};
            return reader.Parse<kFlags>(stream, first_handler);
        }
        return reader.Parse<kFlags>(stream, last_handler);
    };
    const auto parsed = parse();
    auto status = MaskingStatus::kSuccess;
    if (!parsed) {
        status =
            writer.IsLimitReached() && reader.GetParseErrorCode() == rapidjson::kParseErrorTermination
                ? MaskingStatus::kLimitReached
                : MaskingStatus::kParseError;
    } else if (stream.Tell() != input.size()) {
        status = MaskingStatus::kParseError;
    }

    MaskedJson result{std::string{output.GetString(), std::min(output.GetSize(), log_limit)}, status};
    if (result.status != MaskingStatus::kSuccess) {
        utils::text::utf8::TrimTruncatedEnding(result.text);
    }

    return result;
}

MaskedJson MaskJson(std::string_view input, const MaskingRules& rules, std::size_t log_limit) {
    return MaskingRules::Impl::Mask(input, nullptr, *rules.impl_, *rules.impl_, log_limit);
}

MaskedJson MaskJson(
    std::string_view input,
    const MaskingRules& rules,
    const MaskingRules& additional_rules,
    std::size_t log_limit
) {
    const auto& stub_source = additional_rules.impl_->has_stub_override ? *additional_rules.impl_ : *rules.impl_;
    if (rules.impl_->mode == MaskingListMode::kBlacklist && additional_rules.impl_->mode == MaskingListMode::kWhitelist)
    {
        return MaskingRules::Impl::Mask(input, additional_rules.impl_.get(), *rules.impl_, stub_source, log_limit);
    }
    return MaskingRules::Impl::Mask(input, rules.impl_.get(), *additional_rules.impl_, stub_source, log_limit);
}

}  // namespace formats::json

USERVER_NAMESPACE_END
