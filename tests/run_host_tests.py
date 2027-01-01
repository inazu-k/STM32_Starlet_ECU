#!/usr/bin/env python3
"""CMakeなしでも同一のホスト試験を実行する。生成物は一時ディレクトリへ置く。"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
simulation_sources = [
    'Core/Src/engine_simulation.c', 'Core/Src/ignition_plan.c', 'Core/Src/injection_fuel.c',
    'Core/Src/injection_sync.c', 'Core/Src/injection_plan.c', 'Core/Src/engine_sync.c',
    'Core/Src/engine_sync_service.c', 'Core/Src/ecu_maps.c', 'Core/Src/ecu_model.c',
]
ts_burn_sources = [
    'Core/Src/ts_burn.c', 'Core/Src/ts_edit.c', 'Core/Src/ts_readout.c', 'Core/Src/ecu_maps.c',
    'Core/Src/ecu_model.c', 'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c',
]
cases = {
    'engine_sync': ['tests/engine_sync_test.c', 'Core/Src/engine_sync.c'],
    'engine_sync_checks': ['tests/engine_sync_checks_test.c', 'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c'],
    'engine_sync_service': ['tests/engine_sync_service_test.c', 'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c'],
    'engine_simulation': ['tests/engine_simulation_test.c', *simulation_sources],
    'engine_timing': ['tests/engine_timing_test.c', *simulation_sources],
    'engine_range': ['tests/engine_range_test.c', *simulation_sources],
    'engine_restart': ['tests/engine_restart_test.c', *simulation_sources],
    'engine_threshold': ['tests/engine_threshold_test.c', *simulation_sources],
    'engine_noise': ['tests/engine_noise_test.c', *simulation_sources],
    'engine_budget': ['tests/engine_budget_test.c', *simulation_sources],
    'ignition_plan': ['tests/ignition_plan_test.c', 'Core/Src/ignition_plan.c', 'Core/Src/ecu_maps.c',
                      'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c', 'Core/Src/ecu_model.c'],
    'injection_fuel': ['tests/injection_fuel_test.c', 'Core/Src/injection_fuel.c', 'Core/Src/ecu_maps.c',
                       'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c',
                       'Core/Src/injection_sync.c', 'Core/Src/injection_plan.c', 'Core/Src/ecu_model.c'],
    'injection_sync': ['tests/injection_sync_test.c', 'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c',
                       'Core/Src/injection_sync.c', 'Core/Src/injection_plan.c', 'Core/Src/ecu_model.c'],
    'ecu_model': ['tests/ecu_model_test.c', 'Core/Src/ecu_model.c', 'Core/Src/injection_plan.c', 'Core/Src/engine_sync.c'],
    'ecu_maps': ['tests/ecu_maps_test.c', 'Core/Src/ecu_maps.c', 'Core/Src/ecu_model.c',
                 'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c'],
    'ts_readout': ['tests/ts_readout_test.c', 'Core/Src/ts_readout.c', 'Core/Src/ecu_maps.c',
                   'Core/Src/ecu_model.c', 'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c'],
    'ts_edit': ['tests/ts_edit_test.c', 'Core/Src/ts_edit.c', 'Core/Src/ts_readout.c',
                'Core/Src/ecu_maps.c', 'Core/Src/ecu_model.c',
                'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c'],
    'ts_burn': ['tests/ts_burn_test.c', *ts_burn_sources],
    'ts_rotation': ['tests/ts_rotation_test.c', *ts_burn_sources],
    'ts_rotation_sample': ['tests/ts_rotation_sample_test.c', *ts_burn_sources],
    'ts_interlock': ['tests/ts_interlock_test.c', *ts_burn_sources],
    'ts_interlock_time': ['tests/ts_interlock_time_test.c', *ts_burn_sources],
    'ts_interlock_restart': ['tests/ts_interlock_restart_test.c', *ts_burn_sources],
    'ts_power_cycle': ['tests/ts_power_cycle_test.c', *ts_burn_sources],
    'ts_initial_setup': ['tests/ts_initial_setup_test.c', *ts_burn_sources],
    'ts_boot_recovery': ['tests/ts_boot_recovery_test.c', 'Core/Src/sync_boot.c', *ts_burn_sources],
    'ts_boot_checkpoint': ['tests/ts_boot_checkpoint_test.c', 'Core/Src/sync_boot.c', *ts_burn_sources],
    'ts_boot_diagnostics': ['tests/ts_boot_diagnostics_test.c', 'Core/Src/sync_boot.c', *ts_burn_sources],
    'ts_boot_maps': ['tests/ts_boot_maps_test.c', 'Core/Src/sync_boot.c', *ts_burn_sources],
    'ts_save_retry': ['tests/ts_save_retry_test.c', 'Core/Src/sync_boot.c', *ts_burn_sources],
    'ts_save_read': ['tests/ts_save_read_test.c', 'Core/Src/sync_boot.c', *ts_burn_sources],
    'ts_read_window': ['tests/ts_read_window_test.c', 'Core/Src/sync_boot.c', *ts_burn_sources],
    'ts_uart': ['tests/ts_uart_test.c', 'Core/Src/ts_bench.c', 'Core/Src/ts_uart_board.c',
                'Core/Src/ts_readout.c', 'Core/Src/ecu_maps.c', 'Core/Src/ecu_model.c',
                'Core/Src/engine_sync.c', 'Core/Src/engine_sync_service.c'],
    'ecu_regression': ['tests/ecu_regression_test.c', 'Core/Src/ecu_model.c', 'Core/Src/injection_plan.c', 'Core/Src/engine_sync.c'],
    'model_boundary': ['tests/model_boundary_test.c', 'Core/Src/ecu_model.c', 'Core/Src/injection_plan.c'],
    'sensors': ['tests/sensor_test.c', 'Core/Src/efi_calc.c'],
}
with tempfile.TemporaryDirectory(prefix='starlet-tests-') as tmp:
    for name, sources in cases.items():
        binary = str(Path(tmp) / name)
        command = shlex.split(os.environ.get('CC', 'cc')) + [
            '-std=c11', '-Wall', '-Wextra', '-Wpedantic', '-Werror',
            '-UNDEBUG', '-Itests/stubs', '-ICore/Inc', *sources, '-lm', '-o', binary]
        subprocess.run(command, cwd=root, check=True)
        subprocess.run([binary], check=True)
        if name in ('ts_readout', 'ts_uart'):
            subprocess.run([sys.executable, 'tests/ts_ini_test.py', binary], cwd=root, check=True)
        if name == 'ts_uart':
            subprocess.run([sys.executable, 'tests/ts_resync_test.py', binary], cwd=root, check=True)
