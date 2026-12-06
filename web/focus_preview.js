/* Shared same-origin H264 AU transport -> Rust fMP4 mux -> browser MSE.
 * One HTTP stream per page; main/ONVIF video elements share its fragments. */
(() => {
 'use strict';
 const BUFFER_MODES={smooth:{target:2,maxLag:4},live:{target:.25,maxLag:1.2}};
 class ByteQueue {
  constructor(){this.parts=[];this.offset=0;this.length=0;}
  add(bytes){this.parts.push(bytes);this.length+=bytes.length;if(this.length>8*1024*1024)throw Error('视频接收缓冲超过上限');}
  take(n){if(n>this.length)throw Error('视频分包不完整');const out=new Uint8Array(n);let at=0;while(at<n){const part=this.parts[0],count=Math.min(n-at,part.length-this.offset);out.set(part.subarray(this.offset,this.offset+count),at);at+=count;this.offset+=count;if(this.offset===part.length){this.parts.shift();this.offset=0;}}this.length-=n;return out;}
 }
 class Player {
  constructor(video,report,mode){this.mode=mode;this.bufferTarget=BUFFER_MODES[mode].target;this.video=video;this.report=report;this.queue=[];this.bytes=0;this.frames=0;this.generation=0;this.lastInit=null;this.codec='';this.waitingKey=true;this.active=true;this.started=false;}
  close(){this.generation++;this.started=false;this.queue=[];this.bytes=0;if(this.frameCallback!==undefined)this.video.cancelVideoFrameCallback?.(this.frameCallback);if(this.onFrame)this.video.removeEventListener('timeupdate',this.onFrame);if(this.onError)this.video.removeEventListener('error',this.onError);if(this.onWaiting)this.video.removeEventListener('waiting',this.onWaiting);this.video.pause();this.video.removeAttribute('src');this.video.load();if(this.url)URL.revokeObjectURL(this.url);this.url=null;this.source=null;this.buffer=null;}
  init(bytes,codec){
   this.close();this.lastInit=bytes;this.codec=codec;this.waitingKey=true;this.needsReset=false;
   const MSE=window.MediaSource||window.ManagedMediaSource,mime=`video/mp4; codecs="${codec}"`;
   if(!MSE?.isTypeSupported?.(mime)){const error=Error('此浏览器无法播放当前 H.264 模式，请尝试较低分辨率或 JPEG');error.fatal=true;throw error;}
   const generation=this.generation;this.source=new MSE();this.url=URL.createObjectURL(this.source);
   this.video.autoplay=false;this.video.muted=true;this.video.playsInline=true;this.video.disableRemotePlayback=true;this.video.src=this.url;
   this.queue=[bytes];this.bytes=bytes.length;
   this.source.addEventListener('sourceopen',()=>{if(generation!==this.generation)return;try{this.buffer=this.source.addSourceBuffer(mime);this.buffer.addEventListener('updateend',()=>this.pump());this.buffer.addEventListener('error',()=>{this.waitingKey=true;this.needsReset=true;this.report({state:'loading',message:'正在重新同步视频关键帧…'});});this.pump();}catch(error){this.report({state:'error',message:error.message});}},{once:true});
   this.onFrame=()=>{if(!this.active||generation!==this.generation||this.video.readyState<2)return;this.frames++;this.report({state:'playing',width:this.video.videoWidth,height:this.video.videoHeight,frames:this.frames});};
   if(this.video.requestVideoFrameCallback){const tick=()=>{this.onFrame();if(this.active&&generation===this.generation)this.frameCallback=this.video.requestVideoFrameCallback(tick);};this.frameCallback=this.video.requestVideoFrameCallback(tick);}else this.video.addEventListener('timeupdate',this.onFrame);
   this.onError=()=>{if(generation!==this.generation||!this.video.error)return;this.waitingKey=true;this.needsReset=true;this.report({state:'loading',message:'正在等待下一个视频关键帧…'});};this.video.addEventListener('error',this.onError);this.onWaiting=()=>{if(!this.started||this.video.seeking)return;const ranges=this.video.buffered;let ahead=0;for(let i=0;i<ranges.length;i++)if(this.video.currentTime>=ranges.start(i)&&this.video.currentTime<=ranges.end(i))ahead=ranges.end(i)-this.video.currentTime;if(ahead<.15){if(this.mode==='smooth')this.bufferTarget=Math.min(3,this.bufferTarget+.5);this.started=false;this.video.pause();}};this.video.addEventListener('waiting',this.onWaiting);
  }
  push(bytes,key){
   if(this.needsReset&&key)this.init(this.lastInit,this.codec);
   if(this.waitingKey&&!key)return;
   if(this.queue.length>=128||this.bytes+bytes.length>8*1024*1024){this.init(this.lastInit,this.codec);if(!key)return;}
   this.waitingKey=false;this.queue.push(bytes);this.bytes+=bytes.length;this.pump();
  }
  setMode(mode){this.mode=mode;this.bufferTarget=BUFFER_MODES[mode].target;this.started=false;this.video.pause();this.pump();}
  pump(){
   const buffer=this.buffer;if(!buffer||buffer.updating||this.source?.readyState!=='open')return;const target=this.bufferTarget,maxLag=BUFFER_MODES[this.mode].maxLag+target-BUFFER_MODES[this.mode].target;
   try{
    if(buffer.buffered.length){const start=buffer.buffered.start(0),last=buffer.buffered.length-1,end=buffer.buffered.end(last),liveStart=buffer.buffered.start(last);const available=end-Math.max(liveStart,this.video.currentTime);if(!this.started){if(available>=target){const resume=Math.max(this.video.currentTime,liveStart,end-target);if(this.video.currentTime<liveStart||resume-this.video.currentTime>.25)this.video.currentTime=resume;this.started=true;}}else if(end-liveStart>=target&&(this.video.currentTime<start||end-this.video.currentTime>maxLag||(last>0&&this.video.currentTime<liveStart)))this.video.currentTime=Math.max(this.video.currentTime,liveStart,end-target);const cutoff=Math.min(end-4,this.video.currentTime-1);if(cutoff>start+.25){buffer.remove(0,cutoff);return;}}
    const bytes=this.queue.shift();if(bytes){this.bytes-=bytes.length;buffer.appendBuffer(bytes);}
    if(this.started&&this.video.paused){const generation=this.generation;void this.video.play().catch(error=>{if(generation===this.generation&&error.name!=='AbortError')this.report({state:'loading',message:'点击继续预览以播放视频'});});}
   }catch(error){this.waitingKey=true;this.needsReset=true;this.queue=[];this.bytes=0;this.report({state:'loading',message:'视频正在重新同步…'});}
  }
  stop(){this.active=false;this.close();}
 }
 class Hub {
  constructor(){this.mode='smooth';try{const saved=localStorage.getItem('focus-preview-buffer');if(BUFFER_MODES[saved])this.mode=saved;}catch(_){}this.players=new Map();this.generation=0;this.controller=null;this.lastInit=null;this.codec='';this.retry=null;this.fatal=null;}
  attach(video,report){
   let player=this.players.get(video);if(player){player.report=report;if(video.readyState>=2)report({state:'playing',width:video.videoWidth,height:video.videoHeight,frames:player.frames});return;}
   player=new Player(video,report,this.mode);this.players.set(video,player);report({state:'loading',message:'正在等待 H.264 视频关键帧…'});
   try{if(this.lastInit)player.init(this.lastInit,this.codec);}catch(error){report({state:'error',message:error.message});}
   if(this.fatal)report({state:'error',message:this.fatal});else void this.run();
  }
  setMode(mode){if(!BUFFER_MODES[mode])return;this.mode=mode;try{localStorage.setItem('focus-preview-buffer',mode);}catch(_){}for(const player of this.players.values())player.setMode(mode);}
  detach(video){const player=this.players.get(video);if(!player)return;player.stop();this.players.delete(video);if(!this.players.size){this.halt();this.fatal=null;}}
  halt(){this.generation++;clearTimeout(this.retry);this.controller?.abort();this.controller=null;this.lastInit=null;for(const player of this.players.values())player.close();}
  async run(){
   if(this.controller||!this.players.size||document.hidden||this.fatal)return;
   const generation=++this.generation,controller=new AbortController();this.controller=controller;
   try{
    if(!(window.MediaSource||window.ManagedMediaSource)){const e=Error('此浏览器不支持 H.264 网页预览，请选择 JPEG 或使用支持的视频浏览器');e.fatal=true;throw e;}
    const core=window.focusWasmCore||(window.focusWasmCore=new window.FocusOnvifClient());await core.load();if(generation!==this.generation)return;
    const wasm=core.module;if(wasm.focus_h264_abi_version?.()!==1)throw Error('请刷新网页以加载新版视频模块');wasm.focus_h264_reset();
    const response=await fetch('/preview.h264',{mode:'same-origin',credentials:'omit',redirect:'error',cache:'no-store',signal:controller.signal});
    if(!response.ok){let reason='';try{reason=(await response.json()).error;}catch(_){}throw Error(reason||`视频连接暂不可用 (${response.status})`);}
    if(response.headers.get('X-Focus-Framing')!=='au-v1')throw Error('设备视频接口版本不匹配');
    const reader=response.body.getReader(),queue=new ByteQueue();let header=null;
    while(generation===this.generation){
     const timer=setTimeout(()=>controller.abort(),12000);let part;try{part=await reader.read();}finally{clearTimeout(timer);}
     if(part.done)throw Error('视频连接已中断，正在重连');queue.add(part.value);
     while(generation===this.generation){
      if(!header){if(queue.length<32)break;header=new DataView(queue.take(32).buffer);if(header.getUint32(0)!==0x4b463031||header.getUint32(4)>4*1024*1024+2048||!header.getUint32(4))throw Error('视频帧格式或大小无效');}
      const length=header.getUint32(4);if(queue.length<length)break;
      const bytes=queue.take(length),pointer=wasm.focus_h264_input_ptr(length);if(!pointer)throw Error('视频帧超过浏览器缓冲上限');
      new Uint8Array(wasm.memory.buffer,pointer,length).set(bytes);
      wasm.focus_h264_push(header.getUint16(24),header.getUint16(26),header.getUint32(8),header.getUint32(16),header.getUint32(20));header=null;
      const meta=JSON.parse(new TextDecoder().decode(new Uint8Array(wasm.memory.buffer,wasm.focus_h264_meta_ptr(),wasm.focus_h264_meta_len())));
      if(!meta.ok)throw Error(`相机视频暂时无法解码：${meta.error}`);
      const initLength=wasm.focus_h264_init_len(),fragmentLength=wasm.focus_h264_fragment_len();
      if(initLength){this.lastInit=new Uint8Array(wasm.memory.buffer,wasm.focus_h264_init_ptr(),initLength).slice();this.codec=meta.codec;for(const player of this.players.values())player.init(this.lastInit,this.codec);}
      if(fragmentLength){const fragment=new Uint8Array(wasm.memory.buffer,wasm.focus_h264_fragment_ptr(),fragmentLength).slice();for(const player of this.players.values())player.push(fragment,meta.key);}
     }
    }
   }catch(error){if(generation===this.generation){if(error.fatal)this.fatal=error.message;for(const player of this.players.values()){player.close();player.report({state:error.fatal?'error':'loading',message:error.name==='AbortError'?'视频连接超时，正在重连…':error.message});}}}
   finally{if(generation===this.generation){controller.abort();this.controller=null;this.lastInit=null;if(!this.fatal&&this.players.size&&!document.hidden)this.retry=setTimeout(()=>void this.run(),1200);}}
  }
 }
 const hub=new Hub();window.FocusLivePreview={attach:(video,report)=>hub.attach(video,report),detach:video=>hub.detach(video),setMode:mode=>{hub.setMode(mode);syncMode();},getMode:()=>hub.mode};
 const selectors=[...document.querySelectorAll('[data-preview-buffer]')];const syncMode=()=>{for(const select of selectors)select.value=hub.mode;};for(const select of selectors)select.addEventListener('change',()=>{hub.setMode(select.value);syncMode();});syncMode();
 document.addEventListener('visibilitychange',()=>{if(document.hidden)hub.halt();else void hub.run();});
 window.addEventListener('pagehide',()=>hub.halt());
 window.dispatchEvent(new Event('focus-preview-ready'));
})();
