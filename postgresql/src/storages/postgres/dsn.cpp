#include <userver/storages/postgres/dsn.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <string_view>
#include <utility>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <libpq-fe.h>

#include <storages/postgres/detail/dsn.hpp>

#include <userver/clients/dns/resolver.hpp>
#include <userver/logging/log.hpp>
#include <userver/storages/postgres/exceptions.hpp>
#include <userver/utils/regex.hpp>
#include <userver/utils/text_light.hpp>

USERVER_NAMESPACE_BEGIN

namespace storages::postgres {

namespace {

const std::string kPostgreSQLDefaultHost = "localhost";
const std::string kPostgreSQLDefaultPort = "5432";

std::vector<std::string> SplitDsnValue(std::string_view value) {
    return USERVER_NAMESPACE::utils::text::Split(value, ",", USERVER_NAMESPACE::utils::text::SplitFlags::kNone);
}

std::string JoinDsnValues(const std::vector<std::string>& values) { return fmt::to_string(fmt::join(values, ",")); }

using OptionsHandle = std::unique_ptr<PQconninfoOption, decltype(&PQconninfoFree)>;

OptionsHandle MakeDSNOptions(const Dsn& dsn) {
    char* errmsg = nullptr;
    OptionsHandle opts{PQconninfoParse(dsn.GetUnderlying().c_str(), &errmsg), &PQconninfoFree};

    if (errmsg) {
        InvalidDSN err{DsnMaskPassword(dsn), errmsg};
        PQfreemem(errmsg);
        throw std::move(err);
    }
    return opts;
}

struct HostAndPort {
    using StringList = std::vector<std::string>;

    StringList hosts;
    StringList ports;
};

HostAndPort ParseDSNOptions(
    const Dsn& dsn,
    std::function<void(PQconninfoOption*)> other_opt_builder = [](PQconninfoOption*) {}
) {
    HostAndPort hap;
    auto opts = MakeDSNOptions(dsn);

    auto* opt = opts.get();
    while (opt != nullptr && opt->keyword != nullptr) {
        if (opt->val) {
            if (::strcmp(opt->keyword, "host") == 0) {
                hap.hosts = SplitDsnValue(opt->val);
            } else if (::strcmp(opt->keyword, "port") == 0) {
                hap.ports = SplitDsnValue(opt->val);
            } else {
                other_opt_builder(opt);
            }
        }
        ++opt;
    }
    return hap;
}

std::string QuoteOptionValue(const char* value) {
    size_t len_with_escapes = 0;
    bool needs_quoting = false;
    for (const char* p = value; *p; ++p) {
        if (*p == ' ' || *p == '\'' || *p == '\\') {
            needs_quoting = true;
            if (*p != ' ') {
                ++len_with_escapes;
            }
        }
        ++len_with_escapes;
    }
    if (!needs_quoting) {
        return {value, len_with_escapes};
    }

    std::string quoted;
    quoted.reserve(len_with_escapes + 2);
    quoted += '\'';
    for (const char* p = value; *p; ++p) {
        switch (*p) {
            case '\\':
            case '\'':
                quoted += '\\';
                [[fallthrough]];
            default:
                quoted += *p;
        }
    }
    quoted += '\'';
    return quoted;
}

template <typename T>
Dsn MakeDsn(const T& values) {
    std::string result;
    for (const auto& [key, value] : values) {
        result += key + '=' + QuoteOptionValue(value.c_str()) + ' ';
    }
    if (!result.empty()) {
        result.pop_back();
    }
    return Dsn{result};
}

}  // namespace

Dsn detail::WithEndpoint(
    const Dsn& dsn,
    const std::string& host,
    const std::string& port,
    const clients::dns::AddrVector& addresses
) {
    std::map<std::string, std::string> options;
    ParseDSNOptions(dsn, [&options](PQconninfoOption* opt) {
        if (std::strcmp(opt->keyword, "hostaddr") != 0 && std::strcmp(opt->keyword, "target_session_attrs") != 0) {
            options.emplace(opt->keyword, opt->val);
        }
    });
    options["host"] = host;
    options["port"] = port;
    if (!addresses.empty()) {
        std::vector<std::string> addrs;
        for (const auto& addr : addresses) {
            addrs.push_back(addr.PrimaryAddressString());
        }
        options["host"] = JoinDsnValues(std::vector<std::string>(addrs.size(), host));
        options["hostaddr"] = JoinDsnValues(addrs);
    }
    std::string result;
    for (const auto& [key, value] : options) {
        if (!result.empty()) {
            result += ' ';
        }
        // Always quote: explicit empty values and whitespace in credentials must
        // survive rebuilding the DSN. Leave the existing DSN builders unchanged.
        result += key + "='";
        for (const char c : value) {
            if (c == '\\' || c == '\'') {
                result += '\\';
            }
            result += c;
        }
        result += '\'';
    }
    return Dsn{std::move(result)};
}

void detail::DsnAddressHints::Update(Entries entries) { entries_.Assign(std::move(entries)); }

Dsn detail::DsnAddressHints::Resolve(
    const Dsn& dsn,
    clients::dns::Resolver& resolver,
    engine::Deadline deadline
) const {
    const auto entries = entries_.Read();
    if (!entries->has_value()) {
        // Explicit bootstrap hosts are configured by the user, not discovered.
        return ResolveDsnHostaddrs(dsn, resolver, deadline);
    }
    const auto options = OptionsFromDsn(dsn);
    const auto it = entries->value().find({options.host, options.port});
    const bool has_hint = it != entries->value().end() && !it->second.expires.IsReached();
    clients::dns::AddrVector addresses;
    try {
        // With a hint we can use a cached answer or start a lookup without waiting.
        addresses = resolver.Resolve(options.host, has_hint ? engine::Deadline::Passed() : deadline);
    } catch (const clients::dns::NotResolvedException&) {
        if (!has_hint) {
            throw;
        }
        addresses = it->second.addresses;
    }
    if (addresses.empty()) {
        throw clients::dns::NotResolvedException{"SVCB target has no addresses"};
    }
    // Keep the target in pool keys. Only libpq sees the service identity and the target's IPs.
    return detail::WithEndpoint(dsn, cluster_host_, options.port, addresses);
}

DsnList SplitByHost(const Dsn& dsn) {
    std::ostringstream options;
    const auto hap = ParseDSNOptions(dsn, [&options](PQconninfoOption* opt) {
        // Ignore target_session_attrs
        if (std::strcmp(opt->keyword, "target_session_attrs") != 0) {
            options << " " << opt->keyword << "=" << QuoteOptionValue(opt->val);
        }
    });

    const auto& hosts = hap.hosts;
    const auto& ports = hap.ports;
    DsnList res;
    if (hosts.empty()) {
        // default host, just return the options string
        if (ports.size() > 1) {
            throw InvalidDSN{DsnMaskPassword(dsn), "Invalid port options count"};
        }
        if (!ports.empty()) {
            options << " port=" << ports.front();
        }
        res.emplace_back(options.str());
    } else {
        if (ports.size() > 1 && ports.size() != hosts.size()) {
            throw InvalidDSN{DsnMaskPassword(dsn), "Invalid port options count"};
        }
        // NOLINTNEXTLINE(readability-qualified-auto)
        for (auto host = hosts.begin(); host != hosts.end(); ++host) {
            std::ostringstream os;
            os << "host=" << *host;
            if (ports.size() == 1) {
                os << " port=" << ports.front();
            } else if (!ports.empty()) {
                os << " port=" << ports[host - hosts.begin()];
            }
            os << options.str();
            res.emplace_back(os.str());
        }
    }

    return res;
}

std::string MakeDsnNick(const Dsn& dsn, bool escape) {
    std::map<std::string, std::string> opt_dict{{"host", kPostgreSQLDefaultHost}, {"port", kPostgreSQLDefaultPort}};

    const auto hap = ParseDSNOptions(dsn, [&opt_dict](PQconninfoOption* opt) { opt_dict[opt->keyword] = opt->val; });

    const auto& hosts = hap.hosts;
    if (!hosts.empty()) {
        opt_dict["host"] = hosts.front();
    }

    const auto& ports = hap.ports;
    if (!ports.empty()) {
        opt_dict["port"] = ports.front();
    }

    std::string dsn_str;
    std::array<const char*, 4> keys = {"user", "host", "port", "dbname"};
    std::array<char, 3> delims = {'@', ':', '/'};
    for (size_t i = 0; i < keys.size(); ++i) {
        const auto& key = keys[i];
        if (opt_dict[key].empty()) {
            continue;
        }

        if (i != 0) {
            dsn_str += escape ? '_' : delims[i - 1];
        }
        dsn_str += opt_dict[key];
    }

    if (escape) {
        const auto garbage = std::ranges::remove_if(dsn_str, [](char c) {
            return !std::isalpha(c) && !std::isdigit(c) && c != '_';
        });
        dsn_str.erase(garbage.begin(), garbage.end());
    }
    return dsn_str;
}

DsnOptions OptionsFromDsn(const Dsn& dsn) {
    DsnOptions options;
    const auto hap = ParseDSNOptions(dsn, [&options](PQconninfoOption* opt) {
        const std::string keyword = opt->keyword;
        if (options.dbname.empty() && keyword == "dbname") {
            options.dbname = opt->val;
        }
    });
    options.host = hap.hosts.empty() ? kPostgreSQLDefaultHost : hap.hosts.front();
    if (!hap.ports.empty()) {
        options.port = hap.ports.front();
    }
    return options;
}

std::string GetHostPort(const Dsn& dsn) {
    auto options = OptionsFromDsn(dsn);
    std::string host_port = std::move(options.host);
    if (!options.port.empty()) {
        host_port += ':';
        host_port += options.port;
    }
    return host_port;
}

std::string DsnCutPassword(const Dsn& dsn) {
    OptionsHandle opts = {nullptr, &PQconninfoFree};
    try {
        opts = MakeDSNOptions(dsn);
    } catch (const InvalidDSN&) {
        return {};
    }

    std::string cleared;
    const std::string password = "password";

    auto* opt = opts.get();
    while (opt != nullptr && opt->keyword != nullptr) {
        if (opt->val != nullptr && opt->keyword != password) {
            cleared += std::string(opt->keyword) + '=' + std::string(opt->val) + ' ';
        }
        ++opt;
    }
    return cleared;
}

std::string DsnMaskPassword(const Dsn& dsn) {
    // libpq accepts both designators for the URI form, see
    // https://www.postgresql.org/docs/current/libpq-connect.html#LIBPQ-CONNSTRING-URIS
    static constexpr std::string_view pg_url_starts[]{"postgresql://", "postgres://"};
    static constexpr USERVER_NAMESPACE::utils::Re2Replacement url_replace{"\\1***\\2"};
    static constexpr USERVER_NAMESPACE::utils::Re2Replacement option_replace{"\\1***"};
    const auto is_url = std::ranges::any_of(pg_url_starts, [&dsn](std::string_view pg_url_start) {
        return dsn.GetUnderlying().starts_with(pg_url_start);
    });
    if (is_url) {
        static const USERVER_NAMESPACE::utils::regex kUrlRe("^(postgres(?:ql)?://[^:]*:)[^@]+(@)");
        static const USERVER_NAMESPACE::utils::regex kOptionRe("\\b(password=)[^&]+");
        auto masked = regex_replace(dsn.GetUnderlying(), kUrlRe, url_replace);
        masked = regex_replace(masked, kOptionRe, option_replace);
        return masked;
    } else {
        // (\bpassword\s*=\s*)            # option keyword
        // (?:                            # followed by
        //   (?:'(?:(?:\\['\\])|[^'])+')  # a single-quoted value
        //                                # with escaped ' or \ symbols
        //   |                            # or
        //   \S+                          # a sequence without spaces
        // )
        static const USERVER_NAMESPACE::utils::regex
            kOptionRe(R"~((\bpassword\s*=\s*)(?:(?:'(?:(?:\\['\\])|[^'])+')|\S+))~");
        auto masked = regex_replace(dsn.GetUnderlying(), kOptionRe, option_replace);
        return masked;
    }
}

std::string EscapeHostName(const std::string& hostname, char escape_char) {
    auto escaped = hostname;
    std::replace_if(
        escaped.begin(),
        escaped.end(),
        [](char c) { return !std::isalpha(c) && !std::isdigit(c); },
        escape_char
    );
    return escaped;
}

Dsn ResolveDsnHostaddrs(const Dsn& dsn, clients::dns::Resolver& resolver, engine::Deadline deadline) {
    std::vector<std::pair<std::string, std::string>> values;
    bool has_addrs{false};
    auto hap = ParseDSNOptions(dsn, [&values, &has_addrs](PQconninfoOption* opt) {
        if (std::strcmp(opt->keyword, "hostaddr") == 0) {
            has_addrs = has_addrs || *opt->val;  // empty hostaddr does not count
        }
        values.emplace_back(opt->keyword, opt->val);
    });

    if (has_addrs || hap.hosts.empty()) {
        return dsn;
    }

    if (hap.ports.size() > 1 && hap.ports.size() != hap.hosts.size()) {
        throw InvalidDSN{DsnMaskPassword(dsn), "Invalid port options count"};
    }

    std::vector<std::string> names;
    std::vector<std::string> ports;
    std::vector<std::string> addrs;

    if (hap.ports.size() == 1) {
        std::swap(ports, hap.ports);
    }

    for (size_t i = 0; i < hap.hosts.size(); ++i) {
        try {
            for (const auto& addr : resolver.Resolve(hap.hosts[i], deadline)) {
                names.push_back(hap.hosts[i]);
                addrs.push_back(addr.PrimaryAddressString());
                if (!hap.ports.empty()) {
                    ports.push_back(hap.ports[i]);
                }
            }
        } catch (const clients::dns::NotResolvedException& ex) {
            LOG_LIMITED_WARNING() << "Could not resolve " << hap.hosts[i] << ex;
        }
    }

    if (names.empty()) {
        throw InvalidDSN{DsnMaskPassword(dsn), "Could not resolve any hosts"};
    }

    values.emplace_back("host", JoinDsnValues(names));
    values.emplace_back("hostaddr", JoinDsnValues(addrs));
    if (!ports.empty()) {
        values.emplace_back("port", JoinDsnValues(ports));
    }

    return MakeDsn(values);
}

}  // namespace storages::postgres

USERVER_NAMESPACE_END
