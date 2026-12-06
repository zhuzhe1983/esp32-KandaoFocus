// Real distributable Rust/WASM + mocked SOAP transport. No physical movement.
async(page)=>{
 const check=(value,message)=>{if(!value)throw Error(message);};
 const s='http://www.w3.org/2003/05/soap-envelope',d='http://www.onvif.org/ver10/device/wsdl',m='http://www.onvif.org/ver10/media/wsdl',p='http://www.onvif.org/ver20/ptz/wsdl',i='http://www.onvif.org/ver20/imaging/wsdl',t='http://www.onvif.org/ver10/schema';
 let mode={width:640,height:360,fps:24,encoding:'JPEG'},holdSet=false,releaseSet=null,failSet=false,failMove=false,foreignSnapshot=false,oversized=false,tracking=false;
 const calls=[],restWrites=[],errors=[];page.on('pageerror',e=>errors.push(e.message));
 const xml=(ns,name,body='')=>`<a:Envelope xmlns:a="${s}" xmlns:r="${ns}" xmlns:x="${t}"><a:Body><r:${name}Response>${body}</r:${name}Response></a:Body></a:Envelope>`;
 const encoder=()=>`<x:Name>USB passthrough</x:Name><x:UseCount>1</x:UseCount><x:Encoding>${mode.encoding}</x:Encoding><x:Resolution><x:Width>${mode.width}</x:Width><x:Height>${mode.height}</x:Height></x:Resolution><x:Quality>0</x:Quality>`;
 const fault=()=>`<a:Envelope xmlns:a="${s}"><a:Body><a:Fault><a:Reason><a:Text>Injected camera failure</a:Text></a:Reason></a:Fault></a:Body></a:Envelope>`;
 const json=(route,value)=>route.fulfill({contentType:'application/json',body:JSON.stringify(value)});
 await page.route('**/api/**',route=>{
  if(route.request().method()!=='GET')restWrites.push(route.request().url());
  const path=new URL(route.request().url()).pathname;
  if(path==='/api/status')return json(route,{camera:{connected:true,streaming:true,control_ready:true,codec:'MJPEG',width:640,height:360,fps:24,tracking},network:{ready:true}});
  if(path==='/api/camera/options')return json(route,{ok:true,epoch:1,video:{modes:[],pending:false},controls:[]});
  if(path==='/api/ota')return json(route,{ok:true,version:'0.2.7+stamp_p4_usbc',profile:'stamp_p4_usbc',available:true,boot_checked:true,state:'idle',busy:false});
  return json(route,{ok:true,hostname:'test',time:{},ntp:{}});
 });
 await page.route('**/snapshot.jpg',route=>route.fulfill({status:503,body:'{"error":"mock, no room image"}',contentType:'application/json'}));
 await page.route('**/onvif/*_service',async route=>{
  const req=route.request(),body=req.postData(),op=body.match(/<s:Body><m:(\w+)>/)?.[1];
  check(req.method()==='POST'&&req.headers().authorization==='Basic YWRtaW46MTIzNDU2Nzg=','missing SOAP Basic credentials');
  check(req.headers()['content-type'].includes('application/soap+xml'),'wrong SOAP content type');
  check(op,'Rust did not build SOAP 1.2');calls.push({op,body});
  let ns=m,result='';
  if(op==='GetDeviceInformation'){if(oversized)return route.fulfill({contentType:'application/soap+xml',body:'x'.repeat(70000)});ns=d;result='<r:Manufacturer>Kandao</r:Manufacturer><r:Model>Focus &amp; P4</r:Model><r:FirmwareVersion>test</r:FirmwareVersion><r:SerialNumber>test-only</r:SerialNumber>';}
  else if(op==='GetServices'){ns=d;result=`<r:Service><r:Namespace>${m}</r:Namespace><r:XAddr>http://example.invalid/onvif/media_service</r:XAddr></r:Service>`;}
  else if(op==='GetProfiles')result=`<r:Profiles token="live&amp;one"><x:Name>Focus profile</x:Name><x:VideoSourceConfiguration><x:SourceToken>video0</x:SourceToken></x:VideoSourceConfiguration><x:VideoEncoderConfiguration token="encoder0">${encoder()}</x:VideoEncoderConfiguration><x:PTZConfiguration token="ptz0"/></r:Profiles>`;
  else if(op==='GetVideoEncoderConfigurations')result=`<r:Configurations token="encoder0">${encoder()}</r:Configurations>`;
  else if(op==='GetVideoSources')result=`<r:VideoSources token="video0"><x:Framerate>${mode.fps}</x:Framerate></r:VideoSources>`;
  else if(op==='GetVideoEncoderConfigurationOptions')result='<r:Options><x:JPEG>'+[[640,360],[1280,720],[3840,2160],[368,640],[2176,3840]].map(([w,h])=>`<x:ResolutionsAvailable><x:Width>${w}</x:Width><x:Height>${h}</x:Height></x:ResolutionsAvailable>`).join('')+'<x:FrameRateRange><x:Min>24</x:Min><x:Max>60</x:Max></x:FrameRateRange></x:JPEG></r:Options>';
  else if(op==='GetStreamUri'||op==='GetSnapshotUri'){
   check(body.includes('<m:ProfileToken>live&amp;one</m:ProfileToken>'),'profile token hard-coded or not escaped');
   result=`<r:MediaUri><x:Uri>${op==='GetStreamUri'?'rtsp://127.0.0.1:8554/live':foreignSnapshot?'http://example.invalid/snapshot.jpg':new URL('/snapshot.jpg',page.url()).href}</x:Uri></r:MediaUri>`;
  }else if(op==='GetStatus'){ns=p;result='<r:PTZStatus><x:MoveStatus><x:PanTilt>UNKNOWN</x:PanTilt></x:MoveStatus><x:UtcTime>2026-12-05T10:00:00Z</x:UtcTime></r:PTZStatus>';}
  else if(op==='GetImagingSettings'){ns=i;result='<r:ImagingSettings><x:Brightness>10</x:Brightness></r:ImagingSettings>';}
  else if(op==='Stop'){ns=p;check(body.includes('<m:Zoom>false</m:Zoom>'),'unsupported zoom STOP');}
  else if(op==='ContinuousMove'){
   ns=p;check(body.includes('<m:Timeout>PT0.150S</m:Timeout>'),'unbounded motion');
   if(failMove)return route.fulfill({status:500,contentType:'application/soap+xml',body:fault()});
  }else if(op==='SetVideoEncoderConfiguration'){
   check(body.includes('<m:ForcePersistence>true</m:ForcePersistence>'),'persistence not explicit');
   if(failSet)return route.fulfill({status:500,contentType:'application/soap+xml',body:fault()});
   if(holdSet)await new Promise(resolve=>{releaseSet=resolve;});
   mode={width:Number(body.match(/<tt:Width>(\d+)/)[1]),height:Number(body.match(/<tt:Height>(\d+)/)[1]),fps:Number(body.match(/<tt:FrameRateLimit>(\d+)/)[1]),encoding:'JPEG'};
  }else throw Error('unexpected operation '+op);
  return route.fulfill({contentType:'application/soap+xml',body:xml(ns,op,result)});
 });
 await page.reload();await page.locator('#onvifClientPanel>summary').click();await page.locator('#onvifConnect').click();
 await page.locator('#onvifMessage').filter({hasText:'已通过 ONVIF 读取'}).waitFor();
 check((await page.locator('#onvifEngine').textContent()).includes('WASM 已运行'),'did not execute real WASM');
 check((await page.locator('#onvifDeviceFacts').textContent()).includes('Focus & P4'),'XML entities not decoded');
 check(await page.locator('#onvifProfiles').inputValue()==='live&one','real token dropped');
 await page.locator('#onvifStream').click();await page.locator('#onvifStreamUri').filter({hasText:'rtsp://127.0.0.1:8554/live'}).waitFor();
 await page.locator('#onvifSnapshot').click();await page.locator('#onvifSnapshotUri').filter({hasText:'/snapshot.jpg'}).waitFor();
 foreignSnapshot=true;await page.locator('#onvifSnapshot').click();await page.locator('#onvifMessage').filter({hasText:'不适用的媒体地址'}).waitFor();foreignSnapshot=false;
 await page.locator('#onvifStatus').click();await page.locator('#onvifMessage').filter({hasText:'UNKNOWN'}).waitFor();
 check((await page.locator('#onvifMessage').textContent()).includes('未提供绝对角度'),'invented PTZ position');
 await page.locator('#onvifImaging').click();await page.locator('#onvifMessage').filter({hasText:'亮度：10'}).waitFor();
 await page.locator('#onvifVideoOrientation').selectOption('portrait');check(await page.locator('#onvifVideoSize option').evaluateAll(items=>items.map(i=>i.value).join(','))==='2176x3840,368x640','orientation mixed');
 await page.locator('#onvifVideoOrientation').selectOption('landscape');await page.locator('#onvifVideoSize').selectOption('1280x720');
 holdSet=true;await page.locator('#onvifApplyVideo').click();
 for(let n=0;n<100&&!releaseSet;n++)await page.waitForTimeout(25);check(releaseSet,'video request missing');
 check(await page.locator('#onvifApplyVideo').isDisabled(),'overlapping write enabled');check(!await page.locator('#onvifStop').isDisabled(),'STOP blocked by video write');
 check(await page.locator('[data-pan="1"][data-tilt="0"]').isDisabled(),'main motion races ONVIF write');
 await page.locator('#onvifStop').click();releaseSet();await page.locator('#onvifMessage').filter({hasText:'视频已回读确认并保存'}).waitFor();holdSet=false;
 check(mode.width===1280,'video not applied');
 failSet=true;await page.locator('#onvifApplyVideo').click();await page.locator('#onvifMessage').filter({hasText:'Injected camera failure'}).waitFor();failSet=false;
 tracking=true;await page.evaluate(()=>{current.camera.tracking=true;});await page.waitForTimeout(1100);check(await page.locator('[data-onvif-pan="-1"]').isDisabled(),'AI tracking did not disable manual ONVIF motion');tracking=false;await page.evaluate(()=>{current.camera.tracking=false;});await page.waitForTimeout(1100);
 failMove=true;const movesBefore=calls.length;await page.locator('[data-onvif-pan="-1"]').click();await page.locator('#onvifMessage').filter({hasText:'Injected camera failure'}).waitFor();
 for(let n=0;n<100&&calls.slice(movesBefore).at(-1)?.op!=='Stop';n++)await page.waitForTimeout(25);
 const motionCalls=calls.slice(movesBefore).map(call=>call.op);check(motionCalls.includes('ContinuousMove')&&motionCalls.at(-1)==='Stop','ambiguous move did not STOP');failMove=false;
 check(!(await page.locator('#onvifTrace').textContent()).includes('YWRtaW46'),'Authorization leaked into trace');
 mode.encoding='H264';await page.locator('#onvifRefresh').click();await page.locator('#onvifVideoHint').filter({hasText:'本面板只读'}).waitFor();check(await page.locator('#onvifApplyVideo').isDisabled(),'invented H264 write options');
 const explicit=await page.evaluate(async()=>await new window.FocusOnvifClient().soap('device',{op:'move',kind:'response'}));check(explicit.manufacturer==='Kandao','operation overwritten by arguments');
 oversized=true;const error=await page.evaluate(async()=>{try{await new window.FocusOnvifClient().soap('device');return '';}catch(error){return error.message;}});check(error.includes('64 KiB'),'response limit missing');
 const missing=route=>route.fulfill({status:404,body:'missing'});await page.route('**/onvif_client.wasm',missing);const loadError=await page.evaluate(async()=>{try{await new window.FocusOnvifClient().soap('device');return '';}catch(error){return error.message;}});check(loadError.includes('无法加载 WASM'),'missing WASM silently fell back');await page.unroute('**/onvif_client.wasm',missing);
 await page.setViewportSize({width:390,height:844});await page.locator('#onvifClientPanel').scrollIntoViewIfNeeded();check(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),'mobile overflow');
 await page.screenshot({path:'output/playwright/onvif-wasm-mobile.png',fullPage:true});
 check(!restWrites.length,'ONVIF controls silently used REST');check(!errors.length,errors.join(';'));
 return {result:'passed',real_wasm:true,mocked_soap:true,soap_requests:calls.length,checks:['real Rust module','namespace/entity parsing','dynamic profile token','same-origin URI guard','media readback and persistence','STOP during write','failed move always STOP','SOAP fault not success','H264 options truthful','response bound','no REST write fallback','mobile fit']};
}
