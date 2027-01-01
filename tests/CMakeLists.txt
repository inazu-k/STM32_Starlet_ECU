cmake_minimum_required(VERSION 3.22)
project(engine_sync_tests C)
enable_testing()

# テスト名と実行ファイル名を維持し、共通のコンパイル設定と登録をまとめる。
function(add_host_test name target)
    add_executable(${target} ${ARGN})
    target_include_directories(${target} PRIVATE ../Core/Inc)
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror -UNDEBUG)
    endif()
    add_test(NAME ${name} COMMAND ${target})
endfunction()

add_host_test(engine_sync engine_sync_tests
    engine_sync_test.c ../Core/Src/engine_sync.c)
add_host_test(engine_sync_service engine_sync_service_tests
    engine_sync_service_test.c ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c)
add_host_test(engine_sync_checks engine_sync_checks_tests
    engine_sync_checks_test.c ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c)
set(simulation_sources
    ../Core/Src/engine_simulation.c ../Core/Src/ignition_plan.c
    ../Core/Src/injection_fuel.c ../Core/Src/injection_sync.c ../Core/Src/injection_plan.c
    ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c
    ../Core/Src/ecu_maps.c ../Core/Src/ecu_model.c)
add_host_test(engine_simulation engine_simulation_tests engine_simulation_test.c ${simulation_sources})
add_host_test(engine_timing engine_timing_tests engine_timing_test.c ${simulation_sources})
foreach(name engine_range engine_noise engine_restart engine_threshold engine_budget)
    add_host_test(${name} ${name}_tests ${name}_test.c ${simulation_sources})
    target_link_libraries(${name}_tests PRIVATE m)
endforeach()
add_host_test(ignition_plan ignition_plan_tests
    ignition_plan_test.c ../Core/Src/ignition_plan.c ../Core/Src/ecu_maps.c
    ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c ../Core/Src/ecu_model.c)
add_host_test(injection_fuel injection_fuel_tests
    injection_fuel_test.c ../Core/Src/injection_fuel.c ../Core/Src/ecu_maps.c
    ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c
    ../Core/Src/injection_sync.c ../Core/Src/injection_plan.c ../Core/Src/ecu_model.c)
add_host_test(injection_sync injection_sync_tests
    injection_sync_test.c ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c
    ../Core/Src/injection_sync.c ../Core/Src/injection_plan.c ../Core/Src/ecu_model.c)
add_host_test(ecu_model ecu_model_tests
    ecu_model_test.c ../Core/Src/ecu_model.c ../Core/Src/injection_plan.c ../Core/Src/engine_sync.c)
add_host_test(ecu_maps ecu_maps_tests
    ecu_maps_test.c ../Core/Src/ecu_maps.c ../Core/Src/ecu_model.c
    ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c)
add_host_test(ts_readout ts_readout_tests
    ts_readout_test.c ../Core/Src/ts_readout.c ../Core/Src/ecu_maps.c
    ../Core/Src/ecu_model.c ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c)
add_host_test(ts_edit ts_edit_tests
    ts_edit_test.c ../Core/Src/ts_edit.c ../Core/Src/ts_readout.c
    ../Core/Src/ecu_maps.c ../Core/Src/ecu_model.c
    ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c)
set(ts_burn_sources
    ../Core/Src/ts_burn.c ../Core/Src/ts_edit.c ../Core/Src/ts_readout.c
    ../Core/Src/ecu_maps.c ../Core/Src/ecu_model.c
    ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c)
add_host_test(ts_burn ts_burn_tests ts_burn_test.c ${ts_burn_sources})
add_host_test(ts_rotation ts_rotation_tests ts_rotation_test.c ${ts_burn_sources})
add_host_test(ts_rotation_sample ts_rotation_sample_tests ts_rotation_sample_test.c ${ts_burn_sources})
add_host_test(ts_interlock ts_interlock_tests ts_interlock_test.c ${ts_burn_sources})
add_host_test(ts_interlock_time ts_interlock_time_tests ts_interlock_time_test.c ${ts_burn_sources})
add_host_test(ts_interlock_restart ts_interlock_restart_tests ts_interlock_restart_test.c ${ts_burn_sources})
add_host_test(ts_power_cycle ts_power_cycle_tests ts_power_cycle_test.c ${ts_burn_sources})
add_host_test(ts_initial_setup ts_initial_setup_tests ts_initial_setup_test.c ${ts_burn_sources})
add_host_test(ts_boot_recovery ts_boot_recovery_tests ts_boot_recovery_test.c ../Core/Src/sync_boot.c ${ts_burn_sources})
add_host_test(ts_boot_checkpoint ts_boot_checkpoint_tests ts_boot_checkpoint_test.c ../Core/Src/sync_boot.c ${ts_burn_sources})
add_host_test(ts_boot_diagnostics ts_boot_diagnostics_tests ts_boot_diagnostics_test.c ../Core/Src/sync_boot.c ${ts_burn_sources})
add_host_test(ts_boot_maps ts_boot_maps_tests ts_boot_maps_test.c ../Core/Src/sync_boot.c ${ts_burn_sources})
add_host_test(ts_save_retry ts_save_retry_tests ts_save_retry_test.c ../Core/Src/sync_boot.c ${ts_burn_sources})
add_host_test(ts_save_read ts_save_read_tests ts_save_read_test.c ../Core/Src/sync_boot.c ${ts_burn_sources})
add_host_test(ts_read_window ts_read_window_tests ts_read_window_test.c ../Core/Src/sync_boot.c ${ts_burn_sources})
add_host_test(ts_uart ts_uart_tests
    ts_uart_test.c ../Core/Src/ts_bench.c ../Core/Src/ts_uart_board.c
    ../Core/Src/ts_readout.c ../Core/Src/ecu_maps.c ../Core/Src/ecu_model.c
    ../Core/Src/engine_sync.c ../Core/Src/engine_sync_service.c)
target_include_directories(ts_uart_tests BEFORE PRIVATE stubs)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME ts_ini COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/ts_ini_test.py" "$<TARGET_FILE:ts_readout_tests>")
    add_test(NAME ts_resync COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/ts_resync_test.py" "$<TARGET_FILE:ts_uart_tests>")
    add_test(NAME ts_uart_ini COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/ts_ini_test.py" "$<TARGET_FILE:ts_uart_tests>")
endif()
add_host_test(sensors sensor_tests sensor_test.c ../Core/Src/efi_calc.c)
add_host_test(ecu_regression ecu_regression_tests
    ecu_regression_test.c ../Core/Src/ecu_model.c ../Core/Src/injection_plan.c ../Core/Src/engine_sync.c)
add_host_test(model_boundary model_boundary_tests
    model_boundary_test.c ../Core/Src/ecu_model.c ../Core/Src/injection_plan.c)

# ADC試験では実機用main.hよりHALスタブを優先する。
target_include_directories(sensor_tests BEFORE PRIVATE stubs)
foreach(target ts_initial_setup_tests ts_read_window_tests ts_save_read_tests ts_save_retry_tests ts_boot_maps_tests ts_boot_diagnostics_tests ts_boot_checkpoint_tests ts_boot_recovery_tests ts_power_cycle_tests ts_interlock_restart_tests ts_interlock_time_tests ts_interlock_tests ts_rotation_sample_tests ts_rotation_tests ts_burn_tests ts_edit_tests ts_uart_tests ts_readout_tests ecu_model_tests ecu_maps_tests ecu_regression_tests model_boundary_tests injection_sync_tests injection_fuel_tests ignition_plan_tests engine_simulation_tests engine_timing_tests)
    target_link_libraries(${target} PRIVATE m)
endforeach()
