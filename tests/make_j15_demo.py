"""将两版 ELF 实测的离线记录和调图台打包为单个可离线打开的文件。"""
import sys,json,base64
from pathlib import Path
h=Path(sys.argv[1]).resolve()
dest=Path(sys.argv[2]).resolve()
dest.mkdir(exist_ok=True,parents=True)
cases=json.loads((h/'roundtrip.json').read_bytes())
assert len(cases)==15 and sum(c['accepted'] for c in cases)==3
for i,c in enumerate(cases):
    assert c['accepted'] or c['host'].startswith('STOP')
    if c['accepted']:assert c['before']==c['trial'] and c['written']==c['readback']
iq=(h/'v11/SC2336_IQ3.html').read_text(encoding='utf8').replace('AMCap IQ3','J15 · IQ3')
def enc(b): return base64.b64encode(b).decode()
page=Path(__file__).with_name('j15_demo.template.html').read_text(encoding='utf8')
page=page.replace('__TRACE__',json.dumps(cases,separators=(',',':'))).replace('__IQ__',enc(iq.encode()))
page=page.replace('__PIC__',enc((h/'v11/synthetic.jpg').read_bytes())).replace('__SIZE__',str(cases[0]['written']))
(dest/'00_J15单口升级与九项调参.html').write_text(page,encoding='utf8')
print('Single-file playback + tuning ready',len(page))
