// Mock-only WebUI OTA/device-management checks. Never contacts a physical board.
// Run through playwright_cli.sh run-code --filename after opening the local UI.
async (page) => {
  const errors=[],requests=[],uploads=[],events=[];
  let legacyOta=false,uploadPlan='profile-error',uploadRelease=null,rebootReject=false,rebootPlan='success';
  let returningBoot=false,offlineReads=0,allowBootCheck=false,expectedBoot=null,reboots=0;
  let ota={ok:true,version:'0.2.0+stamp_p4_usbc',profile:'stamp_p4_usbc',running_partition:'factory',boot_partition:'factory',available:true,max_image_bytes:2097152,rollback_enabled:true,boot_pending_verify:false,boot_checked:true,busy:false,state:'idle',received:0,total:0,progress:0,error:'',reboot_required:false,candidate_version:''};
  const device={ok:true,hostname:'focus-test',settings_persisted:true,ntp:{enabled:true,server:'pool.ntp.org',running:true,synced:false,last_error:'ESP_OK'},time:{mode:'NTP',timezone:'UTC0',daylight_savings:false,clock_set:false,utc_unix:0,utc:'1970-01-01T00:00:00Z'}};
  const assert=(value,message)=>{if(!value)throw new Error(message);};
  const json=(route,body,status=200)=>route.fulfill({status,contentType:'application/json',body:JSON.stringify(body)});
  const waitFor=async(predicate,message)=>{const until=Date.now()+8000;while(!predicate()&&Date.now()<until)await page.waitForTimeout(30);assert(predicate(),message);};
  const image=Buffer.alloc(512);image[0]=0xe9;image[1]=1;image[12]=18;image.writeUInt32LE(0xabcd5432,32);image.write('0.2.1+stamp_p4_usbc',48);
  const choose=async(name,buffer=image)=>page.locator('#firmwareFile').setInputFiles({name,mimeType:'application/octet-stream',buffer});
  page.on('pageerror',error=>errors.push(error.message));
  await page.route('**/api/**',async route=>{
    const request=route.request(),path=new URL(request.url()).pathname,method=request.method();requests.push({path,method});
    assert(!request.headers().authorization,'WebUI sent a password or Authorization');
    if(path==='/api/status')return json(route,{camera:{connected:true,streaming:true,control_ready:!ota.busy,codec:'MJPEG',width:640,height:360,fps:24,tracking:false,usb_host_port:'p4-usbc-fs-gpio24-25',position_feedback:false},network:{ready:true,ap_up:true,ap_ssid:'Focus-TEST',ap_ip:'192.168.4.1',sta_connected:true,sta_ip:'192.168.199.142',sta_ssid:'test-router'}});
    if(path==='/api/camera/options')return json(route,{ok:true,epoch:1,video:{modes:[],selected:null,requested:null,pending:false,revision:0,error:'ESP_OK'},controls:[],control_pending:false,control_revision:0,control_error:'ESP_OK'});
    if(path==='/api/stop'){events.push('stop');return json(route,{ok:true});}
    if(path==='/api/device')return json(route,device);
    if(path==='/api/device/hostname'){
      const body=JSON.parse(request.postData());assert(body.hostname==='lab-camera-1','incorrect hostname body');device.hostname=body.hostname;return json(route,{ok:true});
    }
    if(path==='/api/device/ntp'){
      const body=JSON.parse(request.postData());assert(typeof body.enabled==='boolean'&&body.server==='time.example.net','incorrect NTP body');device.ntp.enabled=body.enabled;device.ntp.server=body.server;device.ntp.running=body.enabled;return json(route,{ok:true});
    }
    if(path==='/api/ota'&&method==='GET'){
      if(legacyOta)return json(route,{error:'old firmware'},404);
      if(returningBoot){
        if(offlineReads-- >0)return route.abort('connectionrefused');
        const destination=rebootPlan==='rollback' ? expectedBoot.previous : expectedBoot.target;
        ota={...ota,version:destination.version,running_partition:destination.partition,boot_partition:destination.partition,state:'idle',busy:false,received:0,total:0,progress:0,error:'',reboot_required:false,candidate_version:'',boot_pending_verify:!allowBootCheck,boot_checked:allowBootCheck};
        if(allowBootCheck)returningBoot=false;
      }
      return json(route,ota);
    }
    if(path==='/api/ota'&&method==='POST'){
      assert(request.headers()['x-focus-ota']==='1','OTA custom header missing');assert(request.headers()['content-type']==='application/octet-stream','OTA used wrong content type');
      const bytes=request.postDataBuffer();assert(bytes&&bytes.length===image.length&&bytes[0]===0xe9&&bytes.readUInt32LE(32)===0xabcd5432,'OTA was not the raw application bytes');
      uploads.push({bytes:bytes.length,plan:uploadPlan});assert(events.at(-1)==='stop','upload did not quiesce the camera first');
      ota={...ota,state:'receiving',busy:true,total:bytes.length,received:bytes.length/2,progress:50,error:'',reboot_required:false};
      if(uploadPlan==='profile-error'){
        ota={...ota,state:'failed',busy:false,received:bytes.length,progress:100,error:'Firmware profile mismatch'};return json(route,{...ota,ok:false},400);
      }
      if(uploadPlan==='held-success')await new Promise(resolve=>{uploadRelease=resolve;});
      const next=ota.running_partition==='ota_0'?'ota_1':'ota_0';
      ota={...ota,state:'ready',busy:true,received:bytes.length,progress:100,error:'',reboot_required:true,boot_partition:next,candidate_version:ota.version.startsWith('0.2.0')?'0.2.1+stamp_p4_usbc':ota.version.startsWith('0.2.1')?'0.2.2+stamp_p4_usbc':'0.2.3+stamp_p4_usbc'};
      return json(route,ota);
    }
    if(path==='/api/reboot'){
      assert(method==='POST'&&request.headers()['x-focus-ota']==='1','reboot method/header invalid');assert(!request.postData(),'reboot body must be empty');
      reboots++;if(rebootReject)return json(route,{ok:false,error:'reboot temporarily unavailable'},503);
      expectedBoot={previous:{version:ota.version,partition:ota.running_partition},target:{version:ota.candidate_version||ota.version,partition:ota.boot_partition}};
      allowBootCheck=false;offlineReads=1;returningBoot=true;ota={...ota,state:'rebooting',busy:true};return json(route,{ok:true,state:'rebooting',reboot_required:true});
    }
    return json(route,{ok:true});
  });
  await page.route('**/snapshot.jpg',route=>route.fulfill({status:503,contentType:'application/json',body:'{"error":"mock camera has no physical JPEG"}'}));
  await page.reload();
  await page.locator('#otaAvailability').filter({hasText:'可在线更新'}).waitFor();
  assert(await page.locator('#loginPanel,#devicePassword,#loginButton').count()===0,'unexpected webpage login');
  assert(await page.locator('#deviceVersion').textContent()==='0.2.0+stamp_p4_usbc','running version was invented');
  assert((await page.locator('#devicePositionFeedback').textContent())==='未提供','angle feedback was invented');
  assert(await page.locator('#deviceUtc').textContent()==='时钟尚未校准','uncalibrated epoch was shown as accurate time');
  assert((await page.locator('#deviceNtpState').textContent()).includes('尚未确认'),'running NTP was claimed as synchronized');
  assert((await page.locator('#deviceOnvifAddress').textContent()).endsWith('/onvif/device_service'),'ONVIF URL missing');
  assert((await page.locator('#deviceRtspAddress').textContent()).includes(':8554/live'),'RTSP URL missing');
  await page.locator('#devicePanel .device-details summary').click();
  await page.locator('#deviceHostname').fill('lab-camera-1');await page.locator('#saveHostname').click();await page.locator('#deviceSettingsMessage').filter({hasText:'设备名称已回读确认'}).waitFor();
  await page.locator('#ntpServer').fill('https://bad.example:123');const oldNtp=requests.filter(item=>item.path==='/api/device/ntp').length;
  await page.locator('#saveNtp').click();await page.locator('#deviceSettingsMessage').filter({hasText:'不能带网址前缀'}).waitFor();assert(requests.filter(item=>item.path==='/api/device/ntp').length===oldNtp,'invalid NTP server sent');
  await page.locator('#ntpServer').fill('time.example.net');await page.locator('#saveNtp').click();await page.locator('#deviceSettingsMessage').filter({hasText:'是否校时成功请查看 NTP 状态'}).waitFor();
  await page.locator('#ntpEnabled').uncheck();await page.locator('#saveNtp').click();await page.locator('#deviceSettingsMessage').filter({hasText:'服务器地址已保留'}).waitFor();assert(device.ntp.server==='time.example.net'&&!device.ntp.enabled,'NTP disabled lost the server');

  // Local coarse checks prevent wrong files before any OTA POST.
  await choose('wrong.zip');await page.locator('#uploadFirmware').click();await page.locator('#otaMessage').filter({hasText:'.bin 文件'}).waitFor();assert(uploads.length===0,'ZIP uploaded');
  const bad=Buffer.alloc(512);bad[0]=0xe9;bad[1]=1;await choose('bootloader.bin',bad);await page.locator('#uploadFirmware').click();await page.locator('#otaMessage').filter({hasText:'不使用 bootloader'}).waitFor();assert(uploads.length===0,'bootloader uploaded');
  await choose('too-large.bin',Buffer.alloc(2097153));await page.locator('#uploadFirmware').click();await page.locator('#otaMessage').filter({hasText:'超过本设备允许的大小'}).waitFor();assert(uploads.length===0,'oversized image uploaded');

  // Board/profile authority belongs to the device; a rejection never reboots.
  await choose('other-profile.bin');await page.locator('#uploadFirmware').click();await page.locator('#otaMessage').filter({hasText:'Firmware profile mismatch'}).waitFor();assert(uploads.length===1&&reboots===0,'rejected firmware triggered reboot');assert(!(await page.locator('#otaMessage').textContent()).includes('更新已确认'),'failure claimed applied firmware');

  // Upload100/verify100 are not update success; boot_checked is mandatory.
  uploadPlan='held-success';await choose('kandao_bridge.bin');await page.locator('#uploadFirmware').click();await waitFor(()=>uploadRelease!==null,'OTA POST was not issued');
  await page.locator('#otaDeviceLabel').filter({hasText:'接收固件'}).waitFor();
  assert(await page.locator('#uploadFirmware').isDisabled(),'another upload allowed concurrently');assert(await page.getByRole('button',{name:'向右',exact:true}).isDisabled(),'movement allowed during OTA');
  ota={...ota,state:'verifying',received:ota.total,progress:100};await page.locator('#otaDeviceLabel').filter({hasText:'校验固件'}).waitFor();assert(reboots===0&&!(await page.locator('#otaMessage').textContent()).includes('更新已确认'),'100% was mistaken for success');
  uploadRelease();uploadRelease=null;
  await page.locator('#otaMessage').filter({hasText:'等待启动自检'}).waitFor();assert(!(await page.locator('#otaMessage').textContent()).includes('更新已确认'),'reconnect without boot verification claimed success');
  allowBootCheck=true;await page.locator('#otaMessage').filter({hasText:'更新已确认：0.2.1+stamp_p4_usbc'}).waitFor();assert(ota.running_partition==='ota_0'&&ota.boot_checked,'wrong partition or unchecked boot accepted');
  assert((await page.locator('#otaUploadLabel').textContent()).includes('新固件已通过启动确认'),'completed upload kept a stale reboot-pending label');
  await page.locator('#devicePanel').scrollIntoViewIfNeeded();await page.screenshot({path:'output/playwright/camera-ota-ui-desktop.png',fullPage:true});
  await page.setViewportSize({width:390,height:844});assert(!await page.evaluate(()=>document.documentElement.scrollWidth>innerWidth),'OTA/device mobile horizontal overflow');
  await page.evaluate(()=>document.getElementById('devicePanel').scrollIntoView({block:'start'}));await page.screenshot({path:'output/playwright/camera-ota-ui-mobile-info.png'});
  await page.evaluate(()=>document.getElementById('otaForm').scrollIntoView({block:'start'}));await page.screenshot({path:'output/playwright/camera-ota-ui-mobile-upload.png'});

  // Reboot-request failure stays ready; manual retry uses the same verified target.
  uploadPlan='success';rebootReject=true;await choose('next-version.bin');await page.locator('#uploadFirmware').click();await page.locator('#otaMessage').filter({hasText:'reboot temporarily unavailable'}).waitFor();
  assert(!(await page.locator('#otaMessage').textContent()).includes('更新已确认'),'failed reboot claimed updated firmware');assert(ota.running_partition==='ota_0'&&ota.state==='ready','reboot failure changed running image');
  await page.locator('#rebootDevice').filter({hasText:'重启并应用固件'}).waitFor();rebootReject=false;await page.locator('#rebootDevice').click();await page.locator('#otaMessage').filter({hasText:'等待启动自检'}).waitFor();allowBootCheck=true;await page.locator('#otaMessage').filter({hasText:'更新已确认：0.2.2+stamp_p4_usbc'}).waitFor();

  // Returning to the old partition/version is a failure, even though HTTP is back.
  rebootPlan='rollback';await choose('rollback-test.bin');await page.locator('#uploadFirmware').click();await page.locator('#otaMessage').filter({hasText:'等待启动自检'}).waitFor();allowBootCheck=true;
  await page.locator('#otaMessage').filter({hasText:'当前运行的不是所选固件'}).waitFor();assert(!(await page.locator('#otaMessage').textContent()).includes('更新已确认'),'rollback was claimed as update success');
  assert(ota.version==='0.2.2+stamp_p4_usbc'&&ota.running_partition==='ota_1','rollback mock not retained');

  legacyOta=true;await page.locator('#refreshDeviceInfo').click();await page.locator('#otaAvailability').filter({hasText:'先通过 USB'}).waitFor();assert(await page.locator('#uploadFirmware').isDisabled(),'old firmware upload control enabled');
  await page.waitForFunction(()=>!document.querySelector('button[aria-label="向右"]').disabled);
  assert(!await page.getByRole('button',{name:'向右',exact:true}).isDisabled(),'old OTA endpoint failure broke PTZ after fresh camera status');
  assert(errors.length===0,'JS errors: '+errors.join('; '));assert(!await page.evaluate(()=>localStorage.length||sessionStorage.length),'new UI persisted credentials');
  return {result:'passed',mocked:true,upload_count:uploads.length,reboot_requests:reboots,checks:['hostname readback','NTP validation/disable persistence','uncalibrated clock truthful','wrong extension/header/size','raw app upload/header','profile rejection no reboot','receiving/verifying distinct from success','boot_checked gate','target version and partition','reboot failure manual retry','rollback rejected','old OTA fallback','mobile fit','no auth/no storage']};
}
