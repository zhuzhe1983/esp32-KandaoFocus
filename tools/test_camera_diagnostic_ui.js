// Mocked status transitions only; does not claim an actual USB diagnosis.
async(page)=>{
 let state='standard';const errors=[];
 page.on('pageerror',e=>errors.push(String(e)));
 const json=(route,obj)=>route.fulfill({contentType:'application/json',body:JSON.stringify(obj)});
 await page.route('**/api/**',route=>{
  const path=new URL(route.request().url()).pathname;
  if(path==='/api/status')return json(route,{ok:true,camera:{connected:state==='h264',streaming:state==='h264',control_ready:false,codec:state==='h264'?'H264':'none',width:state==='h264'?1280:0,height:state==='h264'?720:0,last_error:state==='h264'||state==='missing'?'ESP_OK':'ESP_ERR_TIMEOUT',usb:{detected:state!=='missing',operation:state==='standard'?'standard_control':'tracking',parameter:state==='standard'?'brightness':'',last_video_attempt:'none'}},network:{ready:true,ap_ssid:'Focus-test',ap_ip:'192.168.4.1'}});
  if(path==='/api/camera/options')return json(route,{ok:true,epoch:1,video:{modes:[],pending:false,revision:0},controls:[],control_revision:0,control_pending:false});
  if(path==='/api/ota')return json(route,{ok:true,available:false,state:'idle',boot_checked:true,boot_pending_verify:false});
  if(path==='/api/device')return json(route,{ok:true,hostname:'test',settings_persisted:true,time:{clock_set:false},ntp:{enabled:false}});
  return json(route,{ok:true});
 });
 await page.reload();await page.locator('#previewPlaceholder').filter({hasText:'读取亮度能力时超时'}).waitFor();
 if((await page.locator('#previewPlaceholder').textContent()).includes('H.264'))throw Error('USB timeout claimed H264');
 if(await page.locator('#cameraBadge').textContent()!=='USB 控制超时')throw Error('timeout badge missing');
 state='tracking';await page.locator('#previewPlaceholder').filter({hasText:'读取相机跟踪状态时超时'}).waitFor();
 state='missing';await page.locator('#previewPlaceholder').filter({hasText:'等待 USB 相机连接'}).waitFor();
 state='h264';await page.waitForFunction(()=>current?.camera?.codec==='H264');
 if(!(await page.locator('#frameInfo').textContent()).includes('H.264'))throw Error('H264 mode not shown');
 if(errors.length)throw Error(errors.join(';'));
 return {result:'passed',mocked:true,checks:['standard control timeout names field','tracking timeout phase','USB missing has no H264 diagnosis','H264 hint only when status reports H264']};
}
