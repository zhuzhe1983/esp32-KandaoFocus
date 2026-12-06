#!/usr/bin/env python3
"""Flash guard regression tests. Never opens serial; substitutes esptool I/O."""
import hashlib
import json
from pathlib import Path
import runpy
import subprocess
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

SCRIPT=Path(__file__).with_name('flash.py')
class FlashGuardTests(unittest.TestCase):
    def exercise(self,scenario,before='default-reset',backup_only=False):
        calls=[]
        with tempfile.TemporaryDirectory() as temp:
            root=Path(temp);build=root/'build';build.mkdir()
            def image(profile='stamp_p4_rev3'):
                header=bytearray(24);header[:2]=bytes((0xe9,1));header[23]=1
                struct.pack_into('<H',header,12,18);struct.pack_into('<HH',header,15,301,399)
                payload=bytearray(256);struct.pack_into('<I',payload,0,0xabcd5432)
                version=('0.2.0+'+profile).encode();payload[16:16+len(version)]=version
                payload[48:61]=b'kandao_bridge'
                blob=header+struct.pack('<II',0x40000000,len(payload))+payload
                checksum=0xef
                for value in payload:checksum^=value
                blob+=bytes((len(blob)|15)-len(blob))+bytes((checksum,))
                return blob+hashlib.sha256(blob).digest()
            (build/'bootloader').mkdir();(build/'partition_table').mkdir()
            (build/'bootloader/bootloader.bin').write_bytes(image())
            (build/'kandao_bridge.bin').write_bytes(image())
            rows=[(1,2,0x9000,0x6000,'nvs'),(1,1,0xf000,0x1000,'phy_init'),(0,0,0x10000,0x200000,'factory'),(1,0,0x210000,0x2000,'otadata'),(0,0x10,0x220000,0x200000,'ota_0'),(0,0x11,0x420000,0x200000,'ota_1')]
            table=b''.join(struct.pack('<HBBII16sI',0x50aa,kind,sub,offset,size,name.encode(),0)for kind,sub,offset,size,name in rows)
            table+=b'\xeb\xeb'+b'\xff'*14+hashlib.md5(table).digest()
            (build/'partition_table/partition-table.bin').write_bytes(table.ljust(0xc00,b'\xff'))
            (build/'ota_data_initial.bin').write_bytes(b'\xff'*0x2000)
            files={'0x2000':'bootloader/bootloader.bin','0x8000':'partition_table/partition-table.bin','0x10000':'kandao_bridge.bin','0x210000':'ota_data_initial.bin'}
            if scenario=='tampered_image':
                app=build/'kandao_bridge.bin';data=app.read_bytes();app.write_bytes(data[:-1]+bytes((data[-1]^1,)))
            if scenario=='missing_otadata':del files['0x210000']
            if scenario=='stale_otadata':(build/'ota_data_initial.bin').write_bytes(bytes(0x2000))
            if scenario=='wrong_profile':(build/'kandao_bridge.bin').write_bytes(image('stamp_p4_usbc'))
            if scenario=='wrong_offset':files['0x9000']=files.pop('0x8000')
            if scenario=='escaping_path':files['0x10000']='../private.bin';(root/'private.bin').write_bytes(b'private')
            if scenario=='bad_partition':(build/'partition_table/partition-table.bin').write_bytes(b'\xaa\x50'+bytes(30))
            (build/'flasher_args.json').write_text(json.dumps({'extra_esptool_args':{'chip':'esp32p4','stub':True},'flash_files':files,'flash_settings':{'flash_mode':'dio','flash_freq':'80m','flash_size':'8MB'}}))
            args=[str(SCRIPT),'--build',str(build),'--port','not-a-real-port','--chip','esp32p4','--expected-mac','80:f1:b2:d7:8c:7e','--flash-size-mb','8','--expected-profile','stamp_p4_rev3','--backup-dir',str(root/'backup'),'--before',before,'--execute']
            if backup_only:args+=['--backup-only']
            def tool(command,**kwargs):
                calls.append(command)
                self.assertEqual(command[command.index('--before')+1],before)
                if 'read-mac' in command:text='ESP32-P4 (revision v3.2)\nMAC: '+('00:11:22:33:44:55' if scenario=='wrong_mac' else '80:f1:b2:d7:8c:7e')
                elif 'flash-id' in command:text='Detected flash size: '+('16MB' if scenario=='wrong_size' else '8MB')
                elif 'get-security-info' in command:text='Secure Boot: '+('Enabled' if scenario=='secured' else 'Disabled')+('\nunknown encryption mode' if scenario=='unknown_security' else '\nFlash Encryption: Disabled')
                elif 'read-flash' in command:
                    if scenario=='backup_error':raise subprocess.CalledProcessError(2,command)
                    if scenario=='changed_during_backup':(build/'kandao_bridge.bin').write_bytes(b'replaced after verification')
                    path=Path(command[command.index('read-flash')+3]);self.assertEqual(path.stat().st_mode&0o777,0o600)
                    path.write_bytes(b'x'*(1024 if scenario=='short_backup' else int(command[command.index('read-flash')+2])));text='read'
                elif 'write-flash' in command:
                    files=list((root/'backup').glob('*.json'));self.assertEqual(len(files),1)
                    meta=json.loads(files[0].read_text());backup=files[0].with_suffix('.bin')
                    self.assertEqual(meta['sha256'],hashlib.sha256(backup.read_bytes()).hexdigest())
                    self.assertEqual(backup.stat().st_size,8*1024*1024)
                    self.assertEqual(command[command.index('--after')+1],'hard-reset');text='written'
                else:self.fail('Unexpected subprocess')
                return subprocess.CompletedProcess(command,0,stdout=text)
            with patch.object(sys,'argv',args),patch.object(subprocess,'run',side_effect=tool),patch('esptool.__version__','5.6.0'):
                try:runpy.run_path(str(SCRIPT),run_name='__main__')
                except (SystemExit,subprocess.CalledProcessError):
                    if scenario=='success':raise
            return calls
    def test_rejects_unsafe_ota_inputs_before_any_serial_io(self):
        for scenario in ['missing_otadata','stale_otadata','wrong_profile','wrong_offset','escaping_path','bad_partition','tampered_image']:
            with self.subTest(scenario=scenario):self.assertEqual(self.exercise(scenario),[])
    def test_backup_only_accepts_legacy_layout_but_never_writes(self):
        calls=self.exercise('missing_otadata',backup_only=True)
        self.assertEqual(sum('read-flash' in c for c in calls),8)
        self.assertFalse(any('write-flash' in c for c in calls))
    def test_refuses_mismatched_identity_capacity_or_security(self):
        for scenario in ['wrong_mac','wrong_size','secured','unknown_security']:
            with self.subTest(scenario=scenario):self.assertFalse(any('write-flash'in c or'read-flash'in c for c in self.exercise(scenario)))
    def test_backup_failure_never_writes(self):
        for scenario in ['backup_error','short_backup','changed_during_backup']:
            with self.subTest(scenario=scenario):self.assertFalse(any('write-flash'in c for c in self.exercise(scenario)))
    def test_full_private_verified_backup_precedes_write(self):
        calls=self.exercise('success');self.assertLess(next(i for i,c in enumerate(calls)if'read-flash'in c),next(i for i,c in enumerate(calls)if'write-flash'in c))
    def test_manual_download_mode_does_not_reset_between_backup_reads(self):
        calls=self.exercise('success',before='no-reset')
        self.assertEqual(sum('read-flash' in c for c in calls),8)
        self.assertEqual(sum('write-flash' in c for c in calls),1)
if __name__=='__main__':unittest.main()
