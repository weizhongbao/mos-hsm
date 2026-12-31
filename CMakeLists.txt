cmake_minimum_required(VERSION 3.16)

project(mos-hsm
    VERSION 0.1.0
    DESCRIPTION "Static Active Object (AO) and Hierarchical State Machine (HSM) framework in C99"
    LANGUAGES C
)

set(MOS_KERNEL "COOP" CACHE STRING "MOS scheduler kernel variant: COOP or PREEMPT")
set_property(CACHE MOS_KERNEL PROPERTY STRINGS COOP PREEMPT)

if(MOS_KERNEL STREQUAL "COOP")
    set(_mos_kernel_def "MOS_KERNEL=MOS_KERNEL_COOP")
elseif(MOS_KERNEL STREQUAL "PREEMPT")
    set(_mos_kernel_def "MOS_KERNEL=MOS_KERNEL_PREEMPT")
else()
    message(FATAL_ERROR "MOS_KERNEL must be COOP or PREEMPT (got '${MOS_KERNEL}')")
endif()

set(MOS_USER_CONF_FILE "" CACHE STRING "Optional header name/path included at the top of mos_conf.h")
set(MOS_COMMON_USER_CONF_FILE "" CACHE STRING "Optional header name/path included at the top of mos_common_conf.h")

option(MOS_ENABLE_WARNINGS "Enable -Wall -Wextra for mos-hsm targets on GCC/Clang" OFF)

set(_mos_is_top_level OFF)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(_mos_is_top_level ON)
endif()
option(MOS_BUILD_TESTS "Enable host CTest integration" ${_mos_is_top_level})

# --- mos_core: AO + HSM 内核与可选运行时组件（未启用的功能与另一内核编译为空） ---
# 注意：mos_log_trace.c（强符号覆盖 trace/assert）与 mos_cal_service.c（依赖 mos_common）
# 拆分为独立按需目标，避免默认破坏 weak 停机契约或引入多余依赖。
add_library(mos_core STATIC
    mos/mos_cfg_ab.c
    mos/mos_coop.c
    mos/mos_core.c
    mos/mos_fmt.c
    mos/mos_heap.c
    mos/mos_hsm.c
    mos/mos_log.c
    mos/mos_pool.c
    mos/mos_preempt.c
    mos/mos_prof.c
    mos/mos_ref.c
    mos/mos_ref_heap.c
    mos/mos_shell.c
    mos/mos_shell_mem.c
)
add_library(mos::core ALIAS mos_core)

target_include_directories(mos_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/mos>
)
target_compile_features(mos_core PUBLIC c_std_99)
target_compile_definitions(mos_core PUBLIC ${_mos_kernel_def})

if(NOT MOS_USER_CONF_FILE STREQUAL "")
    target_compile_definitions(mos_core
        PUBLIC
            MOS_USER_CONF_FILE="${MOS_USER_CONF_FILE}"
    )
endif()

# --- mos_common: 无内核依赖、零 malloc 的嵌入式通用组件库 ---
add_library(mos_common STATIC
    mos_common/mos_base64.c
    mos_common/mos_battery.c
    mos_common/mos_button.c
    mos_common/mos_calendar.c
    mos_common/mos_cobs.c
    mos_common/mos_crc.c
    mos_common/mos_deadline.c
    mos_common/mos_fault_record.c
    mos_common/mos_filter.c
    mos_common/mos_frame_parser.c
    mos_common/mos_framer.c
    mos_common/mos_frb.c
    mos_common/mos_json_emit.c
    mos_common/mos_modbus.c
    mos_common/mos_nvs.c
    mos_common/mos_ota.c
    mos_common/mos_param.c
    mos_common/mos_pid.c
    mos_common/mos_ping_pong.c
    mos_common/mos_power_gate.c
    mos_common/mos_rec_store.c
    mos_common/mos_recorder.c
    mos_common/mos_retry.c
    mos_common/mos_ring.c
    mos_common/mos_sampler.c
    mos_common/mos_session.c
    mos_common/mos_sha256.c
    mos_common/mos_supervisor.c
    mos_common/mos_tlv.c
    mos_common/mos_ymodem.c
)
add_library(mos::common ALIAS mos_common)

# --- mos_log_trace: 可选 trace->log 桥接（强符号覆盖内核 weak trace/overflow/assert 钩子） ---
add_library(mos_log_trace STATIC EXCLUDE_FROM_ALL
    mos/mos_log_trace.c
)
target_link_libraries(mos_log_trace PUBLIC mos::core)
target_compile_features(mos_log_trace PUBLIC c_std_99)
add_library(mos::log_trace ALIAS mos_log_trace)

# --- mos_cal_service: 可选日历服务（按需链接，依赖 mos_common/mos_calendar.h） ---
add_library(mos_cal_service STATIC EXCLUDE_FROM_ALL
    mos/mos_cal_service.c
)
target_link_libraries(mos_cal_service PUBLIC mos::core mos::common)
target_compile_features(mos_cal_service PUBLIC c_std_99)
add_library(mos::cal_service ALIAS mos_cal_service)

target_include_directories(mos_common
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/mos_common>
)
target_compile_features(mos_common PUBLIC c_std_99)

if(NOT MOS_COMMON_USER_CONF_FILE STREQUAL "")
    target_compile_definitions(mos_common
        PUBLIC
            MOS_COMMON_USER_CONF_FILE="${MOS_COMMON_USER_CONF_FILE}"
    )
endif()

# --- mos_templates: 服务模板头路径入口及按需链接的单服务 target（EXCLUDE_FROM_ALL） ---
# 每个模板要求应用实现对应头文件声明的硬件 port 回调，请仅链接实际使用的模板。
add_library(mos_templates INTERFACE)
add_library(mos::templates ALIAS mos_templates)

target_include_directories(mos_templates
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/mos/templates>
)
target_link_libraries(mos_templates INTERFACE mos::core mos::common)

set(MOS_TEMPLATE_NAMES
    mos_adc_service_template
    mos_bus_txn_service_template
    mos_can_service_template
    mos_modbus_master_template
    mos_modbus_slave_template
    mos_nv_service_template
    mos_power_service_template
    mos_rs485_service_template
    mos_stream_service_template
    mos_uart_service_template
    mos_uart_tx_service_template
    mos_watchdog_service_template
)

foreach(_tpl IN LISTS MOS_TEMPLATE_NAMES)
    add_library(${_tpl} STATIC EXCLUDE_FROM_ALL
        mos/templates/${_tpl}.c
    )
    target_link_libraries(${_tpl} PUBLIC mos::templates)
    target_compile_features(${_tpl} PUBLIC c_std_99)
    add_library(mos::${_tpl} ALIAS ${_tpl})
endforeach()

if(MOS_ENABLE_WARNINGS AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    foreach(_tgt IN ITEMS mos_core mos_log_trace mos_cal_service mos_common ${MOS_TEMPLATE_NAMES})
        target_compile_options(${_tgt} PRIVATE -Wall -Wextra)
    endforeach()
endif()

if(MOS_BUILD_TESTS)
    include(CTest)
    if(BUILD_TESTING)
        add_executable(mos_selftest mos/tests/mos_selftest.c)
        target_link_libraries(mos_selftest PRIVATE mos::core)
        target_include_directories(mos_selftest PRIVATE mos/tests)
        add_test(NAME mos_selftest COMMAND mos_selftest)

        find_program(MOS_BASH_EXECUTABLE bash)
        if(MOS_BASH_EXECUTABLE AND UNIX)
            add_test(
                NAME mos_run_all_san
                COMMAND ${MOS_BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/mos/tests/run_all.sh san
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            )
        endif()
    endif()
endif()
