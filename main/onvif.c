/* Bounded ONVIF subset, not a claim of ONVIF conformance. Basic auth is provided
 * by protocol_authorize(); SOAP also accepts WSSE UsernameToken PasswordDigest.
 * Writes are capability-backed and confirmed. Absolute zoom has standard UVC
 * readback; absolute pan/tilt, presets, home, relative motion and events do not.
 * XML dispatch resolves namespace bindings; no operation is selected by strstr.
 * WSDL reference: onvif.org/ver10/{device,media}/wsdl and ver20/ptz/wsdl. */
#ifndef ONVIF_HOST_TEST
#include "app.h"
#include "device.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_sntp.h"
#include "lwip/sockets.h"
#include "mbedtls/md.h"
#include "mbedtls/base64.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <stdatomic.h>

#define NS_S12 "http://www.w3.org/2003/05/soap-envelope"
#define NS_S11 "http://schemas.xmlsoap.org/soap/envelope/"
#define NS_DEV "http://www.onvif.org/ver10/device/wsdl"
#define NS_MED "http://www.onvif.org/ver10/media/wsdl"
#define NS_PTZ "http://www.onvif.org/ver20/ptz/wsdl"
#define NS_IMG "http://www.onvif.org/ver20/imaging/wsdl"
#define NS_TT "http://www.onvif.org/ver10/schema"
#define NS_WSA "http://schemas.xmlsoap.org/ws/2004/08/addressing"
#define NS_DISC "http://schemas.xmlsoap.org/ws/2005/04/discovery"
#define NS_DN "http://www.onvif.org/ver10/network/wsdl"
#define NS_WSSE "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd"
#define NS_WSU "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-utility-1.0.xsd"
#define WSSE_DIGEST "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-username-token-profile-1.0#PasswordDigest"
#define WSSE_B64 "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-soap-message-security-1.0#Base64Binary"
#define VELOCITY_SPACE "http://www.onvif.org/ver10/tptz/PanTiltSpaces/VelocityGenericSpace"
#define ZOOM_SPACE "http://www.onvif.org/ver10/tptz/ZoomSpaces/PositionGenericSpace"
#define XML_MAX_BYTES 8192
#define XML_MAX_NODES 96
#define XML_MAX_ATTRS 128
#define XML_MAX_DEPTH 20
#define RESPONSE_CAP 12288

typedef struct { const char *p; size_t n; } span_t;
typedef struct { span_t name, value; } xml_attr_t;
typedef struct {
    span_t name, text;
    int parent, first_child, next;
    unsigned first_attr, attr_count;
} xml_node_t;
typedef struct {
    xml_node_t nodes[XML_MAX_NODES];
    xml_attr_t attrs[XML_MAX_ATTRS];
    unsigned count, attr_count;
    int root;
} xml_doc_t;

static bool span_eq(span_t s, const char *v) { return s.n == strlen(v) && !memcmp(s.p, v, s.n); }
static bool span_same(span_t a, span_t b) { return a.n == b.n && !memcmp(a.p, b.p, a.n); }
static span_t trimmed(span_t s) {
    while (s.n && isspace((unsigned char)*s.p)) { ++s.p; --s.n; }
    while (s.n && isspace((unsigned char)s.p[s.n-1])) --s.n;
    return s;
}
static bool whitespace(span_t s) { return trimmed(s).n == 0; }
static bool name_start(unsigned char c) { return isalpha(c) || c == '_'; }
static bool name_part(unsigned char c) { return name_start(c) || isdigit(c) || c == '-' || c == '.'; }
static bool read_name(const char **p, const char *end, span_t *name) {
    const char *start = *p;
    if (*p == end || !name_start((unsigned char)**p)) return false;
    ++*p;
    while (*p < end && name_part((unsigned char)**p)) ++*p;
    if (*p < end && **p == ':') {
        ++*p;
        if (*p == end || !name_start((unsigned char)**p)) return false;
        ++*p;
        while (*p < end && name_part((unsigned char)**p)) ++*p;
    }
    *name = (span_t){start, (size_t)(*p-start)};
    return true;
}
/* Decode only predefined/numeric XML entities. DTD/ENTITY/CDATA are rejected.
 * Control characters and non-ASCII values are rejected in protocol identifiers. */
static bool text_decode(span_t s, char *out, size_t cap) {
    size_t used = 0;
    for (size_t i=0; i<s.n; ++i) {
        unsigned char c = (unsigned char)s.p[i];
        if (c == '&') {
            size_t j=i+1;
            while (j<s.n && s.p[j]!=';' && j-i<16) ++j;
            if (j==s.n || s.p[j]!=';') return false;
            span_t e={s.p+i+1,j-i-1};
            if (span_eq(e,"amp")) c='&'; else if (span_eq(e,"lt")) c='<';
            else if (span_eq(e,"gt")) c='>'; else if (span_eq(e,"quot")) c='"';
            else if (span_eq(e,"apos")) c='\'';
            else if (e.n>1 && e.p[0]=='#') {
                unsigned long v=0; size_t k=1; unsigned base=10;
                if (k<e.n && e.p[k]=='x') { base=16; ++k; }
                if (k==e.n) return false;
                for (;k<e.n;++k) {
                    unsigned char z=e.p[k]; int d=isdigit(z)?z-'0':(z>='a'&&z<='f'?z-'a'+10:(z>='A'&&z<='F'?z-'A'+10:-1));
                    if (d<0 || (unsigned)d>=base || v>127) return false;
                    v=v*base+(unsigned)d;
                }
                if (v>127) return false;
                c=(unsigned char)v;
            } else return false;
            i=j;
        }
        if ((c<32 && c!='\t' && c!='\r' && c!='\n') || c==127 || c>=128 || used+1>=cap) return false;
        out[used++]=(char)c;
    }
    if (!cap) return false;
    out[used]=0;
    return true;
}
static span_t local_name(span_t n) {
    const char *colon=memchr(n.p,':',n.n);
    return colon?(span_t){colon+1,n.n-(size_t)(colon+1-n.p)}:n;
}
static span_t prefix_name(span_t n) {
    const char *colon=memchr(n.p,':',n.n);
    return (span_t){n.p,colon?(size_t)(colon-n.p):0};
}
static bool resolve_ns(const xml_doc_t *d, int node, span_t prefix, char *out, size_t cap) {
    if (span_eq(prefix,"xml")) {
        if (cap<sizeof("http://www.w3.org/XML/1998/namespace")) return false;
        strcpy(out,"http://www.w3.org/XML/1998/namespace"); return true;
    }
    for (int i=node;i>=0;i=d->nodes[i].parent) {
        const xml_node_t *n=&d->nodes[i];
        for (unsigned a=n->first_attr;a<n->first_attr+n->attr_count;++a) {
            xml_attr_t at=d->attrs[a];
            bool hit = !prefix.n?span_eq(at.name,"xmlns"):
                (at.name.n==6+prefix.n && !memcmp(at.name.p,"xmlns:",6) && !memcmp(at.name.p+6,prefix.p,prefix.n));
            if (hit) return text_decode(at.value,out,cap);
        }
    }
    if (!prefix.n && cap) { out[0]=0; return true; }
    return false;
}
static bool node_is(const xml_doc_t *d, int i, const char *uri, const char *name) {
    if (i<0 || !span_eq(local_name(d->nodes[i].name),name)) return false;
    char ns[160];
    return resolve_ns(d,i,prefix_name(d->nodes[i].name),ns,sizeof(ns)) && !strcmp(ns,uri);
}
/* Validates all used prefixes and expanded attribute-name uniqueness after
 * namespace declarations have been read, including aliases for the same URI. */
static bool namespace_valid(const xml_doc_t *d, int i) {
    const xml_node_t *n=&d->nodes[i]; char ns[160], prev[160];
    if (span_eq(prefix_name(n->name),"xmlns") || !resolve_ns(d,i,prefix_name(n->name),ns,sizeof(ns))) return false;
    for (unsigned a=n->first_attr;a<n->first_attr+n->attr_count;++a) {
        xml_attr_t at=d->attrs[a]; span_t pf=prefix_name(at.name), local=local_name(at.name);
        if (span_eq(at.name,"xmlns") || span_eq(pf,"xmlns")) {
            if (!text_decode(at.value,ns,sizeof(ns))) return false;
            if (span_eq(local,"xmlns") && pf.n) return false;
            if (span_eq(local,"xml") && strcmp(ns,"http://www.w3.org/XML/1998/namespace")) return false;
            if (!span_eq(local,"xml") && !strcmp(ns,"http://www.w3.org/XML/1998/namespace")) return false;
            if (!strcmp(ns,"http://www.w3.org/2000/xmlns/") || (pf.n && !ns[0])) return false;
            continue;
        }
        ns[0]=0;
        if (pf.n && !resolve_ns(d,i,pf,ns,sizeof(ns))) return false;
        for (unsigned b=n->first_attr;b<a;++b) {
            xml_attr_t before=d->attrs[b]; span_t bp=prefix_name(before.name);
            if (!span_same(local,local_name(before.name)) || span_eq(before.name,"xmlns") || span_eq(bp,"xmlns")) continue;
            prev[0]=0;
            if (bp.n && !resolve_ns(d,i,bp,prev,sizeof(prev))) return false;
            if (!strcmp(ns,prev)) return false;
        }
    }
    return true;
}
static bool xml_parse(xml_doc_t *d, const char *data, size_t len) {
    memset(d,0,sizeof(*d)); d->root=-1;
    if (!len || len>XML_MAX_BYTES || memchr(data,0,len)) return false;
    const char *p=data,*end=data+len; int current=-1; unsigned depth=0;
    if (len>=3 && !memcmp(p,"\xef\xbb\xbf",3)) p+=3;
    while (p<end) {
        if (*p!='<') {
            const char *start=p; while (p<end && *p!='<') ++p;
            span_t s={start,(size_t)(p-start)};
            if (current<0) { if (!whitespace(s)) return false; }
            else if (d->nodes[current].first_child>=0) { if (!whitespace(s)) return false; }
            else {
                if (d->nodes[current].text.n && !whitespace(s)) return false;
                d->nodes[current].text=s;
                /* Validate entity syntax even in ignored fields. */
                for (size_t k=0;k<s.n;++k) if (s.p[k]=='&') {
                    size_t stop=k+1; while (stop<s.n && s.p[stop]!=';' && stop-k<16) ++stop;
                    char check[8]; if (stop==s.n || !text_decode((span_t){s.p+k,stop-k+1},check,sizeof(check))) return false;
                    k=stop;
                }
            }
            continue;
        }
        if (end-p>=4 && !memcmp(p,"<!--",4)) {
            const char *q=p+4; while (end-q>=3 && memcmp(q,"-->",3)) { if (end-q>=2 && !memcmp(q,"--",2)) return false; ++q; }
            if (end-q<3) return false;
            p=q+3; continue;
        }
        if (end-p>=6 && !memcmp(p,"<?xml",5) && isspace((unsigned char)p[5]) && d->root<0 && current<0) {
            const char *q=p+5; while (end-q>=2 && memcmp(q,"?>",2)) ++q;
            if (end-q<2) return false;
            p=q+2; continue;
        }
        ++p;
        if (p<end && *p=='/') {
            ++p; span_t close;
            if (current<0 || !read_name(&p,end,&close) || !span_same(close,d->nodes[current].name)) return false;
            while (p<end && isspace((unsigned char)*p)) ++p;
            if (p==end || *p++!='>') return false;
            current=d->nodes[current].parent; --depth; continue;
        }
        if (d->count==XML_MAX_NODES || depth>=XML_MAX_DEPTH) return false;
        int id=(int)d->count++; xml_node_t *n=&d->nodes[id];
        n->parent=current; n->first_child=-1; n->next=-1; n->first_attr=d->attr_count;
        if (!read_name(&p,end,&n->name)) return false;
        if (current<0) { if (d->root>=0) return false; d->root=id; }
        else {
            xml_node_t *par=&d->nodes[current];
            if (!whitespace(par->text)) return false;
            if (par->first_child<0) par->first_child=id;
            else { int last=par->first_child; while (d->nodes[last].next>=0) last=d->nodes[last].next; d->nodes[last].next=id; }
        }
        while (p<end) {
            bool had_ws=false;
            while (p<end && isspace((unsigned char)*p)) { ++p; had_ws=true; }
            if (p==end || *p=='>' || *p=='/') break;
            if (!had_ws || d->attr_count==XML_MAX_ATTRS) return false;
            xml_attr_t *a=&d->attrs[d->attr_count++]; ++n->attr_count;
            if (!read_name(&p,end,&a->name)) return false;
            for (unsigned k=n->first_attr;k+1<d->attr_count;++k) if (span_same(d->attrs[k].name,a->name)) return false;
            while (p<end && isspace((unsigned char)*p)) ++p;
            if (p==end || *p++!='=') return false;
            while (p<end && isspace((unsigned char)*p)) ++p;
            if (p==end || (*p!='\'' && *p!='"')) return false;
            char quote=*p++; const char *start=p;
            while (p<end && *p!=quote) { if (*p=='<') return false; ++p; }
            if (p==end) return false;
            a->value=(span_t){start,(size_t)(p-start)}; ++p;
        }
        if (!namespace_valid(d,id) || p==end) return false;
        if (*p=='/') { ++p; if (p==end || *p++!='>') return false; }
        else if (*p=='>') { ++p; current=id; ++depth; }
        else return false;
    }
    return current<0 && d->root>=0;
}
static int child(const xml_doc_t *d, int parent, const char *uri, const char *name) {
    int found=-1;
    if (parent<0) return -1;
    for (int i=d->nodes[parent].first_child;i>=0;i=d->nodes[i].next) {
        if (node_is(d,i,uri,name)) { if (found>=0) return -2; found=i; }
    }
    return found;
}
static bool node_text(const xml_doc_t *d,int node,char *out,size_t cap) {
    return node>=0 && d->nodes[node].first_child<0 && text_decode(trimmed(d->nodes[node].text),out,cap);
}
static bool attr_text(const xml_doc_t *d,int node,const char *name,char *out,size_t cap) {
    if (node<0) return false;
    const xml_node_t *n=&d->nodes[node];
    for (unsigned a=n->first_attr;a<n->first_attr+n->attr_count;++a)
        if (span_eq(d->attrs[a].name,name)) return text_decode(d->attrs[a].value,out,cap);
    return false;
}
static bool has_attr(const xml_doc_t *d,int node,const char *name) {
    if (node<0) return false;
    const xml_node_t *n=&d->nodes[node];
    for (unsigned a=n->first_attr;a<n->first_attr+n->attr_count;++a) if (span_eq(d->attrs[a].name,name)) return true;
    return false;
}
static int soap_operation(const xml_doc_t *d, bool *soap11, int *header) {
    *soap11=node_is(d,d->root,NS_S11,"Envelope");
    const char *ns=*soap11?NS_S11:NS_S12;
    if (!node_is(d,d->root,ns,"Envelope")) return -1;
    int body=child(d,d->root,ns,"Body"); *header=child(d,d->root,ns,"Header");
    if (body<0 || *header==-2) return -1;
    for (int i=d->nodes[d->root].first_child;i>=0;i=d->nodes[i].next)
        if (i!=body && i!=*header) return -1;
    if (*header>=0 && *header>body) return -1;
    int op=d->nodes[body].first_child;
    return op>=0 && d->nodes[op].next<0?op:-1;
}
static bool token(const xml_doc_t *d,int op,const char *ns,const char *name,const char *expected,bool optional) {
    int n=child(d,op,ns,name); char value[96];
    return (optional && n==-1) || (node_text(d,n,value,sizeof(value)) && !strcmp(value,expected));
}
static bool parse_float(const char *s,float *out) {
    if (!s[0]) return false;
    bool digit=false;
    for (const char *p=s;*p;++p) { if (isdigit((unsigned char)*p)) digit=true;else if (*p!='+'&&*p!='-'&&*p!='.'&&*p!='e'&&*p!='E') return false; }
    if (!digit) return false;
    errno=0; char *end; float x=strtof(s,&end);
    if (errno || *end || !isfinite(x) || x < -1.0f || x > 1.0f) return false;
    *out=x; return true;
}
static bool duration_ms(const char *s,unsigned *out) {
    /* Deliberately accept only a positive seconds duration up to one second. */
    if (strncmp(s,"PT",2)) return false;
    const char *p=s+2; unsigned whole=0,milli=0,digits=0;
    if (!isdigit((unsigned char)*p)) return false;
    while (isdigit((unsigned char)*p)) { whole=whole*10+(unsigned)(*p++-'0'); if (whole>1) return false; }
    if (*p=='.') { ++p; while (isdigit((unsigned char)*p)) { if (digits==3) return false; milli=milli*10+(unsigned)(*p++-'0'); ++digits; } if (!digits) return false; }
    while (digits && digits<3) { milli*=10; ++digits; }
    if (*p++!='S' || *p) return false;
    unsigned ms=whole*1000+milli; if (!ms || ms>1000) return false;
    *out=ms; return true;
}
static const char *scopes[] = {
    "onvif://www.onvif.org/type/video_encoder", "onvif://www.onvif.org/type/ptz",
    "onvif://www.onvif.org/name/KandaoFocus", "onvif://www.onvif.org/hardware/ESP32USBHost"
};
static bool scope_matches(const char *requested) {
    /* RFC3986 hierarchical URI prefix matching for the advertised ONVIF scopes.
     * Decode unreserved octets and compare scheme/authority without case. */
    char normalized[256];size_t used=0;
    for (size_t i=0;requested[i];++i) {
        unsigned char c=(unsigned char)requested[i];
        if (c=='%') {
            if (!requested[i+1] || !requested[i+2]) return false;
            unsigned char h=requested[i+1],l=requested[i+2];
            int hi=isdigit(h)?h-'0':(tolower(h)>='a'&&tolower(h)<='f'?tolower(h)-'a'+10:-1);
            int lo=isdigit(l)?l-'0':(tolower(l)>='a'&&tolower(l)<='f'?tolower(l)-'a'+10:-1);
            if (hi<0||lo<0) return false;
            unsigned char decoded=(unsigned char)(hi*16+lo);
            if (name_part(decoded)||decoded=='~') {c=decoded;i+=2;}
        }
        if (used+1>=sizeof(normalized)) return false;
        normalized[used++]=(char)c;
    }
    normalized[used]=0;
    const size_t base=sizeof("onvif://www.onvif.org")-1;
    if (used<base || strncasecmp(normalized,"onvif://www.onvif.org",base) || (used>base&&normalized[base]!='/')) return false;
    for (unsigned i=0;i<base;++i) normalized[i]=(char)tolower((unsigned char)normalized[i]);
    for (unsigned i=0;i<sizeof(scopes)/sizeof(scopes[0]);++i) {
        size_t n=strlen(scopes[i]);
        if (used<=n && !memcmp(normalized,scopes[i],used) && (used==n || normalized[used-1]=='/' || scopes[i][used]=='/')) return true;
    }
    return false;
}

/* Shared with discovery.c. Probe filter terms are QName-resolved, not trusted
 * by prefix spelling. Unknown type/scope requests receive no match. */
bool onvif_discovery_probe(const char *data,size_t len,char *message_id,size_t cap) {
    xml_doc_t *d=calloc(1,sizeof(*d)); if (!d) return false;
    bool ok=false,s11=false; int header=-1;
    if (!xml_parse(d,data,len)) goto done;
    int op=soap_operation(d,&s11,&header);
    if (s11 || !node_is(d,op,NS_DISC,"Probe") || header<0) goto done;
    char action[160];
    if (!node_text(d,child(d,header,NS_WSA,"Action"),action,sizeof(action)) || strcmp(action,NS_DISC "/Probe")) goto done;
    if (!node_text(d,child(d,header,NS_WSA,"MessageID"),message_id,cap) || !message_id[0]) goto done;
    int types=child(d,op,NS_DISC,"Types"), scopes=child(d,op,NS_DISC,"Scopes");
    if (types==-2 || scopes==-2) goto done;
    for (int i=d->nodes[op].first_child;i>=0;i=d->nodes[i].next) if (i!=types && i!=scopes) goto done;
    if (types>=0) {
        char list[256]; if (!node_text(d,types,list,sizeof(list))) goto done;
        const char *p=list,*end=list+strlen(list);
        while (p<end) {
            while (p<end && isspace((unsigned char)*p)) ++p;
            if (p==end) break;
            span_t q; if (!read_name(&p,end,&q) || (p<end && !isspace((unsigned char)*p))) goto done;
            char uri[160]; if (!resolve_ns(d,types,prefix_name(q),uri,sizeof(uri))) goto done;
            if (!((!strcmp(uri,NS_DN)&&span_eq(local_name(q),"NetworkVideoTransmitter")) ||
                  (!strcmp(uri,NS_DEV)&&span_eq(local_name(q),"Device")))) goto done;
        }
    }
    if (scopes>=0) {
        char list[512],match[160]; if (!node_text(d,scopes,list,sizeof(list))) goto done;
        if (has_attr(d,scopes,"MatchBy") && (!attr_text(d,scopes,"MatchBy",match,sizeof(match)) || strcmp(match,NS_DISC "/rfc3986"))) goto done;
        char *save=NULL;
        for (char *s=strtok_r(list," \t\r\n",&save);s;s=strtok_r(NULL," \t\r\n",&save)) {
            if (!scope_matches(s)) goto done;
        }
    }
    ok=true;
done: free(d); return ok;
}

#ifndef ONVIF_PARSER_ONLY
/* HTTPD invokes handlers serially. Three 300s rotating Bloom windows retain
 * every accepted nonce for at least 600s with bounded 6KiB storage. A Bloom
 * collision only rejects a fresh nonce; clients can retry with a new nonce.
 * Freshness is enforced after SNTP has set a credible clock. Before that,
 * GetSystemDateAndTime can bootstrap clients and replay filtering still applies. */
static uint8_t nonce_windows[3][2048];
static uint64_t nonce_window_epoch;
static bool nonce_epoch_set;
static bool accept_nonce(const uint8_t hash[20],int64_t tick) {
    uint64_t epoch=(uint64_t)tick/300000000ULL;
    if (!nonce_epoch_set || epoch<nonce_window_epoch || epoch-nonce_window_epoch>=3) memset(nonce_windows,0,sizeof(nonce_windows));
    else for (uint64_t e=nonce_window_epoch+1;e<=epoch;++e) memset(nonce_windows[e%3],0,sizeof(nonce_windows[0]));
    nonce_epoch_set=true;nonce_window_epoch=epoch;
    unsigned bits[4];
    for (unsigned i=0;i<4;++i) bits[i]=(((unsigned)hash[i*2]<<8)|hash[i*2+1])&16383U;
    for (unsigned w=0;w<3;++w) {
        bool seen=true;
        for (unsigned i=0;i<4;++i) if (!(nonce_windows[w][bits[i]/8]&(1U<<(bits[i]%8)))) seen=false;
        if (seen) return false;
    }
    for (unsigned i=0;i<4;++i) nonce_windows[epoch%3][bits[i]/8]|=(uint8_t)(1U<<(bits[i]%8));
    return true;
}
static bool sha1_bytes(const unsigned char *data,size_t len,unsigned char out[20]) {
    const mbedtls_md_info_t *info=mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    return info && !mbedtls_md(info,data,len,out);
}
static int decimal_at(const char *s,unsigned pos,unsigned count) {
    int n=0;
    for (unsigned i=0;i<count;++i) {if (!isdigit((unsigned char)s[pos+i])) return -1;n=n*10+s[pos+i]-'0';}
    return n;
}
static bool created_epoch(const char *s,int64_t *epoch) {
    size_t n=strlen(s);
    if (n<20 || n>32 || s[4]!='-'||s[7]!='-'||s[10]!='T'||s[13]!=':'||s[16]!=':') return false;
    int y=decimal_at(s,0,4),m=decimal_at(s,5,2),d=decimal_at(s,8,2),h=decimal_at(s,11,2),mi=decimal_at(s,14,2),sec=decimal_at(s,17,2);
    if (y<1970||y>2399||m<1||m>12||h<0||h>23||mi<0||mi>59||sec<0||sec>59) return false;
    const unsigned month_days[]={31,28,31,30,31,30,31,31,30,31,30,31};
    bool leap=y%4==0 && (y%100!=0 || y%400==0);
    if (d<1 || d>(int)month_days[m-1]+(m==2&&leap)) return false;
    size_t pos=19;
    if (s[pos]=='.') {++pos;size_t first=pos;while (pos<n && isdigit((unsigned char)s[pos])) ++pos;if (pos==first) return false;}
    int offset=0;
    if (pos+1==n && s[pos]=='Z') { /* UTC suffix */ }
    else if (pos+6==n && (s[pos]=='+' || s[pos]=='-') && s[pos+3]==':') {
        int oh=decimal_at(s,(unsigned)pos+1,2),om=decimal_at(s,(unsigned)pos+4,2);
        if (oh<0 || oh>14 || om<0 || om>59 || (oh==14 && om!=0)) return false;
        offset=(oh*60+om)*60;
        if (s[pos]=='-') offset=-offset;
    } else return false;
    int64_t days=0;
    for (int year=1970;year<y;++year) days+=365+(year%4==0&&(year%100!=0||year%400==0));
    for (int month=1;month<m;++month) days+=month_days[month-1]+(month==2&&leap);
    /* Only freshness uses normalized UTC. wsse_authorize hashes the original
     * Created text exactly as sent, including the timezone and fraction. */
    *epoch=((days+d-1)*24+h)*3600+mi*60+sec-offset;return true;
}
static bool wsse_authorize(const xml_doc_t *d,int header) {
    int security=child(d,header,NS_WSSE,"Security"),ut=child(d,security,NS_WSSE,"UsernameToken");
    if (security<0 || ut<0) return false;
    int pw=child(d,ut,NS_WSSE,"Password"),nn=child(d,ut,NS_WSSE,"Nonce");
    char user[32],password[96],nonce_b64[128],created[40],type[192];
    if (!node_text(d,child(d,ut,NS_WSSE,"Username"),user,sizeof(user)) || strcmp(user,"admin") ||
        !node_text(d,pw,password,sizeof(password)) || !attr_text(d,pw,"Type",type,sizeof(type)) || strcmp(type,WSSE_DIGEST) ||
        !node_text(d,nn,nonce_b64,sizeof(nonce_b64)) || !node_text(d,child(d,ut,NS_WSU,"Created"),created,sizeof(created))) return false;
    if (has_attr(d,nn,"EncodingType") && (!attr_text(d,nn,"EncodingType",type,sizeof(type)) || strcmp(type,WSSE_B64))) return false;
    int64_t epoch,now=(int64_t)time(NULL);
    if (!created_epoch(created,&epoch) || (now>=1704067200LL && (epoch<now-300 || epoch>now+300))) return false;
    uint8_t nonce[64],supplied[20],expected[20],hash[20],input[256];size_t nonce_len=0,digest_len=0;
    if (mbedtls_base64_decode(nonce,sizeof(nonce),&nonce_len,(const unsigned char*)nonce_b64,strlen(nonce_b64)) || nonce_len<16 ||
        mbedtls_base64_decode(supplied,sizeof(supplied),&digest_len,(const unsigned char*)password,strlen(password)) || digest_len!=20) return false;
    const char *secret=app_password();if (!secret || !secret[0]) return false;
    size_t created_len=strlen(created),secret_len=strlen(secret),input_len=nonce_len+created_len+secret_len;
    if (input_len>sizeof(input)) return false;
    memcpy(input,nonce,nonce_len);memcpy(input+nonce_len,created,created_len);memcpy(input+nonce_len+created_len,secret,secret_len);
    bool hashed=sha1_bytes(input,input_len,expected);memset(input,0,sizeof(input));
    if (!hashed || !sha1_bytes(nonce,nonce_len,hash)) return false;
    unsigned difference=0;for (unsigned i=0;i<20;++i) difference|=expected[i]^supplied[i];
    if (difference) return false;
    return accept_nonce(hash,esp_timer_get_time());
}

typedef struct { char *p; size_t used,cap; bool failed; } output_t;
static void emit(output_t *o,const char *fmt,...) {
    if (o->failed) return;
    va_list args; va_start(args,fmt); int n=vsnprintf(o->p+o->used,o->cap-o->used,fmt,args); va_end(args);
    if (n<0 || (size_t)n>=o->cap-o->used) o->failed=true; else o->used+=(size_t)n;
}
static void xml_escape(output_t *o,const char *s) {
    for (;*s;++s) { switch(*s) { case '&':emit(o,"&amp;");break; case '<':emit(o,"&lt;");break;case '>':emit(o,"&gt;");break;case '"':emit(o,"&quot;");break;case '\'':emit(o,"&apos;");break;default:emit(o,"%c",*s); } }
}
static void start_envelope(output_t *o,bool s11) {
    emit(o,"<?xml version=\"1.0\" encoding=\"UTF-8\"?><s:Envelope xmlns:s=\"%s\" xmlns:tds=\"%s\" xmlns:trt=\"%s\" xmlns:tptz=\"%s\" xmlns:tt=\"%s\" xmlns:timg=\"http://www.onvif.org/ver20/imaging/wsdl\" xmlns:ter=\"http://www.onvif.org/ver10/error\"><s:Body>",s11?NS_S11:NS_S12,NS_DEV,NS_MED,NS_PTZ,NS_TT);
}
static void fault(output_t *o,bool s11,bool receiver,const char *subcode,const char *reason) {
    o->used=0; o->failed=false; start_envelope(o,s11);
    if (s11) { emit(o,"<s:Fault><faultcode>s:%s</faultcode><faultstring>",receiver?"Server":"Client"); xml_escape(o,reason); emit(o,"</faultstring><detail><ter:%s/></detail></s:Fault>",subcode); }
    else {
        bool argument=!strcmp(subcode,"NoProfile")||!strcmp(subcode,"NoConfig")||!strcmp(subcode,"NoEntity")||!strcmp(subcode,"NoSource");
        emit(o,"<s:Fault><s:Code><s:Value>s:%s</s:Value><s:Subcode><s:Value>ter:%s</s:Value>",receiver?"Receiver":"Sender",argument?"InvalidArgVal":subcode);
        if (argument) emit(o,"<s:Subcode><s:Value>ter:%s</s:Value></s:Subcode>",subcode);
        emit(o,"</s:Subcode></s:Code><s:Reason><s:Text xml:lang=\"en\">");xml_escape(o,reason);emit(o,"</s:Text></s:Reason></s:Fault>");
    }
}
static bool hardware_result(output_t *o,bool s11,esp_err_t err) {
    if (err==ESP_OK) return true;
    fault(o,s11,true,"Action",err==ESP_ERR_INVALID_STATE?"Camera unavailable, busy, or AI tracking enabled":"USB camera command failed"); return false;
}
static bool media_ready(camera_info_t c) { return c.connected && c.codec!=CAM_NONE && c.width && c.height && c.fps; }
static void utc_parts(output_t *o,const char *prefix,time_t now) {
    struct tm t={0}; gmtime_r(&now,&t);
    emit(o,"<%s><tt:Time><tt:Hour>%d</tt:Hour><tt:Minute>%d</tt:Minute><tt:Second>%d</tt:Second></tt:Time><tt:Date><tt:Year>%d</tt:Year><tt:Month>%d</tt:Month><tt:Day>%d</tt:Day></tt:Date></%s>",prefix,t.tm_hour,t.tm_min,t.tm_sec,t.tm_year+1900,t.tm_mon+1,t.tm_mday,prefix);
}
static void utc_iso(output_t *o) {
    time_t now=time(NULL); struct tm t={0}; char date[32]; gmtime_r(&now,&t); strftime(date,sizeof(date),"%Y-%m-%dT%H:%M:%SZ",&t); emit(o,"%s",date);
}
static cJSON *json_field(const cJSON *o,const char *name) {return cJSON_GetObjectItemCaseSensitive(o,name);}
static bool json_i64(const cJSON *o,int64_t *v) {
    if (!cJSON_IsNumber(o) || !isfinite(o->valuedouble) || fabs(o->valuedouble)>9007199254740991.0 || trunc(o->valuedouble)!=o->valuedouble) return false;
    *v=(int64_t)o->valuedouble;return true;
}
static bool json_number(const cJSON *o,const char *name,int64_t *v) {return json_i64(json_field(o,name),v);}
static const char *json_string(const cJSON *o,const char *name) {
    const cJSON *v=json_field(o,name);return cJSON_IsString(v)?v->valuestring:"";
}
static const cJSON *control_row(const cJSON *options,const char *id) {
    const cJSON *row;
    cJSON_ArrayForEach(row,json_field(options,"controls")) if (!strcmp(json_string(row,"id"),id)) return row;
    return NULL;
}
static bool control_ready(const cJSON *row) {return row && cJSON_IsTrue(json_field(row,"ready"));}
static bool choice(const cJSON *row,int64_t value) {
    const cJSON *choices=json_field(row,"choices"),*item;
    if (cJSON_IsArray(choices)) {
        cJSON_ArrayForEach(item,choices) {int64_t v;if (json_number(item,"value",&v)&&v==value) return true;}
        return false;
    }
    int64_t lo,hi,step;
    return json_number(row,"min",&lo)&&json_number(row,"max",&hi)&&json_number(row,"step",&step)&&step>0&&value>=lo&&value<=hi&&(value-lo)%step==0;
}
static bool zoom_bounds(const cJSON *options,int64_t *lo,int64_t *hi,int64_t *step,int64_t *value) {
    const cJSON *row=control_row(options,"zoom");
    return control_ready(row)&&cJSON_IsTrue(json_field(row,"writable"))&&json_number(row,"min",lo)&&json_number(row,"max",hi)&&json_number(row,"step",step)&&json_number(row,"value",value)&&*lo<*hi&&*step>0&&*value>=*lo&&*value<=*hi;
}
static bool zoom_supported(const cJSON *options) {int64_t a,b,c,d;return zoom_bounds(options,&a,&b,&c,&d);}
static void ptz_spaces(output_t *o,const cJSON *options) {
    if (zoom_supported(options)) emit(o,"<tt:AbsoluteZoomPositionSpace><tt:URI>%s</tt:URI><tt:XRange><tt:Min>0</tt:Min><tt:Max>1</tt:Max></tt:XRange></tt:AbsoluteZoomPositionSpace>",ZOOM_SPACE);
    emit(o,"<tt:ContinuousPanTiltVelocitySpace><tt:URI>%s</tt:URI><tt:XRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:XRange><tt:YRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:YRange></tt:ContinuousPanTiltVelocitySpace>",VELOCITY_SPACE);
}
static void ptz_config(output_t *o,const char *tag,const cJSON *options) {
    emit(o,"<%s token=\"ptz0\"><tt:Name>Focus pan tilt</tt:Name><tt:UseCount>1</tt:UseCount><tt:NodeToken>node0</tt:NodeToken>",tag);
    if (zoom_supported(options)) emit(o,"<tt:DefaultAbsoluteZoomPositionSpace>%s</tt:DefaultAbsoluteZoomPositionSpace>",ZOOM_SPACE);
    emit(o,"<tt:DefaultContinuousPanTiltVelocitySpace>%s</tt:DefaultContinuousPanTiltVelocitySpace><tt:DefaultPTZTimeout>PT0.25S</tt:DefaultPTZTimeout></%s>",VELOCITY_SPACE,tag);
}
static void source_config(output_t *o,const char *tag,camera_info_t c) {
    emit(o,"<%s token=\"sourcecfg0\"><tt:Name>USB UVC source</tt:Name><tt:UseCount>1</tt:UseCount><tt:SourceToken>video0</tt:SourceToken><tt:Bounds x=\"0\" y=\"0\" width=\"%u\" height=\"%u\"/></%s>",tag,c.width,c.height,tag);
}
static void encoder_config(output_t *o,const char *tag,camera_info_t c) {
    /* UVC passthrough has no configurable quality/bitrate: Quality=0 is the
     * single opaque device-controlled value. No fictitious bitrate/GoV/profile. */
    emit(o,"<%s token=\"encoder0\"><tt:Name>USB passthrough</tt:Name><tt:UseCount>1</tt:UseCount><tt:Encoding>%s</tt:Encoding><tt:Resolution><tt:Width>%u</tt:Width><tt:Height>%u</tt:Height></tt:Resolution><tt:Quality>0</tt:Quality><tt:Multicast><tt:Address><tt:Type>IPv4</tt:Type><tt:IPv4Address>0.0.0.0</tt:IPv4Address></tt:Address><tt:Port>0</tt:Port><tt:TTL>1</tt:TTL><tt:AutoStart>false</tt:AutoStart></tt:Multicast><tt:SessionTimeout>PT60S</tt:SessionTimeout></%s>",tag,c.codec==CAM_H264?"H264":"JPEG",c.width,c.height,tag);
}
static void profile(output_t *o,const char *tag,camera_info_t c,const cJSON *options) {
    emit(o,"<%s token=\"profile0\" fixed=\"true\"><tt:Name>Kandao Focus USB</tt:Name>",tag);
    source_config(o,"tt:VideoSourceConfiguration",c);encoder_config(o,"tt:VideoEncoderConfiguration",c);ptz_config(o,"tt:PTZConfiguration",options);emit(o,"</%s>",tag);
}
static void service_capability(output_t *o,const char *ns,camera_info_t c,const cJSON *options) {
    if (!strcmp(ns,NS_MED)) emit(o,"<trt:Capabilities SnapshotUri=\"%s\"><trt:ProfileCapabilities MaximumNumberOfProfiles=\"1\"/><trt:StreamingCapabilities RTPMulticast=\"false\" RTP_TCP=\"true\" RTP_RTSP_TCP=\"true\"/></trt:Capabilities>",c.codec==CAM_JPEG?"true":"false");
    else if (!strcmp(ns,NS_PTZ)) emit(o,"<tptz:Capabilities EFlip=\"false\" Reverse=\"false\" GetCompatibleConfigurations=\"false\" MoveStatus=\"false\" StatusPosition=\"%s\"/>",zoom_supported(options)?"true":"false");
    else if (!strcmp(ns,NS_IMG)) emit(o,"<timg:Capabilities ImageStabilization=\"false\"/>");
    else emit(o,"<tds:Capabilities><tds:Network IPFilter=\"false\" ZeroConfiguration=\"false\" IPVersion6=\"false\" DynDNS=\"false\"/><tds:Security TLS1.0=\"false\" TLS1.1=\"false\" TLS1.2=\"false\" OnboardKeyGeneration=\"false\" AccessPolicyConfig=\"false\" X.509Token=\"false\" SAMLToken=\"false\" KerberosToken=\"false\" UsernameToken=\"true\" HttpDigest=\"false\" RELToken=\"false\"/><tds:System DiscoveryResolve=\"false\" DiscoveryBye=\"false\" RemoteDiscovery=\"false\" SystemBackup=\"false\" SystemLogging=\"false\" FirmwareUpgrade=\"false\"/></tds:Capabilities>");
}
static bool read_bool(const xml_doc_t *d,int node,bool *out) {
    char s[8]; if (!node_text(d,node,s,sizeof(s))) return false;
    if (!strcmp(s,"true") || !strcmp(s,"1")) *out=true;
    else if (!strcmp(s,"false") || !strcmp(s,"0")) *out=false;
    else return false;
    return true;
}
static bool only_nodes(const xml_doc_t *d,int parent,const char *ns,const char *const *names,size_t count) {
    if (parent<0) return false;
    for (int i=d->nodes[parent].first_child;i>=0;i=d->nodes[i].next) {
        bool found=false;
        for (size_t n=0;n<count;++n) if (node_is(d,i,ns,names[n])) {if (child(d,parent,ns,names[n])!=i) return false;found=true;break;}
        if (!found) return false;
    }
    return true;
}
#define ALLOWED(d,p,ns,...) only_nodes(d,p,ns,(const char *const[]){__VA_ARGS__},sizeof((const char *const[]){__VA_ARGS__})/sizeof(const char *))
static bool xml_double(const xml_doc_t *d,int node,double *value) {
    char text[64];if (!node_text(d,node,text,sizeof(text)) || !text[0]) return false;
    bool digit=false;
    for (const char *p=text;*p;++p) {if (isdigit((unsigned char)*p)) digit=true;else if (*p!='+'&&*p!='-'&&*p!='.'&&*p!='e'&&*p!='E') return false;}
    if (!digit) return false;
    errno=0;char *end;double n=strtod(text,&end);
    if (errno || *end || !isfinite(n) || fabs(n)>9007199254740991.0) return false;
    *value=n;return true;
}
static bool xml_i64(const xml_doc_t *d,int node,int64_t *value) {
    double n;if (!xml_double(d,node,&n)||trunc(n)!=n) return false;*value=(int64_t)n;return true;
}
static bool xml_value(const xml_doc_t *d,int parent,const char *ns,const char *name,const char *value) {
    char text[128];return node_text(d,child(d,parent,ns,name),text,sizeof(text))&&!strcmp(text,value);
}
static esp_err_t checked_epoch(const cJSON *options,unsigned *epoch) {
    int64_t n;
    if (!json_number(options,"epoch",&n)||n<0||n>UINT32_MAX) return ESP_ERR_INVALID_STATE;
    *epoch=(unsigned)n;return ESP_OK;
}
static bool action_result(output_t *o,bool s11,esp_err_t err) {
    if (err==ESP_OK) return true;
    if (err==ESP_ERR_INVALID_ARG) fault(o,s11,false,"InvalidArgVal","Invalid, duplicate, or unsupported setting value");
    else if (err==ESP_ERR_NOT_SUPPORTED) fault(o,s11,false,"ActionNotSupported","Setting is unsupported, read-only, or cannot be persisted");
    else fault(o,s11,true,"Action","Setting was not confirmed; device unavailable, busy, changed, or failed readback/persistence");
    return false;
}
static bool emit_encoder_options(output_t *o,const cJSON *options) {
    const cJSON *modes=json_field(json_field(options,"video"),"modes"),*row;
    int64_t widths[128],heights[128];unsigned count=0;double minfps=1e9,maxfps=0;
    cJSON_ArrayForEach(row,modes) {
        if (strcmp(json_string(row,"codec"),"MJPEG")) continue;
        int64_t w,h;const cJSON *fps=json_field(row,"fps");
        if (!json_number(row,"width",&w)||!json_number(row,"height",&h)||w<=0||h<=0||!cJSON_IsNumber(fps)||!isfinite(fps->valuedouble)||fps->valuedouble<=0) continue;
        if (fps->valuedouble<minfps) minfps=fps->valuedouble;
        if (fps->valuedouble>maxfps) maxfps=fps->valuedouble;
        bool seen=false;for (unsigned i=0;i<count;++i) if (widths[i]==w&&heights[i]==h) seen=true;
        if (!seen) {if (count==128) return false;widths[count]=w;heights[count++]=h;}
    }
    /* H264Options requires GOP/profile facts absent from UVC mode discovery.
     * Real H264 modes may be selected, but those options are not fabricated. */
    if (!count) return false;
    emit(o,"<trt:Options><tt:QualityRange><tt:Min>0</tt:Min><tt:Max>0</tt:Max></tt:QualityRange><tt:JPEG>");
    for (unsigned i=0;i<count;++i) emit(o,"<tt:ResolutionsAvailable><tt:Width>%lld</tt:Width><tt:Height>%lld</tt:Height></tt:ResolutionsAvailable>",(long long)widths[i],(long long)heights[i]);
    emit(o,"<tt:FrameRateRange><tt:Min>%.0f</tt:Min><tt:Max>%.0f</tt:Max></tt:FrameRateRange><tt:EncodingIntervalRange><tt:Min>1</tt:Min><tt:Max>1</tt:Max></tt:EncodingIntervalRange></tt:JPEG></trt:Options>",round(minfps),round(maxfps));return true;
}
static bool session_timeout_unchanged(const xml_doc_t *d,int node) {
    /* XML duration serializers may turn PT60S into PT1M. Compare the actual
     * fixed day/time duration, never the spelling; years/months are unsupported. */
    char text[64];if (!node_text(d,node,text,sizeof(text))||text[0]!='P') return false;
    const char *p=text+1;bool in_time=false,any=false;int previous=-1;double total=0;
    while (*p) {
        if (*p=='T'&&!in_time) {in_time=true;++p;if (!*p) return false;continue;}
        if (!isdigit((unsigned char)*p)) return false;
        const char *start=p;while (isdigit((unsigned char)*p)) ++p;bool fractional=false;
        if (*p=='.') {fractional=true;++p;const char *first=p;while (isdigit((unsigned char)*p)) ++p;if (p==first) return false;}
        char number[32];size_t length=(size_t)(p-start);if (length>=sizeof(number)) return false;
        memcpy(number,start,length);number[length]=0;double value=strtod(number,NULL),factor;int rank;
        if (*p=='D'&&!in_time) {factor=86400;rank=0;}
        else if (*p=='H'&&in_time) {factor=3600;rank=1;}
        else if (*p=='M'&&in_time) {factor=60;rank=2;}
        else if (*p=='S'&&in_time) {factor=1;rank=3;}
        else return false;
        if (rank<=previous||(fractional&&rank!=3)||!isfinite(value)) return false;
        previous=rank;any=true;total+=value*factor;if (total>60) return false;++p;
    }
    return any&&fabs(total-60)<1e-9;
}
static esp_err_t set_encoder(const xml_doc_t *d,int op,const cJSON *options,camera_info_t current) {
    int config=child(d,op,NS_MED,"Configuration");bool persist;
    if (!ALLOWED(d,op,NS_MED,"Configuration","ForcePersistence") || !read_bool(d,child(d,op,NS_MED,"ForcePersistence"),&persist) ||
        !ALLOWED(d,config,NS_TT,"Name","UseCount","Encoding","Resolution","Quality","RateControl","Multicast","SessionTimeout")) return ESP_ERR_INVALID_ARG;
    (void)persist; /* Video preference persistence is unconditional in confirmed API. */
    char codec[24];int64_t w,h,fps=current.fps,used;double quality;
    int res=child(d,config,NS_TT,"Resolution"),rate=child(d,config,NS_TT,"RateControl");
    if (!node_text(d,child(d,config,NS_TT,"Encoding"),codec,sizeof(codec)) || (strcmp(codec,"JPEG")&&strcmp(codec,"H264")) ||
        !ALLOWED(d,res,NS_TT,"Width","Height") || !xml_i64(d,child(d,res,NS_TT,"Width"),&w)||!xml_i64(d,child(d,res,NS_TT,"Height"),&h)||w<=0||h<=0 ||
        !xml_double(d,child(d,config,NS_TT,"Quality"),&quality)||quality!=0 ||
        !xml_value(d,config,NS_TT,"Name","USB passthrough")||!xml_i64(d,child(d,config,NS_TT,"UseCount"),&used)||used!=1) return ESP_ERR_INVALID_ARG;
    if (has_attr(d,config,"GuaranteedFrameRate")) {char v[8];if (!attr_text(d,config,"GuaranteedFrameRate",v,sizeof(v))||(strcmp(v,"false")&&strcmp(v,"0"))) return ESP_ERR_NOT_SUPPORTED;}
    if (rate==-2) return ESP_ERR_INVALID_ARG;
    if (rate>=0) {
        int64_t interval,bitrate;
        if (!ALLOWED(d,rate,NS_TT,"FrameRateLimit","EncodingInterval","BitrateLimit") || !xml_i64(d,child(d,rate,NS_TT,"FrameRateLimit"),&fps)||fps<1 ||
            !xml_i64(d,child(d,rate,NS_TT,"EncodingInterval"),&interval)||interval!=1 ||
            !xml_i64(d,child(d,rate,NS_TT,"BitrateLimit"),&bitrate)||bitrate!=0) return ESP_ERR_NOT_SUPPORTED;
    }
    int mc=child(d,config,NS_TT,"Multicast"),address=child(d,mc,NS_TT,"Address");bool autostart;
    int64_t port,ttl;
    if (!ALLOWED(d,mc,NS_TT,"Address","Port","TTL","AutoStart")||!ALLOWED(d,address,NS_TT,"Type","IPv4Address")||
        !xml_value(d,address,NS_TT,"Type","IPv4")||!xml_value(d,address,NS_TT,"IPv4Address","0.0.0.0")||
        !xml_i64(d,child(d,mc,NS_TT,"Port"),&port)||port!=0||!xml_i64(d,child(d,mc,NS_TT,"TTL"),&ttl)||ttl!=1||
        !read_bool(d,child(d,mc,NS_TT,"AutoStart"),&autostart)||autostart||!session_timeout_unchanged(d,child(d,config,NS_TT,"SessionTimeout"))) return ESP_ERR_NOT_SUPPORTED;
    unsigned epoch;if (checked_epoch(options,&epoch)!=ESP_OK) return ESP_ERR_INVALID_STATE;
    const cJSON *row,*modes=json_field(json_field(options,"video"),"modes");
    cJSON_ArrayForEach(row,modes) {
        int64_t rw,rh,id;const cJSON *rf=json_field(row,"fps");
        if (strcmp(json_string(row,"codec"),!strcmp(codec,"JPEG")?"MJPEG":"H264") || !json_number(row,"width",&rw)||!json_number(row,"height",&rh)||
            !json_number(row,"id",&id)||id<0||id>UINT32_MAX||!cJSON_IsNumber(rf)||!isfinite(rf->valuedouble)) continue;
        if (rw==w&&rh==h&&round(rf->valuedouble)==fps) return camera_select_video_confirmed(epoch,(unsigned)id,25000);
    }
    return ESP_ERR_INVALID_ARG;
}
typedef struct {const char *id;int64_t value;} setting_update_t;
typedef struct {setting_update_t items[12];unsigned count,epoch;} setting_plan_t;
static esp_err_t plan_add(setting_plan_t *plan,const cJSON *options,const char *id,int64_t value) {
    const cJSON *row=control_row(options,id);
    if (!control_ready(row)) return ESP_ERR_NOT_SUPPORTED;
    if (!choice(row,value)) return ESP_ERR_INVALID_ARG;
    if (!cJSON_IsTrue(json_field(row,"writable"))) {
        const char *blocked=json_string(row,"blocked_by");bool released=false;
        for (unsigned i=0;i<plan->count;++i) if (!strcmp(plan->items[i].id,blocked)&&plan->items[i].value==(!strcmp(blocked,"exposure_mode")?1:0)) released=true;
        if (!blocked[0]||!released) return ESP_ERR_NOT_SUPPORTED;
    }
    for (unsigned i=0;i<plan->count;++i) if (!strcmp(plan->items[i].id,id)) return ESP_ERR_INVALID_ARG;
    if (plan->count==12) return ESP_ERR_INVALID_ARG;
    plan->items[plan->count++]=(setting_update_t){id,value};return ESP_OK;
}
static void imaging_range(output_t *o,const char *name,const cJSON *row,int scale) {
    int64_t lo,hi;if (!control_ready(row)||!json_number(row,"min",&lo)||!json_number(row,"max",&hi)) return;
    emit(o,"<tt:%s><tt:Min>%lld</tt:Min><tt:Max>%lld</tt:Max></tt:%s>",name,(long long)(lo*scale),(long long)(hi*scale),name);
}
static void imaging_data(output_t *o,const cJSON *options,bool ranges) {
    const char *ids[]={"brightness","saturation","contrast","sharpness"};
    const char *tags[]={"Brightness","ColorSaturation","Contrast","Sharpness"};
    for (unsigned i=0;i<3;++i) {
        const cJSON *row=control_row(options,ids[i]);int64_t value;
        if (ranges) imaging_range(o,tags[i],row,1);
        else if (control_ready(row)&&json_number(row,"value",&value)) emit(o,"<tt:%s>%lld</tt:%s>",tags[i],(long long)value,tags[i]);
    }
    const cJSON *ex=control_row(options,"exposure_mode"),*et=control_row(options,"exposure");int64_t value;
    if (control_ready(ex)&&(ranges?(choice(ex,1)||choice(ex,2)):(json_number(ex,"value",&value)&&(value==1||value==2)))) {
        emit(o,"<tt:Exposure>");
        if (ranges) {
            if (choice(ex,2)) emit(o,"<tt:Mode>AUTO</tt:Mode>");
            if (choice(ex,1)) emit(o,"<tt:Mode>MANUAL</tt:Mode>");
            imaging_range(o,"ExposureTime",et,100);
        } else {
            emit(o,"<tt:Mode>%s</tt:Mode>",value==1?"MANUAL":"AUTO");
            if (value==1&&control_ready(et)&&json_number(et,"value",&value)) emit(o,"<tt:ExposureTime>%lld</tt:ExposureTime>",(long long)(value*100));
        }
        emit(o,"</tt:Exposure>");
    }
    const cJSON *af=control_row(options,"autofocus");
    if (control_ready(af)&&json_number(af,"value",&value)) {
        emit(o,"<tt:Focus>");
        if (ranges) {if (choice(af,1)) emit(o,"<tt:AutoFocusModes>AUTO</tt:AutoFocusModes>");if (choice(af,0)) emit(o,"<tt:AutoFocusModes>MANUAL</tt:AutoFocusModes>");}
        else emit(o,"<tt:AutoFocusMode>%s</tt:AutoFocusMode>",value?"AUTO":"MANUAL");
        emit(o,"</tt:Focus>");
    }
    const cJSON *sharp=control_row(options,"sharpness");
    if (ranges) imaging_range(o,"Sharpness",sharp,1);
    else if (control_ready(sharp)&&json_number(sharp,"value",&value)) emit(o,"<tt:Sharpness>%lld</tt:Sharpness>",(long long)value);
    const cJSON *wb=control_row(options,"white_balance_auto");
    if (control_ready(wb)&&json_number(wb,"value",&value)) {
        emit(o,"<tt:WhiteBalance>");
        if (ranges) {if (choice(wb,1)) emit(o,"<tt:Mode>AUTO</tt:Mode>");if (choice(wb,0)) emit(o,"<tt:Mode>MANUAL</tt:Mode>");}
        else emit(o,"<tt:Mode>%s</tt:Mode>",value?"AUTO":"MANUAL");
        emit(o,"</tt:WhiteBalance>");
    }
}
static esp_err_t set_imaging(const xml_doc_t *d,int op,const cJSON *options) {
    int settings=child(d,op,NS_IMG,"ImagingSettings"),persist=child(d,op,NS_IMG,"ForcePersistence");bool force=false;
    if (!ALLOWED(d,op,NS_IMG,"VideoSourceToken","ImagingSettings","ForcePersistence")||persist==-2||(persist>=0&&!read_bool(d,persist,&force))) return ESP_ERR_INVALID_ARG;
    if (force) return ESP_ERR_NOT_SUPPORTED;
    if (!ALLOWED(d,settings,NS_TT,"Brightness","ColorSaturation","Contrast","Exposure","Focus","Sharpness","WhiteBalance")) return ESP_ERR_NOT_SUPPORTED;
    setting_plan_t plan={0};esp_err_t err=checked_epoch(options,&plan.epoch);if (err!=ESP_OK) return err;
    const char *parent[]={"Exposure","Focus","WhiteBalance"},*mode[]={"Mode","AutoFocusMode","Mode"},*id[]={"exposure_mode","autofocus","white_balance_auto"};
    for (unsigned i=0;i<3;++i) {
        int n=child(d,settings,NS_TT,parent[i]);if (n<0) continue;
        if (!(i==0?ALLOWED(d,n,NS_TT,"Mode","ExposureTime"):only_nodes(d,n,NS_TT,&mode[i],1))) return ESP_ERR_NOT_SUPPORTED;
        char m[16];if (!node_text(d,child(d,n,NS_TT,mode[i]),m,sizeof(m))||(strcmp(m,"AUTO")&&strcmp(m,"MANUAL"))) return ESP_ERR_INVALID_ARG;
        int64_t target=i==0?(!strcmp(m,"AUTO")?2:1):!strcmp(m,"AUTO");
        err=plan_add(&plan,options,id[i],target);if (err!=ESP_OK) return err;
        if (i==0) {
            int et=child(d,n,NS_TT,"ExposureTime");
            if (et>=0) {
                double us;if (target!=1||!xml_double(d,et,&us)||us<0||trunc(us/100)!=us/100) return ESP_ERR_INVALID_ARG;
                err=plan_add(&plan,options,"exposure",(int64_t)(us/100));if (err!=ESP_OK) return err;
            }
        }
    }
    const char *tags[]={"Brightness","ColorSaturation","Contrast","Sharpness"},*ids[]={"brightness","saturation","contrast","sharpness"};
    for (unsigned i=0;i<4;++i) {
        int n=child(d,settings,NS_TT,tags[i]);if (n<0) continue;
        int64_t target;if (!xml_i64(d,n,&target)) return ESP_ERR_INVALID_ARG;
        err=plan_add(&plan,options,ids[i],target);if (err!=ESP_OK) return err;
    }
    if (!plan.count) return ESP_ERR_INVALID_ARG;
    int64_t deadline=esp_timer_get_time()+8000000;
    for (unsigned i=0;i<plan.count;++i) {
        int64_t remaining=(deadline-esp_timer_get_time())/1000;
        if (remaining<1) return ESP_ERR_TIMEOUT;
        err=camera_apply_parameter_confirmed(plan.epoch,plan.items[i].id,plan.items[i].value,(unsigned)(remaining<2000?remaining:2000));
        if (err!=ESP_OK) return err;
    }
    return ESP_OK;
}
static esp_err_t set_zoom(const xml_doc_t *d,int op,const cJSON *options) {
    int position=child(d,op,NS_PTZ,"Position"),zoom=child(d,position,NS_TT,"Zoom");
    if (!ALLOWED(d,op,NS_PTZ,"ProfileToken","Position")||!ALLOWED(d,position,NS_TT,"Zoom")||zoom<0||d->nodes[zoom].first_child>=0) return ESP_ERR_NOT_SUPPORTED;
    int64_t lo,hi,step,value;unsigned epoch;
    if (!zoom_bounds(options,&lo,&hi,&step,&value)||checked_epoch(options,&epoch)!=ESP_OK) return ESP_ERR_NOT_SUPPORTED;
    char x[64],space[160];float normalized;
    if (!attr_text(d,zoom,"x",x,sizeof(x))||!parse_float(x,&normalized)||normalized<0 ||
        (has_attr(d,zoom,"space")&&(!attr_text(d,zoom,"space",space,sizeof(space))||strcmp(space,ZOOM_SPACE)))) return ESP_ERR_INVALID_ARG;
    int64_t count=(hi-lo)/step,target=lo+llround((double)normalized*(double)count)*step;
    return camera_apply_parameter_confirmed(epoch,"zoom",target,2000);
}
static esp_err_t set_ntp(const xml_doc_t *d,int op) {
    bool dhcp;int manual=child(d,op,NS_DEV,"NTPManual");
    if (!ALLOWED(d,op,NS_DEV,"FromDHCP","NTPManual")||!read_bool(d,child(d,op,NS_DEV,"FromDHCP"),&dhcp)) return ESP_ERR_INVALID_ARG;
    if (dhcp) return ESP_ERR_NOT_SUPPORTED;
    if (!ALLOWED(d,manual,NS_TT,"Type","IPv4Address","DNSname")) return ESP_ERR_INVALID_ARG;
    char type[16],server[254];
    if (!node_text(d,child(d,manual,NS_TT,"Type"),type,sizeof(type))) return ESP_ERR_INVALID_ARG;
    if (!strcmp(type,"IPv4")) {
        struct in_addr addr;
        if (child(d,manual,NS_TT,"DNSname")!=-1||!node_text(d,child(d,manual,NS_TT,"IPv4Address"),server,sizeof(server))||inet_pton(AF_INET,server,&addr)!=1) return ESP_ERR_INVALID_ARG;
    } else if (!strcmp(type,"DNS")) {
        if (child(d,manual,NS_TT,"IPv4Address")!=-1||!node_text(d,child(d,manual,NS_TT,"DNSname"),server,sizeof(server))) return ESP_ERR_INVALID_ARG;
    } else return ESP_ERR_NOT_SUPPORTED;
    return device_set_ntp(server);
}
static esp_err_t set_datetime(const xml_doc_t *d,int op) {
    if (!ALLOWED(d,op,NS_DEV,"DateTimeType","DaylightSavings","TimeZone","UTCDateTime")) return ESP_ERR_INVALID_ARG;
    char type[16],zone[16]="UTC0";bool dst;
    int tz=child(d,op,NS_DEV,"TimeZone");
    if (!node_text(d,child(d,op,NS_DEV,"DateTimeType"),type,sizeof(type))||!read_bool(d,child(d,op,NS_DEV,"DaylightSavings"),&dst)) return ESP_ERR_INVALID_ARG;
    if (tz>=0 && (!ALLOWED(d,tz,NS_TT,"TZ")||!node_text(d,child(d,tz,NS_TT,"TZ"),zone,sizeof(zone)))) return ESP_ERR_INVALID_ARG;
    if (!strcmp(type,"NTP")) return device_set_time(DEVICE_TIME_NTP,dst,zone,NULL);
    if (strcmp(type,"Manual")) return ESP_ERR_INVALID_ARG;
    int utc=child(d,op,NS_DEV,"UTCDateTime"),date=child(d,utc,NS_TT,"Date"),tm=child(d,utc,NS_TT,"Time");
    if (!ALLOWED(d,utc,NS_TT,"Time","Date")||!ALLOWED(d,date,NS_TT,"Year","Month","Day")||!ALLOWED(d,tm,NS_TT,"Hour","Minute","Second")) return ESP_ERR_INVALID_ARG;
    const char *names[]={"Year","Month","Day","Hour","Minute","Second"};int values[6];
    for (unsigned i=0;i<6;++i) {int64_t n;if (!xml_i64(d,child(d,i<3?date:tm,NS_TT,names[i]),&n)||n<0||n>9999) return ESP_ERR_INVALID_ARG;values[i]=(int)n;}
    device_datetime_t value={values[0],values[1],values[2],values[3],values[4],values[5]};
    return device_set_time(DEVICE_TIME_MANUAL,dst,zone,&value);
}
static bool dispatch_current(output_t *o,const xml_doc_t *d,int op,bool s11,const char *service,const char *ip,const cJSON *options) {
    camera_info_t c=camera_info();
    const char *ns=!strcmp(service,"device")?NS_DEV:(!strcmp(service,"media")?NS_MED:(!strcmp(service,"imaging")?NS_IMG:NS_PTZ));
    char method[80]; if (!text_decode(local_name(d->nodes[op].name),method,sizeof(method)) || !node_is(d,op,ns,method)) goto unsupported;
    const char *pfx=!strcmp(ns,NS_DEV)?"tds":(!strcmp(ns,NS_MED)?"trt":(!strcmp(ns,NS_IMG)?"timg":"tptz"));
    emit(o,"<%s:%sResponse>",pfx,method);
    if (!strcmp(method,"GetServiceCapabilities")) { service_capability(o,ns,c,options); }
    else if (!strcmp(ns,NS_DEV)) {
        if (!strcmp(method,"GetDeviceInformation")) {
            char id[32]; network_identity(id,sizeof(id));
            emit(o,"<tds:Manufacturer>Focus USB bridge project</tds:Manufacturer><tds:Model>");xml_escape(o,app_board_profile());
            emit(o,"</tds:Model><tds:FirmwareVersion>");xml_escape(o,app_firmware_version());
            emit(o,"</tds:FirmwareVersion><tds:SerialNumber>");xml_escape(o,id);emit(o,"</tds:SerialNumber><tds:HardwareId>");xml_escape(o,app_board_profile());emit(o,"</tds:HardwareId>");
        } else if (!strcmp(method,"GetSystemDateAndTime")) {
            device_time_status_t state;if (!action_result(o,s11,device_get_time(&state))) return false;
            emit(o,"<tds:SystemDateAndTime><tt:DateTimeType>%s</tt:DateTimeType><tt:DaylightSavings>false</tt:DaylightSavings><tt:TimeZone><tt:TZ>UTC0</tt:TZ></tt:TimeZone>",state.mode==DEVICE_TIME_NTP?"NTP":"Manual");utc_parts(o,"tt:UTCDateTime",state.utc);emit(o,"</tds:SystemDateAndTime>");
        } else if (!strcmp(method,"GetHostname")) {
            char hostname[64];if (!action_result(o,s11,device_get_hostname(hostname,sizeof(hostname)))) return false;
            emit(o,"<tds:HostnameInformation><tt:FromDHCP>false</tt:FromDHCP><tt:Name>");xml_escape(o,hostname);emit(o,"</tt:Name></tds:HostnameInformation>");
        } else if (!strcmp(method,"SetHostname")) {
            char hostname[64];if (!ALLOWED(d,op,NS_DEV,"Name")||!node_text(d,child(d,op,NS_DEV,"Name"),hostname,sizeof(hostname))) goto invalid;
            if (!action_result(o,s11,device_set_hostname(hostname))) return false;
        } else if (!strcmp(method,"GetNTP")) {
            device_ntp_config_t ntp;if (!action_result(o,s11,device_get_ntp(&ntp))) return false;
            struct in_addr addr;bool ipv4=inet_pton(AF_INET,ntp.server,&addr)==1;
            emit(o,"<tds:NTPInformation><tt:FromDHCP>false</tt:FromDHCP><tt:NTPManual><tt:Type>%s</tt:Type><tt:%s>",ipv4?"IPv4":"DNS",ipv4?"IPv4Address":"DNSname");xml_escape(o,ntp.server);emit(o,"</tt:%s></tt:NTPManual></tds:NTPInformation>",ipv4?"IPv4Address":"DNSname");
        } else if (!strcmp(method,"SetNTP")) {
            if (!action_result(o,s11,set_ntp(d,op))) return false;
        } else if (!strcmp(method,"SetSystemDateAndTime")) {
            if (!action_result(o,s11,set_datetime(d,op))) return false;
        } else if (!strcmp(method,"SystemReboot")) {
            if (d->nodes[op].first_child>=0) goto invalid;
            if (!action_result(o,s11,device_schedule_reboot(2500))) return false;
            emit(o,"<tds:Message>Reboot scheduled</tds:Message>");
        } else if (!strcmp(method,"GetScopes")) {
            for (unsigned i=0;i<sizeof(scopes)/sizeof(scopes[0]);++i) emit(o,"<tds:Scopes><tt:ScopeDef>Fixed</tt:ScopeDef><tt:ScopeItem>%s</tt:ScopeItem></tds:Scopes>",scopes[i]);
        } else if (!strcmp(method,"GetServices")) {
            bool caps=false;
            if (!read_bool(d,child(d,op,NS_DEV,"IncludeCapability"),&caps)) goto invalid;
            const char *namespaces[]={NS_DEV,NS_MED,NS_PTZ,NS_IMG},*paths[]={"device","media","ptz","imaging"};
            for (unsigned i=0;i<4;++i) {
                emit(o,"<tds:Service><tds:Namespace>%s</tds:Namespace><tds:XAddr>http://%s/onvif/%s_service</tds:XAddr>",namespaces[i],ip,paths[i]);
                if (caps) { emit(o,"<tds:Capabilities>");service_capability(o,namespaces[i],c,options);emit(o,"</tds:Capabilities>"); }
                emit(o,"<tds:Version><tt:Major>%u</tt:Major><tt:Minor>0</tt:Minor></tds:Version></tds:Service>",i>=2?2:1);
            }
        } else if (!strcmp(method,"GetCapabilities")) {
            bool all=false,dev=false,med=false,ptz=false,img=false; bool any=false;
            for (int n=d->nodes[op].first_child;n>=0;n=d->nodes[n].next) {
                char v[40];if (!node_is(d,n,NS_DEV,"Category") || !node_text(d,n,v,sizeof(v))) goto invalid;
                any=true;if (!strcmp(v,"All")) all=true;else if (!strcmp(v,"Device")) dev=true;else if (!strcmp(v,"Media")) med=true;else if (!strcmp(v,"PTZ")) ptz=true;else if (!strcmp(v,"Imaging")) img=true;else goto unsupported;
            }
            if (!any) all=true;
            emit(o,"<tds:Capabilities>");
            if (all||dev) emit(o,"<tt:Device><tt:XAddr>http://%s/onvif/device_service</tt:XAddr><tt:Network><tt:IPFilter>false</tt:IPFilter><tt:ZeroConfiguration>false</tt:ZeroConfiguration><tt:IPVersion6>false</tt:IPVersion6><tt:DynDNS>false</tt:DynDNS></tt:Network><tt:System><tt:DiscoveryResolve>false</tt:DiscoveryResolve><tt:DiscoveryBye>false</tt:DiscoveryBye><tt:RemoteDiscovery>false</tt:RemoteDiscovery><tt:SystemBackup>false</tt:SystemBackup><tt:SystemLogging>false</tt:SystemLogging><tt:FirmwareUpgrade>false</tt:FirmwareUpgrade><tt:SupportedVersions><tt:Major>2</tt:Major><tt:Minor>0</tt:Minor></tt:SupportedVersions></tt:System><tt:Security><tt:TLS1.1>false</tt:TLS1.1><tt:TLS1.2>false</tt:TLS1.2><tt:OnboardKeyGeneration>false</tt:OnboardKeyGeneration><tt:AccessPolicyConfig>false</tt:AccessPolicyConfig><tt:X.509Token>false</tt:X.509Token><tt:SAMLToken>false</tt:SAMLToken><tt:KerberosToken>false</tt:KerberosToken><tt:RELToken>false</tt:RELToken></tt:Security></tt:Device>",ip);
            if (all||img) emit(o,"<tt:Imaging><tt:XAddr>http://%s/onvif/imaging_service</tt:XAddr></tt:Imaging>",ip);
            if (all||med) emit(o,"<tt:Media><tt:XAddr>http://%s/onvif/media_service</tt:XAddr><tt:StreamingCapabilities><tt:RTPMulticast>false</tt:RTPMulticast><tt:RTP_TCP>true</tt:RTP_TCP><tt:RTP_RTSP_TCP>true</tt:RTP_RTSP_TCP></tt:StreamingCapabilities></tt:Media>",ip);
            if (all||ptz) emit(o,"<tt:PTZ><tt:XAddr>http://%s/onvif/ptz_service</tt:XAddr></tt:PTZ>",ip);
            emit(o,"</tds:Capabilities>");
        } else goto unsupported;
    } else if (!strcmp(ns,NS_MED)) {
        if (!strcmp(method,"GetProfiles")) { if (media_ready(c)) profile(o,"trt:Profiles",c,options); }
        else if (!strcmp(method,"GetVideoSources")) {
            if (media_ready(c)) emit(o,"<trt:VideoSources token=\"video0\"><tt:Framerate>%u</tt:Framerate><tt:Resolution><tt:Width>%u</tt:Width><tt:Height>%u</tt:Height></tt:Resolution></trt:VideoSources>",c.fps,c.width,c.height);
        } else {
            if (!media_ready(c)) goto unavailable;
            if (!strcmp(method,"GetProfile")) { if (!token(d,op,ns,"ProfileToken","profile0",false)) goto no_profile;profile(o,"trt:Profile",c,options); }
            else if (!strcmp(method,"GetVideoSourceConfigurations")) source_config(o,"trt:Configurations",c);
            else if (!strcmp(method,"GetVideoSourceConfiguration")) {if (!token(d,op,ns,"ConfigurationToken","sourcecfg0",false)) goto no_config;source_config(o,"trt:Configuration",c);}
            else if (!strcmp(method,"GetVideoEncoderConfigurations")) encoder_config(o,"trt:Configurations",c);
            else if (!strcmp(method,"GetVideoEncoderConfiguration")) {if (!token(d,op,ns,"ConfigurationToken","encoder0",false)) goto no_config;encoder_config(o,"trt:Configuration",c);}
            else if (!strcmp(method,"GetVideoEncoderConfigurationOptions")) {
                if (!token(d,op,ns,"ProfileToken","profile0",true)) goto no_profile;
                if (!token(d,op,ns,"ConfigurationToken","encoder0",true)) goto no_config;
                if (!emit_encoder_options(o,options)) goto unsupported;
            } else if (!strcmp(method,"SetVideoEncoderConfiguration")) {
                char value[64];int config=child(d,op,ns,"Configuration");
                if (!attr_text(d,config,"token",value,sizeof(value))||strcmp(value,"encoder0")) goto no_config;
                if (!action_result(o,s11,set_encoder(d,op,options,c))) return false;
            } else if (!strcmp(method,"GetStreamUri") || !strcmp(method,"GetSnapshotUri")) {
                if (!token(d,op,ns,"ProfileToken","profile0",false)) goto no_profile;
                if (!c.streaming) goto unavailable;
                bool snapshot=!strcmp(method,"GetSnapshotUri");
                if (snapshot && c.codec!=CAM_JPEG) goto unsupported;
                if (!snapshot) {
                    int setup=child(d,op,ns,"StreamSetup"),trans=child(d,setup,NS_TT,"Transport");char stream[40],proto[40];
                    if (!node_text(d,child(d,setup,NS_TT,"Stream"),stream,sizeof(stream)) || strcmp(stream,"RTP-Unicast") ||
                        !node_text(d,child(d,trans,NS_TT,"Protocol"),proto,sizeof(proto)) || strcmp(proto,"RTSP") || child(d,trans,NS_TT,"Tunnel")!=-1) goto invalid;
                }
                emit(o,"<trt:MediaUri><tt:Uri>%s://%s%s</tt:Uri><tt:InvalidAfterConnect>false</tt:InvalidAfterConnect><tt:InvalidAfterReboot>true</tt:InvalidAfterReboot><tt:Timeout>PT60S</tt:Timeout></trt:MediaUri>",snapshot?"http":"rtsp",ip,snapshot?"/snapshot.jpg":":8554/live");
            } else goto unsupported;
        }
    } else if (!strcmp(ns,NS_IMG)) {
        if (!token(d,op,ns,"VideoSourceToken","video0",false)) {fault(o,s11,false,"NoSource","Unknown or missing video source token");return false;}
        if (!c.connected || !options) goto unavailable;
        if (!strcmp(method,"GetImagingSettings")||!strcmp(method,"GetOptions")) {
            if (!ALLOWED(d,op,ns,"VideoSourceToken")) goto invalid;
            bool ranges=!strcmp(method,"GetOptions");
            emit(o,"<timg:%s>",ranges?"ImagingOptions":"ImagingSettings");imaging_data(o,options,ranges);emit(o,"</timg:%s>",ranges?"ImagingOptions":"ImagingSettings");
        } else if (!strcmp(method,"SetImagingSettings")) {
            if (!action_result(o,s11,set_imaging(d,op,options))) return false;
        } else goto unsupported;
    } else {
        if (!strcmp(method,"GetConfigurations")) ptz_config(o,"tptz:PTZConfiguration",options);
        else if (!strcmp(method,"GetConfiguration")) { if (!token(d,op,ns,"PTZConfigurationToken","ptz0",false)) goto no_config;ptz_config(o,"tptz:PTZConfiguration",options); }
        else if (!strcmp(method,"GetConfigurationOptions")) {
            if (!token(d,op,ns,"ConfigurationToken","ptz0",false)) goto no_config;
            emit(o,"<tptz:PTZConfigurationOptions><tt:Spaces>");ptz_spaces(o,options);emit(o,"</tt:Spaces><tt:PTZTimeout><tt:Min>PT0.001S</tt:Min><tt:Max>PT1S</tt:Max></tt:PTZTimeout></tptz:PTZConfigurationOptions>");
        } else if (!strcmp(method,"GetNodes") || !strcmp(method,"GetNode")) {
            if (!strcmp(method,"GetNode") && !token(d,op,ns,"NodeToken","node0",false)) {fault(o,s11,false,"NoEntity","Unknown PTZ node token");return false;}
            emit(o,"<tptz:PTZNode token=\"node0\"><tt:Name>Focus pan tilt</tt:Name><tt:SupportedPTZSpaces>");ptz_spaces(o,options);emit(o,"</tt:SupportedPTZSpaces><tt:MaximumNumberOfPresets>0</tt:MaximumNumberOfPresets><tt:HomeSupported>false</tt:HomeSupported></tptz:PTZNode>");
        } else if (!strcmp(method,"AbsoluteMove")) {
            if (!token(d,op,ns,"ProfileToken","profile0",false)) goto no_profile;
            if (!c.connected) goto unavailable;
            if (!action_result(o,s11,set_zoom(d,op,options))) return false;
        } else if (!strcmp(method,"GetStatus") || !strcmp(method,"ContinuousMove") || !strcmp(method,"Stop")) {
            if (!token(d,op,ns,"ProfileToken","profile0",false)) goto no_profile;
            if (!c.connected) goto unavailable;
            if (!strcmp(method,"GetStatus")) {
                /* No encoder/position feedback exists. Never invent coordinates
                 * or infer a measured movement state from a submitted command. */
                emit(o,"<tptz:PTZStatus>");
                int64_t lo,hi,step,value;
                if (zoom_bounds(options,&lo,&hi,&step,&value)) emit(o,"<tt:Position><tt:Zoom x=\"%.9g\" space=\"%s\"/></tt:Position>",(double)(value-lo)/(double)(hi-lo),ZOOM_SPACE);
                emit(o,"<tt:MoveStatus><tt:PanTilt>UNKNOWN</tt:PanTilt></tt:MoveStatus><tt:UtcTime>");utc_iso(o);emit(o,"</tt:UtcTime></tptz:PTZStatus>");
            } else if (!strcmp(method,"Stop")) {
                bool pan=true,zoom=false; int pn=child(d,op,ns,"PanTilt"),zn=child(d,op,ns,"Zoom");
                if (pn==-2 || zn==-2 || (pn>=0&&!read_bool(d,pn,&pan)) || (zn>=0&&!read_bool(d,zn,&zoom))) goto invalid;
                if (zoom) goto unsupported;
                if (pan && !hardware_result(o,s11,camera_stop())) return false;
            } else {
                int velocity=child(d,op,ns,"Velocity"),pt=child(d,velocity,NS_TT,"PanTilt"),timeout=child(d,op,ns,"Timeout");
                if (velocity<0 || pt<0 || child(d,velocity,NS_TT,"Zoom")!=-1 || timeout==-2) goto invalid;
                for (int n=d->nodes[velocity].first_child;n>=0;n=d->nodes[n].next) if (n!=pt) goto invalid;
                char x[48],y[48],space[160],duration[40];float pan,tilt;unsigned ms=250;
                if (!attr_text(d,pt,"x",x,sizeof(x)) || !attr_text(d,pt,"y",y,sizeof(y)) || !parse_float(x,&pan) || !parse_float(y,&tilt)) goto invalid;
                if (has_attr(d,pt,"space") && (!attr_text(d,pt,"space",space,sizeof(space)) || strcmp(space,VELOCITY_SPACE))) goto invalid;
                if (timeout>=0 && (!node_text(d,timeout,duration,sizeof(duration)) || !duration_ms(duration,&ms))) goto invalid;
                if (!hardware_result(o,s11,(pan==0 && tilt==0)?camera_stop():camera_move(pan,tilt,ms))) return false;
            }
        } else goto unsupported;
    }
    emit(o,"</%s:%sResponse>",pfx,method); return true;
unsupported: fault(o,s11,false,"ActionNotSupported","Operation, transport, or optional feature is not supported");return false;
invalid: fault(o,s11,false,"InvalidArgVal","Invalid or duplicate argument; only RTSP TCP and PT0.001S..PT1S pan/tilt are supported");return false;
no_profile: fault(o,s11,false,"NoProfile","Unknown or missing profile token");return false;
no_config: fault(o,s11,false,"NoConfig","Unknown or missing configuration token");return false;
unavailable: fault(o,s11,true,"Action","Camera stream is not available");return false;
}
static bool dispatch(output_t *o,const xml_doc_t *d,int op,bool s11,const char *service,const char *ip) {
    bool fast=node_is(d,op,NS_PTZ,"Stop")||node_is(d,op,NS_PTZ,"ContinuousMove")||
        (!strcmp(service,"device")&&!node_is(d,op,NS_DEV,"GetServices"));
    cJSON *options=fast?NULL:camera_options_json();
    bool result=dispatch_current(o,d,op,s11,service,ip,options);
    cJSON_Delete(options);return result;
}
static bool understood_headers(const xml_doc_t *d,int header,bool s11) {
    if (header<0) return true;
    for (int i=d->nodes[header].first_child;i>=0;i=d->nodes[i].next) {
        const xml_node_t *n=&d->nodes[i];
        for (unsigned a=n->first_attr;a<n->first_attr+n->attr_count;++a) {
            xml_attr_t at=d->attrs[a];char ns[160],v[8];
            if (!span_eq(local_name(at.name),"mustUnderstand") || !prefix_name(at.name).n ||
                !resolve_ns(d,i,prefix_name(at.name),ns,sizeof(ns)) || strcmp(ns,s11?NS_S11:NS_S12)) continue;
            if (!text_decode(at.value,v,sizeof(v))) return false;
            if (!strcmp(v,"false") || !strcmp(v,"0")) continue;
            if (strcmp(v,"true") && strcmp(v,"1")) return false;
            if (!(node_is(d,i,NS_WSA,"Action") || node_is(d,i,NS_WSA,"To") ||
                  node_is(d,i,NS_WSA,"MessageID") || node_is(d,i,NS_WSA,"ReplyTo") ||
                  node_is(d,i,"http://www.w3.org/2005/08/addressing","Action") ||
                  node_is(d,i,"http://www.w3.org/2005/08/addressing","To") ||
                  node_is(d,i,NS_WSSE,"Security"))) return false;
        }
    }
    return true;
}
typedef struct {
    httpd_req_t *req;xml_doc_t *doc;char *body,*response;
    const char *service;int op;bool soap11,async;char ip[48];
} soap_job_t;
static atomic_bool write_worker_active,service_ready;
static esp_err_t soap_finish(soap_job_t *job,output_t *o,bool success) {
    emit(o,"</s:Body></s:Envelope>");
    esp_err_t result;
    if (o->failed) result=httpd_resp_send_err(job->req,HTTPD_500_INTERNAL_SERVER_ERROR,"SOAP response exceeds buffer");
    else {
        if (!success) httpd_resp_set_status(job->req,"500 Internal Server Error");
        httpd_resp_set_type(job->req,job->soap11?"text/xml; charset=utf-8":"application/soap+xml; charset=utf-8");
        httpd_resp_set_hdr(job->req,"Cache-Control","no-store");result=httpd_resp_send(job->req,o->p,o->used);
    }
    if (job->async) httpd_req_async_handler_complete(job->req);
    free(job->body);free(job->response);free(job->doc);free(job);return result;
}
static void soap_write_worker(void *arg) {
    soap_job_t *job=arg;output_t o={.p=job->response,.cap=RESPONSE_CAP};start_envelope(&o,job->soap11);
    bool success=dispatch(&o,job->doc,job->op,job->soap11,job->service,job->ip);
    soap_finish(job,&o,success);atomic_store(&write_worker_active,false);vTaskDelete(NULL);
}
static bool is_write_operation(const xml_doc_t *d,int op,const char *service) {
    if (!strcmp(service,"media")) return node_is(d,op,NS_MED,"SetVideoEncoderConfiguration");
    if (!strcmp(service,"imaging")) return node_is(d,op,NS_IMG,"SetImagingSettings");
    if (!strcmp(service,"ptz")) return node_is(d,op,NS_PTZ,"AbsoluteMove");
    const char *names[]={"SetHostname","SetNTP","SetSystemDateAndTime","SystemReboot"};
    for (unsigned i=0;i<sizeof(names)/sizeof(names[0]);++i) if (node_is(d,op,NS_DEV,names[i])) return true;
    return false;
}
static esp_err_t soap_handler(httpd_req_t *req) {
    if (req->content_len<=0 || req->content_len>XML_MAX_BYTES) return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"XML body must be 1..8192 bytes");
    char *body=malloc(req->content_len+1),*response=malloc(RESPONSE_CAP);
    xml_doc_t *d=calloc(1,sizeof(*d));
    if (!body || !response || !d) { free(body);free(response);free(d);return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory"); }
    size_t used=0;
    while (used<req->content_len) {
        int n=httpd_req_recv(req,body+used,req->content_len-used);
        if (n<=0) {free(body);free(response);free(d);return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Incomplete XML body");}used+=(size_t)n;
    }
    body[used]=0;output_t o={.p=response,.cap=RESPONSE_CAP};bool s11=false,success=false;int header=-1,op=-1;
    if (xml_parse(d,body,used)) op=soap_operation(d,&s11,&header);
    bool time_bootstrap=op>=0 && !strcmp((const char*)req->user_ctx,"device") && node_is(d,op,NS_DEV,"GetSystemDateAndTime");
    if (!time_bootstrap && !wsse_authorize(d,header) && !protocol_authorize(req)) {free(body);free(response);free(d);return ESP_OK;}
    soap_job_t *job=calloc(1,sizeof(*job));
    if (!job) {free(body);free(response);free(d);return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");}
    job->req=req;job->body=body;job->response=response;job->doc=d;job->op=op;job->soap11=s11;job->service=(const char*)req->user_ctx;
    start_envelope(&o,s11);
    if (op<0) fault(&o,s11,false,"InvalidArgVal","Malformed SOAP envelope or XML exceeds parser limits");
    else if (!understood_headers(d,header,s11)) fault(&o,s11,false,"ActionNotSupported","Required SOAP header is unsupported; use HTTP Basic authentication");
    else {
        struct sockaddr_in local={0};socklen_t len=sizeof(local);
        if (!getsockname(httpd_req_to_sockfd(req),(struct sockaddr*)&local,&len) && local.sin_family==AF_INET && local.sin_addr.s_addr) inet_ntop(AF_INET,&local.sin_addr,job->ip,sizeof(job->ip));
        if (!job->ip[0]) network_ip(job->ip,sizeof(job->ip));
        if (is_write_operation(d,op,job->service)) {
            bool expected=false;
            if (!atomic_compare_exchange_strong(&write_worker_active,&expected,true)) fault(&o,s11,true,"Action","Another setting request is still running");
            else {
                httpd_req_t *async=NULL;esp_err_t err=httpd_req_async_handler_begin(req,&async);
                if (err==ESP_OK) {
                    job->req=async;job->async=true;
                    if (xTaskCreate(soap_write_worker,"onvif_write",10240,job,3,NULL)==pdPASS) return ESP_OK;
                }
                atomic_store(&write_worker_active,false);fault(&o,s11,true,"Action","No setting worker available");
            }
        } else success=dispatch(&o,d,op,s11,job->service,job->ip);
    }
    return soap_finish(job,&o,success);
}
bool onvif_is_ready(void) {return atomic_load(&service_ready);}
void onvif_register(httpd_handle_t server) {
    static const char *paths[]={"/onvif/device_service","/onvif/media_service","/onvif/ptz_service","/onvif/imaging_service"};
    static const char *contexts[]={"device","media","ptz","imaging"};bool ok=true;
    atomic_store(&service_ready,false);
    for (unsigned i=0;i<4;++i) {
        httpd_uri_t uri={.uri=paths[i],.method=HTTP_POST,.handler=soap_handler,.user_ctx=(void*)contexts[i]};
        esp_err_t err=httpd_register_uri_handler(server,&uri);
        if (err!=ESP_OK) {ok=false;ESP_LOGE("onvif","register %s: %d",paths[i],(int)err);}
    }
    atomic_store(&service_ready,ok);
}
#endif /* ONVIF_PARSER_ONLY */
