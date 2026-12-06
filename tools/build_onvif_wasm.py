#!/usr/bin/env python3
"""Build the checked-in Rust ONVIF core, or --check its portable artifact.

Ordinary ESP-IDF builds only check: recipients need Rust only after changing
this core. Cargo.lock pins dependencies; target/ never enters the skill ZIP.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
CRATE = ROOT / 'web/onvif-client'
ASSET = ROOT / 'web/onvif_client.wasm'
MANIFEST = ROOT / 'web/onvif_client.manifest.json'
SOURCES = ['web/onvif-client/Cargo.toml','web/onvif-client/Cargo.lock',
           'web/onvif-client/src/lib.rs','web/onvif-client/src/media.rs','web/onvif_client.js','web/focus_preview.js']

def digest(path): return hashlib.sha256(path.read_bytes()).hexdigest()
def check():
    manifest = json.loads(MANIFEST.read_text())
    blob = ASSET.read_bytes()
    if blob[:8] != b'\0asm\x01\0\0\0' or len(blob) > 512*1024:
        raise ValueError('Invalid or oversized WebAssembly artifact')
    if manifest['abi'] != 1 or manifest['sha256'] != digest(ASSET):
        raise ValueError('WASM artifact does not match manifest')
    if manifest['sources'] != {name:digest(ROOT/name) for name in SOURCES}:
        raise ValueError('Rust/JS sources changed: rebuild with tools/build_onvif_wasm.py')
    print(f'ONVIF Rust/WASM verified: {len(blob)} bytes, ABI 1')

if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check',action='store_true')
    args=parser.parse_args()
    try:
        if not args.check:
            env=dict(os.environ)
            env['RUSTFLAGS']='-C link-arg=--max-memory=33554432'
            subprocess.run(['cargo','build','--manifest-path',str(CRATE/'Cargo.toml'),
                '--locked','--release','--target','wasm32-unknown-unknown','--target-dir',str(CRATE/'target')],env=env,check=True)
            ASSET.write_bytes((CRATE/'target/wasm32-unknown-unknown/release/focus_onvif_client.wasm').read_bytes())
            MANIFEST.write_text(json.dumps({'abi':1,'sha256':digest(ASSET),'sources':{name:digest(ROOT/name) for name in SOURCES}},indent=2)+'\n')
        check()
    except (OSError,ValueError,KeyError,subprocess.CalledProcessError) as error:
        sys.exit(str(error))
