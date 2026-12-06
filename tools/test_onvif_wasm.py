#!/usr/bin/env python3
"""Real Rust/WASM requests/replies round-trip through production onvif.c.

Node executes the distributable binary. Device/USB use the existing native C
harness: no physical camera, firmware write, movement or network access.
"""
import base64
import json
from pathlib import Path
import subprocess
import unittest
import test_onvif as host

ROOT=Path(__file__).resolve().parents[1]
NODE=r'''
const fs=require('node:fs');
(async()=>{
 const {instance}=await WebAssembly.instantiate(fs.readFileSync(process.argv[1]),{});
 const e=instance.exports;if(e.focus_abi_version()!==1)throw Error('ABI mismatch');
 const values=JSON.parse(fs.readFileSync(0,'utf8'));
 const result=values.map(value=>{
  const bytes=new TextEncoder().encode(JSON.stringify(value));
  const p=e.focus_input_ptr(bytes.length);if(!p)throw Error('Allocation failed');
  new Uint8Array(e.memory.buffer,p,bytes.length).set(bytes);
  const length=e.focus_call();
  return JSON.parse(new TextDecoder().decode(new Uint8Array(e.memory.buffer,e.focus_output_ptr(),length)));
 });
 process.stdout.write(JSON.stringify(result));
})().catch(e=>{console.error(e);process.exit(1)});
'''
def wasm(values):
    return json.loads(subprocess.check_output(['node','-e',NODE,str(ROOT/'web/onvif_client.wasm')],input=json.dumps(values).encode()))

class WasmInterop(unittest.TestCase):
    @classmethod
    def setUpClass(cls):host.OnvifTest.setUpClass();cls.harness=host.OnvifTest(methodName='test_device_actions')
    @classmethod
    def tearDownClass(cls):host.OnvifTest.tearDownClass()
    def setUp(self):self.harness.setUp()
    def exchange(self,op,**args):
        request=wasm([{'kind':'request','op':op,**args}])[0]
        self.assertTrue(request['ok'],request);request=request['data']
        self.assertEqual(base64.b64decode(request['authorization'][6:]),b'admin:12345678')
        service=request['path'].split('/')[-1].removesuffix('_service')
        xml=self.harness.request(request['body'],service=service)
        parsed=wasm([{'kind':'response','op':op,'xml':xml}])[0]
        self.assertTrue(parsed['ok'],parsed)
        return self.harness.lib.test_status(),parsed['data']
    def test_all_read_operations(self):
        cases=[('device',{}),('services',{}),('profiles',{}),('encoders',{}),('sources',{}),('options',{'encoder':'encoder0'}),('stream',{'profile':'profile0'}),('snapshot',{'profile':'profile0'}),('ptz_status',{'profile':'profile0'}),('imaging',{'source':'video0'})]
        for op,args in cases:
            with self.subTest(op=op):
                status,data=self.exchange(op,**args);self.assertEqual(status,200,data);self.assertFalse(data.get('fault'),data)
        _,profiles=self.exchange('profiles');self.assertEqual(profiles['profiles'][0]['token'],'profile0');self.assertTrue(profiles['profiles'][0]['has_ptz'])
        _,options=self.exchange('options',encoder='encoder0');self.assertIn({'width':640,'height':480},options['jpeg_sizes'])
    def test_move_stop_and_video_write(self):
        status,data=self.exchange('move',profile='profile0',pan=.2,tilt=0,duration_ms=150);self.assertEqual(status,200,data);self.assertEqual(self.harness.lib.test_moves(),1)
        status,data=self.exchange('stop',profile='profile0');self.assertEqual(status,200,data);self.assertEqual(self.harness.lib.test_stops(),1)
        status,data=self.exchange('set_video',encoder='encoder0',encoding='JPEG',width=640,height=480,fps=30);self.assertEqual(status,200,data);self.assertEqual(self.harness.lib.test_video_writes(),1)
    def test_real_fault_preserved(self):
        status,data=self.exchange('stream',profile='unknown');self.assertEqual(status,500);self.assertTrue(data['fault']);self.assertIn('profile',data['reason'].lower())
    def test_real_binary_rejects_unsafe_messages(self):
        results=wasm([{'kind':'request','op':'move','profile':'p','pan':9,'tilt':0,'duration_ms':150},{'kind':'response','op':'device','xml':'<!DOCTYPE x [<!ENTITY a "x">]><x/>'},{'kind':'request','op':'remote_fetch','url':'http://outside/'}])
        self.assertTrue(all(not value['ok'] for value in results))

if __name__=='__main__':unittest.main(verbosity=2)
