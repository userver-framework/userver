project(userver-uboost-coro)

include(CMakeDependentOption)
# Sanitizers require ucontext-based switching (BOOST_USE_ASAN) so ASAN can track
# fiber stacks. ucontext is deprecated and broken on modern macOS (especially
# arm64): getcontext() crashes when Boost places ucontext_t on a fiber stack.
# On Darwin never force ucontext — sanitizers are disabled separately.
set(_uboost_force_ucontext OFF)
if(USERVER_SANITIZE AND NOT CMAKE_SYSTEM_NAME MATCHES "Darwin")
    set(_uboost_force_ucontext ON)
endif()
cmake_dependent_option(
    UBOOST_CORO_USE_UCONTEXT "Use ucontext for context switching" OFF "NOT _uboost_force_ucontext" ON
)
if(UBOOST_CORO_USE_UCONTEXT)
    message(STATUS "Context impl: ucontext")
else()
    message(STATUS "Context impl: fcontext")
endif()

set(SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/context/posix/stack_traits.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/context/fcontext.cpp
)

enable_language(ASM)
if(APPLE)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^x86" OR CMAKE_SYSTEM_PROCESSOR MATCHES "^amd64")
        list(APPEND SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/jump_x86_64_sysv_macho_gas.S
             ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/make_x86_64_sysv_macho_gas.S
             ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/ontop_x86_64_sysv_macho_gas.S
        )
    else()
        list(APPEND SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/jump_arm64_aapcs_macho_gas.S
             ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/make_arm64_aapcs_macho_gas.S
             ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/ontop_arm64_aapcs_macho_gas.S
        )
    endif()
else() # Unix
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^x86" OR CMAKE_SYSTEM_PROCESSOR MATCHES "^amd64")
        if(CMAKE_SIZEOF_VOID_P EQUAL 4)
            list(APPEND SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/jump_i386_sysv_elf_gas.S
                 ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/make_i386_sysv_elf_gas.S
                 ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/ontop_i386_sysv_elf_gas.S
            )
        else()
            list(APPEND SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/jump_x86_64_sysv_elf_gas.S
                 ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/make_x86_64_sysv_elf_gas.S
                 ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/ontop_x86_64_sysv_elf_gas.S
            )
        endif()
    else()
        if(CMAKE_SIZEOF_VOID_P EQUAL 4)
            list(APPEND SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/jump_arm_aapcs_elf_gas.S
                 ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/make_arm_aapcs_elf_gas.S
                 ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/ontop_arm_aapcs_elf_gas.S
            )
        else()
            list(APPEND SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/jump_arm64_aapcs_elf_gas.S
                 ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/make_arm64_aapcs_elf_gas.S
                 ${CMAKE_CURRENT_SOURCE_DIR}/src/context/asm/ontop_arm64_aapcs_elf_gas.S
            )
        endif()
    endif()
endif()

if(UBOOST_CORO_USE_UCONTEXT)
    list(APPEND SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/context/continuation.cpp
         ${CMAKE_CURRENT_SOURCE_DIR}/src/context/fiber.cpp
    )
endif()

add_library(${PROJECT_NAME} OBJECT ${SOURCES})
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

target_include_directories(${PROJECT_NAME} PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

target_compile_options(${PROJECT_NAME} PRIVATE "-w") # no warnings
target_compile_definitions(${PROJECT_NAME} PRIVATE "BOOST_CONTEXT_SOURCE")

include(Sanitizers)
_userver_get_sanitize_options(SANITIZERS_LIST SANITIZE_COMPILE_FLAGS SANITIZE_LINK_FLAGS)

if("addr" IN_LIST SANITIZERS_LIST)
    target_compile_definitions(${PROJECT_NAME} PUBLIC "BOOST_USE_ASAN")
endif()

if("thread" IN_LIST SANITIZERS_LIST)
    target_compile_definitions(${PROJECT_NAME} PUBLIC "BOOST_USE_TSAN")
endif()

if(UBOOST_CORO_USE_UCONTEXT)
    target_compile_definitions(${PROJECT_NAME} PUBLIC "BOOST_USE_UCONTEXT")
    if(MACOS)
        # *context functions are deprecated on macos
        target_compile_options(${PROJECT_NAME} PUBLIC "-Wno-error=deprecated-declarations")
        # for full ucontext definition
        target_compile_definitions(${PROJECT_NAME} PUBLIC "_XOPEN_SOURCE=600")
        # to retain non-POSIX extensions
        target_compile_definitions(${PROJECT_NAME} PUBLIC "_DARWIN_C_SOURCE")
    endif()
endif()

target_link_libraries(${PROJECT_NAME} PUBLIC userver-internal-compile-options)
if(USERVER_CONAN)
    target_link_libraries(${PROJECT_NAME} PUBLIC Boost::headers)
elseif(BOOST_CPM)
    # Boost::headers can pull in Boost::context through Boost::coroutine2.
    target_link_libraries(
        ${PROJECT_NAME}
        PUBLIC $<BUILD_INTERFACE:Boost::assert>
               $<BUILD_INTERFACE:Boost::config>
               $<BUILD_INTERFACE:Boost::core>
               $<BUILD_INTERFACE:Boost::mp11>
               $<BUILD_INTERFACE:Boost::pool>
               $<BUILD_INTERFACE:Boost::predef>
               $<BUILD_INTERFACE:Boost::smart_ptr>
    )
endif()
_userver_install_targets(COMPONENT core TARGETS ${PROJECT_NAME})
