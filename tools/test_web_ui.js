// Run with playwright_cli.sh run-code --filename after opening the local UI.
// Mocked REST checks frontend behavior only; never treated as hardware evidence.
async (page) => {
  const requests=[], events=[], errors=[];
  let legacy=false, cameraConnected=true, activeMoves=0, settingsInFlight=0, maxSettingsInFlight=0;
  let holdVideo=false, holdControl=false, failControlReadback=false, failVideo=false, queuedVideo=null, queuedControl=null;
  const physicalValues={};
  const modes=[
    {id:0,width:640,height:360,fps:24,codec:'MJPEG'},
    {id:1,width:1280,height:720,fps:24,codec:'MJPEG'},
    {id:2,width:1280,height:720,fps:30,codec:'MJPEG'},
    {id:3,width:1920,height:1080,fps:30,codec:'H264'},
    {id:4,width:3840,height:2160,fps:24,codec:'MJPEG'},
    {id:5,width:2176,height:3840,fps:24,codec:'MJPEG'},
    {id:6,width:736,height:1280,fps:24,codec:'MJPEG'},
    {id:7,width:1088,height:1920,fps:30,codec:'H264'},
  ];
  const controls=[
    {id:'zoom',label:'变焦',ready:true,min:100,max:300,step:25,value:100,default:100},
    {id:'brightness',label:'亮度',ready:true,min:-64,max:64,step:1,value:0,default:0},
    {id:'contrast',label:'对比度',ready:false,min:0,max:255,step:1,value:10,default:10},
    {id:'saturation',label:'饱和度',ready:true,min:0,max:100,step:1,value:50,default:50},
    {id:'autofocus',label:'自动对焦',ready:true,writable:true,kind:'bool',min:0,max:1,step:1,value:1,default:1,choices:[{value:0,label:'关闭'},{value:1,label:'开启'}]},
    {id:'focus',label:'手动对焦',ready:true,writable:false,blocked_by:'autofocus',kind:'range',min:0,max:255,step:5,value:100,default:100},
    {id:'exposure_mode',label:'曝光模式',ready:true,writable:true,kind:'enum',min:1,max:8,step:1,value:2,default:2,choices:[{value:1,label:'手动'},{value:2,label:'自动'},{value:4,label:'快门优先'}]},
    {id:'exposure',label:'曝光时间',ready:true,writable:false,blocked_by:'exposure_mode',kind:'range',unit:'100µs',min:1,max:10000,step:1,value:100,default:100},
    {id:'white_balance_auto',label:'自动白平衡',ready:true,writable:true,kind:'bool',min:0,max:1,step:1,value:1,default:1,choices:[{value:0,label:'关闭'},{value:1,label:'开启'}]},
    {id:'white_balance',label:'白平衡色温',ready:true,writable:false,blocked_by:'white_balance_auto',kind:'range',unit:'K',min:2000,max:8000,step:100,value:4500,default:4500},
    {id:'hue',label:'色调',ready:true,writable:true,kind:'range',min:-180,max:180,step:1,value:0,default:0},
    {id:'power_line',label:'抗闪烁',ready:true,writable:true,kind:'enum',min:0,max:2,step:1,value:1,default:1,choices:[{value:0,label:'关闭'},{value:1,label:'50 Hz'},{value:2,label:'60 Hz'}]},
  ];
  const syncDependencies=()=>{for(const [id,parent,allowed]of[['focus','autofocus',[0]],['exposure','exposure_mode',[1,4]],['white_balance','white_balance_auto',[0]]]){const control=controls.find(item=>item.id===id);control.writable=allowed.includes(controls.find(item=>item.id===parent).value);if(control.writable)delete control.blocked_by;else control.blocked_by=parent;}};
  const options={ok:true,epoch:7,video:{modes,selected:0,requested:0,pending:false,revision:1,error:'ESP_OK',buffer_bytes:524288},controls,control_pending:false,control_revision:1,control_error:'ESP_OK'};
  const assert=(value,message)=>{if(!value)throw new Error(message);};
  const json=async(route,body,status=200)=>route.fulfill({status,contentType:'application/json',body:JSON.stringify(body)});
  page.on('pageerror',error=>errors.push(error.message));
  await page.route('**/api/**', async route => {
    const req=route.request(), path=new URL(req.url()).pathname, body=req.postData()?JSON.parse(req.postData()):null;
    requests.push({path,body,method:req.method()});
    if(req.headers().authorization)throw new Error('WebUI must not send login credentials');
    if(path==='/api/ptz') {activeMoves++;events.push('move:start');await new Promise(resolve=>setTimeout(resolve,250));activeMoves--;events.push('move:done');}
    if(path==='/api/stop')events.push('stop');
    if(path==='/api/status'){
      const mode=modes.find(item=>item.id===options.video.selected)||modes[0];
      return json(route,{camera:{connected:cameraConnected,streaming:cameraConnected,control_ready:cameraConnected,codec:mode.codec,width:mode.width,height:mode.height,fps:mode.fps,tracking:false,usb_host_port:'p4-usbc-fs-gpio24-25',position_feedback:false},network:{ready:true,ap_up:true,ap_ssid:'Focus-TEST',ap_ip:'192.168.4.1',sta_connected:false}});
    }
    if(path==='/api/ota')return json(route,{ok:true,version:'0.2.0+stamp_p4_usbc',profile:'stamp_p4_usbc',available:false,rollback_enabled:true,boot_checked:true,boot_pending_verify:false,running_partition:'factory',boot_partition:'factory',busy:false,state:'idle',received:0,total:0,progress:0,error:'',reboot_required:false});
    if(path==='/api/device')return json(route,{ok:true,hostname:'focus-test',settings_persisted:true,ntp:{enabled:true,server:'pool.ntp.org',running:false,synced:false},time:{clock_set:false,utc:'1970-01-01T00:00:00Z'}});
    if(path==='/api/camera/options'){
      if(legacy)return json(route,{error:'old firmware'},404);
      if(queuedVideo&&!holdVideo){
        if(failVideo){options.video.error='ESP_ERR_TIMEOUT';failVideo=false;}
        else{options.video.selected=queuedVideo.mode;options.video.error='ESP_OK';}
        options.video.pending=false;options.video.revision++;queuedVideo=null;
      }
      if(queuedControl&&!holdControl){
        if(failControlReadback){physicalValues[queuedControl.id]=queuedControl.value;options.controls.find(control=>control.id===queuedControl.id).ready=false;options.control_error='ESP_ERR_INVALID_RESPONSE';failControlReadback=false;}
        else{options.controls.find(control=>control.id===queuedControl.id).value=queuedControl.value;options.control_error='ESP_OK';syncDependencies();}
        options.control_pending=false;options.control_revision++;queuedControl=null;
      }
      return json(route,options);
    }
    if(path==='/api/camera/video'||path==='/api/camera/control'){
      settingsInFlight++;maxSettingsInFlight=Math.max(maxSettingsInFlight,settingsInFlight);
      assert(activeMoves===0,'settings request raced a still-pending move');
      assert(events.at(-1)==='stop','settings request was not preceded by STOP');
      assert(body.epoch===options.epoch,'stale epoch sent');
      if(path.endsWith('/video')){
        assert(modes.some(mode=>mode.id===body.mode),'invented video mode sent');queuedVideo=body;options.video.requested=body.mode;options.video.pending=true;events.push('video');
      }else{
        const control=controls.find(control=>control.id===body.id);
        assert(control&&control.ready&&control.writable!==false&&body.value>=control.min&&body.value<=control.max&&(control.kind==='bool'||control.kind==='enum' ? control.choices.some(choice=>choice.value===body.value) : (body.value-control.min)%control.step===0),'invalid native camera control sent');
        queuedControl=body;options.control_pending=true;events.push('control');
      }
      await new Promise(resolve=>setTimeout(resolve,50));settingsInFlight--;return json(route,{ok:true,queued:true});
    }
    if(path==='/api/wifi/scan')return json(route,{ok:true,networks:[{ssid:'test-router',rssi:-44,secure:true}]});
    return json(route,{ok:true});
  });
  await page.route('**/snapshot.jpg',route=>route.fulfill({status:503,body:'{"error":"test: no physical camera"}',contentType:'application/json'}));
  await page.reload();
  await page.locator('#cameraBadge').filter({hasText:'相机在线'}).waitFor();
  await page.locator('#cameraSettingsState').filter({hasText:'8 个相机视频组合'}).waitFor();
  assert(await page.locator('#loginPanel,#devicePassword,#loginButton').count()===0,'Login UI still exists');
  assert(await page.locator('#videoResolution option').evaluateAll(items=>items.map(item=>item.value).join(','))==='3840x2160,1280x720,640x360','resolution list does not match the camera codec');
  assert(await page.locator('#setting-contrast').isDisabled(),'unconfirmed control is enabled');
  assert(await page.locator('#setting-sharpness').isDisabled(),'unreported control is enabled');
  assert(await page.locator('#zoomOut').isDisabled(),'zoom-out should be disabled at minimum');
  const right=page.getByRole('button',{name:'向右',exact:true});
  await right.focus();await page.keyboard.down('Space');await page.waitForTimeout(50);await page.keyboard.up('Space');await page.waitForTimeout(650);
  const relevant=requests.filter(item=>['/api/ptz','/api/stop'].includes(item.path));
  assert(relevant.some(item=>item.path==='/api/ptz')&&relevant.at(-1)?.path==='/api/stop','release must finish with STOP after pending move');
  assert(!relevant.filter(item=>item.path==='/api/ptz').some(item=>item.body.duration_ms>1000),'unbounded motion request');

  // POST200 means queued, so controls remain disabled until a new revision is read.
  holdControl=true;await page.locator('#zoomIn').click();
  await page.locator('#cameraSettingsMessage').filter({hasText:'设置已排队'}).waitFor();
  assert(options.controls[0].value===100,'mock should not have applied the queued zoom');
  assert(await page.locator('#zoomIn').isDisabled(),'zoom allowed another request while pending');
  assert(await right.isDisabled(),'direction move allowed during camera setting');
  assert(await page.locator('#setting-zoom-value').textContent()==='100','queued value was claimed as applied');
  holdControl=false;await page.locator('#cameraSettingsMessage').filter({hasText:'已回读确认：125'}).waitFor();
  assert(await page.locator('#setting-zoom').inputValue()==='125','zoom readback not rendered');
  await page.locator('#default-zoom').click();await page.locator('#cameraSettingsMessage').filter({hasText:'已回读确认：100'}).waitFor();
  assert(await page.locator('#zoomOut').isDisabled(),'zoom minimum not enforced after default restore');

  // Auto dependencies and enums come from camera metadata, not invented options.
  assert(await page.locator('#setting-focus').isDisabled(),'manual focus enabled while autofocus is active');
  assert(await page.locator('#setting-exposure').isDisabled(),'manual exposure enabled in auto mode');
  assert(await page.locator('#setting-white_balance').isDisabled(),'manual white balance enabled in auto mode');
  assert(await page.locator('#setting-exposure_mode option').evaluateAll(items=>items.map(item=>item.value).join(','))==='1,2,4','unreported exposure enum was invented');
  assert(await page.locator('#setting-power_line option').evaluateAll(items=>items.map(item=>item.value).join(','))==='0,1,2','unreported flicker enum was invented');
  await page.locator('#setting-autofocus').selectOption('0');await page.locator('#apply-autofocus').click();await page.locator('#cameraSettingsMessage').filter({hasText:'自动对焦已回读确认：关闭'}).waitFor();
  assert(!await page.locator('#setting-focus').isDisabled(),'manual focus stayed disabled after confirmed autofocus-off');
  await page.locator('#setting-focus').evaluate(element=>{element.value='105';element.dispatchEvent(new Event('input',{bubbles:true}));});await page.locator('#apply-focus').click();await page.locator('#cameraSettingsMessage').filter({hasText:'手动对焦已回读确认：105'}).waitFor();
  await page.locator('#setting-autofocus').selectOption('1');await page.locator('#apply-autofocus').click();await page.locator('#cameraSettingsMessage').filter({hasText:'自动对焦已回读确认：开启'}).waitFor();
  assert(await page.locator('#setting-focus').isDisabled(),'manual focus did not lock when autofocus returned');
  await page.locator('#setting-exposure_mode').selectOption('4');await page.locator('#apply-exposure_mode').click();await page.locator('#cameraSettingsMessage').filter({hasText:'曝光模式已回读确认：快门优先'}).waitFor();
  assert(!await page.locator('#setting-exposure').isDisabled(),'shutter-priority did not enable reported exposure control');
  assert((await page.locator('#setting-exposure-hint').textContent()).includes('100µs'),'exposure units were omitted');
  await page.locator('#setting-white_balance_auto').selectOption('0');await page.locator('#apply-white_balance_auto').click();await page.locator('#cameraSettingsMessage').filter({hasText:'自动白平衡已回读确认：关闭'}).waitFor();
  await page.locator('#setting-white_balance').evaluate(element=>{element.value='4800';element.dispatchEvent(new Event('input',{bubbles:true}));});await page.locator('#apply-white_balance').click();await page.locator('#cameraSettingsMessage').filter({hasText:'白平衡色温已回读确认：4800 K'}).waitFor();
  await page.locator('#setting-hue').evaluate(element=>{element.value='-10';element.dispatchEvent(new Event('input',{bubbles:true}));});await page.locator('#apply-hue').click();await page.locator('#cameraSettingsMessage').filter({hasText:'色调已回读确认：-10'}).waitFor();
  await page.locator('#setting-power_line').selectOption('2');await page.locator('#apply-power_line').click();await page.locator('#cameraSettingsMessage').filter({hasText:'抗闪烁已回读确认：60 Hz'}).waitFor();

  // Orientation filters actual camera modes and keeps a comparable size.
  assert(await page.locator('#videoOrientation').inputValue()==='landscape','initial orientation wrong');
  assert(await page.locator('#videoResolution option').evaluateAll(items=>items.map(item=>item.value).join(','))==='3840x2160,1280x720,640x360','landscape sizes not sorted or mixed with portrait');
  await page.locator('#videoOrientation').selectOption('portrait');
  assert(await page.locator('#videoResolution option').evaluateAll(items=>items.map(item=>item.value).join(','))==='2176x3840,736x1280','portrait list mixed or 4K omitted');
  assert(await page.locator('#videoResolution').inputValue()==='736x1280','orientation change jumped straight to 4K');
  await page.locator('#videoResolution').selectOption('2176x3840');
  await page.locator('#applyVideo').click();await page.locator('#cameraSettingsMessage').filter({hasText:'视频设置已确认'}).waitFor();
  assert(options.video.selected===5,'portrait mode used invented or landscape id');
  await page.locator('#videoOrientation').selectOption('landscape');
  await page.locator('#videoResolution').selectOption('640x360');
  await page.locator('#applyVideo').click();await page.locator('#videoCurrent').filter({hasText:'640 × 360'}).waitFor();

  // Resolution/FPS choices are constrained by the selected real codec/resolution.
  await page.locator('#videoResolution').selectOption('1280x720');
  assert(await page.locator('#videoFps option').evaluateAll(items=>items.map(item=>item.value).join(','))==='24,30','FPS choices were invented or dropped');
  await page.locator('#videoFps').selectOption('30');
  holdVideo=true;
  await right.focus();await page.keyboard.down('Space');await page.waitForTimeout(30);
  await page.locator('#applyVideo').click();await page.keyboard.up('Space');
  await page.locator('#cameraSettingsMessage').filter({hasText:'视频设置已排队'}).waitFor();
  assert(options.video.selected===0&&options.video.pending,'queued video mode claimed as applied');
  assert(await page.locator('#applyVideo').isDisabled(),'video submit allowed overlapping setting');
  const videoEvent=events.indexOf('video');assert(events[videoEvent-1]==='stop','video did not wait for final STOP');
  holdVideo=false;await page.locator('#cameraSettingsMessage').filter({hasText:'视频设置已确认'}).waitFor();
  assert(options.video.selected===2,'wrong real video mode sent');
  assert(await page.locator('#videoCurrent').textContent()==='当前视频：1280 × 720 · JPEG · 30 fps','actual video mode not rendered');
  failVideo=true;await page.locator('#videoResolution').selectOption('3840x2160');
  assert((await page.locator('#videoModeHint').textContent()).includes('暂不支持 RTSP'),'large JPEG RTSP limit is hidden');
  assert((await page.locator('#videoModeHint').textContent()).includes('尝试恢复原模式')&&(await page.locator('#videoModeHint').textContent()).includes('恢复失败可点击“恢复 USB 相机”'),'video recovery failure is hidden');
  await page.locator('#applyVideo').click();await page.locator('#cameraSettingsMessage').filter({hasText:'ESP_ERR_TIMEOUT'}).waitFor();
  assert((await page.locator('#cameraSettingsMessage').textContent()).includes('已恢复为 1280 × 720'),'rollback confirmation hidden');
  assert(options.video.selected===2&&await page.locator('#videoResolution').inputValue()==='1280x720','failed video mode did not display the retained working mode');
  await page.locator('#videoCodec').selectOption('H264');
  assert(await page.locator('#videoResolution option').evaluateAll(items=>items.map(item=>item.value).join(','))==='1920x1080','H264 inherited unsupported JPEG sizes');
  await page.locator('#applyVideo').click();await page.waitForFunction(()=>String(current?.camera?.codec).includes('264'));
  await page.locator('#previewImage').waitFor({state:'hidden'});
  assert(options.video.selected===3,'H264 selection not applied');
  assert(await page.locator('#previewImage').isHidden(),'H264 displayed as JPEG');

  // A successful SET followed by failed GET leaves the physical value unknown.
  await page.locator('#setting-brightness').evaluate(element=>{element.value='-12';element.dispatchEvent(new Event('input',{bubbles:true}));});
  await page.locator('#apply-brightness').click();await page.locator('#cameraSettingsMessage').filter({hasText:'已回读确认：-12'}).waitFor();
  failControlReadback=true;
  await page.locator('#setting-brightness').evaluate(element=>{element.value='-13';element.dispatchEvent(new Event('input',{bubbles:true}));});
  await page.locator('#apply-brightness').click();await page.locator('#cameraSettingsMessage').filter({hasText:'设置未确认，请刷新查看相机当前值'}).waitFor();
  assert(physicalValues.brightness===-13,'mock SET should have changed the physical value despite readback failure');
  assert(await page.locator('#setting-brightness').isDisabled()&&await page.locator('#setting-brightness-value').textContent()==='不可用','uncertain readback remained enabled or claimed a confirmed value');
  assert(!(await page.locator('#cameraSettingsMessage').textContent()).includes('未应用'),'readback failure was incorrectly described as no physical change');
  controls.find(control=>control.id==='brightness').value=physicalValues.brightness;controls.find(control=>control.id==='brightness').ready=true;
  await page.locator('#refreshCameraSettings').click();
  await page.locator('#setting-brightness-value').filter({hasText:'-13'}).waitFor();
  assert(!await page.locator('#setting-brightness').isDisabled(),'successful read-only reprobe did not reenable the control');
  assert(maxSettingsInFlight===1,'overlapping settings writes observed');

  // A reconnect invalidates the old session and all old capabilities.
  holdControl=true;await page.locator('#zoomIn').click();await page.locator('#cameraSettingsMessage').filter({hasText:'设置已排队'}).waitFor();
  options.epoch++;options.controls=[];options.video.modes=[];options.control_pending=false;queuedControl=null;
  await page.locator('#cameraSettingsMessage').filter({hasText:'相机已重新连接'}).waitFor();
  assert(await page.locator('#zoomIn').isDisabled(),'stale zoom capability survived reconnect');
  options.epoch++;options.controls=controls;options.video.modes=modes;holdControl=false;
  await page.locator('#refreshCameraSettings').click();await page.locator('#cameraSettingsState').filter({hasText:'8 个相机视频组合'}).waitFor();
  await page.locator('#videoCodec').selectOption('MJPEG');await page.locator('#videoResolution').selectOption('640x360');await page.locator('#applyVideo').click();
  await page.locator('#cameraSettingsMessage').filter({hasText:'视频设置已确认：640'}).waitFor();
  await page.screenshot({path:'output/playwright/camera-settings-ui-desktop.png',fullPage:true});
  await page.setViewportSize({width:390,height:844});
  assert(!await page.evaluate(()=>document.documentElement.scrollWidth>innerWidth),'mobile horizontal overflow');
  await page.evaluate(()=>document.getElementById('cameraSettings').scrollIntoView({block:'start'}));
  await page.screenshot({path:'output/playwright/camera-settings-ui-mobile.png'});
  await page.evaluate(()=>document.getElementById('setting-brightness').closest('.image-setting').scrollIntoView({block:'start'}));
  await page.screenshot({path:'output/playwright/camera-settings-ui-mobile-adjustments.png'});

  // Old firmware degrades only the settings card, with STOP and Wi-Fi intact.
  legacy=true;await page.locator('#refreshCameraSettings').click();
  await page.locator('#cameraSettingsState').filter({hasText:'请升级设备固件'}).waitFor();
  assert(await page.locator('#zoomIn').isDisabled(),'old firmware left stale native controls enabled');
  assert(!await right.isDisabled(),'old firmware settings failure disabled basic PTZ');
  await page.locator('#scanButton').click();await page.locator('#wifiNetworks option').waitFor({state:'attached'});
  await page.locator('#wifiSsid').fill('test-router');await page.locator('#wifiPassword').fill('test-wifi-secret');await page.locator('#wifiButton').click();
  await page.waitForTimeout(100);assert(!await page.locator('#wifiPassword').inputValue(),'WiFi secret remains after successful save');
  assert(!await page.evaluate(()=>localStorage.length||sessionStorage.length),'credentials persisted in browser storage');
  assert(errors.length===0,'browser JS error: '+errors.join('; '));
  return {result:'passed',mocked:true,max_settings_in_flight:maxSettingsInFlight,motion_sequence:relevant.map(item=>item.path),checks:['landscape/portrait separated','4K sorted and labeled','orientation preserves comparable size','real portrait mode id','timeout reports restored mode','no login','real mode filtering','FPS by resolution/codec','STOP before reconfigure','queued versus readback','video failure recovery attempt','native zoom bounds/default','auto dependencies','actual enum choices','focus/exposure/WB/hue/flicker','signed image adjustment','SET succeeded/GET failed stays unconfirmed','read-only reprobe','reconnect invalidates capabilities','old firmware fallback','WiFi save','mobile fit','no persistent storage']};
}
