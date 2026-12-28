#pragma once

#include <array>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include <userver/chaotic/object.hpp>
#include <userver/chaotic/primitive.hpp>
#include <userver/chaotic/sax_parser/primitive.hpp>
#include <userver/chaotic/sax_parser_join.hpp>
#include <userver/formats/json/parser/array_parser.hpp>
#include <userver/formats/json/parser/dummy_parser.hpp>
#include <userver/formats/json/parser/nullable_item_parser.hpp>
#include <userver/formats/json/parser/parser_json.hpp>
#include <userver/formats/json/value_builder.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/constexpr_indices.hpp>
#include <userver/utils/meta.hpp>
#include <userver/utils/overloaded.hpp>
#include <userver/utils/string_literal.hpp>
#include <userver/utils/trivial_map.hpp>

USERVER_NAMESPACE_BEGIN

namespace chaotic::sax::impl {

class UnknownSubscriber final : public formats::json::parser::Subscriber<formats::json::Value> {
public:
    void Reset();

    void SetKey(std::string_view key);

    void OnSend(formats::json::Value&& value) override;

    formats::json::Value ExtractValue();

private:
    formats::json::ValueBuilder builder_;
    std::string key_;
};

template <typename Mode>
struct FieldModeParser {
    using Type = Parser<typename Mode::Descriptor>;
};

// Handle null before the enum's string/integer parser rejects it.
// Required enum fields keep using the non-nullable parser.
template <typename Enum>
requires std::is_enum_v<Enum>
struct FieldModeParser<Optional<Primitive<Enum>>> {
    using ValueParser = Parser<Primitive<Enum>>;
    using NullableParser = formats::json::parser::NullableItemParser<std::optional<Enum>, ValueParser>;
    using Type = JoinedParser<NullableParser, ValueParser>;
};

template <typename Field>
using FieldSubscriber = formats::json::parser::SubscriberSinkOptional<TypeOfDescriptor<typename Field::Descriptor>>;

template <typename Unknown>
class UnknownFieldsParser {};

template <>
class UnknownFieldsParser<UnknownFields::Ignore> {
public:
    formats::json::parser::BaseParser& GetParser() { return dummy_parser_; }

    void Key(std::string_view, std::string_view) {}

    void Reset() {}

    template <typename T>
    void SetExtra(T&) {}

private:
    formats::json::parser::DummyParser dummy_parser_;
};

template <>
class UnknownFieldsParser<UnknownFields::Forbid> {
public:
    formats::json::parser::BaseParser& GetParser() { return dummy_parser_; }

    void Key(std::string_view key, std::string_view type) {
        throw formats::json::parser::InternalParseError(fmt::format("unknown field '{}' for type '{}'", key, type));
    }

    template <typename T>
    void SetExtra(T&) {}

    void Reset() {}

private:
    formats::json::parser::DummyParser dummy_parser_;
};

template <>
class UnknownFieldsParser<UnknownFields::StoreJson> {
public:
    UnknownFieldsParser()
    {
        unknown_parser_.Subscribe(unknown_subscriber_);
    }

    formats::json::parser::BaseParser& GetParser() { return unknown_parser_; }

    void Key(std::string_view key, std::string_view) { unknown_subscriber_.SetKey(key); }

    template <typename T>
    void SetExtra(T& s)
    {
        s.extra = unknown_subscriber_.ExtractValue();
    }

    void Reset() {
        unknown_parser_.Reset();
        unknown_subscriber_.Reset();
    }

private:
    formats::json::parser::JsonValueParser unknown_parser_;
    UnknownSubscriber unknown_subscriber_;
};

template <typename T>
class UnknownFieldsParser<UnknownFields::StoreTyped<T>>
    : private formats::json::parser::Subscriber<TypeOfDescriptor<T>> {
public:
    using ResultType = TypeOfDescriptor<T>;

    UnknownFieldsParser()
    {
        parser_.Subscribe(*this);
    }

    void Key(std::string_view key, std::string_view) {
        key_ = key;
        parser_.Reset();
    }

    formats::json::parser::BaseParser& GetParser() { return parser_.GetParser(); }

    void Reset() {
        parser_.Reset();
        map_.clear();
        key_.clear();
    }

    template <typename U>
    void SetExtra(U& s)
    {
        using TargetType = decltype(s.extra);
        if constexpr (std::is_same_v<TargetType, MapType>) {
            s.extra = std::move(map_);
        } else if constexpr (meta::IsMap<TargetType>) {
            s.extra.clear();
            s.extra.insert(std::move_iterator(map_.begin()), std::move_iterator(map_.end()));
        } else {
            s.extra = chaotic::ConvertTo<TargetType>(std::move(map_));
        }
    }

private:
    void OnSend(ResultType&& value) override { map_.emplace(std::move(key_), std::move(value)); }

    using MapType = std::unordered_map<std::string, ResultType>;
    MapType map_;
    Parser<T> parser_;
    std::string key_;
};

template <typename Struct, typename... Fields>
struct ObjectStorage {
    using ResultType = Struct;

    std::tuple<std::optional<TypeOfDescriptor<typename Fields::Descriptor>>...> fields;
    std::array<bool, sizeof...(Fields)> seen{};

    template <std::size_t Idx>
    auto& Get() {
        return std::get<Idx>(fields);
    }

    ResultType Extract() {
        return std::apply(
            [](auto&... values) { return ResultType{ObjectStorage::template ExtractField<Fields>(values)...}; },
            fields
        );
    }

private:
    template <typename Field, typename Value>
    static decltype(auto) ExtractField(std::optional<Value>& value) {
        if constexpr (meta::IsInstantiationOf<typename Field::ModeDescriptorType, Optional>) {
            return std::move(value);
        } else {
            UASSERT(value.has_value());
            return std::move(*value);
        }
    }
};

template <typename Storage, typename Unknown, typename... Field>
class FieldSubparser {
    static constexpr std::size_t Count = sizeof...(Field);

public:
    explicit FieldSubparser(Storage& storage)
        : storage_(storage)
    {}

    void Key(std::string_view key) {
        auto handler = kKeyHandlersMap.TryFindByFirst(key);
        if (handler) {
            auto method = *handler;
            (this->*method)();
            is_key_known_ = true;
        } else {
            // Unknown field
            unknown_field_parser_.Key(key, compiler::GetTypeName<typename Storage::ResultType>());
            is_key_known_ = false;
        }
    }

    formats::json::parser::BaseParser& GetParser() {
        if (!is_key_known_) {
            return unknown_field_parser_.GetParser();
        }

        return std::visit(
            utils::Overloaded{
                [](auto& parser) -> formats::json::parser::BaseParser& { return parser.GetParser(); },
                [](std::monostate) -> formats::json::parser::BaseParser& {
                    throw formats::json::parser::InternalParseError("Trying to get empty parser");
                }
            },
            parser_
        );
    }

    void ValidateSeen(std::string& missing_key) { ValidateSeen(missing_key, std::make_index_sequence<Count>()); }

    template <std::size_t... Idx>
    void ValidateSeen(std::string& missing_key, std::index_sequence<Idx...>) {
        // An ugly way to get `Idx` in pack expansion
        (DoValidateSeen<Idx, Field>(missing_key), ...);
    }

    template <std::size_t Idx, typename FieldType>
    void DoValidateSeen(std::string& missing_key) {
        using ModeDescriptorType = typename FieldType::ModeDescriptorType;

        if constexpr (meta::IsInstantiationOf<ModeDescriptorType, Required>) {
            static_assert(Idx < Count);
            if (!storage_.seen[Idx]) {
                missing_key = FieldType::Name;
                throw formats::json::parser::InternalParseError(
                    fmt::format("missing required field '{}'", FieldType::Name)
                );
            }
        } else if constexpr (IsDefaulted<ModeDescriptorType>::value) {
            if (storage_.seen[Idx]) {
                return;
            }

            auto& target = storage_.template Get<Idx>();
            using TargetType = typename FieldType::FieldType;
            using DefaultType = std::decay_t<decltype(ModeDescriptorType::GetDefaultValue())>;
            if constexpr (std::is_same_v<TargetType, DefaultType>) {
                target = ModeDescriptorType::GetDefaultValue();
            } else if constexpr (std::is_arithmetic_v<TargetType> && std::is_arithmetic_v<DefaultType>) {
                target = TargetType{ModeDescriptorType::GetDefaultValue()};
            } else {
                target = chaotic::ConvertTo<TargetType>(ModeDescriptorType::GetDefaultValue());
            }
        }
    }

    void Reset() { unknown_field_parser_.Reset(); }

    void SetExtra(typename Storage::ResultType& s) { unknown_field_parser_.SetExtra(s); }

private:
    std::variant<std::monostate, typename FieldModeParser<typename Field::ModeDescriptorType>::Type...> parser_{};
    std::variant<std::monostate, FieldSubscriber<Field>...> subscriber_{};
    Storage& storage_;

    UnknownFieldsParser<Unknown> unknown_field_parser_;
    bool is_key_known_{false};

    template <std::size_t Idx, typename FieldType>
    void HandleKey() {
        static_assert(Idx < Count);
        if (storage_.seen[Idx]) {
            throw formats::json::parser::InternalParseError(fmt::format("duplicate key '{}'", FieldType::Name));
        }

        // Mark key name as seen
        storage_.seen[Idx] = true;

        // Create field parser, use Idx instead of FieldType due to possible duplicates
        parser_.template emplace<Idx + 1>();
        auto& p = std::get<Idx + 1>(parser_);
        p.Reset();

        // Subscribe on field
        subscriber_.template emplace<Idx + 1>(storage_.template Get<Idx>());
        auto& s = std::get<Idx + 1>(subscriber_);
        p.Subscribe(s);
    }

    template <std::size_t... Idx>
    static constexpr std::array<void (FieldSubparser::*)(), Count> MakeHandlers(std::index_sequence<Idx...>) {
        return {&FieldSubparser::HandleKey<Idx, Field>...};
    }

    static constexpr utils::StringLiteral kKeys[] = {Field::Name...};
    static constexpr auto kKeyHandlers = MakeHandlers(std::make_index_sequence<Count>{});
    static constexpr utils::TrivialBiMap kKeyHandlersMap = utils::MakeTrivialBiMap<kKeys, kKeyHandlers>();
};

template <typename Storage, typename Unknown>
class FieldSubparser<Storage, Unknown> : public UnknownFieldsParser<Unknown> {
public:
    explicit FieldSubparser(Storage&) {}

    void Key(std::string_view key) {
        UnknownFieldsParser<Unknown>::Key(key, compiler::GetTypeName<typename Storage::ResultType>());
    }

    void ValidateSeen(std::string&) {}
};

template <typename StructType, typename Unknown, typename... Fields>
class ObjectParser final : public formats::json::parser::TypedParser<StructType> {
    static_assert(std::is_aggregate_v<StructType>, "chaotic::Object requires an aggregate");

    using Storage = ObjectStorage<StructType, Fields...>;

public:
    void Reset() override {
        state_ = State::kStart;
        storage_ = {};
        field_subparser_.Reset();
    }

    void StartObject() override {
        switch (state_) {
            case State::kStart:
                state_ = State::kInside;
                break;

            case State::kInside:
                this->Throw("{");
        }
    }

    void Key(std::string_view key) override {
        key_ = key;
        field_subparser_.Key(key);
        this->parser_state_->PushParser(field_subparser_.GetParser());
    }

    void EndObject() override {
        switch (state_) {
            case State::kStart:
                this->Throw("}");

            case State::kInside:
                key_.clear();
                field_subparser_.ValidateSeen(key_);
                auto result = storage_.Extract();
                field_subparser_.SetExtra(result);
                this->SetResult(std::move(result));
                break;
        }
    }

private:
    std::string Expected() const override {
        switch (state_) {
            case State::kStart:
                return "object";

            case State::kInside:
                return "field name";
        }

        UINVARIANT(false, "Invalid state");
    }

    std::string GetPathItem() const override { return key_; }

    enum class State {
        kStart,
        kInside,
    };
    State state_;

    Storage storage_;
    std::string key_;

    FieldSubparser<Storage, Unknown, Fields...> field_subparser_{storage_};
};

template <typename StructType>
class ObjectParser<StructType, UnknownFields::StoreJson> final
    : public formats::json::parser::TypedParser<StructType>,
      private formats::json::parser::Subscriber<formats::json::Value> {
    static_assert(std::is_aggregate_v<StructType>, "chaotic::Object requires an aggregate");

public:
    ObjectParser() { json_parser_.Subscribe(*this); }

    void StartObject() override {
        json_parser_.Reset();
        this->parser_state_->PushParser(json_parser_);
        json_parser_.StartObject();
    }

private:
    void OnSend(formats::json::Value&& value) override {
        StructType result{};
        result.extra = std::move(value);
        this->SetResult(std::move(result));
    }

    std::string Expected() const override { return "object"; }

    std::string GetPathItem() const override { return {}; }

    formats::json::parser::JsonValueParser json_parser_;
};

}  // namespace chaotic::sax::impl

USERVER_NAMESPACE_END
