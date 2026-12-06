#!/usr/bin/env python3
"""Board metadata must not relabel an incompatible cached sdkconfig. No builds."""
from pathlib import Path
import runpy
import sys
import tempfile
import unittest
from unittest.mock import patch

class BuildProfiles(unittest.TestCase):
    def invoke(self,board,cache='',config=None):
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory)
            if cache:(root/'CMakeCache.txt').write_text(cache)
            if config is not None:(root/'sdkconfig').write_text(config)
            with patch.object(sys,'argv',['build.py',board,'--build-dir',str(root)]),patch('shutil.which',return_value='/mock/idf.py'),patch('subprocess.run') as launch:
                try:runpy.run_path(str(Path(__file__).with_name('build.py')),run_name='__main__')
                except SystemExit as exc:self.assertEqual(exc.code,2)
                return launch.call_args_list
    def test_different_same_chip_profile_cannot_relabel_cached_image(self):
        self.assertFalse(self.invoke('stamp_p4','KANDAO_BOARD_PROFILE:UNINITIALIZED=stamp_p4_usbc\n'))
    def test_legacy_rollback_and_wrong_port_configs_are_rejected(self):
        for config in ['', 'CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y\nCONFIG_KANDAO_P4_USBC_FS=y\n',
                       'CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y\nCONFIG_KANDAO_BOARD_STAMP_S3BAT=y\n']:
            self.assertFalse(self.invoke('stamp_p4',config=config))
    def test_matching_profile_preserves_explicit_metadata_argument(self):
        calls=self.invoke('stamp_p4_usbc','KANDAO_BOARD_PROFILE:UNINITIALIZED=stamp_p4_usbc\n',
            'CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y\nCONFIG_KANDAO_P4_USBC_FS=y\n')
        self.assertEqual(len(calls),1)
        self.assertIn('KANDAO_BOARD_PROFILE=stamp_p4_usbc',calls[0].args[0])

if __name__=='__main__':unittest.main()
