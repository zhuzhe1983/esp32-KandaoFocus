#!/usr/bin/env python3
"""Run inside an exported ESP-IDF 6.1 shell. No board writes."""
import argparse
import pathlib
import shutil
import subprocess
import sys
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('board',choices=['stamp_p4','stamp_p4_rev3','esp32s3','esp32s31','stamp_s3bat','stamp_p4_usbc'])
p.add_argument('--build-dir',type=pathlib.Path)
p.add_argument('--menuconfig',action='store_true')
a=p.parse_args()
project=pathlib.Path(__file__).resolve().parents[1]
target='esp32p4' if a.board.startswith('stamp_p4') else 'esp32s3' if a.board=='stamp_s3bat' else a.board
build=(a.build_dir or project/f'build-{a.board}').resolve()
if not shutil.which('idf.py'):p.error('First source ESP-IDF 6.1 export.sh')
# A cached sdkconfig overrides SDKCONFIG_DEFAULTS. Relabeling such a build
# would defeat the same-profile OTA guard, even for two profiles of one chip.
cache=build/'CMakeCache.txt'
if cache.is_file():
    for line in cache.read_text().splitlines():
        if line.startswith('KANDAO_BOARD_PROFILE:') and '=' in line:
            previous=line.split('=',1)[1]
            if previous and previous!=a.board:p.error(f'Build directory belongs to {previous}; choose a fresh --build-dir for {a.board}')
config=build/'sdkconfig'
if config.is_file():
    values=set(config.read_text().splitlines())
    if 'CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y' not in values:p.error('Existing sdkconfig lacks OTA rollback; preserve it and use a fresh --build-dir')
    if ('CONFIG_KANDAO_P4_USBC_FS=y' in values)!=(a.board=='stamp_p4_usbc'):p.error('Cached USB port differs from the selected board profile; choose a fresh --build-dir')
    if ('CONFIG_KANDAO_BOARD_STAMP_S3BAT=y' in values)!=(a.board=='stamp_s3bat'):p.error('Cached S3Bat configuration differs from the selected board profile; choose a fresh --build-dir')
subprocess.run([sys.executable,str(project/'tools/build_onvif_wasm.py'),'--check'],check=True)
presets=['sdkconfig.defaults']+(['sdkconfig.stamp_p4'] if a.board=='stamp_p4_usbc' else [])+['sdkconfig.'+a.board]
args=['idf.py','-C',str(project),'-B',str(build),'-D',f'IDF_TARGET={target}','-D',f'KANDAO_BOARD_PROFILE={a.board}','-D',f'SDKCONFIG={build / "sdkconfig"}','-D','SDKCONFIG_DEFAULTS='+';'.join(str(project/name) for name in presets)]
subprocess.run(args+(['menuconfig'] if a.menuconfig else ['build']),check=True)
