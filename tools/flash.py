#!/usr/bin/env python3
"""Identity-checked flash with a full private backup first. Default is preview."""
import argparse, datetime, hashlib, json, os, pathlib, re, struct, subprocess, sys, tempfile
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--build',required=True,type=pathlib.Path)
p.add_argument('--port',required=True)
p.add_argument('--chip',required=True,choices=['esp32p4','esp32s3','esp32s31'])
p.add_argument('--expected-mac',required=True)
p.add_argument('--expected-profile',choices=['stamp_p4','stamp_p4_rev3','stamp_p4_usbc','esp32s3','stamp_s3bat','esp32s31'],help='Optional additional application board-profile guard')
p.add_argument('--flash-size-mb',required=True,type=int,choices=[4,8,16,32])
p.add_argument('--backup-dir',type=pathlib.Path,default=pathlib.Path.home()/'kandao-board-backups')
p.add_argument('--execute',action='store_true')
p.add_argument('--backup-only',action='store_true')
p.add_argument('--backup-chunk-kb',type=int,default=1024)
p.add_argument('--before',choices=['default-reset','no-reset'],default='default-reset',
               help='Use no-reset after manually entering download mode on boards without automatic reset')
a=p.parse_args(); build=a.build.resolve()
if not 64<=a.backup_chunk_kb<=1024:p.error('backup chunk must be64..1024KiB')
if not re.fullmatch(r'(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}',a.expected_mac):p.error('Invalid expected MAC')
flash=json.loads((build/'flasher_args.json').read_text())
if flash['extra_esptool_args']['chip']!=a.chip:p.error('Build target differs from selected chip')
images=[];blobs={};extents=[]
for offset,name in flash['flash_files'].items():
    if not isinstance(name,str) or '\\' in name or pathlib.PurePosixPath(name).is_absolute() or any(part in ('','.','..') for part in name.split('/')):p.error('Unsafe image path')
    original=build/name
    if any(part.is_symlink() for part in (original,*original.parents) if part!=build.parent):p.error('Symlinked image path')
    image=(build/name).resolve()
    if not image.is_relative_to(build) or not image.is_file():p.error(f'Missing or escaped image: {image}')
    address=int(offset,0);size=image.stat().st_size
    if address<0 or not size or address+size>a.flash_size_mb*1024*1024:p.error('Image exceeds selected flash size')
    extents.append((address,address+size));blobs[name]=image.read_bytes()
    images += [offset,str(image)]
extents.sort()
if any(left[1]>right[0] for left,right in zip(extents,extents[1:])):p.error('Overlapping image extents')
if not a.backup_only:
    # Field OTA changes only an inactive app slot. This first wired provision
    # installs the common table and explicitly clears stale boot-selection data.
    expected={0 if a.chip=='esp32s3' else 0x2000:'bootloader/bootloader.bin',0x8000:'partition_table/partition-table.bin',0x10000:'kandao_bridge.bin',0x210000:'ota_data_initial.bin'}
    actual={int(offset,0):name for offset,name in flash['flash_files'].items()}
    if len(flash['flash_files'])!=4 or actual!=expected:p.error('OTA provisioning requires exactly bootloader, partition table, factory app and initial otadata at their approved offsets')
    if flash.get('flash_settings',{}).get('flash_size')!=f'{a.flash_size_mb}MB':p.error('Build flash capacity differs from selected physical capacity')
    for name in ('bootloader/bootloader.bin','kandao_bridge.bin'):
        data=blobs[name]
        if len(data)<24 or data[0]!=0xe9 or not 1<=data[1]<=16 or data[23]!=1:p.error('Invalid ESP image or missing appended SHA256')
        if struct.unpack_from('<H',data,12)[0]!={'esp32p4':18,'esp32s3':9,'esp32s31':32}[a.chip]:p.error('ESP image chip differs from selected target')
        position=24;checksum=0xef
        for _ in range(data[1]):
            if position+8>len(data):p.error('Truncated ESP image segment')
            size=struct.unpack_from('<I',data,position+4)[0];position+=8
            if position+size>len(data):p.error('Truncated ESP image segment data')
            for value in data[position:position+size]:checksum^=value
            position+=size
        position|=15
        if position>=len(data) or data[position]!=checksum:p.error('ESP image checksum mismatch')
        end=position+1
        if end+32>len(data) or hashlib.sha256(data[:end]).digest()!=data[end:end+32]:p.error('ESP image appended SHA256 mismatch')
    if blobs['ota_data_initial.bin']!=b'\xff'*0x2000:p.error('Initial otadata must be erased 8KiB')
    if len(blobs['bootloader/bootloader.bin'])+next(offset for offset,name in expected.items() if name=='bootloader/bootloader.bin')>0x8000:p.error('Bootloader overlaps partition table')
    app=blobs['kandao_bridge.bin']
    if len(app)>0x200000:p.error('Application exceeds factory/OTA slot')
    if len(app)<288 or app[0]!=0xe9 or struct.unpack_from('<I',app,28)[0]<256 or struct.unpack_from('<I',app,32)[0]!=0xabcd5432:p.error('Missing application descriptor')
    def desc_field(offset):
        raw=app[32+offset:64+offset]
        if b'\0' not in raw:p.error('Unterminated application descriptor')
        try:return raw.split(b'\0',1)[0].decode('ascii')
        except UnicodeDecodeError:p.error('Invalid application descriptor')
    family,version=desc_field(48),desc_field(16)
    profiles={'esp32p4':('stamp_p4','stamp_p4_rev3','stamp_p4_usbc'),'esp32s3':('esp32s3','stamp_s3bat'),'esp32s31':('esp32s31',)}[a.chip]
    match=re.fullmatch(r'[0-9]+\.[0-9]+\.[0-9]+\+([a-z0-9_]+)',version)
    if family!='kandao_bridge' or not match or match[1] not in profiles or (a.expected_profile and match[1]!=a.expected_profile):p.error('Application family/board profile mismatch')
    table=blobs['partition_table/partition-table.bin'];parts={};md5_seen=False
    if not table or len(table)>0x1000 or len(table)%32:p.error('Invalid partition table size')
    for pos in range(0,len(table),32):
        record=table[pos:pos+32]
        if record==b'\xff'*32:
            if any(value!=255 for value in table[pos:]):p.error('Unexpected partition table data')
            break
        if record[:16]==b'\xeb\xeb'+b'\xff'*14:
            if md5_seen or record[16:]!=hashlib.md5(table[:pos]).digest():p.error('Partition table MD5 mismatch')
            md5_seen=True;continue
        if md5_seen or record[:2]!=b'\xaa\x50':p.error('Invalid partition table record')
        _,kind,subtype,off,size,label,flags=struct.unpack('<HBBII16sI',record)
        try:label=label.split(b'\0',1)[0].decode('ascii')
        except UnicodeDecodeError:p.error('Invalid partition label')
        if label in parts or flags or off+size>a.flash_size_mb*1024*1024:p.error('Duplicate, flagged or oversized partition')
        parts[label]=(kind,subtype,off,size)
    approved={'nvs':(1,2,0x9000,0x6000),'phy_init':(1,1,0xf000,0x1000),'factory':(0,0,0x10000,0x200000),'otadata':(1,0,0x210000,0x2000),'ota_0':(0,0x10,0x220000,0x200000),'ota_1':(0,0x11,0x420000,0x200000)}
    if not md5_seen or parts!=approved:p.error('Unsafe OTA partition layout; NVS and both slots must match approved layout')
base=[sys.executable,'-m','esptool','--chip',a.chip,'--port',a.port,'--baud','460800','--before',a.before,'--after','no-reset']
if not flash['extra_esptool_args'].get('stub',True):base+=['--no-stub']
settings=flash['flash_settings']
write=base.copy()
write[write.index('--after')+1]='hard-reset'
write+=['write-flash','--flash-mode',settings['flash_mode'],'--flash-freq',settings['flash_freq'],'--flash-size',f'{a.flash_size_mb}MB']+images
if not a.execute:
    print(json.dumps({'port':a.port,'chip':a.chip,'expected_mac':a.expected_mac,'before':a.before,'backup_bytes':a.flash_size_mb*1024*1024,'images':flash['flash_files'],'execute':False,'backup_only':a.backup_only},indent=2));sys.exit(0)
import esptool
version=tuple(map(int,re.match(r'(\d+)\.(\d+)\.(\d+)',esptool.__version__).groups()))
if version<(5,6,0):raise SystemExit('Use the activated ESP-IDF Python/esptool >=5.6.0; older P4 read stubs failed on this board')
def checked(args):
    r=subprocess.run(args,check=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
    return r.stdout
identity=checked(base+['read-mac'])
if a.expected_mac.lower() not in identity.lower():raise SystemExit('MAC mismatch; no flash write performed')
if not a.backup_only:
    from esptool.bin_image import LoadFirmwareImage
    revision=re.search(r'revision v(\d+)\.(\d+)',identity)
    if not revision:raise SystemExit('Unknown chip revision; no flash write performed')
    actual_rev=int(revision[1])*100+int(revision[2])
    for name in flash['flash_files'].values():
        path=build/name
        if path.read_bytes()[:1]!=b'\xe9':continue
        image=LoadFirmwareImage(a.chip,str(path))
        if actual_rev<image.min_rev_full or (image.max_rev_full and actual_rev>image.max_rev_full):raise SystemExit('Image/chip revision mismatch; no flash write performed')
# Detect actual capacity before backup; do not truncate a larger original flash.
chip_info=checked(base+['flash-id'])
m=re.search(r'Detected flash size:\s*(\d+)\s*MB',chip_info,re.I)
if not m or int(m[1])!=a.flash_size_mb:raise SystemExit('Flash capacity mismatch or unknown; no write performed')
security=checked(base+['get-security-info'])
if re.search(r'Secure Boot:\s*Enabled|Flash Encryption:\s*Enabled',security,re.I):raise SystemExit('Secure boot/encryption enabled; no write performed')
if not re.search(r'Secure Boot:\s*Disabled',security,re.I) or not re.search(r'Flash Encryption:\s*Disabled',security,re.I):raise SystemExit('Unknown security state; no write performed')
a.backup_dir.mkdir(parents=True,exist_ok=True,mode=0o700)
backup=a.backup_dir/(a.chip+'-'+a.expected_mac.replace(':','')+'-'+datetime.datetime.now().strftime('%Y%m%d-%H%M%S')+'.bin')
# Restrict permissions before any original flash data is written.
fd=os.open(backup,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600);os.close(fd)
total=a.flash_size_mb*1024*1024
# Bound every stub read. P4 v1.3 native USB stalled on a16MiB command here;
# 1MiB commands independently verify the esptool digest before concatenation.
with tempfile.TemporaryDirectory(prefix='.kandao-parts-',dir=a.backup_dir) as temporary:
    with backup.open('wb') as output:
        for offset in range(0,total,a.backup_chunk_kb*1024):
            count=min(a.backup_chunk_kb*1024,total-offset)
            part=pathlib.Path(temporary)/'part.bin'
            part.touch(mode=0o600,exist_ok=False)
            subprocess.run(base+['read-flash',str(offset),str(count),str(part),'--no-progress'],check=True)
            if part.stat().st_size!=count:raise SystemExit('Incomplete backup chunk; no write performed')
            output.write(part.read_bytes());output.flush();part.unlink()
if backup.stat().st_size!=a.flash_size_mb*1024*1024:raise SystemExit('Incomplete backup; no write performed')
restore=base.copy();restore[restore.index('--after')+1]='hard-reset'
meta={'port':a.port,'chip':a.chip,'mac':a.expected_mac,'bytes':backup.stat().st_size,'sha256':hashlib.sha256(backup.read_bytes()).hexdigest(),'restore':restore+['write-flash','0',str(backup)],'images':{name:hashlib.sha256(blob).hexdigest()for name,blob in blobs.items()}}
backup.with_suffix('.json').write_text(json.dumps(meta,indent=2)+'\n')
print('Private full backup:',backup)
if not a.backup_only:
    # Backing up a board takes time. Refuse an image rebuilt or replaced while
    # reading the device rather than flashing bytes different from those checked.
    for name,blob in blobs.items():
        path=build/name
        if path.is_symlink() or path.read_bytes()!=blob:raise SystemExit('Build image changed during backup; no flash write performed')
    subprocess.run(write,check=True)
