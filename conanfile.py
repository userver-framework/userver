# pylint: disable=no-member
import os
import platform

from conan import ConanFile
from conan.errors import ConanInvalidConfiguration
from conan.tools.build import check_min_cppstd
from conan.tools.cmake import CMake
from conan.tools.cmake import cmake_layout
from conan.tools.cmake import CMakeDeps
from conan.tools.cmake import CMakeToolchain
from conan.tools.files import copy
from conan.tools.files import export_conandata_patches
from conan.tools.files import get
from conan.tools.scm import Git

required_conan_version = '>=2.8.0'  # pylint: disable=invalid-name


class UserverConan(ConanFile):
    name = 'userver'
    description = 'The C++ Asynchronous Framework'
    topics = ('framework', 'coroutines', 'asynchronous')
    url = 'https://github.com/conan-io/conan-center-index'
    homepage = 'https://userver.tech/'
    license = 'Apache-2.0'
    package_type = 'static-library'

    settings = 'os', 'arch', 'compiler', 'build_type'
    options = {
        'fPIC': [True, False],
        'lto': [True, False],
        'with_jemalloc': [True, False],
        'with_mongodb': [True, False],
        'with_postgresql': [True, False],
        'with_postgresql_extra': [True, False],
        'with_redis': [True, False],
        'with_redis_tls': [True, False],
        'with_grpc': [True, False],
        'with_clickhouse': [True, False],
        'with_rabbitmq': [True, False],
        'with_utest': [True, False],
        'with_kafka': [True, False],
        'with_otlp': [True, False],
        'with_sqlite': [True, False],
        'with_easy': [True, False],
        'with_s3api': [True, False],
        'with_sqs': [True, False],
        'with_grpc_reflection': [True, False],
        'with_grpc_protovalidate': [True, False],
        'with_phdr_cache': [True, False],
    }

    default_options = {
        'fPIC': True,
        'lto': False,
        'with_jemalloc': (platform.system() != 'Darwin'),
        'with_mongodb': True,
        'with_postgresql': True,
        'with_postgresql_extra': False,
        'with_redis': True,
        'with_redis_tls': True,
        'with_grpc': True,
        'with_clickhouse': True,
        'with_rabbitmq': True,
        'with_utest': True,
        'with_kafka': True,
        'with_otlp': True,
        'with_sqlite': True,
        'with_easy': True,
        'with_s3api': True,
        'with_sqs': False,
        'with_grpc_reflection': True,
        'with_grpc_protovalidate': False,
        'with_phdr_cache': True,
        'mongo-c-driver/*:with_sasl': 'cyrus',
        'hiredis/*:with_ssl': True,
        'librdkafka/*:ssl': True,
        'librdkafka/*:sasl': True,
        're2/*:with_icu': True,
    }

    def source(self):
        known_version = (self.conan_data or {}).get('sources', {}).get(self.version)
        if known_version:
            get(self, **known_version, strip_root=True)
        else:
            # Running from develop branch, do nothing
            pass

    def export_sources(self):
        known_version = (self.conan_data or {}).get('sources', {}).get(self.version)
        if known_version:
            export_conandata_patches(self)
        else:
            # Running from develop branch, no patches
            git = Git(self)
            tracked_sources = git.included_files()
            # To speed up copying, we take only the root folders
            tracked_sources = {f.split('/')[0] for f in tracked_sources}
            for i in tracked_sources:
                copy(self, f'{i}*', self.recipe_folder, self.export_sources_folder)

    def layout(self):
        cmake_layout(self)

    def configure(self):
        if self.options.with_sqs:
            aws_options = self.options['aws-sdk-cpp']
            # The aws-sdk-cpp recipe enables these umbrella modules by default.
            # Keep the SQS component opt-in narrow and avoid building unrelated SDKs.
            for module in (
                'access-management',
                'identity-management',
                'monitoring',
                'queues',
                's3-encryption',
                'text-to-speech',
                'transfer',
            ):
                setattr(aws_options, module, False)
            aws_options.sqs = True

    def requirements(self):
        self.requires('base64/[>=0.5.2 <0.6]')
        self.requires('boost/[>=1.83 <1.88 || >=1.92]', transitive_headers=True)
        self.requires('c-ares/[^1.33]')
        self.requires('cctz/[^2.4]', transitive_headers=True)

        self.requires('concurrentqueue/[^1.0.5]', transitive_headers=True)

        self.requires('cryptopp/[^8.9]')
        self.requires('fmt/[>=8.1.1 <13]', transitive_headers=True)
        self.requires('libiconv/[^1.17]')
        self.requires('libnghttp2/[^1.61]')
        self.requires('libcurl/[>=7.86.0 <7.88 || >8.1.2]')
        self.requires('libev/[^4.33]')
        if self.settings.os == 'Linux':
            self.requires('liburing/[^2.4]')
        self.requires('openssl/[>=1.1 <4]')
        self.requires('rapidjson/[>=cci.20230929 <cci.20230930]', transitive_headers=True)
        self.requires('simdjson/5.4.1')
        self.requires('yaml-cpp/[>=0.8.0 <=0.9.0]')
        self.requires('zlib/[^1.3]')
        self.requires('zstd/[~1.5]')
        self.requires('icu/[>=74.1 <77]', force=True)
        self.requires('re2/[>=20251105]')

        if self.options.with_jemalloc:
            self.requires('jemalloc/[^5.3]')
        if self.options.with_grpc or self.options.with_clickhouse:
            self.requires('abseil/20260526.0', force=True)
        if self.options.with_grpc:
            self.requires(
                'grpc/[^1.83.0]',
                transitive_headers=True,
                transitive_libs=True,
            )
            self.requires(
                'protobuf/[>=6.33.0 <7]',
                transitive_headers=True,
                transitive_libs=True,
                force=True,
            )
            self.requires('googleapis/cci.20230501')
        if self.options.with_postgresql:
            # `run=True` required to find `pg_config` binary during `psycopg2` python module build
            # without system package. We use system package.
            #
            # `<16` is due to link errors `undefined reference to `gss_release_buffer'`
            self.requires('libpq/[>=14.9 <16]')
        if self.options.with_postgresql_extra:
            self.requires('openldap/[^2.6]')
            self.requires('krb5/[^1.21]')
        if self.options.with_mongodb or self.options.with_kafka:
            self.requires('cyrus-sasl/[^2.1]')
        if self.options.with_mongodb:
            self.requires(
                'mongo-c-driver/[^1.30]',
                transitive_headers=True,
                transitive_libs=True,
            )
        if self.options.with_redis:
            self.requires('hiredis/[^1.2]')
        if self.options.with_rabbitmq:
            self.requires('amqp-cpp/[^4.3]')
        if self.options.with_clickhouse:
            self.requires('clickhouse-cpp/[>=2.6.0 <3]')
            self.requires('lz4/[^1.10.0]', force=True)
        if self.options.with_utest:
            self.requires(
                'gtest/[>=1.15 <3]',
                transitive_headers=True,
                transitive_libs=True,
            )
            self.requires(
                'benchmark/[>=1.9 <3]',
                transitive_headers=True,
                transitive_libs=True,
            )
        if self.options.with_kafka:
            self.requires('librdkafka/[^2.6]')
        if self.options.with_sqlite:
            self.requires('sqlite3/[>=3.46.1 <5]')
        if self.options.with_s3api:
            self.requires('pugixml/[^1.14]')
        if self.options.with_sqs:
            self.requires(
                'aws-sdk-cpp/1.11.692',
                transitive_headers=True,
                transitive_libs=True,
            )
        if self.options.with_otlp:
            self.requires('opentelemetry-proto/[^1.3]')

    def build_requirements(self):
        self.tool_requires('protobuf/<host_version>')

    def validate(self):
        check_min_cppstd(self, 20)

        if self.settings.os == 'Windows':
            raise ConanInvalidConfiguration(
                'userver cannot be built on Windows',
            )

        if self.options.with_mongodb and self.dependencies['mongo-c-driver'].options.with_sasl != 'cyrus':
            raise ConanInvalidConfiguration(
                f'{self.ref} requires mongo-c-driver with_sasl cyrus',
            )

    def generate(self):
        tool_ch = CMakeToolchain(self)
        tool_ch.cache_variables['CMAKE_FIND_DEBUG_MODE'] = False

        tool_ch.cache_variables['USERVER_CONAN'] = True
        tool_ch.cache_variables['USERVER_INSTALL'] = True
        tool_ch.cache_variables['USERVER_DOWNLOAD_PACKAGES'] = True
        tool_ch.cache_variables['USERVER_FEATURE_DWCAS'] = True

        tool_ch.cache_variables['USERVER_LTO'] = self.options.lto
        tool_ch.cache_variables['USERVER_FEATURE_JEMALLOC'] = self.options.with_jemalloc
        tool_ch.cache_variables['USERVER_FEATURE_MONGODB'] = self.options.with_mongodb
        tool_ch.cache_variables['USERVER_FEATURE_POSTGRESQL'] = self.options.with_postgresql
        tool_ch.cache_variables['USERVER_FEATURE_PATCH_LIBPQ'] = self.options.with_postgresql_extra
        tool_ch.cache_variables['USERVER_FEATURE_REDIS'] = self.options.with_redis
        tool_ch.cache_variables['USERVER_FEATURE_REDIS_TLS'] = self.options.with_redis_tls
        tool_ch.cache_variables['USERVER_FEATURE_GRPC'] = self.options.with_grpc
        tool_ch.cache_variables['USERVER_FEATURE_CLICKHOUSE'] = self.options.with_clickhouse
        tool_ch.cache_variables['USERVER_FEATURE_RABBITMQ'] = self.options.with_rabbitmq
        tool_ch.cache_variables['USERVER_FEATURE_UTEST'] = self.options.with_utest
        tool_ch.cache_variables['USERVER_FEATURE_TESTSUITE'] = self.options.with_utest
        tool_ch.cache_variables['USERVER_FEATURE_KAFKA'] = self.options.with_kafka
        tool_ch.cache_variables['USERVER_FEATURE_OTLP'] = self.options.with_otlp
        tool_ch.cache_variables['USERVER_FEATURE_SQLITE'] = self.options.with_sqlite
        tool_ch.cache_variables['USERVER_FEATURE_EASY'] = self.options.with_easy
        tool_ch.cache_variables['USERVER_FEATURE_S3API'] = self.options.with_s3api
        tool_ch.cache_variables['USERVER_FEATURE_SQS'] = self.options.with_sqs
        tool_ch.cache_variables['USERVER_FEATURE_GRPC_REFLECTION'] = self.options.with_grpc_reflection
        tool_ch.cache_variables['USERVER_FEATURE_GRPC_PROTOVALIDATE'] = self.options.with_grpc_protovalidate
        tool_ch.cache_variables['USERVER_DISABLE_PHDR_CACHE'] = not self.options.with_phdr_cache

        cmake_modules_path = os.path.join(self.source_folder, 'cmake', 'modules')
        existing_module_path = tool_ch.cache_variables.get('CMAKE_MODULE_PATH', '')
        if existing_module_path:
            tool_ch.cache_variables['CMAKE_MODULE_PATH'] = f'{cmake_modules_path};{existing_module_path}'
        else:
            tool_ch.cache_variables['CMAKE_MODULE_PATH'] = cmake_modules_path

        if self.options.with_grpc:
            tool_ch.cache_variables['USERVER_GOOGLE_COMMON_PROTOS'] = (
                self.dependencies['googleapis'].cpp_info.components['google_rpc_status_proto'].resdirs[0]
            )

        if self.options.with_otlp:
            tool_ch.cache_variables['USERVER_OPENTELEMETRY_PROTO'] = self.dependencies[
                'opentelemetry-proto'
            ].conf_info.get(
                'user.opentelemetry-proto:proto_root',
            )

        if self.options.with_postgresql_extra:
            libpq = self.dependencies['libpq']
            libpq_package_folder = libpq.package_folder

            tool_ch.cache_variables['USERVER_PG_SERVER_INCLUDE_DIR'] = os.path.join(
                libpq_package_folder, 'include', 'postgresql', 'server'
            )
            tool_ch.cache_variables['USERVER_PG_SERVER_LIBRARY_DIR'] = os.path.join(libpq_package_folder, 'lib')

        tool_ch.generate()

        CMakeDeps(self).generate()

    def build(self):
        # pg_config is required to build psycopg2 from source without system package.
        # However, this approach fails on later stage, when venv for tests is built.
        if self.options.with_postgresql:
            os.environ['PATH'] = os.environ['PATH'] + ':' + self.dependencies['libpq'].package_folder + '/bin'

        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        cmake = CMake(self)
        cmake.install()

    def package_info(self):
        # https://docs.conan.io/2/examples/tools/cmake/cmake_toolchain/use_package_config_cmake.html
        self.cpp_info.set_property('cmake_find_mode', 'none')
        self.cpp_info.builddirs.append(os.path.join('lib', 'cmake', 'userver'))
