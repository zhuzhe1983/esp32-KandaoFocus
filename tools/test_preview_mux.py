#!/usr/bin/env python3
"""Execute the real Rust/WASM MP4 mux and decode its output using FFmpeg.
Only a generated test pattern is used; no network/device/room pictures.
"""
from pathlib import Path
import json,subprocess,tempfile
ROOT=Path(__file__).resolve().parents[1]
NODE=r'''
const fs=require('node:fs');
(async()=>{
 const {instance}=await WebAssembly.instantiate(fs.readFileSync(process.argv[1]),{}),e=instance.exports;
 if(e.focus_h264_abi_version()!==1)throw Error('Media ABI');
 const b=fs.readFileSync(process.argv[2]),starts=[];
 for(let i=0;i+4<b.length;i++){let n=b[i]===0&&b[i+1]===0&&b[i+2]===0&&b[i+3]===1?4:b[i]===0&&b[i+1]===0&&b[i+2]===1?3:0;if(n){starts.push([i,n,b[i+n]&31]);i+=n-1;}}
 const aud=starts.filter(x=>x[2]===9).map(x=>x[0]);if(aud.length<10)throw Error('Missing generated access units');
 aud.push(b.length);const output=[];let frame=0,initCount=0;
 e.focus_h264_reset();
 for(let i=0;i+1<aud.length;i++){
  ++frame;if(process.argv[4]==='loss'&&(i===3||i===4))continue;
  const au=b.subarray(aud[i],aud[i+1]),p=e.focus_h264_input_ptr(au.length);new Uint8Array(e.memory.buffer,p,au.length).set(au);
  if(!e.focus_h264_push(160,96,frame,0,frame*100000))throw Error('Mux failed');
  const meta=JSON.parse(new TextDecoder().decode(new Uint8Array(e.memory.buffer,e.focus_h264_meta_ptr(),e.focus_h264_meta_len())));
  if(!meta.ok)throw Error(meta.error);
  for(const type of ['init','fragment']){const size=e[`focus_h264_${type}_len`]();if(size){if(type==='init')initCount++;output.push(Buffer.from(new Uint8Array(e.memory.buffer,e[`focus_h264_${type}_ptr`](),size)));}}
 }
 if(initCount!==1)throw Error('Packet loss recreated the media initialization');
 fs.writeFileSync(process.argv[3],Buffer.concat(output));
 const large=Buffer.alloc(4*1024*1024-1024,0x88);Buffer.from([0,0,0,1,0x67,0x42,0,0x1e,0x80,0,0,0,1,0x68,0x80,0,0,0,1,0x65,0x88]).copy(large);e.focus_h264_reset();
 for(let n=1;n<=3;n++){const pointer=e.focus_h264_input_ptr(large.length);new Uint8Array(e.memory.buffer,pointer,large.length).set(large);if(!e.focus_h264_push(3840,2160,n,0,n*100000))throw Error('Maximum-frame mux failed');}
 if(e.memory.buffer.byteLength>32*1024*1024)throw Error('Memory bound exceeded');
 console.log(JSON.stringify({input_frames:frame,output_bytes:output.reduce((n,b)=>n+b.length,0),bounded_large_frame_memory:e.memory.buffer.byteLength}));
})().catch(e=>{console.error(e);process.exit(1)});
'''
with tempfile.TemporaryDirectory(prefix='focus-preview-mux-') as directory:
    temp=Path(directory);raw=temp/'input.h264';mp4=temp/'output.mp4'
    subprocess.run(['ffmpeg','-hide_banner','-loglevel','error','-f','lavfi','-i','testsrc2=size=160x96:rate=10','-frames:v','24','-c:v','libx264','-profile:v','baseline','-tune','zerolatency','-x264-params','aud=1:repeat-headers=1:keyint=10:bframes=0','-f','h264',str(raw)],check=True)
    subprocess.run(['node','-e',NODE,str(ROOT/'web/onvif_client.wasm'),str(raw),str(mp4)],check=True)
    result=json.loads(subprocess.check_output(['ffprobe','-v','error','-select_streams','v:0','-count_frames','-show_entries','stream=width,height,nb_read_frames,codec_name','-of','json',str(mp4)]))
    stream=result['streams'][0];assert stream['width']==160 and stream['height']==96 and int(stream['nb_read_frames'])>=20,result
    subprocess.run(['ffmpeg','-hide_banner','-loglevel','error','-i',str(mp4),'-frames:v','20','-f','null','-'],check=True)
    recovered=temp/'recovered.mp4'
    subprocess.run(['node','-e',NODE,str(ROOT/'web/onvif_client.wasm'),str(raw),str(recovered),'loss'],check=True)
    loss=json.loads(subprocess.check_output(['ffprobe','-v','error','-select_streams','v:0','-count_frames','-show_entries','stream=nb_read_frames','-of','json',str(recovered)]))
    assert int(loss['streams'][0]['nb_read_frames'])==15,loss
    subprocess.run(['ffmpeg','-hide_banner','-loglevel','error','-i',str(recovered),'-fps_mode','passthrough','-f','null','-'],check=True)
    print(json.dumps({'result':'passed','real_wasm':True,'real_ffmpeg_decode':True,'stream':stream}))
