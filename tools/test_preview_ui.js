// Real H264/MSE playback with generated test pattern and simulated camera/SOAP.
async(page)=>{
 const errors=[];page.on('pageerror',e=>errors.push(e.message));
 const waitVideo=async selector=>{await page.waitForFunction(selector=>{const v=document.querySelector(selector);return v&&!v.hidden&&v.videoWidth===160&&v.videoHeight===96&&v.currentTime>.1&&v.readyState>=2;},selector,{timeout:20000});};
 await page.setViewportSize({width:1600,height:1000});await page.reload();await waitVideo('#h264PreviewVideo');
 const before=await page.locator('#h264PreviewVideo').evaluate(v=>v.currentTime);await page.waitForTimeout(700);if(await page.locator('#h264PreviewVideo').evaluate(v=>v.currentTime)<=before)throw Error('Main video not advancing');
 const initialStats=await page.evaluate(async()=>await(await fetch('/api/test/stats')).json());
 await page.locator('#onvifClientPanel>summary').click();await page.locator('#onvifConnect').click();await page.locator('#onvifMessage').filter({hasText:'已通过 ONVIF'}).waitFor();await waitVideo('#onvifPreviewVideo');
 let stats=await page.evaluate(async()=>await(await fetch('/api/test/stats')).json());if(stats.active!==1||stats.connections!==initialStats.connections)throw Error('Main/ONVIF opened separate H264 streams: '+JSON.stringify(stats));
 const selectors=page.locator('[data-preview-buffer]');if(await selectors.nth(0).inputValue()!=='smooth')throw Error('Default mode is not smooth');
 await selectors.nth(0).selectOption('live');if(await selectors.nth(1).inputValue()!=='live')throw Error('Buffer modes not synchronized');
 await page.waitForFunction(()=>!document.getElementById('h264PreviewVideo').paused);
 await selectors.nth(1).selectOption('smooth');if(await selectors.nth(0).inputValue()!=='smooth')throw Error('Reverse mode synchronization failed');
 await page.waitForFunction(()=>!document.getElementById('h264PreviewVideo').paused);
 const falseWaiting=await page.locator('#h264PreviewVideo').evaluate(video=>{const ahead=video.buffered.end(video.buffered.length-1)-video.currentTime;video.dispatchEvent(new Event('waiting'));return {ahead,paused:video.paused};});
 if(falseWaiting.ahead>.2&&falseWaiting.paused)throw Error('A decoder waiting event paused an already buffered video');
 const modesStats=await page.evaluate(async()=>await(await fetch('/api/test/stats')).json());if(modesStats.connections!==initialStats.connections)throw Error('Mode switch reopened transport');
 await page.locator('#onvifFullscreenPreview').click();await page.waitForFunction(()=>document.fullscreenElement?.id==='onvifPreviewViewport');await page.waitForTimeout(500);await page.evaluate(()=>document.exitFullscreen());
 await page.locator('#togglePreview').click();if(!await page.locator('#h264PreviewVideo').isHidden())throw Error('Main pause did not stop target');await waitVideo('#onvifPreviewVideo');
 await page.locator('#onvifTogglePreview').click();await page.waitForTimeout(700);stats=await page.evaluate(async()=>await(await fetch('/api/test/stats')).json());if(stats.active!==0)throw Error('Paused previews retained stream');
 await page.locator('#onvifTogglePreview').click();await waitVideo('#onvifPreviewVideo');await page.locator('#togglePreview').click();await waitVideo('#h264PreviewVideo');
 await page.evaluate(async()=>await fetch('/api/test/codec',{method:'POST',body:JSON.stringify({codec:'MJPEG'})}));await page.locator('#previewImage').waitFor({state:'visible'});await page.locator('#onvifPreviewImage').waitFor({state:'visible'});
 if(!await page.locator('#onvifPreviewVideo').isHidden())throw Error('Codec switch retained H264 video');
 await page.evaluate(async()=>await fetch('/api/test/codec',{method:'POST',body:JSON.stringify({codec:'H264'})}));await waitVideo('#h264PreviewVideo');await waitVideo('#onvifPreviewVideo');
 await page.evaluate(async()=>await fetch('/api/test/jitter',{method:'POST',body:JSON.stringify({frames:10})}));await page.waitForTimeout(2500);
 const jitter=await page.locator('#h264PreviewVideo').evaluate(async video=>{let waiting=0;const event=()=>waiting++;video.addEventListener('waiting',event);const before=video.currentTime;await new Promise(r=>setTimeout(r,4000));video.removeEventListener('waiting',event);return{waiting,progress:video.currentTime-before};});
 if(jitter.waiting||jitter.progress<3.5)throw Error('Burst jitter still stalls playback: '+JSON.stringify(jitter));
 await page.evaluate(async()=>await fetch('/api/test/jitter',{method:'POST',body:JSON.stringify({frames:1})}));
 const continuity=await page.locator('#h264PreviewVideo').evaluate(v=>({source:v.currentSrc,time:v.currentTime}));
 await page.evaluate(async()=>await fetch('/api/test/loss',{method:'POST',body:JSON.stringify({frames:15})}));
 await page.waitForFunction(before=>{const v=document.getElementById('h264PreviewVideo');return v.readyState>=2&&v.currentTime>before.time+2;},continuity,{timeout:12000});
 if(await page.locator('#h264PreviewVideo').evaluate(v=>v.currentSrc)!==continuity.source)throw Error('Packet loss recreated MediaSource');
 await page.locator('#onvifPreviewViewport').screenshot({path:'output/playwright/preview-h264-synthetic.png'});
 await page.setViewportSize({width:390,height:844});if(!await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth))throw Error('Mobile overflow');
 if(errors.length)throw Error(errors.join(';'));
 return {result:'passed',real_wasm_mux:true,real_browser_h264_decode:true,synthetic_pixels:true,checks:['HTTP MSE','main/ONVIF concurrent playback','one shared HTTP stream','synchronized buffer modes without transport restart','fullscreen','pause releases transport','resume','JPEG/H264 switch','one-second burst jitter without waiting','loss recovery without player reset','mobile fit']};
}
