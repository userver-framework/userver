#include <userver/formats/json/serialize.hpp>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>
#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/istreamwrapper.h>
#include <rapidjson/ostreamwrapper.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/writer.h>

#include <formats/json/impl/accept.hpp>
#include <formats/json/impl/json_tree.hpp>
#include <formats/json/impl/python_compatible_writer.hpp>
#include <formats/json/impl/simdjson_sax.hpp>
#include <formats/json/impl/types_impl.hpp>
#include <userver/formats/json/exception.hpp>
#include <userver/formats/json/impl/simdjson_parsing_scope.hpp>
#include <userver/formats/json/value.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace formats::json {

namespace impl {

class StableSerializer final {
public:
    template <typename Writer>
    static std::string Serialize(formats::json::Value&& doc);
};

}  // namespace impl

namespace {

::rapidjson::CrtAllocator g_allocator;
constinit std::atomic<impl::ParsingBackend> g_parsing_backend{impl::ParsingBackend::kRapidJson};

std::string_view AsStringView(const impl::Value& jval) { return {jval.GetString(), jval.GetStringLength()}; }

}  // namespace

template <typename Writer>
std::string impl::StableSerializer::Serialize(formats::json::Value&& doc) {
    if (!doc.IsUniqueReference()) {
        return Serialize<Writer>(doc.Clone());
    }

    formats::json::Value value = std::move(doc);
    rapidjson::StringBuffer buffer;
    Writer writer(buffer);
    if (!AcceptNoRecursion<ObjectProcessing::kInplaceSorting>(value.GetNative(), writer)) {
        throw Exception("Failed to serialize JSON");
    }
    return std::string{buffer.GetString(), buffer.GetLength()};
}

namespace {

void CheckKeyUniqueness(const impl::Value* root) {
    using KeysStack = boost::container::small_vector<std::string_view, impl::kInitialStackDepth>;

    impl::TreeStack stack;
    const impl::Value* value = root;

    stack.emplace_back();  // fake "top" frame to avoid extra checks for an empty
                           // stack inside walker loop
    KeysStack keys;
    std::size_t depth = 0;
    for (;;) {
        stack.back().Advance();
        if (value->IsObject()) {
            const std::size_t count = value->MemberCount();
            const auto begin = value->MemberBegin();
            if (count > keys.size()) {
                keys.resize(count);
            }
            for (std::size_t i = 0; i < count; ++i) {
                keys[i] = AsStringView(begin[i].name);
            }
            std::sort(keys.begin(), keys.begin() + count, [](const auto& lhs, const auto& rhs) {
                const auto lhs_size = lhs.size();
                const auto rhs_size = rhs.size();
                // We don't need a complete lexicographical order here,
                // and we believe that this comparison is faster in general.
                // Think of it as of a clustering by size.
                return std::tie(lhs_size, lhs) < std::tie(rhs_size, rhs);
            });
            const auto* cons_eq_element = std::adjacent_find(keys.data(), keys.data() + count);
            if (cons_eq_element != keys.data() + count) {
                throw ParseException(
                    "Duplicate key: " + std::string(*cons_eq_element) + " at " + impl::ExtractPath(stack)
                );
            }
        }

        if ((value->IsObject() && value->MemberCount() > 0) || (value->IsArray() && value->Size() > 0)) {
            depth++;
            if (depth >= kDepthParseLimit) {
                throw ParseException("Exceeded maximum allowed JSON depth of: " + std::to_string(kDepthParseLimit));
            }
            // descend
            stack.emplace_back(value);
        } else {
            while (!stack.back().HasMoreElements()) {
                depth--;
                stack.pop_back();
                if (stack.empty()) {
                    return;
                }
            }
        }

        value = stack.back().CurrentValue();
    }
}

impl::VersionedValuePtr EnsureValid(impl::Document&& json) {
    CheckKeyUniqueness(&json);

    return impl::VersionedValuePtr::Create(std::move(json));
}

bool TryParseSimdjson(std::string_view input, impl::Document& output) {
    constexpr std::string_view kUtf8ByteOrderMark = "\xEF\xBB\xBF";
    // simdjson strips the BOM, while FromString treats it as an invalid token.
    if (input.starts_with(kUtf8ByteOrderMark)) {
        return false;
    }

    impl::SimdjsonInput simd_input;
    if (simd_input.Parse(input) != simdjson::SUCCESS) {
        return false;
    }

    auto& document = simd_input.GetDocument();
    bool complete = false;
    auto generate = [&document, &complete](impl::Document& target) {
        impl::EmitSimdjsonEvents<impl::SimdjsonMode::kFromString>(document, target);
        complete = document.at_end();
        return complete;
    };
    try {
        output.Populate(generate);
    } catch (const simdjson::simdjson_error&) {
        return false;
    }
    return complete;
}

std::string MakeParseErrorMessage(std::string_view doc, std::size_t offset, rapidjson::ParseErrorCode error_code) {
    UASSERT(offset <= doc.size());
    const std::size_t line = 1 + std::count(doc.begin(), doc.begin() + offset, '\n');
    // Some versions of libstdc++ have runtime issues in
    // string_view::find_last_of("\n", 0, offset) implementation.
    const std::size_t from_pos = doc.substr(0, offset).find_last_of('\n');
    const std::size_t column = offset > from_pos ? offset - from_pos : offset + 1;

    return fmt::format(
        "JSON parse error at line {} column {}: {}",
        line,
        column,
        rapidjson::GetParseError_En(error_code)
    );
}

impl::VersionedValuePtr ParseRapidJson(std::string_view doc) {
    rapidjson::MemoryStream ms(doc.data(), doc.size());
    impl::Document json{&g_allocator};
    const rapidjson::ParseResult ok = json.ParseStream<
        rapidjson::kParseDefaultFlags | rapidjson::kParseIterativeFlag | rapidjson::kParseFullPrecisionFlag>(ms);
    if (!ok) {
        throw ParseException(MakeParseErrorMessage(doc, ok.Offset(), ok.Code()));
    }

    if (ms.Tell() != doc.size()) {
        throw ParseException(
            MakeParseErrorMessage(doc, ms.Tell(), rapidjson::ParseErrorCode::kParseErrorDocumentRootNotSingular)
        );
    }

    return EnsureValid(std::move(json));
}

}  // namespace

impl::SimdjsonParsingScope::SimdjsonParsingScope(ParsingBackend backend) noexcept
    : previous_backend_(g_parsing_backend.exchange(backend, std::memory_order_relaxed))
{}

impl::SimdjsonParsingScope::~SimdjsonParsingScope() {
    g_parsing_backend.store(previous_backend_, std::memory_order_relaxed);
}

bool impl::IsSimdjsonParsingEnabled() noexcept {
    return g_parsing_backend.load(std::memory_order_relaxed) == ParsingBackend::kSimdjson;
}

Value FromString(std::string_view doc) {
    if (impl::IsSimdjsonParsingEnabled()) {
        impl::Document json{&g_allocator};
        if (TryParseSimdjson(doc, json)) {
            return Value{EnsureValid(std::move(json))};
        }
    }
    return Value{ParseRapidJson(doc)};
}

Value FromStream(std::istream& is) {
    if (!is) {
        throw BadStreamException(is);
    }

    // simdjson needs a contiguous, padded document. Reading the entire stream first would
    // consume input past the point where incremental parsing can report an error.
    rapidjson::IStreamWrapper in(is);
    impl::Document json{&g_allocator};
    const rapidjson::ParseResult ok = json.ParseStream<
        rapidjson::kParseDefaultFlags | rapidjson::kParseIterativeFlag | rapidjson::kParseFullPrecisionFlag>(in);
    if (!ok) {
        throw ParseException(
            fmt::format("JSON parse error at offset {}: {}", ok.Offset(), rapidjson::GetParseError_En(ok.Code()))
        );
    }

    const std::size_t pos = in.Tell();
    in.Take();  // increases the position indicator if the stream has not ended
    if (pos != in.Tell()) {
        throw ParseException(fmt::format(
            "JSON parse error at offset {}: {}",
            pos,
            rapidjson::GetParseError_En(rapidjson::ParseErrorCode::kParseErrorDocumentRootNotSingular)
        ));
    }

    return Value{EnsureValid(std::move(json))};
}

void Serialize(const Value& doc, std::ostream& os) {
    rapidjson::OStreamWrapper out{os};
    rapidjson::Writer writer(out);
    AcceptNoRecursion(doc.GetNative(), writer);
    if (!os) {
        throw BadStreamException(os);
    }
}

std::string ToString(const Value& doc) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer writer(buffer);
    AcceptNoRecursion(doc.GetNative(), writer);
    return std::string{buffer.GetString(), buffer.GetLength()};
}

std::string ToStableString(const Value& doc) {
    return impl::StableSerializer::Serialize<rapidjson::Writer<rapidjson::StringBuffer>>(doc.Clone());
}

std::string ToStableString(Value&& doc) {
    return impl::StableSerializer::Serialize<rapidjson::Writer<rapidjson::StringBuffer>>(std::move(doc));
}

std::string ToPythonCompatibleStableString(const Value& doc) {
    return impl::StableSerializer::Serialize<impl::PythonCompatibleWriter>(doc.Clone());
}

std::string ToPythonCompatibleStableString(Value&& doc) {
    return impl::StableSerializer::Serialize<impl::PythonCompatibleWriter>(std::move(doc));
}

std::string ToPrettyString(const formats::json::Value& doc, PrettyFormat format) {
    rapidjson::StringBuffer buffer;
    rapidjson::PrettyWriter writer(buffer);
    writer.SetIndent(format.indent_char, format.indent_char_count);
    // TODO add kInplaceSorting
    AcceptNoRecursion<ObjectProcessing::kNone>(doc.GetNative(), writer);
    return std::string{buffer.GetString(), buffer.GetLength()};
}

logging::LogHelper& operator<<(logging::LogHelper& lh, const Value& doc) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer writer(buffer);
    AcceptNoRecursion(doc.GetNative(), writer);
    return lh << std::string_view{buffer.GetString(), buffer.GetLength()};
}

namespace blocking {

Value FromFile(const std::string& path) {
    std::ifstream is(path);
    try {
        return FromStream(is);
    } catch (const std::exception& e) {
        throw ParseException(fmt::format("Parsing '{}' failed. {}", path, e.what()));
    }
}

}  // namespace blocking

namespace impl {

struct StringBuffer::Impl final {
    rapidjson::StringBuffer buffer;
};

StringBuffer::StringBuffer(const formats::json::Value& value) {
    rapidjson::Writer writer(pimpl_->buffer);
    AcceptNoRecursion(value.GetNative(), writer);
}

StringBuffer::~StringBuffer() = default;

std::string_view StringBuffer::GetStringView() const {
    return std::string_view{pimpl_->buffer.GetString(), pimpl_->buffer.GetLength()};
}

}  // namespace impl

}  // namespace formats::json

USERVER_NAMESPACE_END
