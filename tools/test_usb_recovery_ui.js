// Browser contract tests with mocked camera; no claim of hardware recovery.
async(page)=>{
 const check=(v,m)=>{if(!v)throw Error(m);};
 let mode='held',release,posts=0;
 const errors=[];page.on('pageerror',e=>errors.push(String(e)));
 const camera=()=>({connected:mode==='streaming',streaming:mode==='streaming',control_ready:mode==='streaming',codec:mode==='streaming'?'MJPEG':'none',last_error:mode==='isolated'?'ESP_ERR_TIMEOUT':'ESP_OK',usb:{recovering:false,isolated:mode==='isolated',detected:mode==='isolated',operation:'standard_control',parameter:'brightness'}});
 const json=(route,value,status=200)=>route.fulfill({status,contentType:'application/json',body:JSON.stringify(value)});
 await page.route('**/api/**',async route=>{
  const req=route.request(),path=new URL(req.url()).pathname;
  if(path==='/api/status')return json(route,{ok:true,camera:camera(),network:{ready:true}});
  if(path==='/api/camera/options')return json(route,{ok:true,epoch:1,video:{modes:[],pending:false,revision:0},controls:[],control_pending:false});
  if(path==='/api/ota')return json(route,{ok:true,available:true,boot_checked:true,state:'idle',busy:false});
  if(path==='/api/device')return json(route,{ok:true,hostname:'mock',time:{},ntp:{}});
  if(path==='/api/camera/recover'){
   posts++;check(req.method()==='POST'&&req.headers()['x-focus-usb']==='1'&&!req.postData(),'incorrect recovery request');
   if(mode==='held')await new Promise(resolve=>{release=resolve;});
   if(mode==='isolated')return json(route,{ok:false,error:'USB drain timed out'},503);
   return json(route,{ok:true,camera:camera()});
  }
  return json(route,{ok:true});
 });
 await page.route('**/snapshot.jpg',route=>json(route,{error:'no real frames'},503));
 await page.reload();await page.locator('#recoverUsb:not([disabled])').waitFor();
 await page.locator('#recoverUsb').click();
 await page.waitForFunction(()=>document.getElementById('recoverUsb').disabled);
 check(posts===1,'missing recovery POST');
 await page.locator('#recoverUsb').dispatchEvent('click');check(posts===1,'duplicate recovery admitted');
 check(await page.locator('[data-pan="1"][data-tilt="0"]').isDisabled(),'movement admitted during recovery');
 mode='absent';release();await page.locator('#usbRecoveryMessage').filter({hasText:'等待相机连接'}).waitFor();
 check(!(await page.locator('#usbRecoveryMessage').textContent()).includes('预览已恢复'),'absent camera claimed frames');
 mode='isolated';await page.waitForTimeout(2800);check(!await page.locator('#recoverUsb').isDisabled(),'isolated state blocks retry');
 await page.locator('#recoverUsb').click();await page.locator('#usbRecoveryMessage').filter({hasText:'尚未确认恢复'}).waitFor();
 check(!await page.locator('#recoverUsb').isDisabled(),'failure blocks retry');
 mode='streaming';await page.locator('#recoverUsb').click();await page.locator('#usbRecoveryMessage').filter({hasText:'已收到相机视频帧'}).waitFor();
 check(posts===3&&!errors.length,errors.join(';')||'unexpected POST count');
 return {result:'passed',mocked:true,checks:['empty POST with header','single worker','motion disabled','absent camera not claimed restored','isolated retry allowed','failed recovery not claimed success','frame status required']};
}
