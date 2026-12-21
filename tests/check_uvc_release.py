"""离线核对 ED6325 实板证据。导出未通过项，不能把校验通过解释为窗口功能通过。"""
from pathlib import Path
import hashlib
import json
import sys

root=Path(__file__).resolve().parents[1]
e=Path(sys.argv[1])/'v182'

def read(f):
    return json.loads(f.read_bytes())

def sha(f):
    return hashlib.sha256(f.read_bytes()).hexdigest()

def require(value,label):
    if not value: raise ValueError(label)

def report(name):
    return read(e/name/'report.json')

def events(r,action):
    return [ev['data'] for ev in r['events'] if ev['action']==action]

app=e/'dental/function_ev_sc2336.bin'
identity=app.read_bytes()[176:208].hex()
require(sha(root/'flash_bin/function_ev_sc2336.bin')==sha(app)==sha(root/'sdk/bin/01_Firmware/12_220D_UVC_v1.8.2.bin'),'release bin')
require(sha(e/'dental/function_ev_sc2336.elf')==identity,'ELF')
after=(e/'board_final.txt').read_text(encoding='utf-8-sig').lower()
require(identity in after and 'speed=3 version=sc2336-j15-v1.8.2-dental state=0' in after,'running image')
before=read(e/'amcap_before.json')
require(len(before)==2 and before==read(e/'amcap_unchanged.json'),'AMCAP changed')
require(sha(root/'sdk/uvc/SC2336.Uvc.dll')==sha(e/'library/SC2336.Uvc.dll'),'library identity')
require({r['InfName'] for r in read(e/'driver.json') if r['DriverProviderName']=='Microsoft'}=={'usbvideo.inf','winusb.inf'},'drivers')
summary=dict(app=sha(app),elf=identity,library=sha(root/'sdk/uvc/SC2336.Uvc.dll'),runs={})
# 对中断的会话单列记录。不能将其失败项算入后面的独占复测。
interrupted=report('scene182')
summary['interrupted']=dict(exit_code=interrupted['exit_code'],recovery=interrupted['recovery_or_cleanup_errors'],
    mismatches=[s for s in interrupted['errors'] if 'changed' in s],final=events(interrupted,'final_check'))
for name in ('meter','trial','soak','live182','repeat182','light182','sequence182'):
    r=report(name)
    require(r['exit_code']==0 and r['restoration_verified'] and r['reception']['session_rejected']==0,name)
    count=0
    for d in events(r,'original_mjpeg'):
        path=e/name/d['file']
        require(path.parent==e/name and path.stat().st_size==d['bytes'] and sha(path)==d['sha256'].lower(),str(path))
        count+=1
    require(count==len(list((e/name).glob('*.jpg'))) and count>0,name+' samples')
    summary['runs'][name]=dict(images=count,received=r['reception']['received'],fps=r['reception']['mean_rx_fps'],rejected=0)
expected=set('brightness contrast saturation sharpness hue gamma wb exposure gain backlight wb_auto exposure_auto backlight_auto powerline_frequency'.split())
require(set(report('trial')['passed_cases'])==expected,'14 DirectShow cases')
require([d['value'] for d in events(report('meter'),'frequency_set')][:12]==[2,0,1]*4,'frequency cycles')
soak,=events(report('soak'),'soak')
require(soak['seconds']>=60 and 29<=soak['fps']<=31 and not soak['rejected'],'soak')
summary['soak']=soak
for k in ('lib_standard','sdk_camera','lib_rgb','xu_final'):
    r=report(k)
    require(r['exit_code']==0 and r['verified'] and (k=='xu_final' or r['restore_verified']),k)
angles={i['value'] for i in report('sdk_camera')['events'] if i.get('action')=='Roll_set_get'}
require(angles==set(range(-180,181)),'roll readback')
mf=report('mf2')
require(mf['exit_code']==0 and mf['brightness_verified'] and mf['restore_verified'],'MF')
require(any(d['action']=='xu_temperature' and d['valid'] for d in mf['events']),'MF XU')
xu,=events(report('xu_final'),'initial_xu')
require(xu['temperature_status']=='Valid' and xu['profile_bits']&88==64 and xu['rgb']==[50]*3,'temperature or saved profile')
summary['extension']=xu
vts=read(e/'vts/vts_sensor_test.json')
require(vts['passed']==153 and not vts['failed'] and vts['sha256']['camera_vts.inc']==sha(root/'main/camera_vts.inc'),'VTS replay')
geo=read(e/'ptz/ptz_geometry_test.json')
require(geo['cases']==19845 and geo['sha256']['camera_ptz.c']==sha(root/'main/camera_ptz.c'),'geometry fixture')
# 单独审计板端、驱动事件和属性页窗口。若属性页结果改变，原记录不能沿用。
p=report('page182')
require(p['exit_code']==3 and p['restoration_verified'] and not p['errors'] and len(p['unmet_checks'])==3,'page evidence')
require(p['checks']['Roll']['passed'] and p['checks']['LowLightAtMinus10']['off_passed'],'page manual controls')
summary['unmet']=p['unmet_checks']
summary['system_pages']={}
for key in ['Exposure','WhiteBalance']:
    samples={s['phase']:s for s in events(p,'sample') if s['control']==key}
    for phase in ['auto_1800ms','auto_3500ms','applied_plus_1s']:
        s=samples[phase]
        require(s['checkbox']==s['iam_flags']==1 and not s['display_matches_get'],key+' mismatch not reproduced')
    require(samples['reopened']['display_matches_get'],key+' reopen')
    summary['system_pages'][key]=[samples[phase] for phase in ('manual','auto_3500ms','applied_plus_1s','reopened')]
require(p['checks']['ColorEnable']['get_hr']=='80070490','ColorEnable')
ks=report('events182')
require(ks['registered'] and ks['disabled'] and ks['signals']>0,'KS event')
first,last=[read(e/('xu7'+part+'.json')) for part in ('first','last')]
counts={k:(last[k]-first[k])%65536 for k in ('wb','exposure')}
require(min(counts.values())>0,'no complete transfer')
summary['notifications']=dict(usb_counts=counts,windows_signals=ks['signals'])
sdk=report('lib_live')
require(sdk['exit_code']==0 and sdk['restoration_verified'] and sdk['sample_count']>=5,'live SDK')
require(events(sdk,'saturation_memory')[0]['sequence']==[137,0,137],'color restore')
auto,=events(sdk,'live_values')
require(auto['white_changed'] and auto['exposure_changed'],'SDK callback')
summary['host_sdk']=dict(samples=sdk['sample_count'],notifications=events(sdk,'xu7'),live=auto)
summary['live']={}
for run in ('live182','repeat182'):
    m,=read(e/(run+'.metrics.json'))
    require(m['frames_sha_verified']==summary['runs'][run]['images'],run+' SHA')
    live=m['live']
    rot=live['rotation']
    require(rot['initially_matched']==len(rot['commands'])==27 and rot['distinct_during_sweep']>=10 and
            rot['reverse_steps_over_1deg']==0,run+' sweep')
    require(rot['steady']['angle_minus81']['estimated_deg']==-81,run+' -81')
    if run=='repeat182':
        require(len(rot['steady'])==10 and all(d['error_deg']==0 for d in rot['steady'].values()),'repeat all angles')
    require(live['colors']['saturation_0']['chroma']<live['colors']['saturation_128']['chroma']/4,run+' mono')
    for mode,light in live['low_light'].items():
        require(light['readback_cycle'],mode)
        if mode.startswith('manual'):
            require(light['status']=='measured' and light['stable_controls'] and
                    light['by_luma_band']['shadow']['delta_on_y']>5 and
                    light['by_luma_band']['shadow']['off_repeat_mae']<2,mode)
    require(len(live['mode_reset'])==2 and all(x['priority_before']==1 and x['priority_after']==0 for x in live['mode_reset']),run+' mode change')
    summary['live'][run]=dict(steady=rot['steady'],sweep_distinct=rot['distinct_during_sweep'],identified=rot['commands_seen_exact'],
        colors=live['colors'],light=live['low_light'])
incomplete=report('confirm182')
require(incomplete['exit_code']==1 and incomplete['restoration_verified'] and 'Unexpected exposure' in incomplete['errors'][0],'AE interruption')
summary['runs']['confirm182']=dict(images=len(list((e/'confirm182').glob('*.jpg'))),exit_code=1,error=incomplete['errors'][0].splitlines()[0],restored=True)
require(set(report('light182')['passed_cases'])=={'light_manual','light_off','light_on','light_off_repeat'},'light repeat')
summary['light_retry']=events(report('light182'),'fps_window')
m,=read(e/'confirm182.metrics.json')
require(m['frames_sha_verified']==summary['runs']['confirm182']['images'],'scene SHA')
summary['extended']=dict(cases=report('confirm182')['passed_cases'],skipped=report('confirm182')['skipped'],
    geometry={k:v['status'] for k,v in m['geometry'].items()},comparison=m['comparison'])
pre,post=[read(e/('exclusive_'+phase+'.json')) for phase in ('before','after')]
for k in pre:
    if k not in ('time','temp','readings','ae_counts','wb_counts'):
        require(pre[k]==post[k],'restore '+k)
latest=read(e/'postsequence.json')
for k in pre:
    if k not in ('time','temp','readings','ae_counts','wb_counts'):
        require(pre[k]==latest[k],'sequence restore '+k)
summary['sequence_retry']=report('sequence182')['passed_cases']
summary['final']={k:v for k,v in latest.items() if k!='readings'}
summary['scope']='Evidence integrity only. Original Windows property page auto fields and ColorEnable did not pass. Single ED6325 and PC. No LED or VITA proof.'
print(json.dumps(summary,indent=2))

