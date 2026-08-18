#pragma once

#include <userver/server/http/http_request.hpp>

#include <server/http/http_response_impl.hpp>
#include <server/http/multipart_form_data_parser.hpp>
#include <userver/server/request/request_context.hpp>
#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace server::http {

namespace impl {

constexpr size_t kBucketCount = 16;

constexpr size_t kZeroAllocationBucketCount = 0;

}  // namespace impl

struct HttpRequest::Impl {
    // Use hash_function() magic to pass out the same RNG seed among all
    // unordered_maps because we don't need different seeds and want to avoid its
    // overhead.
    Impl(HttpRequest& http_request, request::ResponseDataAccounter& data_accounter)
        : start_time(std::chrono::steady_clock::now()),
          form_data_args(impl::kZeroAllocationBucketCount, request_args.hash_function()),
          path_args_by_name_index(impl::kZeroAllocationBucketCount, request_args.hash_function()),
          headers(impl::kBucketCount),
          cookies(impl::kZeroAllocationBucketCount, request_args.hash_function()),
          response(http_request, data_accounter, start_time, cookies.hash_function())
    {}

    enum class MultipartState : std::uint8_t {
        kNotParsed,
        kNotMultipart,
        kParsed,
    };

    const FormDataArgs& GetFormDataArgs() const {
        UINVARIANT(
            multipart_state != MultipartState::kNotParsed,
            "To read multipart fields in middleware, call ParseMultipartFormData() there before the first getter. "
            "The handler adapter prepares multipart fields automatically for handlers."
        );
        return form_data_args;
    }

    void CheckBodyMutable() const {
        UINVARIANT(
            multipart_state != MultipartState::kParsed,
            "Cannot change the request body after parsing multipart fields"
        );
    }

    const std::chrono::steady_clock::time_point start_time;

    HttpMethod method{HttpMethod::kUnknown};
    int http_major{1};
    int http_minor{1};
    std::string url;
    std::string request_path;
    std::string request_body;
    utils::impl::TransparentMap<std::string, std::vector<std::string>, utils::StrCaseHash> request_args;
    FormDataArgs form_data_args;
    std::vector<std::string> path_args;
    utils::impl::TransparentMap<std::string, size_t, utils::StrCaseHash> path_args_by_name_index;
    HeadersMap headers;
    CookiesMap cookies;
    bool is_final{false};
    MultipartState multipart_state{MultipartState::kNotParsed};
    // The request arrived as an RFC 8441 extended CONNECT with `:protocol: websocket`,
    // and is routed as a GET so that ordinary websocket handlers match it.
    bool is_websocket_extended_connect{false};
#ifndef NDEBUG
    mutable bool args_referenced{false};
#endif
    // TODO
    mutable UpgradeCallback upgrade_websocket_cb;

    mutable HttpResponseImpl response;
    engine::io::Sockaddr remote_address;
    engine::TaskProcessor* task_processor{nullptr};
    const handlers::HttpHandlerBase* handler{nullptr};

    request::RequestContext request_context;
};

}  // namespace server::http

USERVER_NAMESPACE_END
