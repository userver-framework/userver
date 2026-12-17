ARG USERVER_IMAGE_TAG=latest
FROM ghcr.io/userver-framework/ubuntu-24.04-userver-base:${USERVER_IMAGE_TAG}

# The Dockerfile contains:
#  * all userver build dependencies
#  * all userver test dependencies (e.g. for testsuite)
#  * built userver itself

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y pycodestyle sudo

ARG USERVER_IMAGE_TAG
RUN git init userver \
  && cd userver \
  && ref=HEAD \
  && if [ "$USERVER_IMAGE_TAG" != latest ]; then ref="refs/tags/$USERVER_IMAGE_TAG"; fi \
  && git fetch --depth 1 https://github.com/userver-framework/userver "$ref" \
  && git checkout --detach FETCH_HEAD \
  && BUILD_OPTIONS="-DUSERVER_DOWNLOAD_PACKAGE_YDBCPPSDK=OFF -DUSERVER_FORCE_DOWNLOAD_ABSEIL=OFF -DUSERVER_FEATURE_GRPC_CHANNELZ=1 -DUSERVER_FEATURE_YDB=1" ./scripts/build_and_install_all.sh \
  && cd .. \
  && rm -rf userver/
