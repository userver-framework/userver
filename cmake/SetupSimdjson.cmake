# @ingroup download
option(USERVER_DOWNLOAD_PACKAGE_SIMDJSON "Download simdjson if a compatible version is unavailable"
       ${USERVER_DOWNLOAD_PACKAGES}
)

if(NOT USERVER_FORCE_DOWNLOAD_PACKAGES)
    if(USERVER_DOWNLOAD_PACKAGE_SIMDJSON)
        find_package(simdjson 5.4.1 QUIET CONFIG)
    else()
        find_package(simdjson 5.4.1 REQUIRED CONFIG)
    endif()

    if(simdjson_FOUND)
        return()
    endif()
endif()

include(DownloadUsingCPM)
cpmaddpackage(
    NAME simdjson
    VERSION 5.4.1
    URL https://github.com/simdjson/simdjson/archive/v5.4.1.tar.gz URL_HASH
        SHA256=69441a278d01f834d3af21b6298ed7943afebfd04053b3830d584b2c4149f646
    SYSTEM YES
    OPTIONS "SIMDJSON_INSTALL ${USERVER_INSTALL}" "SIMDJSON_SINGLEHEADER ON"
)
