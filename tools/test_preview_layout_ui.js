// Run via playwright_cli.sh run-code --filename against a task-owned local UI.
// Synthetic JPEG only: checks layout/fullscreen and preview refresh, not hardware.
async (page) => {
  const assert=(value,message)=>{if(!value)throw Error(message);};
  await page.unrouteAll({behavior:'wait'});
  const errors=[],events=[];let frames=0,revision=1;
  page.on('pageerror',error=>errors.push(String(error)));
  const controls=['zoom','brightness','contrast','saturation','sharpness','focus','exposure','white_balance','hue','power_line'].map(id=>({id,label:id,ready:true,writable:true,value:100,min:0,max:255,step:1,default:100}));
  const options=()=>({ok:true,epoch:4,video:{modes:[{id:0,width:1280,height:720,fps:24,codec:'MJPEG'}],selected:0,requested:null,pending:false,revision:1,error:'ESP_OK'},controls,control_pending:false,control_revision:revision,control_error:'ESP_OK'});
  const json=(route,value)=>route.fulfill({contentType:'application/json',body:JSON.stringify(value)});
  const fixture=await page.evaluate(()=>{const c=document.createElement('canvas');c.width=1280;c.height=720;const g=c.getContext('2d');g.fillStyle='#233a31';g.fillRect(0,0,1280,720);['#a9c5af','#678572','#d7d6ac','#495d52'].forEach((color,i)=>{g.fillStyle=color;g.fillRect(i*320,0,320,720);});g.fillStyle='#102119';g.fillRect(0,270,1280,180);g.fillStyle='#eff8ed';g.font='44px sans-serif';g.fillText('FOCUS · MOCK LIVE VIEW',290,350);g.font='24px sans-serif';g.fillText('Synthetic JPEG / 1280 × 720',450,400);return c.toDataURL('image/jpeg').split(',')[1];});
  await page.route('**/api/**',async route=>{
    const request=route.request(),path=new URL(request.url()).pathname;
    if(path==='/api/status')return json(route,{ok:true,camera:{connected:true,streaming:true,control_ready:true,codec:'MJPEG',width:1280,height:720,fps:24,tracking:false},network:{ready:true,ap_ssid:'Focus-layout',ap_ip:'192.168.4.1',sta_connected:true,sta_ip:'192.168.199.142'}});
    if(path==='/api/camera/options')return json(route,options());
    if(path==='/api/camera/control'){const body=request.postDataJSON();assert(events.at(-1)==='stop','control must still follow STOP');controls.find(c=>c.id===body.id).value=body.value;++revision;events.push('control');return json(route,{ok:true});}
    if(path==='/api/stop'){events.push('stop');return json(route,{ok:true});}
    if(path==='/api/ota')return json(route,{ok:true,available:false,busy:false,state:'idle',boot_checked:true,boot_pending_verify:false,version:'0.2.1+stamp_p4_usbc',profile:'stamp_p4_usbc'});
    if(path==='/api/device')return json(route,{ok:true,hostname:'focus-layout',settings_persisted:true,ntp:{enabled:true,server:'pool.ntp.org',synced:false,running:true},time:{clock_set:false}});
    return json(route,{ok:true});
  });
  await page.route('**/snapshot.jpg',route=>{++frames;return route.fulfill({contentType:'image/jpeg',body:Buffer.from(fixture,'base64')});});
  await page.setViewportSize({width:1600,height:1000});await page.reload();
  await page.waitForFunction(()=>document.querySelector('#previewImage').naturalWidth===1280);
  await page.locator('#setting-brightness').waitFor({state:'visible'});
  const box=id=>page.locator('#'+id).boundingBox();
  let preview=await box('previewPanel'),rail=await box('cameraSettings'),motion=await box('motionPanel');
  assert(preview.width>900,'desktop preview did not become the main region');
  assert(motion.x<preview.x&&preview.x<rail.x,'controls do not surround preview');
  const pageY=await page.evaluate(()=>scrollY);
  await page.locator('#cameraSettings').evaluate(e=>e.scrollTop=e.scrollHeight);
  assert(Math.abs((await box('previewPanel')).y-preview.y)<2,'settings scrolling moved preview');
  assert(await page.evaluate(()=>scrollY)===pageY,'settings scroll moved page');
  await page.locator('#setting-brightness').evaluate(e=>{e.value='120';e.dispatchEvent(new Event('input',{bubbles:true}));});
  await page.locator('#apply-brightness').click();
  await page.locator('#cameraSettingsMessage').filter({hasText:'已回读确认：120'}).waitFor();
  assert((await box('previewPanel')).y>=0,'preview disappeared while applying settings');
  await page.screenshot({path:'output/playwright/preview-layout-desktop.png'});

  const button=page.locator('#fullscreenPreview');
  await button.click();
  await page.waitForFunction(()=>document.fullscreenElement?.id==='previewViewport');
  assert(await button.getAttribute('aria-pressed')==='true','native fullscreen state not reflected');
  let before=frames;await page.waitForTimeout(950);assert(frames>before,'native fullscreen stopped preview refresh');
  await page.locator('#togglePreview').click();await page.waitForTimeout(150);before=frames;await page.waitForTimeout(750);assert(frames<=before+1,'pause stopped working in fullscreen');
  await page.locator('#togglePreview').click();await page.waitForTimeout(800);assert(frames>before,'resume stopped working in fullscreen');
  await page.screenshot({path:'output/playwright/preview-layout-fullscreen.png'});
  await button.click();await page.waitForFunction(()=>!document.fullscreenElement);
  assert(await button.getAttribute('aria-pressed')==='false','fullscreen exit state stale');
  // External/browser exit must update the UI too.
  await button.click();await page.waitForFunction(()=>document.fullscreenElement?.id==='previewViewport');
  await page.evaluate(()=>document.exitFullscreen());await page.waitForFunction(()=>document.querySelector('#fullscreenPreview').getAttribute('aria-pressed')==='false');

  await page.setViewportSize({width:390,height:844});
  await page.locator('#setting-exposure').scrollIntoViewIfNeeded();
  preview=await box('previewPanel');
  assert(preview.y>=0&&preview.y<20,'mobile preview is not pinned while editing');
  assert(preview.height<400,'mobile preview leaves no room for controls');
  assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),'mobile horizontal overflow');
  await page.screenshot({path:'output/playwright/preview-layout-mobile.png'});

  // Browser rejection/unsupported APIs use page fullscreen with focus/ESC exit.
  await page.evaluate(()=>{document.querySelector('#previewViewport').requestFullscreen=()=>Promise.reject(Error('fullscreen denied for test'));});
  await button.click();await page.waitForFunction(()=>document.querySelector('#previewViewport').classList.contains('page-fullscreen'));
  const fullscreen=await box('previewViewport');assert(fullscreen.x===0&&fullscreen.y===0&&Math.abs(fullscreen.height-844)<2&&fullscreen.width===390,'page fallback does not fill viewport');
  await page.keyboard.press('Tab');assert(await page.locator('#togglePreview').evaluate(e=>e===document.activeElement),'fallback focus did not wrap inside toolbar');
  before=frames;await page.waitForTimeout(850);assert(frames>before,'fallback stopped preview');
  await page.screenshot({path:'output/playwright/preview-layout-mobile-fullscreen.png'});
  await page.keyboard.press('Escape');assert(!await page.locator('#previewViewport').evaluate(e=>e.classList.contains('page-fullscreen')),'ESC did not exit fallback');
  assert(await button.getAttribute('aria-pressed')==='false','fallback exit state stale');
  assert(!await page.evaluate(()=>document.body.classList.contains('preview-fullscreen-open')),'scroll stayed locked after fullscreen');
  await page.evaluate(()=>{document.querySelector('#previewViewport').requestFullscreen=undefined;document.querySelector('#previewViewport').webkitRequestFullscreen=undefined;});
  await button.click();await page.waitForFunction(()=>document.querySelector('#previewViewport').classList.contains('page-fullscreen'));await button.click();
  assert(!await page.locator('#previewViewport').evaluate(e=>e.classList.contains('page-fullscreen')),'unsupported API exit button failed');
  assert(errors.length===0,'page JS error: '+errors.join('; '));
  return {result:'passed',mocked:true,frames,checks:['large desktop preview','controls around image','independent settings scrolling','readback still required','JPEG updates in fullscreen','native button and browser exit','pause/resume fullscreen','pinned mobile preview','no horizontal overflow','rejected/absent fullscreen API fallback','fallback focus containment and Escape','no scroll lock leak']};
}
