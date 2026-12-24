"""仅执行 ELF。以虚拟镜头和合成条纹验证搜索、复测及失败回位，不访问实物。"""
# 模拟器把镜头读写函数换成内存里的档位。检查回位和判定顺序，固定焦距模组不能据此宣称可变焦。
from pathlib import Path
import runpy
env = runpy.run_path(str(Path(__file__).with_name("keys_elf.py")))
globals().update({k:v for k,v in env.items() if not k.startswith("__")})
desc,get,setter,pixels = 0x2d0000,0x2d1000,0x2d1100,0x500000
u.mem_map(pixels,0x400000)
assert run('camera_af_request') and (status()[1]>>9)&15==3
u.mem_write(desc,struct.pack("<H2xIIII",64,50000,100,get,setter))
moves=[]
def mock(machine,pc,size,name):
    if pc==get:
        write(rd(A0),34,'H')
        reg(A0,1)
    elif pc==setter:
        assert rd(A0)<=64
        moves.append(rd(A0))
        reg(A0,int(rd(A0)!=fail_at))
    else:
        reg(A0,desc)
    reg(PC,rd(RA))
for p in (address['board_liquid_lens'],get,setter):
    write(p,0x8067)
    u.hook_add(UC_HOOK_CODE,mock,user_data='lens',begin=p,end=p)

def put_frame(value):
    # 两列宽的黑绿条纹。越接近预定的光学位置，对比度越高。
    row=struct.pack("<4H",0,0,value<<5,value<<5)*480
    u.mem_write(pixels+1920*2*404,row*272)
    for _ in range(3):
        simulated_time_us[0] += 60000
        reg(SP,0x3f0000)
        reg(RA,done)
        for i,n in enumerate((pixels,1920*1080*2,simulated_time_us[0],0)):reg(A0+i,n)
        u.emu_start(address['camera_af_sample'],done,count=2000000)
        assert rd(PC)==done

for peak,fail_at,goal in [(21,-1,2),(0,-1,2),(64,-1,2),(None,-1,5),(18,8,4),(33,-2,4)]:
    moves.clear()
    assert run('camera_af_request')
    assert not run('camera_af_request')
    for i in range(40):
        run('camera_af_poll',1)
        if (status()[1]>>9)&15!=1: break
        if fail_at==-2:
            simulated_time_us[0]+=16000000
            continue
        val=0 if peak is None else max(0,18-abs(moves[-1]-peak))
        put_frame(val)
    assert (status()[1]>>9)&15==goal,(moves,status(),goal)
    assert moves[-1]==(peak if goal==2 else 34),(moves,peak)
    print("PASS simulated target",peak,"fault",fail_at,"state",goal,"end",moves[-1],"moves",len(moves))
print("Simulated driver only. Board driver remains unconfigured.")
