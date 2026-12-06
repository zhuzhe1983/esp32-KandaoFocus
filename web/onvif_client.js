/* Browser transport/UI for the Rust SOAP core. No REST control fallback. */
(() => {
  'use strict';
  class FocusOnvifClient {
    constructor() { this.module = null; this.loading = null; this.lastExchange = null; }
    async load() {
      if (this.module) return this;
      if (!this.loading) this.loading = (async () => {
        const controller=new AbortController(),timer=setTimeout(()=>controller.abort(),10000);
        try {
          const response = await fetch('/onvif_client.wasm', {mode:'same-origin',credentials:'omit',redirect:'error',cache:'no-cache',signal:controller.signal});
          if (!response.ok) throw Error(`无法加载 WASM (${response.status})`);
          const bytes = await response.arrayBuffer();
          if (bytes.byteLength > 512 * 1024) throw Error('WASM 文件超出上限');
          const {instance} = await WebAssembly.instantiate(bytes, {});
          if (instance.exports.focus_abi_version?.() !== 1) throw Error('WASM 接口版本不匹配');
          this.module = instance.exports; return this;
        } catch(error) { if(error.name==='AbortError')throw Error('WASM 加载超时');throw error; }
        finally { clearTimeout(timer); }
      })().catch(error => { this.loading = null; throw error; });
      return this.loading;
    }
    invoke(value) {
      if (!this.module) throw Error('Rust/WASM 尚未加载');
      const bytes = new TextEncoder().encode(JSON.stringify(value));
      if (bytes.length > 96 * 1024) throw Error('协议输入超出上限');
      const pointer = this.module.focus_input_ptr(bytes.length);
      if (!pointer) throw Error('WASM 输入分配失败');
      new Uint8Array(this.module.memory.buffer,pointer,bytes.length).set(bytes);
      const length = this.module.focus_call(), out = this.module.focus_output_ptr();
      if (length > 512 * 1024 || out + length > this.module.memory.buffer.byteLength) throw Error('WASM 输出超出上限');
      const result = JSON.parse(new TextDecoder('utf-8',{fatal:true}).decode(new Uint8Array(this.module.memory.buffer,out,length)));
      if (!result.ok) throw Error(result.error || 'Rust ONVIF 协议处理失败');
      return result.data;
    }
    async soap(op, args = {}, {timeout = 8000, keepalive = false} = {}) {
      await this.load();
      const request = this.invoke({...args,kind:'request',op});
      if (!/^\/onvif\/(device|media|ptz|imaging)_service$/.test(request.path)) throw Error('拒绝非本机 ONVIF 地址');
      const controller = new AbortController(), timer = setTimeout(() => controller.abort(),timeout);
      try {
        const response = await fetch(request.path,{method:'POST',body:request.body,headers:{'Content-Type':`application/soap+xml; charset=utf-8; action="${request.action}"`,Authorization:request.authorization},mode:'same-origin',credentials:'omit',redirect:'error',cache:'no-store',signal:controller.signal,keepalive});
        const reader = response.body.getReader(), chunks = []; let size = 0;
        while (true) {
          const part = await reader.read(); if (part.done) break;
          size += part.value.length;
          if (size > 64 * 1024) { await reader.cancel(); throw Error('SOAP 响应超过 64 KiB'); }
          chunks.push(part.value);
        }
        const bytes = new Uint8Array(size); let offset = 0;
        for (const chunk of chunks) { bytes.set(chunk,offset); offset += chunk.length; }
        const xml = new TextDecoder('utf-8',{fatal:true}).decode(bytes);
        this.lastExchange = {operation:op,status:response.status,request:request.body,response:xml};
        if (response.status === 401) throw Error('本机 ONVIF 固定凭据认证失败');
        let parsed;
        try { parsed = this.invoke({kind:'response',op,xml}); }
        catch (error) { if (!response.ok) throw Error(`ONVIF HTTP ${response.status}：${error.message}`); throw error; }
        if (parsed.fault) throw Error(`ONVIF：${parsed.reason || 'SOAP Fault'}`);
        if (!response.ok) throw Error(`ONVIF HTTP ${response.status}`);
        return parsed;
      } catch (error) {
        if (error.name === 'AbortError') throw Error('ONVIF 请求超时，结果尚未确认');
        throw error;
      } finally { clearTimeout(timer); }
    }
  }
  window.FocusOnvifClient = FocusOnvifClient;
  const panel = document.getElementById('onvifClientPanel');
  if (!panel) return;
  const $ = id => document.getElementById(id), client = window.focusWasmCore || (window.focusWasmCore=new FocusOnvifClient());
  const state = {busy:false,loaded:false,profiles:[],sources:[],options:null,encoder:null,profile:null,motion:false};
  let motionTicket = 0;
  const note = (text,error=false) => { $('onvifMessage').textContent=text; $('onvifMessage').classList.toggle('error',error); };
  const rootLocked = () => window.focusOnvifBusy ? false : typeof settingsLocked === 'function' && settingsLocked();
  function available() {
    const blocked = state.busy || rootLocked();
    const camera = typeof current === 'undefined' ? null : current?.camera;
    const cameraReady = camera?.connected === true && camera.control_ready !== false;
    $('onvifConnect').disabled = blocked;
    $('onvifRefresh').disabled = !state.loaded || blocked;
    $('onvifProfiles').disabled = !state.profiles.length || blocked;
    for (const id of ['onvifStream','onvifSnapshot','onvifStatus','onvifImaging']) $(id).disabled = !state.profile || blocked;
    const ptz = state.profile?.has_ptz === true && cameraReady && camera.tracking !== true && camera.tracking_enabled !== true;
    panel.querySelectorAll('[data-onvif-pan]').forEach(button => { button.disabled = !ptz || blocked; });
    // STOP remains available during another ONVIF request.
    $('onvifStop').disabled = !state.loaded || !state.profile;
    const canWrite = cameraReady && !!state.encoder && state.encoder.encoding === 'JPEG' && !!state.options?.jpeg_sizes?.length && !blocked;
    for (const id of ['onvifVideoOrientation','onvifVideoSize','onvifVideoFps','onvifApplyVideo']) $(id).disabled = !canWrite;
  }
  function trace() {
    const exchange=client.lastExchange;
    $('onvifTrace').textContent=exchange ? `${exchange.operation} · HTTP ${exchange.status}\n\n请求\n${exchange.request}\n\n响应\n${exchange.response}` : '尚无 SOAP 交换记录';
  }
  async function busy(task,write=false) {
    if (state.busy || rootLocked()) return;
    state.busy=true;
    if(write) { window.focusOnvifBusy=true; if(typeof release==='function')release(); if(typeof updateSettingsAvailability==='function')updateSettingsAvailability(); }
    available();
    try { await task(); }
    catch(error) { note(error.message,true); }
    finally {
      state.busy=false;
      if(write) { window.focusOnvifBusy=false; if(typeof updateSettingsAvailability==='function')updateSettingsAvailability(); }
      trace();available();
    }
  }
  function facts(data) {
    const target=$('onvifDeviceFacts');target.replaceChildren();
    for(const [label,key] of [['厂家','manufacturer'],['型号','model'],['固件','firmware'],['序列号','serial']]) {
      const row=document.createElement('div'),dt=document.createElement('dt'),dd=document.createElement('dd');
      dt.textContent=label;dd.textContent=data[key] ?? '未报告';row.append(dt,dd);target.append(row);
    }
  }
  function select(select,items,preferred) {
    select.replaceChildren();for(const item of items){const option=document.createElement('option');option.value=item.value;option.textContent=item.label;select.append(option);}
    if(items.some(item=>String(item.value)===String(preferred)))select.value=preferred;
  }
  const orientation = size => size.width > size.height ? 'landscape' : size.height > size.width ? 'portrait' : 'square';
  function sizes(reset=false) {
    const modes=state.options?.jpeg_sizes || [],old=$('onvifVideoSize').value;
    const labels={landscape:'横屏',portrait:'竖屏',square:'方形'};
    select($('onvifVideoOrientation'),Object.entries(labels).filter(([key])=>modes.some(mode=>orientation(mode)===key)).map(([value,label])=>({value,label})),reset && state.encoder ? orientation(state.encoder) : $('onvifVideoOrientation').value);
    const sorted=modes.filter(mode=>orientation(mode)===$('onvifVideoOrientation').value).sort((a,b)=>b.width*b.height-a.width*a.height);
    select($('onvifVideoSize'),sorted.map(mode=>({value:`${mode.width}x${mode.height}`,label:`${mode.width} × ${mode.height}${Math.max(mode.width,mode.height)>=3840?' · 4K':''}`})),reset && state.encoder ? `${state.encoder.width}x${state.encoder.height}` : old);
  }
  async function media() {
    const encoders=await client.soap('encoders'),sources=await client.soap('sources');
    state.sources=sources.sources || [];
    state.encoder=(encoders.encoders || []).find(encoder=>encoder.token===state.profile?.encoder?.token) || null;
    const encoder=state.encoder,source=state.sources.find(source=>source.token===state.profile?.source);
    $('onvifVideoCurrent').textContent=encoder ? `ONVIF 当前配置：${encoder.width} × ${encoder.height} · ${encoder.encoding}${source?.fps ? ' · 协商 '+source.fps+' fps' : ' · 帧率未报告'}` : 'ONVIF 未返回视频配置';
    state.options=null;
    if(encoder) {
      try { state.options=await client.soap('options',{encoder:encoder.token}); }
      catch(error) { $('onvifVideoHint').textContent=error.message; }
    }
    if(state.options) {
      sizes(true);
      $('onvifVideoFps').min=state.options.fps_min || 1;$('onvifVideoFps').max=state.options.fps_max || 120;
      $('onvifVideoFps').value=source?.fps || state.options.fps_min || '';
      $('onvifVideoHint').textContent=encoder?.encoding==='JPEG' ? '应用后保存到设备，等待新帧与回读确认；协议只报告帧率范围，最终组合由设备校验。' : '当前 H.264 的可写选项未完整报告，本面板只读；可在上方“画面与变焦”切换。';
    }
  }
  async function profiles() {
    const result=await client.soap('profiles');state.profiles=(result.profiles || []).filter(profile=>typeof profile.token==='string' && profile.token);
    select($('onvifProfiles'),state.profiles.map(profile=>({value:profile.token,label:profile.name || profile.token})),$('onvifProfiles').value);
    state.profile=state.profiles.find(profile=>profile.token===$('onvifProfiles').value) || null;
    $('onvifStreamUri').textContent='尚未读取';$('onvifSnapshotUri').textContent='尚未读取';
    if(state.profile)await media();
    else {$('onvifVideoCurrent').textContent='ONVIF 当前没有可用媒体配置；请先连接相机。';state.encoder=null;state.options=null;}
  }
  $('onvifConnect').addEventListener('click',()=>busy(async()=>{
    note('正在加载 Rust/WASM 并读取本机 ONVIF…');await client.load();state.loaded=true;$('onvifEngine').textContent='Rust/WASM 已运行 · SOAP 1.2 · 本机同源';
    facts(await client.soap('device'));
    const services=await client.soap('services');$('onvifServices').textContent=(services.services || []).map(service=>`${service.namespace}\n${service.address}`).join('\n\n');
    await profiles();refreshPreview();note(state.profile ? '已通过 ONVIF 读取设备与媒体配置。' : '设备已连接，ONVIF 暂无媒体配置。');
  }));
  $('onvifRefresh').addEventListener('click',()=>busy(async()=>{await profiles();note('ONVIF 配置已重新读取。');}));
  $('onvifProfiles').addEventListener('change',()=>busy(async()=>{state.profile=state.profiles.find(profile=>profile.token===$('onvifProfiles').value) || null;await media();}));
  $('onvifVideoOrientation').addEventListener('change',()=>sizes());
  for(const [id,op,target] of [['onvifStream','stream','onvifStreamUri'],['onvifSnapshot','snapshot','onvifSnapshotUri']]) $(id).addEventListener('click',()=>busy(async()=>{
    const result=await client.soap(op,{profile:state.profile.token});
    const uri=new URL(result.uri);
    if(uri.username || uri.password || (op==='stream'?uri.protocol!=='rtsp:':uri.origin!==location.origin))throw Error('ONVIF 返回了不适用的媒体地址');
    $(target).textContent=result.uri;note('已读取 ONVIF 媒体地址。');
  }));
  $('onvifStatus').addEventListener('click',()=>busy(async()=>{const result=await client.soap('ptz_status',{profile:state.profile.token});note(`云台运动状态：${result.motion || '未报告'}；${result.position_available?'设备报告了位置字段':'未提供绝对角度'}。`);}));
  $('onvifImaging').addEventListener('click',()=>busy(async()=>{
    if(!state.profile?.source)throw Error('媒体配置未报告视频源令牌');
    const result=await client.soap('imaging',{source:state.profile.source});
    note(Object.entries({亮度:result.brightness,对比度:result.contrast,饱和度:result.saturation,锐度:result.sharpness}).map(([key,value])=>`${key}：${value ?? '未报告'}`).join('；'));
  }));
  $('onvifVideoForm').addEventListener('submit',event=>{
    event.preventDefault();if($('onvifApplyVideo').disabled)return;
    void busy(async()=>{
      const [width,height]=$('onvifVideoSize').value.split('x').map(Number),fps=Number($('onvifVideoFps').value);
      if(!Number.isInteger(fps)||fps<Number($('onvifVideoFps').min)||fps>Number($('onvifVideoFps').max))throw Error('请选择设备报告范围内的整数帧率');
      const token=state.profile.token;note('正在通过 ONVIF 停止云台、设置视频并等待确认…');
      await client.soap('stop',{profile:token});
      await client.soap('set_video',{encoder:state.encoder.token,encoding:'JPEG',width,height,fps},{timeout:32000});
      await profiles();
      const source=state.sources.find(source=>source.token===state.profile?.source);
      if(state.encoder?.width!==width||state.encoder?.height!==height||state.encoder?.encoding!=='JPEG'||source?.fps!==fps)throw Error('设置请求已返回，但视频回读与请求不同，请刷新确认实际状态');
      note(`ONVIF 视频已回读确认并保存：${width} × ${height} · JPEG · ${fps} fps`);
      if(typeof loadStatus==='function')void loadStatus();if(typeof loadCameraOptions==='function')void loadCameraOptions(true);
    },true);
  });
  async function stop(keepalive=false) {
    if(!state.loaded||!state.profile)return;
    ++motionTicket;
    try { await client.soap('stop',{profile:state.profile.token},{timeout:3000,keepalive});note('ONVIF 停止命令已确认。'); }
    catch(error) {note(`停止尚未确认：${error.message}`,true);}
    finally {trace();}
  }
  $('onvifStop').addEventListener('click',()=>void stop());
  panel.querySelectorAll('[data-onvif-pan]').forEach(button=>button.addEventListener('click',()=>void busy(async()=>{
    note('正在通过 ONVIF 短时转动…');
    const ticket=++motionTicket,token=state.profile.token;state.motion=true;
    try {
      await client.soap('move',{profile:token,pan:Number(button.dataset.onvifPan)*.2,tilt:Number(button.dataset.onvifTilt)*.2,duration_ms:150},{timeout:2500});
      if(ticket===motionTicket)await new Promise(resolve=>setTimeout(resolve,150));
    } finally {
      await stop();state.motion=false;
    }
  },true)));
  for(const event of ['pagehide','blur'])window.addEventListener(event,()=>{if(state.motion)void stop(true);});
  document.addEventListener('visibilitychange',()=>{if(document.hidden&&state.motion)void stop(true);});
  let previewEnabled=true,jpegTimer=null,jpegUrl='',jpegBusy=false,previewSerial=0;
  function clearLivePreview() {
    ++previewSerial;clearTimeout(jpegTimer);window.FocusLivePreview?.detach($('onvifPreviewVideo'));$('onvifPreviewVideo').hidden=true;$('onvifPreviewImage').hidden=true;
    if(jpegUrl)URL.revokeObjectURL(jpegUrl);jpegUrl='';
  }
  async function jpegPreview(serial) {
    if(jpegBusy||serial!==previewSerial||document.hidden)return;jpegBusy=true;
    try {
      const response=await fetch('/snapshot.jpg',{cache:'no-store',mode:'same-origin',credentials:'omit',redirect:'error',signal:AbortSignal.timeout(5000)});
      if(!response.ok)throw Error('正在等待 JPEG 视频帧…');const blob=await response.blob();if(serial!==previewSerial)return;
      const url=URL.createObjectURL(blob),old=jpegUrl;jpegUrl=url;$('onvifPreviewImage').src=url;$('onvifPreviewImage').hidden=false;$('onvifPreviewPlaceholder').hidden=true;if(old)URL.revokeObjectURL(old);$('onvifPreviewMessage').textContent='JPEG 实时预览';
    }catch(error){if(serial===previewSerial)$('onvifPreviewMessage').textContent=error.message;}
    finally{jpegBusy=false;if(serial===previewSerial)jpegTimer=setTimeout(()=>void jpegPreview(serial),450);}
  }
  let previewCodec='';
  function refreshPreview() {
    $('onvifTogglePreview').disabled=!state.profile;
    if(!panel.open||!state.profile||!previewEnabled||document.hidden){clearLivePreview();previewCodec='';$('onvifPreviewPlaceholder').hidden=false;$('onvifPreviewPlaceholder').textContent=previewEnabled?'连接本机 ONVIF 后自动开始预览。':'预览已暂停';return;}
    const camera=typeof current==='undefined'?null:current?.camera,codec=String(camera?.codec||state.encoder?.encoding||'');
    if(camera?.connected===false||camera?.settings_pending){clearLivePreview();previewCodec='';$('onvifPreviewPlaceholder').hidden=false;$('onvifPreviewPlaceholder').textContent='正在等待相机视频恢复…';return;}
    if(previewCodec!==codec){clearLivePreview();previewCodec=codec;}
    if(codec.includes('264')) {
      clearTimeout(jpegTimer);if(!window.FocusLivePreview)return;
      window.FocusLivePreview.attach($('onvifPreviewVideo'),info=>{
        if(info.state==='playing'){$('onvifPreviewVideo').hidden=false;$('onvifPreviewImage').hidden=true;$('onvifPreviewPlaceholder').hidden=true;$('onvifPreviewMessage').textContent=`${info.width} × ${info.height} · H.264 实时预览`;}
        else {$('onvifPreviewVideo').hidden=true;$('onvifPreviewPlaceholder').hidden=false;$('onvifPreviewPlaceholder').textContent=info.message;}
      });
    }else if(!jpegTimer&&!jpegBusy)void jpegPreview(previewSerial);
  }
  $('onvifTogglePreview').addEventListener('click',()=>{previewEnabled=!previewEnabled;$('onvifTogglePreview').textContent=previewEnabled?'暂停预览':'继续预览';refreshPreview();});
  $('onvifFullscreenPreview').addEventListener('click',()=>{const view=$('onvifPreviewViewport');if(document.fullscreenElement===view)void document.exitFullscreen();else if(view.requestFullscreen)void view.requestFullscreen().catch(()=>note('此浏览器暂不能进入全屏',true));});
  window.addEventListener('focus-camera-status',refreshPreview);window.addEventListener('focus-preview-ready',refreshPreview);document.addEventListener('visibilitychange',refreshPreview);
  panel.addEventListener('toggle',()=>{available();refreshPreview();});setInterval(available,1000);available();
})();
