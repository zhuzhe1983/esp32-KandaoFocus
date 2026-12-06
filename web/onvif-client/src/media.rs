//! Bounded Annex-B H.264 -> fragmented MP4 for the browser MediaSource decoder.
//! No video decode/transcode in WASM. One delayed AU measures real arrival time.
use std::cell::RefCell;
use serde_json::json;
const MAX_AU: usize=4*1024*1024+2048;
fn be32(v:u32)->[u8;4]{v.to_be_bytes()}
fn atom(name:&[u8;4],body:Vec<u8>)->Vec<u8>{let mut b=Vec::with_capacity(body.len()+8);b.extend(be32((body.len()+8)as u32));b.extend(name);b.extend(body);b}
fn full(name:&[u8;4],version:u8,flags:u32,body:Vec<u8>)->Vec<u8>{let mut b=vec![version,(flags>>16)as u8,(flags>>8)as u8,flags as u8];b.extend(body);atom(name,b)}
fn join(parts:Vec<Vec<u8>>)->Vec<u8>{let mut out=Vec::with_capacity(parts.iter().map(Vec::len).sum());for part in parts{out.extend(part);}out}
fn words(values:&[u32])->Vec<u8>{values.iter().flat_map(|n|n.to_be_bytes()).collect()}
const MATRIX:[u32;9]=[0x10000,0,0,0,0x10000,0,0,0,0x40000000];
fn init(sps:&[u8],pps:&[u8],w:u32,h:u32)->Vec<u8>{
 let ftyp=atom(b"ftyp",[b"isom\0\0\x02\0".as_slice(),b"isomiso6avc1mp41"].concat());
 let mut mv=words(&[0,0,1000,0,0x10000,0x01000000,0,0]);mv.extend(words(&MATRIX));mv.extend([0;24]);mv.extend(be32(2));
 let mut tk=words(&[0,0,1,0,0,0,0,0,0]);tk.extend(words(&MATRIX));tk.extend(words(&[w<<16,h<<16]));
 let mdhd=full(b"mdhd",0,0,join(vec![words(&[0,0,90000,0]),vec![0x55,0xc4,0,0]]));
 let hdlr=full(b"hdlr",0,0,join(vec![words(&[0]),b"vide".to_vec(),vec![0;12],b"Focus video\0".to_vec()]));
 let mut avcc=vec![1,sps[1],sps[2],sps[3],0xff,0xe1];avcc.extend((sps.len()as u16).to_be_bytes());avcc.extend(sps);avcc.push(1);avcc.extend((pps.len()as u16).to_be_bytes());avcc.extend(pps);
 let mut avc1=vec![0;6];avc1.extend(1u16.to_be_bytes());avc1.extend([0;16]);avc1.extend((w as u16).to_be_bytes());avc1.extend((h as u16).to_be_bytes());avc1.extend(words(&[0x480000,0x480000,0]));avc1.extend(1u16.to_be_bytes());avc1.extend([0;32]);avc1.extend([0,24,0xff,0xff]);avc1.extend(atom(b"avcC",avcc));
 let stsd=full(b"stsd",0,0,join(vec![words(&[1]),atom(b"avc1",avc1)]));
 let stbl=atom(b"stbl",join(vec![stsd,full(b"stts",0,0,words(&[0])),full(b"stsc",0,0,words(&[0])),full(b"stsz",0,0,words(&[0,0])),full(b"stco",0,0,words(&[0]))]));
 let dinf=atom(b"dinf",full(b"dref",0,0,join(vec![words(&[1]),full(b"url ",0,1,vec![])])));
 let minf=atom(b"minf",join(vec![full(b"vmhd",0,1,vec![0;8]),dinf,stbl]));
 let trak=atom(b"trak",join(vec![full(b"tkhd",0,7,tk),atom(b"mdia",join(vec![mdhd,hdlr,minf]))]));
 let mvex=atom(b"mvex",full(b"trex",0,0,words(&[1,1,0,0,0])));
 join(vec![ftyp,atom(b"moov",join(vec![full(b"mvhd",0,0,mv),trak,mvex]))])
}
fn fragment(seq:u32,dts:u64,duration:u32,key:bool,sample:&[u8])->Vec<u8>{
 let make=|offset:u32|atom(b"moof",join(vec![full(b"mfhd",0,0,words(&[seq])),atom(b"traf",join(vec![full(b"tfhd",0,0x020000,words(&[1])),full(b"tfdt",1,0,dts.to_be_bytes().to_vec()),full(b"trun",0,0x000701,words(&[1,offset,duration,sample.len()as u32,if key{0x02000000}else{0x01010000}]))]))]));
 let size=make(0).len()as u32;join(vec![make(size+8),atom(b"mdat",sample.to_vec())])
}
fn start(data:&[u8],from:usize)->Option<(usize,usize)>{let mut zeros=0;for(i,&byte)in data.iter().enumerate().skip(from){if byte==0{zeros+=1;}else{if byte==1&&zeros>=2{return Some((i-zeros,i+1));}zeros=0;}}None}
fn nals(data:&[u8])->Result<Vec<&[u8]>,String>{
 if data.is_empty()||data.len()>MAX_AU{return Err("H264 access unit exceeds limit".into());}
 let(at,mut pos)=start(data,0).ok_or("Not Annex-B H264")?;if at!=0{return Err("Invalid Annex-B prefix".into());}
 let mut result=vec![];
 loop{let next=start(data,pos);let mut end=next.map(|v|v.0).unwrap_or(data.len());if next.is_none(){while end>pos&&data[end-1]==0{end-=1;}}
 if end<=pos||result.len()>=128{return Err("Invalid H264 NAL count/length".into());}
 let nal=&data[pos..end];let ty=nal[0]&31;if nal[0]&0x80!=0||ty==0||ty>13{return Err("Unsupported H264 NAL".into());}result.push(nal);
 if let Some((_,after))=next{pos=after;}else{break;}}
 Ok(result)
}
#[derive(Default)]
struct Frame{sample:Vec<u8>,time:u64,key:bool}
#[derive(Default)]
pub struct Mux{ sps:Vec<u8>,pps:Vec<u8>,width:u32,height:u32,last_seq:Option<u32>,pending:Option<Frame>,dts:u64,number:u32,waiting:bool,initialized:bool,origin:u64 }
#[derive(Default)]
pub struct Output{pub init:Vec<u8>,pub fragment:Vec<u8>,pub codec:String,pub key:bool,pub reset:bool,pub ready:bool,pub error:String}
impl Mux{
 pub fn new()->Self{Self{waiting:true,..Default::default()}}
 pub fn push(&mut self,data:&[u8],width:u32,height:u32,seq:u32,time:u64)->Result<Output,String>{
 if !(1..=8192).contains(&width)||!(1..=8192).contains(&height)||seq==0{return Err("Invalid H264 frame metadata".into());}
 let units=nals(data)?;let mut changed=self.width!=0&&(self.width!=width||self.height!=height);self.width=width;self.height=height;
 let mut sample=Vec::with_capacity(data.len()+512);let mut key=false;let mut video=false;
 for nal in units{match nal[0]&31{
  7=>{if nal.len()<4||nal.len()>512{return Err("Invalid H264 SPS".into());}let fresh=!self.sps.is_empty()&&self.sps!=nal;changed|=fresh;if fresh{self.pps.clear();}self.sps=nal.to_vec();}
  8=>{if nal.len()<2||nal.len()>512{return Err("Invalid H264 PPS".into());}changed|=!self.pps.is_empty()&&self.pps!=nal;self.pps=nal.to_vec();}
  ty=>{video|=(1..=5).contains(&ty);key|=ty==5;sample.extend(be32(nal.len()as u32));sample.extend(nal);}
 }}
 let gap=self.last_seq.map(|old|seq!=if old==u32::MAX{1}else{old+1}).unwrap_or(false);self.last_seq=Some(seq);
 let backwards=self.pending.as_ref().map(|old|time<=old.time).unwrap_or(false);
 let stalled=self.pending.as_ref().map(|old|time>old.time&&time-old.time>2_000_000).unwrap_or(false);
 if changed||backwards{self.initialized=false;}
 if changed||gap||backwards||stalled{self.waiting=true;self.pending=None;}
 let mut out=Output::default();if self.sps.len()>=4{out.codec=format!("avc1.{:02x}{:02x}{:02x}",self.sps[1],self.sps[2],self.sps[3]);}
 if !video{return Ok(out);}
 if self.waiting{
  if !key||self.sps.len()<4||self.pps.len()<2{return Ok(out);}
  if !self.initialized {
   out.init=init(&self.sps,&self.pps,width,height);out.reset=true;self.dts=0;self.number=1;self.origin=time;self.initialized=true;
  }else{
   // A lost reference chain needs a fresh IDR, not a new MediaSource. Keep the
   // capture timeline so the browser can hold the old picture and seek across
   // the gap when the next random-access sample arrives.
   self.dts=time.saturating_sub(self.origin)*9/100;
  }
  self.waiting=false;
 }
 if let Some(old)=self.pending.take(){let duration=((time-old.time)*9/100).clamp(1,180000)as u32;out.fragment=fragment(self.number,self.dts,duration,old.key,&old.sample);out.key=old.key;self.dts+=duration as u64;self.number=self.number.wrapping_add(1).max(1);}
 self.pending=Some(Frame{sample,time,key});out.ready=true;Ok(out)
 }
}
thread_local!{
 static INPUT:RefCell<Vec<u8>>=const{RefCell::new(Vec::new())};
 static MUX:RefCell<Mux>=RefCell::new(Mux::new());
 static OUT:RefCell<Output>=RefCell::new(Output::default());
 static META:RefCell<Vec<u8>>=const{RefCell::new(Vec::new())};
}
#[no_mangle]pub extern "C" fn focus_h264_abi_version()->u32{1}
#[no_mangle]pub extern "C" fn focus_h264_reset(){MUX.with(|v|*v.borrow_mut()=Mux::new());OUT.with(|v|*v.borrow_mut()=Output::default());}
#[no_mangle]pub extern "C" fn focus_h264_input_ptr(len:usize)->*mut u8{if len>MAX_AU{return std::ptr::null_mut();}INPUT.with(|v|{let mut v=v.borrow_mut();v.resize(len,0);v.as_mut_ptr()})}
#[no_mangle]pub extern "C" fn focus_h264_push(w:u32,h:u32,seq:u32,hi:u32,lo:u32)->u32{
 let result=INPUT.with(|data|MUX.with(|mux|mux.borrow_mut().push(&data.borrow(),w,h,seq,((hi as u64)<<32)|lo as u64)));
 let mut out=match result{Ok(v)=>v,Err(error)=>Output{error,..Default::default()}};
 let ok=out.error.is_empty();let metadata=json!({"ok":ok,"ready":out.ready,"reset":out.reset,"key":out.key,"codec":out.codec,"width":w,"height":h,"error":out.error});
 META.with(|v|*v.borrow_mut()=serde_json::to_vec(&metadata).unwrap_or_default());OUT.with(|v|std::mem::swap(&mut*v.borrow_mut(),&mut out));ok as u32
}
#[no_mangle]pub extern "C" fn focus_h264_meta_ptr()->*const u8{META.with(|v|v.borrow().as_ptr())}
#[no_mangle]pub extern "C" fn focus_h264_meta_len()->usize{META.with(|v|v.borrow().len())}
#[no_mangle]pub extern "C" fn focus_h264_init_ptr()->*const u8{OUT.with(|v|v.borrow().init.as_ptr())}
#[no_mangle]pub extern "C" fn focus_h264_init_len()->usize{OUT.with(|v|v.borrow().init.len())}
#[no_mangle]pub extern "C" fn focus_h264_fragment_ptr()->*const u8{OUT.with(|v|v.borrow().fragment.as_ptr())}
#[no_mangle]pub extern "C" fn focus_h264_fragment_len()->usize{OUT.with(|v|v.borrow().fragment.len())}
#[cfg(test)]mod tests{
 use super::*;
 fn au(key:bool,params:bool)->Vec<u8>{let mut b=vec![];if params{b.extend([0,0,0,1,0x67,0x42,0,0x1e,0x80,0,0,0,1,0x68,0x80]);}b.extend([0,0,0,1,if key{0x65}else{0x41},0x88]);b}
 #[test]fn waits_for_idr(){let mut m=Mux::new();assert!(m.push(&au(false,true),640,360,1,1).unwrap().init.is_empty());assert!(!m.push(&au(true,false),640,360,2,40001).unwrap().init.is_empty());}
 #[test]fn measured_duration_and_binary_sample(){let mut m=Mux::new();let a=m.push(&au(true,true),640,360,1,1000).unwrap();assert!(a.reset&&a.init.windows(4).any(|s|s==b"avcC"));let b=m.push(&au(false,false),640,360,2,126000).unwrap();assert!(b.key&&b.fragment.windows(4).any(|s|s==b"moof"));assert!(b.fragment.windows(4).any(|s|s==11250u32.to_be_bytes()));assert!(b.fragment.ends_with(&[0,0,0,2,0x65,0x88]));}
 #[test]fn loss_discards_delta_until_idr(){let mut m=Mux::new();m.push(&au(true,true),640,360,1,1).unwrap();assert!(m.push(&au(false,false),640,360,3,80001).unwrap().fragment.is_empty());let recovered=m.push(&au(true,false),640,360,4,120001).unwrap();assert!(!recovered.reset&&recovered.init.is_empty()&&m.dts==10800);let next=m.push(&au(false,false),640,360,5,160001).unwrap();assert!(next.key&&!next.fragment.is_empty());}
 #[test]fn invalid_and_oversized_nals(){let mut m=Mux::new();assert!(m.push(&[1,2,3],640,360,1,1).is_err());assert!(m.push(&[0,0,1,0xff],640,360,1,1).is_err());assert!(m.push(&vec![0;MAX_AU+1],640,360,1,1).is_err());}
 #[test]fn timestamp_discontinuity_resets(){let mut m=Mux::new();m.push(&au(true,true),640,360,1,100).unwrap();assert!(!m.push(&au(false,false),640,360,2,99).unwrap().ready);assert!(m.push(&au(true,false),640,360,3,200).unwrap().reset);}
}
