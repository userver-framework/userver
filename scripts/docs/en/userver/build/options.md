# Build options


@anchor userver_libraries
## The list of userver libraries

userver is split into multiple CMake libraries.

| CMake target               | CMake option to enable building the library       | Component for install | Main documentation page                                   |
|----------------------------|---------------------------------------------------|-----------------------|-----------------------------------------------------------|
| `userver::universal`       | Always on                                         | `universal`           | @ref scripts/docs/en/index.md                             |
| `userver::universal-utest` | `USERVER_FEATURE_UTEST` (`ON` by default)         | `universal`           | @ref scripts/docs/en/userver/testing.md                   |
| `userver::core`            | `USERVER_FEATURE_CORE` (`ON` by default)          | `core`                | @ref scripts/docs/en/index.md                             |
| `userver::utest`           | `USERVER_FEATURE_CORE` + `USERVER_FEATURE_UTEST`  | `core`                | @ref scripts/docs/en/userver/testing.md                   |
| `userver::ubench`          | `USERVER_FEATURE_CORE` + `USERVER_FEATURE_UTEST`  | `core`                | @ref scripts/docs/en/userver/testing.md                   |
| `userver::chaotic`         | `USERVER_FEATURE_CHAOTIC` (`ON` by default)       | `chaotic`             | @ref scripts/docs/en/userver/chaotic.md                   |
| `userver::grpc`            | `USERVER_FEATURE_GRPC`                            | `grpc`                | @ref scripts/docs/en/userver/grpc/grpc.md                 |
| `userver::grpc-utest`      | `USERVER_FEATURE_GRPC` + `USERVER_FEATURE_UTEST`  | `grpc`                | @ref scripts/docs/en/userver/grpc/grpc.md                 |
| `userver::mongo`           | `USERVER_FEATURE_MONGODB`                         | `mongo`               | @ref scripts/docs/en/userver/mongodb.md                   |
| `userver::postgresql`      | `USERVER_FEATURE_POSTGRESQL`                      | `postgresql`          | @ref scripts/docs/en/userver/pg/driver.md                 |
| `userver::redis`           | `USERVER_FEATURE_REDIS`                           | `redis`               | @ref scripts/docs/en/userver/redis.md                     |
| `userver::redis-utest`     | `USERVER_FEATURE_REDIS` + `USERVER_FEATURE_UTEST` | `redis`               | @ref scripts/docs/en/userver/redis.md                     |
| `userver::clickhouse`      | `USERVER_FEATURE_CLICKHOUSE`                      | `clickhouse`          | @ref scripts/docs/en/userver/clickhouse/driver.md         |
| `userver::kafka`           | `USERVER_FEATURE_KAFKA`                           | `kafka`               | @ref scripts/docs/en/userver/kafka.md                     |
| `userver::kafka-utest`     | `USERVER_FEATURE_KAFKA` + `USERVER_FEATURE_UTEST` | `kafka`               | @ref scripts/docs/en/userver/kafka.md                     |
| `userver::rabbitmq`        | `USERVER_FEATURE_RABBITMQ`                        | `rabbitmq`            | @ref scripts/docs/en/userver/rabbitmq_driver.md           |
| `userver::mysql`           | `USERVER_FEATURE_MYSQL`                           | `mysql`               | @ref scripts/docs/en/userver/mysql/mysql_driver.md        |
| `userver::rocks`           | `USERVER_FEATURE_ROCKS`                           | `rocks`               | TODO                                                      |
| `userver::sqlite`          | `USERVER_FEATURE_SQLITE`                          | `sqlite`              | @ref scripts/docs/en/userver/sqlite/sqlite_driver.md      |
| `userver::odbc`            | `USERVER_FEATURE_ODBC`                            | `odbc`                | @ref scripts/docs/en/userver/odbc.md                      |
| `userver::ydb`             | `USERVER_FEATURE_YDB`                             | `ydb`                 | @ref scripts/docs/en/userver/ydb.md                       |
| `userver::sqs`             | `USERVER_FEATURE_SQS`                             | `sqs`                 | @ref scripts/docs/en/userver/libraries/sqs.md             |
| `userver::otlp`            | `USERVER_FEATURE_OTLP`                            | `otlp`                | @ref opentelemetry "OpenTelemetry Protocol"               |
| `userver::s3api`           | `USERVER_FEATURE_S3API`                           | `s3api`               | @ref scripts/docs/en/userver/libraries/s3api.md           |
| `userver::kv-cache`        | `USERVER_FEATURE_KV_CACHE`                        | `kv-cache`            | @ref scripts/docs/en/userver/libraries/kv-cache.md        |
| `userver::multi_index_lru` | `USERVER_FEATURE_MULTI_INDEX_LRU`                 | `multi_index_lru`     | @ref scripts/docs/en/userver/libraries/multi_index_lru.md |
| `userver::easy`            | `USERVER_FEATURE_EASY`                            | `easy`                | @ref scripts/docs/en/userver/libraries/easy.md            |
| `userver::grpc-reflection` | `USERVER_FEATURE_GRPC_REFLECTION`                 | `grpc-reflection`     | @ref scripts/docs/en/userver/libraries/grpc-reflection.md |

Make sure to:

1. Enable the CMake options to build the libraries you need
2. Link against the libraries

The details vary depending on the method of building userver:

* `find_package` + CPM + CMake Presets as used in @ref service_templates "service templates"
* @ref userver_install "userver install"
* @ref userver_cpm "CPM"
* @ref userver_conan "Conan"


@anchor cmake_options
## CMake options

To explicitly specialize the compiler, use the cmake options `CMAKE_C_COMPILER` and `CMAKE_CXX_COMPILER`.
For example, to use `clang-12` compiler, install it and add the following options to cmake Configure:

```shell
cmake ... -DCMAKE_C_COMPILER=clang-12 -DCMAKE_CXX_COMPILER=clang++-12
```

The exact format of setting cmake options varies depending on the method of building userver:

* `find_package` + CPM + CMake Presets as used in @ref service_templates "service templates"
* @ref userver_install "userver install"

### CMake options for selecting userver libraries to build

| Option                            | Description                                                                       | Default                                                     |
|-----------------------------------|-----------------------------------------------------------------------------------|-------------------------------------------------------------|
| `USERVER_FEATURE_CORE`            | Provide a core library with coroutines, otherwise build only `userver::universal` | `ON`                                                        |
| `USERVER_FEATURE_CHAOTIC`         | Provide chaotic-codegen for jsonschema                                            | `ON`                                                        |
| `USERVER_FEATURE_UTEST`           | Provide `utest` and `ubench` for unit testing and benchmarking coroutines         | `${USERVER_FEATURE_CORE}`                                   |
| `USERVER_FEATURE_TESTSUITE`       | Enable functional tests via testsuite                                             | `ON`                                                        |
| `USERVER_FEATURE_MONGODB`         | Provide asynchronous driver for MongoDB                                           | `${USERVER_BUILD_ALL_COMPONENTS}`                NOT `*BSD` |
| `USERVER_FEATURE_POSTGRESQL`      | Provide asynchronous driver for PostgreSQL                                        | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_REDIS`           | Provide asynchronous driver for Redis                                             | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_CLICKHOUSE`      | Provide asynchronous driver for ClickHouse                                        | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_GRPC`            | Provide asynchronous driver for gRPC                                              | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_KAFKA`           | Provide asynchronous driver for Apache Kafka                                      | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_RABBITMQ`        | Provide asynchronous driver for RabbitMQ (AMQP 0-9-1)                             | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_MYSQL`           | Provide asynchronous driver for MySQL/MariaDB                                     | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_ROCKS`           | Provide asynchronous driver for RocksDB                                           | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_SQLITE`          | Provide asynchronous driver for SQLite                                            | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_ODBC`            | Provide asynchronous driver for ODBC                                              | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_YDB`             | Provide asynchronous driver for YDB                                               | `${USERVER_BUILD_ALL_COMPONENTS}` AND C++ standard >= 20    |
| `USERVER_FEATURE_SQS`             | Provide SQS JSON client                                                           | `OFF`                                                       |
| `USERVER_FEATURE_OTLP`            | Provide Logger for OpenTelemetry protocol                                         | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_GRPC_REFLECTION` | Provide reflection service for gRPC                                               | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_S3API`           | Provide S3 client for gRPC                                                        | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_EASY`            | Provide library for easy prototyping                                              | `${USERVER_BUILD_ALL_COMPONENTS}`                           |
| `USERVER_FEATURE_KV_CACHE`        | Provide a local key-value cache                                         | `USERVER_BUILD_ALL_COMPONENTS` AND `USERVER_FEATURE_CORE`      |
| `USERVER_FEATURE_MULTI_INDEX_LRU` | Provide library for Multi Index LRU containers                                    | `${USERVER_BUILD_ALL_COMPONENTS}`                           |


### CMake options for building everything

@see @ref scripts/docs/en/userver/build/userver.md

| Option                         | Description                                                                                          | Default |
|--------------------------------|------------------------------------------------------------------------------------------------------|---------|
| `USERVER_BUILD_ALL_COMPONENTS` | Build all userver libraries compatible with the host except for ones disabled by `USERVER_FEATURE_*` | `OFF`   |
| `USERVER_BUILD_TESTS`          | Build unit tests, functional tests and benchmarks for userver itself                                 | `OFF`   |
| `USERVER_BUILD_SAMPLES`        | Install userver samples; also build them when `USERVER_BUILD_TESTS` is `ON`                          | `OFF`   |

### CMake options for features that are unavailable for some platforms

@see @ref scripts/docs/en/userver/build/dependencies.md

| Option                                 | Description                                                                                                       | Default                                     |
|----------------------------------------|-------------------------------------------------------------------------------------------------------------------|---------------------------------------------|
| `USERVER_FEATURE_CRYPTOPP_BLAKE2`      | Provide wrappers for blake2 algorithms of crypto++                                                                | `ON`                                        |
| `USERVER_FEATURE_PATCH_LIBPQ`          | Apply patches to the libpq (add portals support), requires `libpq.a`                                              | `ON`                                        |
| `USERVER_FEATURE_SIMD_BASE64`          | Use SIMD-accelerated aklomp/base64 for Base64 encoding and decoding instead of crypto++                           | `ON`                                        |
| `USERVER_FEATURE_REDIS_TLS`            | SSL/TLS support for Redis driver. Use with `"secure_connection": true` secdist option for @ref components::Redis  | `OFF`                                       |
| `USERVER_FEATURE_STACKTRACE`           | Allow capturing stacktraces using `boost::stacktrace`                                                             | `ON` except for macOS, `*BSD`, old Boost, or when `Boost::stacktrace_backtrace` is missing |
| `USERVER_FEATURE_JEMALLOC`             | Use jemalloc memory allocator                                                                                     | `ON`                                        |
| `USERVER_FEATURE_DWCAS`                | Require double-width compare-and-swap                                                                             | `ON`                                        |
| `USERVER_FEATURE_GRPC_CHANNELZ`        | Enable Channelz for gRPC                                                                                          | `ON` for "sufficiently new" gRPC versions   |
| `USERVER_MYSQL_ALLOW_BUGGY_LIBMARIADB` | Allows mysql driver to leak memory instead of aborting in some rare cases when linked against `libmariadb3<3.3.4` | `OFF`                                       |
| `USERVER_DISABLE_PHDR_CACHE`           | Disable caching of `dl_phdr_info` items, which interferes with `dlopen`. Does not disable `mlock` of the main binary | `ON` with sanitizers, or when GCC ≥ 12 (or Clang ≥ 15) **and** the runtime unwinder references `_dl_find_object`; otherwise `OFF` |
| `USERVER_DISABLE_RSEQ_ACCELERATION`    | Disable rseq-based optimizations, which may not work depending on kernel/glibc/distro/etc version                 | `OFF` for x86 Linux, `ON` otherwise         |
| `USERVER_FEATURE_UBOOST_CORO`          | Build with the vendored Boost.Context and Boost.Coroutine2, needed for sanitizer builds                           | `OFF` on arm64 macOS or with Boost 1.92 and newer, `ON` otherwise |
| `USERVER_FEATURE_STACK_USAGE_MONITOR`  | Enable coroutine stack usage monitor if available                                                                 | `ON`                                        |


### CMake options for downloading userver dependencies

| Option                                   | Description                                                                             | Default                              |
|------------------------------------------|-----------------------------------------------------------------------------------------|--------------------------------------|
| `USERVER_DOWNLOAD_PACKAGES`              | Download missing third party packages and use the downloaded versions                   | `ON`                                 |
| `USERVER_DOWNLOAD_PACKAGE_BOOST`         | Download and setup Boost C++ if no Boost of matching version was found                  | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_BASE64`        | Download and setup aklomp/base64 if no aklomp/base64 of matching version was found      | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_BROTLI`        | Download and setup Brotli if no Brotli of matching version was found                    | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_CARES`         | Download and setup c-ares if no c-ares of matching version was found                    | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_CCTZ`          | Download and setup cctz if no cctz of matching version was found                        | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_CLICKHOUSECPP` | Download and setup clickhouse-cpp                                                       | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_CRYPTOPP`      | Download and setup CryptoPP if no CryptoPP of matching version was found                | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_CURL`          | Download and setup libcurl if no libcurl of matching version was found                  | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_FMT`           | Download and setup Fmt if no Fmt of matching version was found                          | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_GBENCH`        | Download and setup gbench if no gbench of matching version was found                    | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_GRPC`          | Download and setup gRPC if no gRPC of matching version was found                        | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_GTEST`         | Download and setup gtest if no gtest of matching version was found                      | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_PROTOBUF`      | Download and setup Protobuf if no Protobuf of matching version was found                | `${USERVER_DOWNLOAD_PACKAGE_GRPC}`   |
| `USERVER_DOWNLOAD_PACKAGE_KAFKA`         | Download and setup librdkafka if no librdkafka matching version was found               | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_SIMDJSON`      | Download simdjson if a compatible version is unavailable                                | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_YDBCPPSDK`     | Download and setup ydb-cpp-sdk if no ydb-cpp-sdk of matching version was found          | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_YDBCPPSDK_VERSION`              | ydb-cpp-sdk version to find or download                                                  | `3.25.0`                             |
| `USERVER_DOWNLOAD_PACKAGE_AWSSDK`        | Download and setup AWS SDK for C++ if no AWS SDK of matching version was found          | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_C_ARES`        | Download and setup libc-ares if no libc-ares of matching version was found              | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_LIBEV`         | Download and setup libev if no libev of matching version was found                      | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_LIBNGHTTP2`    | Download and setup libnghttp2 if no libnghttp2 of matching version was found            | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_DOWNLOAD_PACKAGE_YAMLCPP`       | Download and setup libyaml-cpp if no libyaml-cpp of matching version was found          | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_FORCE_DOWNLOAD_PACKAGES`        | Download all possible third-party packages even if there is an installed system package | `OFF`                                |
| `USERVER_FORCE_DOWNLOAD_ABSEIL`          | Download Abseil even if it exists in a system                                           | `${USERVER_DOWNLOAD_PACKAGES}`       |
| `USERVER_FORCE_DOWNLOAD_BOOST`           | Download Boost C++ even if it exists in a system                                        | `${USERVER_FORCE_DOWNLOAD_PACKAGES}` |
| `USERVER_FORCE_DOWNLOAD_CURL`            | Download Curl even if it exists in a system                                             | `${USERVER_FORCE_DOWNLOAD_PACKAGES}` |
| `USERVER_FORCE_DOWNLOAD_PROTOBUF`        | Download Protobuf even if there is an installed system package                          | `${USERVER_FORCE_DOWNLOAD_PACKAGES}` |
| `USERVER_FORCE_DOWNLOAD_GRPC`            | Download gRPC even if there is an installed system package                              | `${USERVER_FORCE_DOWNLOAD_PACKAGES}` |
| `USERVER_FORCE_DOWNLOAD_KAFKA`           | Download librdkafka even if there is an installed system package                        | `${USERVER_FORCE_DOWNLOAD_PACKAGES}` |
| `USERVER_FORCE_DOWNLOAD_FMT`             | Download Fmt even if there is an installed system package                               | `${USERVER_FORCE_DOWNLOAD_PACKAGES}` |

### CMake options for paths to dependencies

| Option                                | Description                                                                                                             | Default                            |
|---------------------------------------|-------------------------------------------------------------------------------------------------------------------------|------------------------------------|
| `USERVER_PYTHON_PATH`                 | Path to the python3 binary for use in testsuite tests                                                                   | `python3`                          |
| `USERVER_PG_SERVER_INCLUDE_DIR`       | Path to the folder with @ref postgres_deps_versions "PostgreSQL server headers", e.g. /usr/include/postgresql/15/server | autodetected                       |
| `USERVER_PG_SERVER_LIBRARY_DIR`       | Path to the folder with @ref postgres_deps_versions "PostgreSQL server libraries", e.g. /usr/lib/postgresql/15/lib      | autodetected                       |
| `USERVER_PG_INCLUDE_DIR`              | Path to the folder with @ref postgres_deps_versions "PostgreSQL libpq headers", e.g. /usr/local/include                 | autodetected                       |
| `USERVER_PG_LIBRARY_DIR`              | Path to the folder with @ref postgres_deps_versions "PostgreSQL libpq libraries", e.g. /usr/local/lib                   | autodetected                       |
| `USERVER_GOOGLE_COMMON_PROTOS_TARGET` | Name of cmake target preparing google common proto library                                                              | Builds `userver-api-common-protos` |
| `USERVER_GOOGLE_COMMON_PROTOS`        | Path to the folder with google common proto files                                                                       | Downloads automatically            |
| `USERVER_OPENTELEMETRY_PROTO`         | Path to the folder with OpenTelemetry proto files                                                                       | Downloads automatically            |

### CMake options for various compilation modes

| Option                                 | Description                                                                                                | Default                                                     |
|----------------------------------------|------------------------------------------------------------------------------------------------------------|-------------------------------------------------------------|
| `USERVER_CHECK_PACKAGE_VERSIONS`       | Check package versions                                                                                     | `ON`                                                        |
| `USERVER_SANITIZE`                     | Build with sanitizers. Combine values via 'val1 val2'. Available: `addr`, `mem`, `ub`, and [thread][tsan]. Not supported on macOS (silently disabled) | (no sanitizers)                                             |
| `USERVER_SANITIZE_BLACKLIST`           | Path to file that is passed to the -fsanitize-blacklist option                                             | (no blacklist)                                              |
| `USERVER_USE_LD`                       | Linker to use, e.g. `gold` or `lld`                                                                        | `lld` for Clang, system linker otherwise (typically GNU ld) |
| `USERVER_USE_STATIC_LIBS`              | Tries to find all dependencies as static libraries                                                         | `ON` for `Clang` not older than `14` version                |
| `USERVER_USE_CCACHE`                   | Use ccache if present, disable for benchmarking build times                                                | `ON`                                                        |
| `USERVER_LTO`                          | Use link time optimizations (SEE NOTE BELOW)                                                               | `OFF`                                                       |
| `USERVER_LTO_CACHE`                    | Use LTO cache if present, disable for benchmarking build times                                             | `ON`                                                        |
| `USERVER_LTO_CACHE_DIR`                | LTO cache directory                                                                                        | `${CMAKE_CURRENT_BINARY_DIR}/.ltocache`                     |
| `USERVER_LTO_CACHE_SIZE_MB`            | LTO cache size limit in MB                                                                                 | `6000`                                                      |
| `USERVER_DEBUG_INFO_COMPRESSION`       | Linker and compiler debug info compression algorithm (z, zstd, none, auto)                                 | `auto`                                                      |
| `USERVER_PGO_GENERATE`                 | Generate PGO profile                                                                                       | `OFF`                                                       |
| `USERVER_PGO_USE`                      | Path to PGO profile file                                                                                   | (no path)                                                   |
| `USERVER_COMPILATION_TIME_TRACE`       | Generate Clang compilation time trace                                                                      | `OFF`                                                       |
| `USERVER_NO_WERROR`                    | Do not treat warnings as errors                                                                            | `ON`                                                        |
| `USERVER_FEATURE_ERASE_LOG_WITH_LEVEL` | Logs of this and below levels are removed from binary. Possible values: trace, info, debug, warning, error | `OFF`                                                       |
| `USERVER_PIP_USE_SYSTEM_PACKAGES`      | Use system python packages inside venv. Useful for Docker, CI and other controlled environments            | `OFF`                                                       |
| `USERVER_PIP_OPTIONS`                  | Options for all pip calls. Useful for passing `--no-index` option to prevent network usage                 | (no options)                                                |
| `USERVER_PIP_USE_UV`                   | Use `uv` tool for creating Python virtual environments instead of the built-in `venv` and `pip`            | `ON` if `uv` is available, `OFF` otherwise                  |
| `USERVER_INSTALL`                      | Build userver for further installation                                                                     | `OFF`                                                       |
| `USERVER_INSTALL_MULTIPACKAGE`         | Whether create per-component packages                                                                      | `OFF`                                                       |
| `USERVER_CONAN`                        | Build userver using Conan packages                                                                         | `ON` if build is launched from Conan, `OFF` otherwise       |
| `USERVER_CHAOTIC_FORMAT`               | Whether to format generated code if FORMAT option is missing                                               | `ON`                                                        |

@warning Using LTO can lead to [some problems](https://github.com/userver-framework/userver/issues/242). We don't
         recommend using `USERVER_LTO` or consider using thread pinning schedulers (see @ref engine::TaskQueueType
         for a list of queues and `task-processor-queue` static config option of
         @ref components::ManagerControllerComponent for a ways to choose a queue).

[tsan]: https://github.com/userver-framework/userver/blob/develop/cmake/tsan.suppressions.txt

## ThreadSanitizer

TSan does not see synchronization in the libraries that are built without it, and reports false data races for the
objects that go through them. A gRPC service may get thousands of such reports with gRPC from a system package. Protobuf
from a system package may even crash in GCC builds with TSan, because TSan changes the layout of some of its classes.

Let userver build these libraries and pass the TSan flag to all the targets. `USERVER_SANITIZE=thread` alone does not
add it to the downloaded libraries:

```shell
cmake -S./ -B./build_tsan \
    -DCMAKE_BUILD_TYPE=Debug \
    -DUSERVER_SANITIZE=thread \
    -DCMAKE_C_FLAGS="-fsanitize=thread" \
    -DCMAKE_CXX_FLAGS="-fsanitize=thread" \
    -DUSERVER_FORCE_DOWNLOAD_GRPC=ON \
    -DUSERVER_FORCE_DOWNLOAD_PROTOBUF=ON \
    -GNinja
```

Run the program with the [suppressions][tsan] of userver:

```shell
TSAN_OPTIONS="suppressions=/path/to/userver/cmake/tsan.suppressions.txt" ./your_service
```

TSan builds with GCC need GCC 14 or newer. In such builds also:

- add `-DUSERVER_DEBUG_INFO_COMPRESSION=z` to the CMake options. TSan from GCC 14 may fail to read debug info compressed
  with zstd. Then it does not know file names, and the suppressions with file names do not work;
- set the environment variable `USERVER_ENABLE_STACK_USAGE_MONITOR=0`, otherwise TSan may hang while it prints a report.

With `-DUSERVER_FORCE_DOWNLOAD_BOOST=ON` also add `-DBOOST_CONTEXT_IMPLEMENTATION=ucontext` and append
`-DBOOST_USE_TSAN -DBOOST_USE_UCONTEXT` to `CMAKE_CXX_FLAGS`.

If TSan fails with `unexpected memory mapping`, including during the build, disable address space randomization for that
command, for example `setarch $(uname -m) -R cmake --build ./build_tsan`.

## Static linking

It is possible to build userver based services with libraries statically linked in.

@warning The support is platform-dependent; as a result, some libraries on some platforms may be linked dynamically. Feel free to provide a PR to support your favourite platform.

Userver does not build dynamic libraries itself, but most of its dependencies do. CMake (by default) prefers dynamic libraries on Unix-like operating systems.

- Use `USERVER_USE_STATIC_LIBS=ON` CMake option to prefer static libraries for all userver dependencies (ON by default for "sufficiently new" `Clang` versions).
With the option, CMake tries to find all dependencies as static libraries (and dependencies of dependencies), fallbacks to dynamic libraries when no static found.
- To link statically with `libstdc++` or `libc++`, use `CMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc"`.
- To force fully static binary (with statically linked `libc`), use `CMAKE_EXE_LINKER_FLAGS="-static"`. In such case, all dependencies must be provided as static libraries. Also `userver` must be built with `USERVER_DISABLE_PHDR_CACHE=ON` (without this flag, it can lead to endless memory allocation).

Some dependencies usually should be built from source for statically linked executable:
1. `Curl`. Use `USERVER_FORCE_DOWNLOAD_CURL=ON` to download and build Curl from source.
2. `cctz`, `yaml-cpp`, `fmt` often have no static libraries in their packages, so they should be built from source and installed in your host system (for instance, in `/usr/local`).

## PGO (clang)

PGO compilation consists of 2 compilation stages: profile collecting and compilation with PGO.
You can use PGO compilation doing the following steps:

1) configure userver AND your service with cmake option `-DUSERVER_PGO_GENERATE=ON`, compile the service;
2) run the resulting binary under the production-like workload to collect profile;
3) run llvm-profdata to convert profraw profile data format into profdata:
   ```sh
   llvm-profdata merge -output=code.profdata default.profraw
   ```
4) configure userver AND your service with cmake option `-DUSERVER_PGO_USE=<path_to_profdata>`, compile the service.

The resulting binary should be 2-15% faster than without PGO, depending on the code and workload.

----------

@htmlonly <div class="bottom-nav"> @endhtmlonly
⇦ @ref scripts/docs/en/userver/build/dependencies.md | @ref scripts/docs/en/userver/build/userver.md ⇨
@htmlonly </div> @endhtmlonly
