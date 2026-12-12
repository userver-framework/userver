#include <userver/kafka/impl/configuration.hpp>

#include <array>
#include <string_view>

#include <fmt/ranges.h>

#include <librdkafka/rdkafka.h>

#include <userver/engine/subprocess/environment_variables.hpp>
#include <userver/logging/level_serialization.hpp>
#include <userver/logging/log.hpp>
#include <userver/logging/log_extra.hpp>
#include <userver/utils/algo.hpp>
#include <userver/utils/overloaded.hpp>
#include <userver/yaml_config/yaml_config.hpp>

#include <kafka/impl/error_buffer.hpp>
#include <kafka/impl/log_level.hpp>

USERVER_NAMESPACE_BEGIN

namespace kafka::impl {

namespace {

constexpr std::string_view kMaskedOptionValue = "*****";

// Redirect librdkafka logs to userver logs.
// https://docs.confluent.io/platform/current/clients/librdkafka/html/rdkafka_8h.html#a06ade2ca41f32eb82c6f7e3d4acbe19f
void KafkaLogCallback(const rd_kafka_t*, int level, const char* facility, const char* message) noexcept {
    try {
        LOG(impl::ConvertRdKafkaLogLevelToLoggingLevel(level)
        ) << logging::LogExtra{{{"facility", facility}}}
          << message;
    } catch (const std::exception& e) {
        UASSERT_MSG(false, e.what());
    }
}

template <class SupportedList>
bool IsSupportedOption(const SupportedList& supported_options, const std::string& configured_option) {
    return std::ranges::find(supported_options, configured_option) != std::ranges::end(supported_options);
}

template <class SupportedList>
[[noreturn]] void ThrowUnsupportedOption(
    std::string_view option,
    const std::string& configured_option,
    const SupportedList& supported_options
) {
    throw std::runtime_error{fmt::format(
        "Unsupported {} '{}'. Expected on of: [{}]",
        option,
        configured_option,
        fmt::join(supported_options, ", ")
    )};
}

void VerifyComponentNamePrefix(const std::string& component_name, const std::string& expected_prefix) {
    // producer's component should start with kafka-producer, consumer's - with
    // kafka-consumer
    if (component_name.rfind(expected_prefix) != 0) {
        throw std::runtime_error{fmt::format("Component '{}' doesn't start with '{}'", component_name, expected_prefix)
        };
    }
}

std::string ResolvePodName(const std::string& env_pod_name) {
    engine::subprocess::UpdateCurrentEnvironmentVariables();
    const auto env_variables = engine::subprocess::GetCurrentEnvironmentVariablesPtr();
    if (auto pod_name = env_variables->GetValueOptional(env_pod_name)) {
        return *pod_name;
    }

    throw std::runtime_error{fmt::format("Not found '{}' in env variables", env_pod_name)};
}

std::string ResolveGroupId(const ConsumerConfiguration& configuration) {
    static constexpr std::string_view kPodNameSubstr{"{pod_name}"};

    auto group_id{configuration.group_id};

    if (!configuration.env_pod_name.has_value()) {
        return group_id;
    }

    const auto pos = group_id.find(kPodNameSubstr);
    if (pos != std::string::npos) {
        const auto pod_name = ResolvePodName(*configuration.env_pod_name);

        return group_id.replace(pos, kPodNameSubstr.size(), pod_name);
    }

    return group_id;
}

std::optional<std::string> ResolveGroupInstanceId(const ConsumerConfiguration& configuration) {
    static constexpr std::string_view kPodNameSubstr{"{pod_name}"};

    if (!configuration.group_instance_id.has_value()) {
        return std::nullopt;
    }
    auto group_instance_id{configuration.group_instance_id.value()};

    if (!configuration.env_pod_name.has_value()) {
        return std::nullopt;
    }

    const auto pos = group_instance_id.find(kPodNameSubstr);
    if (pos != std::string::npos) {
        const auto pod_name = ResolvePodName(*configuration.env_pod_name);

        return group_instance_id.replace(pos, kPodNameSubstr.size(), pod_name);
    }

    return group_instance_id;
}

}  // namespace

CommonConfiguration Parse(const yaml_config::YamlConfig& config, formats::parse::To<CommonConfiguration>) {
    CommonConfiguration common{};
    common.topic_metadata_refresh_interval =
        config["topic_metadata_refresh_interval"].As<std::chrono::milliseconds>(common.topic_metadata_refresh_interval),
    common.metadata_max_age = config["metadata_max_age"].As<std::chrono::milliseconds>(common.metadata_max_age);
    common.client_id = config["client_id"].As<std::string>(common.client_id);

    return common;
}

SecurityConfiguration Parse(const yaml_config::YamlConfig& config, formats::parse::To<SecurityConfiguration>) {
    static constexpr std::string_view kPlainTextProtocol{"PLAINTEXT"};
    static constexpr std::string_view kSaslPlainTextProtocol{"SASL_PLAINTEXT"};
    static constexpr std::string_view kSaslSSLProtocol{"SASL_SSL"};
    static constexpr std::string_view kSSLProtocol{"SSL"};
    static constexpr std::array kSupportedSecurityProtocols{
        kPlainTextProtocol,
        kSaslSSLProtocol,
        kSaslPlainTextProtocol,
        kSSLProtocol,
    };
    static constexpr std::array kSupportedSaslSecurityMechanisms{"PLAIN", "SCRAM-SHA-512"};

    SecurityConfiguration security{};

    const auto protocol = config["security_protocol"].As<std::string>();
    if (!IsSupportedOption(kSupportedSecurityProtocols, protocol)) {
        ThrowUnsupportedOption("security protocol", protocol, kSupportedSecurityProtocols);
    }
    if (protocol == kPlainTextProtocol) {
        security.security_protocol.emplace<SecurityConfiguration::Plaintext>();
        return security;
    }

    if (protocol == kSSLProtocol) {
        security.security_protocol.emplace<SecurityConfiguration::Ssl>(SecurityConfiguration::Ssl{
            .ssl_ca_location = config["ssl_ca_location"].As<std::string>(),
        });
        return security;
    }

    const auto mechanism = config["sasl_mechanisms"].As<std::string>();
    if (!IsSupportedOption(kSupportedSaslSecurityMechanisms, mechanism)) {
        ThrowUnsupportedOption("SASL security mechanism", mechanism, kSupportedSaslSecurityMechanisms);
    }

    if (protocol == kSaslPlainTextProtocol) {
        security.security_protocol.emplace<SecurityConfiguration::SaslPlaintext>(SecurityConfiguration::SaslPlaintext{
            .security_mechanism = mechanism,
        });
    } else if (protocol == kSaslSSLProtocol) {
        security.security_protocol.emplace<SecurityConfiguration::SaslSsl>(SecurityConfiguration::SaslSsl{
            .security_mechanism = mechanism,
            .ssl_ca_location = config["ssl_ca_location"].As<std::string>(),
        });
    }

    return security;
}

ConsumerConfiguration Parse(const yaml_config::YamlConfig& config, formats::parse::To<ConsumerConfiguration>) {
    static constexpr std::string_view kEnvPodNameField{"env_pod_name"};

    ConsumerConfiguration consumer{};
    consumer.common = config.As<CommonConfiguration>();
    consumer.security = config.As<SecurityConfiguration>();
    consumer.rd_kafka_options = config["rd_kafka_custom_options"].As<RdKafkaOptions>({});
    consumer.group_id = config["group_id"].As<std::string>();
    consumer.auto_offset_reset = config["auto_offset_reset"].As<std::string>(consumer.auto_offset_reset);
    consumer.max_callback_duration =
        config["max_callback_duration"].As<std::chrono::milliseconds>(consumer.max_callback_duration);
    if (config.HasMember(kEnvPodNameField)) {
        consumer.env_pod_name = config[kEnvPodNameField].As<std::string>();
    }
    consumer.group_instance_id = config["group_instance_id"].As<std::optional<std::string>>(std::nullopt);

    return consumer;
}

ProducerConfiguration Parse(const yaml_config::YamlConfig& config, formats::parse::To<ProducerConfiguration>) {
    ProducerConfiguration producer{};
    producer.common = config.As<CommonConfiguration>();
    producer.security = config.As<SecurityConfiguration>();
    producer.rd_kafka_options = config["rd_kafka_custom_options"].As<RdKafkaOptions>({});
    producer.delivery_timeout = config["delivery_timeout"].As<std::chrono::milliseconds>(producer.delivery_timeout);
    producer
        .queue_buffering_max = config["queue_buffering_max"].As<std::chrono::milliseconds>(producer.queue_buffering_max
    );
    producer.enable_idempotence = config["enable_idempotence"].As<bool>(producer.enable_idempotence);
    producer.queue_buffering_max_messages =
        config["queue_buffering_max_messages"].As<std::uint32_t>(producer.queue_buffering_max_messages);
    producer.queue_buffering_max_kbytes =
        config["queue_buffering_max_kbytes"].As<std::uint32_t>(producer.queue_buffering_max_kbytes);
    producer.message_max_bytes = config["message_max_bytes"].As<std::uint32_t>(producer.message_max_bytes);
    producer.message_send_max_retries =
        config["message_send_max_retries"].As<std::uint32_t>(producer.message_send_max_retries);
    producer.retry_backoff = config["retry_backoff"].As<std::chrono::milliseconds>(producer.retry_backoff);
    producer.retry_backoff_max = config["retry_backoff_max"].As<std::chrono::milliseconds>(producer.retry_backoff_max);
    producer.debug_info_log_level = config["debug_info_log_level"].As<logging::Level>(producer.debug_info_log_level);
    producer.operation_log_level = config["operation_log_level"].As<logging::Level>(producer.operation_log_level);

    return producer;
}

Configuration::Configuration(const std::string& name, const ConsumerConfiguration& configuration, const Secret& secrets)
    : name_(name),
      conf_(rd_kafka_conf_new())
{
    VerifyComponentNamePrefix(name, "kafka-consumer");

    rd_kafka_conf_set_log_cb(conf_.GetHandle(), KafkaLogCallback);

    SetCommon(configuration.common);
    SetSecurity(configuration.security, secrets);
    SetRdKafka(configuration.rd_kafka_options);
    SetConsumer(configuration);
}

Configuration::Configuration(const std::string& name, const ProducerConfiguration& configuration, const Secret& secrets)
    : name_(name),
      conf_(rd_kafka_conf_new())
{
    VerifyComponentNamePrefix(name, "kafka-producer");

    rd_kafka_conf_set_log_cb(conf_.GetHandle(), KafkaLogCallback);

    SetCommon(configuration.common);
    SetSecurity(configuration.security, secrets);
    SetRdKafka(configuration.rd_kafka_options);
    SetProducer(configuration);
}

const std::string& Configuration::GetName() const { return name_; }

std::string Configuration::GetOption(const char* option) const {
    UINVARIANT(conf_.GetHandle(), "Null conf");

    std::size_t result_size{0};
    const auto get_size_status = rd_kafka_conf_get(conf_.GetHandle(), option, nullptr, &result_size);
    UINVARIANT(RD_KAFKA_CONF_OK == get_size_status, fmt::format("Failed to retrieve configuration option {}", option));
    UINVARIANT(result_size > 0, fmt::format("Got size=0 while retrieving config option {}", option));

    std::string result_data(result_size, '\0');
    const auto get_result_status = rd_kafka_conf_get(conf_.GetHandle(), option, result_data.data(), &result_size);
    UINVARIANT(
        RD_KAFKA_CONF_OK == get_result_status,
        fmt::format("Failed to retrieve configuration option {}", option)
    );

    result_data.resize(result_data.size() - 1);
    return result_data;
}

ConfHolder Configuration::Release() && { return std::move(conf_); }

void Configuration::SetCommon(const CommonConfiguration& common) {
    SetOption("topic.metadata.refresh.interval.ms", std::to_string(common.topic_metadata_refresh_interval.count()));
    SetOption("metadata.max.age.ms", std::to_string(common.metadata_max_age.count()));
    SetOption("client.id", common.client_id);
}

void Configuration::SetSecurity(const SecurityConfiguration& security, const Secret& secrets) {
    SetOption("bootstrap.servers", secrets.brokers);

    utils::Visit(
        security.security_protocol,
        [](const SecurityConfiguration::Plaintext&) { LOG_INFO("Using PLAINTEXT security protocol"); },
        [this, &secrets](const SecurityConfiguration::SaslPlaintext& sasl_plaintext) {
            LOG_INFO("Using SASL_PLAINTEXT security protocol");

            UINVARIANT(
                std::holds_alternative<Secret::SaslCredentials>(secrets.credentials),
                "For 'SASL_PLAINTEXT' security protocol, 'username' and 'password' are required in secdist "
                "'kafka_settings'"
            );
            const auto& credentials = std::get<Secret::SaslCredentials>(secrets.credentials);

            SetOption("security.protocol", "SASL_PLAINTEXT");
            SetOption("sasl.mechanism", sasl_plaintext.security_mechanism);
            SetOption("sasl.username", credentials.username);
            SetOption("sasl.password", credentials.password);
        },
        [this, &secrets](const SecurityConfiguration::SaslSsl& sasl_ssl) {
            LOG_INFO("Using SASL_SSL security protocol");

            UINVARIANT(
                std::holds_alternative<Secret::SaslCredentials>(secrets.credentials),
                "For 'SASL_SSL' security protocol, 'username' and 'password' are required in secdist "
                "'kafka_settings'"
            );
            const auto& credentials = std::get<Secret::SaslCredentials>(secrets.credentials);

            SetOption("security.protocol", "SASL_SSL");
            SetOption("ssl.ca.location", sasl_ssl.ssl_ca_location);
            SetOption("sasl.mechanism", sasl_ssl.security_mechanism);
            SetOption("sasl.username", credentials.username);
            SetOption("sasl.password", credentials.password);
        },
        [this, &secrets](const SecurityConfiguration::Ssl& ssl) {
            LOG_INFO("Using SSL security protocol");

            UINVARIANT(
                std::holds_alternative<Secret::SslCredentials>(secrets.credentials),
                "For 'SSL' security protocol, 'ssl_certificate_location', 'ssl_key_location' and optionally "
                "'ssl_key_password' are required in secdist 'kafka_settings'"
            );

            const auto& credentials = std::get<Secret::SslCredentials>(secrets.credentials);
            SetOption("security.protocol", "SSL");
            SetOption("ssl.ca.location", ssl.ssl_ca_location);
            SetOption("ssl.certificate.location", credentials.ssl_certificate_location);
            SetOption("ssl.key.location", credentials.ssl_key_location);
            if (credentials.ssl_key_password.has_value()) {
                SetOption("ssl.key.password", *credentials.ssl_key_password);
            }
        }
    );
}

void Configuration::SetRdKafka(const RdKafkaOptions& rd_kafka_options) {
    if (rd_kafka_options.empty()) {
        return;
    }

    for (const auto& [option, value] : rd_kafka_options) {
        LOG_WARNING("Setting custom rdkafka option '{}'", option);
        SetOption(option.c_str(), value.c_str(), kMaskedOptionValue);
    }
}

void Configuration::SetConsumer(const ConsumerConfiguration& configuration) {
    const auto group_id = ResolveGroupId(configuration);
    UINVARIANT(!group_id.empty(), "Consumer group_id must not be empty");
    const auto group_instance_id = ResolveGroupInstanceId(configuration);

    LOG_INFO(
        "Consumer '{}' is going to join group '{}' as instance '{}'",
        name_,
        group_id,
        group_instance_id.value_or("<chosen by broker>")
    );

    SetOption("group.id", group_id);
    if (group_instance_id.has_value()) {
        SetOption("group.instance.id", group_instance_id.value());
    }
    SetOption("enable.auto.commit", "false");
    SetOption("auto.offset.reset", configuration.auto_offset_reset);
    SetOption("max.poll.interval.ms", configuration.max_callback_duration);
    rd_kafka_conf_set_events(
        conf_.GetHandle(),
        RD_KAFKA_EVENT_LOG | RD_KAFKA_EVENT_ERROR | RD_KAFKA_EVENT_OFFSET_COMMIT | RD_KAFKA_EVENT_REBALANCE |
            RD_KAFKA_EVENT_FETCH
    );
}

void Configuration::SetProducer(const ProducerConfiguration& configuration) {
    if (GetOption("delivery.report.only.error") == "true") {
        throw std::runtime_error{
            "Kafka producer requires delivery reports for successful sends. Set 'delivery.report.only.error' to false."
        };
    }

    SetOption("delivery.timeout.ms", configuration.delivery_timeout);
    SetOption("queue.buffering.max.ms", configuration.queue_buffering_max);
    SetOption("enable.idempotence", configuration.enable_idempotence ? "true" : "false");
    SetOption("queue.buffering.max.messages", configuration.queue_buffering_max_messages);
    SetOption("queue.buffering.max.kbytes", configuration.queue_buffering_max_kbytes);
    SetOption("message.max.bytes", configuration.message_max_bytes);
    SetOption("message.send.max.retries", configuration.message_send_max_retries);
    SetOption("retry.backoff.ms", configuration.retry_backoff);
    SetOption("retry.backoff.max.ms", configuration.retry_backoff_max);
    rd_kafka_conf_set_events(conf_.GetHandle(), RD_KAFKA_EVENT_LOG | RD_KAFKA_EVENT_ERROR | RD_KAFKA_EVENT_DR);
}

template <class T>
void Configuration::SetOption(const char* option, const char* value, T to_print) {
    UASSERT(conf_.GetHandle());
    UASSERT(option);
    UASSERT(value);

    ErrorBuffer err_buf;
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
    const rd_kafka_conf_res_t err = rd_kafka_conf_set(conf_.GetHandle(), option, value, err_buf.data(), err_buf.size());
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
    if (err == RD_KAFKA_CONF_OK) {
        LOG_INFO("Kafka conf option: '{}' -> '{}'", option, to_print);
        return;
    }

    PrintErrorAndThrow("set config option", err_buf);
}

void Configuration::SetOption(const char* option, const std::string& value) { SetOption(option, value.c_str(), value); }

void Configuration::SetOption(const char* option, std::chrono::milliseconds value) {
    SetOption(option, std::to_string(value.count()).c_str(), fmt::format("{}ms", value.count()));
}

void Configuration::SetOption(const char* option, std::uint32_t value) {
    SetOption(option, std::to_string(value).c_str(), value);
}

void Configuration::SetOption(const char* option, const Secret::SecretType& value) {
    SetOption(option, value.GetUnderlying().c_str(), kMaskedOptionValue);
}

}  // namespace kafka::impl

USERVER_NAMESPACE_END
