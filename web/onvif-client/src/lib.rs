//! Browser ONVIF protocol core. HTTP and DOM remain browser-owned; all SOAP
//! construction, namespace-aware parsing, token escaping and bounds live here.
mod media;
use roxmltree::{Document, Node, ParsingOptions};
use serde_json::{json, Value};
use std::cell::RefCell;

const S12: &str = "http://www.w3.org/2003/05/soap-envelope";
const S11: &str = "http://schemas.xmlsoap.org/soap/envelope/";
const DEV: &str = "http://www.onvif.org/ver10/device/wsdl";
const MED: &str = "http://www.onvif.org/ver10/media/wsdl";
const PTZ: &str = "http://www.onvif.org/ver20/ptz/wsdl";
const IMG: &str = "http://www.onvif.org/ver20/imaging/wsdl";
const TT: &str = "http://www.onvif.org/ver10/schema";
const MAX_INPUT: usize = 96 * 1024;
const MAX_XML: usize = 64 * 1024;

fn operation(op: &str) -> Result<(&'static str, &'static str, &'static str), String> {
    Ok(match op {
        "device" => ("device", DEV, "GetDeviceInformation"),
        "services" => ("device", DEV, "GetServices"),
        "profiles" => ("media", MED, "GetProfiles"),
        "sources" => ("media", MED, "GetVideoSources"),
        "encoders" => ("media", MED, "GetVideoEncoderConfigurations"),
        "options" => ("media", MED, "GetVideoEncoderConfigurationOptions"),
        "set_video" => ("media", MED, "SetVideoEncoderConfiguration"),
        "stream" => ("media", MED, "GetStreamUri"),
        "snapshot" => ("media", MED, "GetSnapshotUri"),
        "ptz_status" => ("ptz", PTZ, "GetStatus"),
        "move" => ("ptz", PTZ, "ContinuousMove"),
        "stop" => ("ptz", PTZ, "Stop"),
        "imaging" => ("imaging", IMG, "GetImagingSettings"),
        _ => return Err("Unsupported ONVIF operation".into()),
    })
}
fn text<'a>(v: &'a Value, key: &str) -> Result<&'a str, String> {
    let s = v[key].as_str().ok_or_else(|| format!("Missing {key}"))?;
    if s.is_empty() || s.len() > 256 || s.chars().any(|c| c.is_control()) {
        return Err(format!("Invalid {key}"));
    }
    Ok(s)
}
fn escape(s: &str) -> String {
    s.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;")
        .replace('"', "&quot;").replace('\'', "&apos;")
}
fn integer(v: &Value, key: &str, min: u64, max: u64) -> Result<u64, String> {
    v[key].as_u64().filter(|n| *n >= min && *n <= max).ok_or_else(|| format!("Invalid {key}"))
}
fn request(v: &Value) -> Result<Value, String> {
    let op = text(v, "op")?;
    let (service, namespace, name) = operation(op)?;
    let mut body = String::new();
    if matches!(op, "stream" | "snapshot" | "ptz_status" | "move" | "stop") {
        if op == "stream" {
            body.push_str("<m:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream><tt:Transport><tt:Protocol>RTSP</tt:Protocol></tt:Transport></m:StreamSetup>");
        }
        body.push_str(&format!("<m:ProfileToken>{}</m:ProfileToken>", escape(text(v, "profile")?)));
    }
    match op {
        "services" => body.push_str("<m:IncludeCapability>false</m:IncludeCapability>"),
        "options" => body.push_str(&format!("<m:ConfigurationToken>{}</m:ConfigurationToken>", escape(text(v, "encoder")?))),
        "imaging" => body.push_str(&format!("<m:VideoSourceToken>{}</m:VideoSourceToken>", escape(text(v, "source")?))),
        "stop" => body.push_str("<m:PanTilt>true</m:PanTilt><m:Zoom>false</m:Zoom>"),
        "move" => {
            let pan = v["pan"].as_f64().filter(|n| n.is_finite() && n.abs() <= 1.).ok_or("Invalid pan")?;
            let tilt = v["tilt"].as_f64().filter(|n| n.is_finite() && n.abs() <= 1.).ok_or("Invalid tilt")?;
            let ms = integer(v, "duration_ms", 1, 1000)?;
            body.push_str(&format!("<m:Velocity><tt:PanTilt x=\"{pan}\" y=\"{tilt}\"/></m:Velocity><m:Timeout>PT{}.{:03}S</m:Timeout>", ms / 1000, ms % 1000));
        }
        "set_video" => {
            // This client targets the Focus bridge, whose single encoder has
            // immutable quality/multicast/session fields. The server checks
            // the actual discrete codec/size/FPS combination and persists it.
            if text(v, "encoder")? != "encoder0" { return Err("Unknown bridge encoder".into()); }
            let codec = text(v, "encoding")?;
            if codec != "JPEG" && codec != "H264" { return Err("Unsupported encoding".into()); }
            let w = integer(v, "width", 1, 8192)?;
            let h = integer(v, "height", 1, 8192)?;
            let fps = integer(v, "fps", 1, 120)?;
            body.push_str(&format!("<m:Configuration token=\"encoder0\"><tt:Name>USB passthrough</tt:Name><tt:UseCount>1</tt:UseCount><tt:Encoding>{codec}</tt:Encoding><tt:Resolution><tt:Width>{w}</tt:Width><tt:Height>{h}</tt:Height></tt:Resolution><tt:Quality>0</tt:Quality><tt:RateControl><tt:FrameRateLimit>{fps}</tt:FrameRateLimit><tt:EncodingInterval>1</tt:EncodingInterval><tt:BitrateLimit>0</tt:BitrateLimit></tt:RateControl><tt:Multicast><tt:Address><tt:Type>IPv4</tt:Type><tt:IPv4Address>0.0.0.0</tt:IPv4Address></tt:Address><tt:Port>0</tt:Port><tt:TTL>1</tt:TTL><tt:AutoStart>false</tt:AutoStart></tt:Multicast><tt:SessionTimeout>PT60S</tt:SessionTimeout></m:Configuration><m:ForcePersistence>true</m:ForcePersistence>"));
        }
        _ => (),
    }
    let xml = format!("<?xml version=\"1.0\" encoding=\"UTF-8\"?><s:Envelope xmlns:s=\"{S12}\" xmlns:m=\"{namespace}\" xmlns:tt=\"{TT}\"><s:Body><m:{name}>{body}</m:{name}></s:Body></s:Envelope>");
    Ok(json!({"path":format!("/onvif/{service}_service"),"action":format!("{namespace}/{name}"),"body":xml,"authorization":"Basic YWRtaW46MTIzNDU2Nzg="}))
}
fn child<'a, 'i>(node: Node<'a, 'i>, ns: &str, name: &str) -> Result<Node<'a, 'i>, String> {
    let mut children = node.children().filter(|n| n.has_tag_name((ns, name)));
    let value = children.next().ok_or_else(|| format!("Missing {name}"))?;
    if children.next().is_some() { return Err(format!("Duplicate {name}")); }
    Ok(value)
}
fn value(node: Node<'_, '_>, ns: &str, name: &str) -> Value {
    child(node, ns, name).ok().and_then(|n| n.text()).map(|s| json!(s.trim())).unwrap_or(Value::Null)
}
fn number(node: Node<'_, '_>, ns: &str, name: &str) -> Value {
    child(node, ns, name).ok().and_then(|n| n.text()).and_then(|s| s.trim().parse::<u32>().ok()).map(|n| json!(n)).unwrap_or(Value::Null)
}
fn encoder(node: Node<'_, '_>) -> Value {
    let resolution = child(node, TT, "Resolution").ok();
    let rate = child(node, TT, "RateControl").ok();
    json!({"token":node.attribute("token"),"name":value(node,TT,"Name"),"encoding":value(node,TT,"Encoding"),"width":resolution.map(|n| number(n,TT,"Width")),"height":resolution.map(|n| number(n,TT,"Height")),"fps":rate.map(|n| number(n,TT,"FrameRateLimit"))})
}
fn response(v: &Value) -> Result<Value, String> {
    let op = text(v, "op")?;
    let (_, namespace, name) = operation(op)?;
    let xml = v["xml"].as_str().ok_or("Missing SOAP XML")?;
    if xml.len() > MAX_XML || xml.to_ascii_uppercase().contains("<!DOCTYPE") || xml.to_ascii_uppercase().contains("<!ENTITY") { return Err("SOAP XML exceeds limits or declares entities".into()); }
    let doc = Document::parse_with_options(xml, ParsingOptions { allow_dtd: false, nodes_limit: 2048, ..Default::default() }).map_err(|e| format!("Invalid SOAP XML: {e}"))?;
    if doc.descendants().any(|n| n.ancestors().count() > 32) { return Err("SOAP nesting exceeds limit".into()); }
    let root = doc.root_element();
    let ns = root.tag_name().namespace().unwrap_or("");
    if root.tag_name().name() != "Envelope" || (ns != S12 && ns != S11) { return Err("Not a SOAP envelope".into()); }
    let body = child(root, ns, "Body")?;
    let mut elements = body.children().filter(Node::is_element);
    let result = elements.next().ok_or("Empty SOAP Body")?;
    if elements.next().is_some() { return Err("Ambiguous SOAP Body".into()); }
    if result.has_tag_name((ns, "Fault")) {
        let reason = if ns == S12 { child(result,ns,"Reason").ok().map(|n| value(n,ns,"Text")) } else { Some(value(result,"","faultstring")) };
        return Ok(json!({"fault":true,"reason":reason.unwrap_or_else(||json!("ONVIF SOAP Fault"))}));
    }
    if !result.has_tag_name((namespace, format!("{name}Response").as_str())) { return Err("SOAP response operation or namespace does not match request".into()); }
    Ok(match op {
        "device" => json!({"manufacturer":value(result,DEV,"Manufacturer"),"model":value(result,DEV,"Model"),"firmware":value(result,DEV,"FirmwareVersion"),"serial":value(result,DEV,"SerialNumber"),"hardware":value(result,DEV,"HardwareId")}),
        "services" => json!({"services":result.children().filter(|n| n.has_tag_name((DEV,"Service"))).map(|n| json!({"namespace":value(n,DEV,"Namespace"),"address":value(n,DEV,"XAddr")})).collect::<Vec<_>>()}),
        "profiles" => json!({"profiles":result.children().filter(|n| n.has_tag_name((MED,"Profiles"))).map(|n| json!({"token":n.attribute("token"),"name":value(n,TT,"Name"),"has_ptz":child(n,TT,"PTZConfiguration").is_ok(),"encoder":child(n,TT,"VideoEncoderConfiguration").ok().map(encoder),"source":child(n,TT,"VideoSourceConfiguration").ok().map(|s|value(s,TT,"SourceToken"))})).collect::<Vec<_>>()}),
        "encoders" => json!({"encoders":result.children().filter(|n| n.has_tag_name((MED,"Configurations"))).map(encoder).collect::<Vec<_>>()}),
        "sources" => json!({"sources":result.children().filter(|n|n.has_tag_name((MED,"VideoSources"))).map(|n| json!({"token":n.attribute("token"),"fps":number(n,TT,"Framerate")})).collect::<Vec<_>>()}),
        "options" => {
            let options = child(result, MED, "Options")?;
            let jpeg = child(options, TT, "JPEG").ok();
            let sizes = jpeg.map(|n| n.children().filter(|s|s.has_tag_name((TT,"ResolutionsAvailable"))).map(|s|json!({"width":number(s,TT,"Width"),"height":number(s,TT,"Height")})).collect::<Vec<_>>()).unwrap_or_default();
            let range = jpeg.and_then(|n|child(n,TT,"FrameRateRange").ok());
            json!({"jpeg_sizes":sizes,"fps_min":range.map(|n|number(n,TT,"Min")),"fps_max":range.map(|n|number(n,TT,"Max"))})
        }
        "stream" | "snapshot" => {
            let uri = child(result, MED, "MediaUri")?;
            json!({"uri":value(uri,TT,"Uri")})
        }
        "ptz_status" => {
            let status = child(result,PTZ,"PTZStatus")?;
            let motion = child(status,TT,"MoveStatus").ok();
            json!({"motion":motion.map(|n|value(n,TT,"PanTilt")),"utc":value(status,TT,"UtcTime"),"position_available":child(status,TT,"Position").is_ok()})
        }
        "imaging" => {
            let settings = child(result,IMG,"ImagingSettings")?;
            json!({"brightness":value(settings,TT,"Brightness"),"contrast":value(settings,TT,"Contrast"),"saturation":value(settings,TT,"ColorSaturation"),"sharpness":value(settings,TT,"Sharpness")})
        }
        _ => json!({"acknowledged":true}),
    })
}
pub fn process(input: &str) -> Value {
    let run = || -> Result<Value, String> {
        if input.len() > MAX_INPUT { return Err("Input exceeds limit".into()); }
        let v: Value = serde_json::from_str(input).map_err(|e| format!("Invalid input: {e}"))?;
        match v["kind"].as_str() { Some("request") => request(&v), Some("response") => response(&v), _ => Err("Unknown message kind".into()) }
    };
    match run() { Ok(data) => json!({"ok":true,"data":data}), Err(error) => json!({"ok":false,"error":error}) }
}
thread_local! {
    static INPUT: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) };
    static OUTPUT: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) };
}
#[no_mangle]
pub extern "C" fn focus_input_ptr(len: usize) -> *mut u8 {
    if len > MAX_INPUT { return std::ptr::null_mut(); }
    INPUT.with(|b| { let mut b=b.borrow_mut(); b.resize(len,0); b.as_mut_ptr() })
}
#[no_mangle]
pub extern "C" fn focus_call() -> usize {
    let result = INPUT.with(|b| match std::str::from_utf8(&b.borrow()) { Ok(s)=>process(s), Err(_)=>json!({"ok":false,"error":"Invalid UTF-8"}) });
    OUTPUT.with(|b| { let mut b=b.borrow_mut(); *b=serde_json::to_vec(&result).unwrap_or_default(); b.len() })
}
#[no_mangle]
pub extern "C" fn focus_output_ptr() -> *const u8 { OUTPUT.with(|b| b.borrow().as_ptr()) }
#[no_mangle]
pub extern "C" fn focus_abi_version() -> u32 { 1 }

#[cfg(test)]
mod tests {
    use super::*;
    fn soap(namespace: &str, name: &str, body: &str) -> String { format!("<s:Envelope xmlns:s=\"{S12}\" xmlns:m=\"{namespace}\" xmlns:tt=\"{TT}\"><s:Body><m:{name}Response>{body}</m:{name}Response></s:Body></s:Envelope>") }
    #[test] fn request_token_is_escaped() { let r=request(&json!({"op":"snapshot","profile":"a<&\"'"})).unwrap();assert!(r["body"].as_str().unwrap().contains("a&lt;&amp;&quot;&apos;"));assert_eq!(r["path"],"/onvif/media_service"); }
    #[test] fn bounds_reject_motion_and_unknown_operations() { for pan in [2.,-2.] { assert!(request(&json!({"op":"move","profile":"p","pan":pan,"tilt":0,"duration_ms":150})).is_err()); } for ms in [0,1001] {assert!(request(&json!({"op":"move","profile":"p","pan":0,"tilt":1,"duration_ms":ms})).is_err());}assert!(request(&json!({"op":"reboot"})).is_err()); }
    #[test] fn stop_does_not_request_zoom() { let r=request(&json!({"op":"stop","profile":"p"})).unwrap();assert!(r["body"].as_str().unwrap().contains("<m:Zoom>false</m:Zoom>")); }
    #[test] fn namespaces_are_resolved() { let xml=soap(DEV,"GetDeviceInformation","<m:Model>Focus &amp; P4</m:Model>");let r=response(&json!({"op":"device","xml":xml})).unwrap();assert_eq!(r["model"],"Focus & P4"); }
    #[test] fn wrong_operation_and_namespace_rejected() { let xml=soap(MED,"GetProfiles","");assert!(response(&json!({"op":"device","xml":xml})).is_err()); }
    #[test] fn duplicate_body_and_entities_rejected() { let xml=format!("<s:Envelope xmlns:s=\"{S12}\"><s:Body/><s:Body/></s:Envelope>");assert!(response(&json!({"op":"profiles","xml":xml})).is_err());assert!(!process(&json!({"kind":"response","op":"profiles","xml":"<!DOCTYPE x []><x/>"}).to_string())["ok"].as_bool().unwrap()); }
    #[test] fn soap_fault_is_not_success_ack() { let xml=format!("<s:Envelope xmlns:s=\"{S12}\"><s:Body><s:Fault><s:Reason><s:Text>Camera unavailable</s:Text></s:Reason></s:Fault></s:Body></s:Envelope>");let r=response(&json!({"op":"move","xml":xml})).unwrap();assert_eq!(r["fault"],true);assert_eq!(r["reason"],"Camera unavailable"); }
    #[test] fn profile_token_and_unreported_fps_preserved() {let xml=soap(MED,"GetProfiles","<m:Profiles token=\"live-2\"><tt:Name>Focus</tt:Name><tt:VideoEncoderConfiguration token=\"encoder0\"><tt:Encoding>H264</tt:Encoding><tt:Resolution><tt:Width>640</tt:Width><tt:Height>360</tt:Height></tt:Resolution></tt:VideoEncoderConfiguration></m:Profiles>");let r=response(&json!({"op":"profiles","xml":xml})).unwrap();assert_eq!(r["profiles"][0]["token"],"live-2");assert!(r["profiles"][0]["encoder"]["fps"].is_null());}
    #[test] fn video_write_has_persistence_and_exact_parameters() {let r=request(&json!({"op":"set_video","encoder":"encoder0","encoding":"JPEG","width":3840,"height":2160,"fps":24})).unwrap();let body=r["body"].as_str().unwrap();assert!(body.contains("<tt:FrameRateLimit>24</tt:FrameRateLimit>"));assert!(body.contains("<m:ForcePersistence>true</m:ForcePersistence>"));assert!(request(&json!({"op":"set_video","encoder":"encoder1","encoding":"JPEG","width":1,"height":1,"fps":24})).is_err());}
    #[test] fn malformed_and_oversized_inputs_fail_closed() {assert_eq!(process("{")["ok"],false);assert_eq!(process(&" ".repeat(MAX_INPUT+1))["ok"],false);}
}
