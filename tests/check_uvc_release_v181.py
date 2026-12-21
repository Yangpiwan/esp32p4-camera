"""只核对本次交付的应用、设备身份、参数恢复与压缩帧日志。不会打开设备。"""
from pathlib import Path
import hashlib
import json
import sys

root=Path(__file__).resolve().parents[1]
base=Path(sys.argv[1])
e=base/'v181'
def read(f):
    return json.loads(f.read_bytes())
def sha(f):
    return hashlib.sha256(f.read_bytes()).hexdigest()
def require(value,label):
    if not value: raise ValueError(label)
def report(name):
    return read(e/name/'report.json')

app=e/'dental/function_ev_sc2336.bin'
firmware=app.read_bytes()
identity=firmware[176:208].hex()
require(sha(root/'flash_bin/function_ev_sc2336.bin')==sha(app)==sha(root/'sdk/bin/01_Firmware/11_220D_UVC_v1.8.1.bin'),'release bin')
require(sha(e/'dental/function_ev_sc2336.elf')==identity,'ELF')
after=(e/'board_final.txt').read_text(encoding='utf-8-sig').lower()
require(identity in after and 'speed=3 version=sc2336-j15-v1.8.1-dental state=0' in after,'running image')
before=read(base/'amcap_original.json')
require(len(before)==2 and {k['Path']:k['Hash'] for k in before}=={k['Path']:k['Hash'] for k in read(e/'amcap_unchanged.json')},'AMCAP changed')
require(sha(root/'sdk/uvc/SC2336.Uvc.dll')==sha(e/'library/SC2336.Uvc.dll')==sha(base/'v177/tools/sdk/SC2336.Uvc.dll'),'library identity')
require({r['InfName'] for r in read(e/'driver.json') if r['DriverProviderName']=='Microsoft'}=={'usbvideo.inf','winusb.inf'},'drivers')
summary=dict(app=sha(app),elf=identity,library=sha(root/'sdk/uvc/SC2336.Uvc.dll'),runs={})
for name in ('meter','trial','soak','confirm181','zoom175','repeat181'):
    r=report(name)
    require(r['exit_code']==0 and r['restoration_verified'] and r['reception']['session_rejected']==0,name)
    if name not in ('confirm181','zoom175'): require(29<=r['reception']['mean_rx_fps']<=31,name+' stream')
    count=0
    for ev in r['events']:
        event=ev['action']
        d=ev['data']
        if event=='original_mjpeg':
            path=e/name/d['file']
            require(path.parent==e/name and path.stat().st_size==d['bytes'] and sha(path)==d['sha256'].lower(),str(path))
            count+=1
        if event.endswith('_state') and d['exposure']['flags']==1:
            require(0<=d['gain']['value']<=128,event+' automatic gain')
    require(count==len(list((e/name).glob('*.jpg'))) and count>0,name+' samples')
    summary['runs'][name]=dict(images=count,received=r['reception']['received'],fps=r['reception']['mean_rx_fps'])
expected=set('brightness contrast saturation sharpness hue gamma wb exposure gain backlight wb_auto exposure_auto backlight_auto powerline_frequency'.split())
require(set(report('trial')['passed_cases'])==expected,'14 DirectShow cases')
m=[ev['data']['value'] for ev in report('meter')['events'] if ev['action']=='frequency_set']
require(m[:12]==[2,0,1]*4,'frequency cycles')
soak,=[ev['data'] for ev in report('soak')['events'] if ev['action']=='soak']
require(soak['seconds']>=60 and 29<=soak['fps']<=31 and not soak['rejected'],'soak')
summary['soak']=soak
for k in ('sdk_read','sdk_rgb','sdk_camera','sdk_standard','xu_final'):
    r=report(k)
    require(r['exit_code']==0 and r['verified'] and (k in ('sdk_read','xu_final') or r['restore_verified']),k)
mf=report('mf')
require(mf['exit_code']==0 and mf['brightness_verified'] and mf['restore_verified'],'MF')
require(any(d['action']=='xu_temperature' and d['valid'] for d in mf['events']),'MF XU')
xu=next(d['data'] for d in report('xu_final')['events'] if d['action']=='initial_xu')
require(xu['temperature_status']=='Valid' and xu['profile_bits']&88==64 and xu['rgb']==[50]*3,'temperature or saved profile')
summary['extension']=xu
vts=read(e/'vts/vts_sensor_test.json')
require(vts['passed']==153 and not vts['failed'] and vts['sha256']['camera_vts.inc']==sha(root/'main/camera_vts.inc'),'VTS replay')
r=report('confirm181')
require(not r['skipped'] and len(r['passed_cases'])==23,'mandatory scene tests')
metrics,=read(e/'confirm181.metrics.json')
require(metrics['frames_sha_verified']==summary['runs']['confirm181']['images'],'scene sample count')
groups=metrics['groups']
g52=metrics['sharpness']['sharpness_52']['detail']
g255=metrics['sharpness']['sharpness_255']['detail']
# 同一场景、相同曝光和增益，比较共同边缘区域，不把画面整体噪声当作清晰度。
require(min(g255['edge_per_frame'])>max(g52['edge_per_frame']),'no measurable edge separation')
summary['sharpness_52_to_255']={k:[d[k] for d in (g52,g255)] for k in
    ('projected_edge_mean','flat_temporal_noise_highpass')}
summary['grid_diagnostic_only']={k:[groups[k][j] for j in ('span96','cluster48','p99_local','flat_pct')]
    for k in ('sharpness_52','sharpness_255')}
require(groups['saturation_0']['chroma']<groups['saturation_128']['chroma']/4,'saturation')
for key,ctrl,start in [('wb','wb',3100),('exposure','exposure',-10)]:
    a,b=[groups[key+suffix]['controls'][ctrl] for suffix in ('_manual','_auto')]
    require(a==dict(flags=2,value=start) and b['flags']==1 and b['value']!=start,key)
require(groups['wb_auto']['chroma']<groups['wb_manual']['chroma'] and
        groups['exposure_auto']['mean_y']>groups['exposure_manual']['mean_y'],'auto image response')
require(groups['ae_gain_before']['controls']['exposure']['flags']==1 and
        groups['ae_gain_after']['controls']['exposure']['flags']==2 and
        groups['ae_gain_after']['controls']['gain']['value']==96 and
        (groups['ae_gain_after']['mean_y']-groups['ae_gain_before']['mean_y'])*
        (96-groups['ae_gain_before']['controls']['gain']['value'])>0,'manual gain')
# 两个端点同为倒立，画面应匹配等价的几何预测，回读仍须保留符号。
geometry=metrics['geometry']
expected={f'zoom_{z}' for z in range(0,201,25)}|{f'portrait_{z}' for z in range(0,201,25) if z!=100}
expected.update('pan_minus10 pan_plus10 tilt_minus10 tilt_plus10 roll_0 roll_180 roll_minus180 roll_90 roll_minus90 pan_autozoom'.split())
require(expected==set(geometry),'PTZ coverage')
for key,d in geometry.items():
    require(d['best']==d['expected'] and d['expected_corr']>.90 and d['active_corr']>.80 and
            d['status'] in ('consistent','reference') and d['bars']['status'] in ('consistent','full_frame'),'PTZ '+key)
summary['ptz_corr']={k:d['expected_corr'] for k,d in geometry.items()}
fps={d['name']:d for d in metrics['fps']}
require(expected<=set(fps) and not any(d['rejected'] for d in fps.values()),'PTZ windows')
for name in ('light_off','light_off_repeat','light_manual'):
    require(fps[name]['enforced'] and fps[name]['within_1fps'],name)
for name in ('light_on','light_before_manual'):
    # 本次未遮镜。优先级 1 允许长快门，现场亮度足够时可以保持 30 fps。
    require(fps[name]['priority']==1 and min(abs(fps[name]['fps']-n) for n in (15,30))<=1,name)
summary['fps']={k:d['fps'] for k,d in fps.items()}
summary['ptz_under_29fps']=[k for k,v in fps.items() if v['kind']=='ptz' and v['fps']<29]
trial=report('scene181')
require(trial['restoration_verified'] and trial['reception']['session_rejected']==1,'initial failure log')
summary['first_run']=dict(received=trial['reception']['received'],rejected=1,errors=trial['errors'])
window,=[ev['data'] for ev in report('zoom175')['events'] if ev['action']=='fps_window']
require(window['name']=='zoom_175_soak' and window['seconds']>=60 and window['rejected']==0 and window['received']>0,'zoom175 repeat')
summary['zoom175_repeat']=window
levels=[groups['backlight_'+str(i)]['mean_y'] for i in range(5)]
require(all(x<y for x,y in zip(levels,levels[1:])),'BLC sweep')
summary['backlight']=levels+[groups['backlight_0_repeat']['mean_y']]
summary['backlight_comparison']=metrics['comparison']['backlight']['status']
summary['sharpness']={}
for name in ('scene181','confirm181','repeat181'):
    m,=read(e/(name+'.metrics.json'))
    require(m['frames_sha_verified']==len(list((e/name).glob('*.jpg'))) and m['comparison']['sharpness']['status']=='comparable',name)
    keys=['sharpness_'+v for v in ('0','52','128','192','255','52_repeat')]
    detail=[m['sharpness'][k]['detail'] for k in keys]
    values=[d['projected_edge_mean'] for d in detail]
    require(values[4]>1.25*values[0] and values[4]>1.10*values[1],'edge separation '+name)
    # 同像素投影受画面移动影响。保留原始统计，发生位移的一组须另有独立固定场景复测。
    if name=='confirm181':
        drift=read(e/'drift.json')
        require(max(abs(d['dx']) for d in drift.values())>=3,'motion evidence')
        summary['moving_repeat']=dict(run=name,drift=drift,check='independent repeat181')
    else:
        require(abs(values[-1]/values[1]-1)<.05,'repeat '+name)
    require(max(detail[0]['edge_per_frame'])<min(detail[1]['edge_per_frame']) and
            max(detail[1]['edge_per_frame'])<min(detail[4]['edge_per_frame']),'edge overlap '+name)
    summary['sharpness'][name]=dict(order=keys,edges=values,noise=[d['flat_temporal_noise_highpass'] for d in detail],
        p99=[m['groups'][k]['p99_local'] for k in keys],brightness=[m['groups'][k]['mean_y'] for k in keys])
pages=report('page_apply')
require(pages['exit_code']==0 and pages['restoration_verified'] and not pages['errors'],'native property page')
samples={(ev['data']['control'],ev['data']['phase']):ev['data'] for ev in pages['events'] if ev['action']=='sample'}
for ctrl,steps in [('Sharpness',[0,52,128,192,255]),('Roll',range(-180,181,90)),('Zoom',range(0,201,25))]:
    for step in steps:
        s=samples[ctrl,'drag_'+str(step)]
        require(s['iam_value']==step and s['display_matches_get'] and s['mode_and_target_ok'],ctrl+str(step))
summary['system_pages']={}
for ctrl,key,prop,start in [('WhiteBalance','wb_10000','wb',10000),('Exposure','exposure_minus8','exposure',-8)]:
    g0,g1=[groups[key+suffix] for suffix in ('_manual','_auto')]
    require(g0['controls'][prop]==dict(value=start,flags=2) and g1['controls'][prop]['flags']==1 and g1['controls'][prop]['value']!=start,key)
    a,b=[samples[ctrl,phase] for phase in ('applied_plus_1s','reopened')]
    require(a['iam_flags']==b['iam_flags']==1 and a['iam_value']!=start and b['display_matches_get'],ctrl)
    summary['system_pages'][ctrl]=dict(manual=start,open_display=a['display'],live=a['iam_value'],
        refreshed_while_open=a['display_matches_get'],reopened=b['display'],reopened_live=b['iam_value'])
geo=read(e/'ptz/ptz_geometry_test.json')
require(geo['cases']==19845 and geo['sha256']['camera_ptz.c']==sha(root/'main/camera_ptz.c'),'geometry fixture')
summary['scope']='Single PC. In-process Windows property pages and actual UVC stream. Open automatic fields remain stale until page reopens. No AMCAP changes or automation. No optical focus, iris, LED gray card or VITA proof.'
print(json.dumps(summary,indent=2))
