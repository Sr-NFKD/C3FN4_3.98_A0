"""Compile and run the YRD0400 transport and panel driver against host SPI stubs."""
import argparse
import pathlib
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument('--compiler', default='cc', help='GCC, Clang or Zig executable')
args = parser.parse_args()
root = pathlib.Path(__file__).resolve().parent.parent
ble = root / 'components/ble_epaper/ble'
bsp = root / 'components/bsp'
compiler = [args.compiler]
if pathlib.Path(args.compiler).stem.lower() == 'zig':
    compiler.append('cc')

with tempfile.TemporaryDirectory(prefix='yrd0400-check-') as directory:
    for header in ['esp_err.h', 'esp_check.h', 'esp_log.h', 'esp_attr.h', 'esp_timer.h',
                   'driver/gpio.h', 'driver/spi_master.h', 'freertos/FreeRTOS.h', 'freertos/task.h']:
        target = pathlib.Path(directory, header)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text('#include "yrd_stubs.h"\n', encoding='utf-8')
    exe = pathlib.Path(directory) / 'check.exe'
    command = compiler + ['-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + directory,
                          '-Itests', '-I' + str(ble), '-I' + str(bsp / 'include')]
    command += ['tests/test_yrd0400.c', str(ble / 'ble_commands.c'), str(ble / 'ble_protocol.c'),
                str(bsp / 'yrd_frame.c'), str(bsp / 'bsp_display.c'), '-o', str(exe)]
    subprocess.run(command, check=True, cwd=root)
    subprocess.run([str(exe)], check=True, cwd=root)
