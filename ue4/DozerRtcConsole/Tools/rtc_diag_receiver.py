# -*- coding: utf-8 -*-
# 诊断接收端：抓一帧回调原始数据，自动判定哪个字节是 alpha，并按两种颜色顺序各出一张 PNG。
import ctypes, os, time, json, tempfile, sys
from ctypes import c_int, c_size_t, c_uint, c_void_p, c_char_p, CFUNCTYPE, POINTER, Structure, byref

BASE = r"G:\Code\remote-control-ros\ue4\DozerRtcConsole\Source\DozerRtcConsole\ThirdParty\VTSRTC\lib"
h = os.add_dll_directory(BASE)
dll = ctypes.CDLL(os.path.join(BASE, "vtsrtc.dll"))
ROOM = sys.argv[1] if len(sys.argv) > 1 else "uetest"
OUTDIR = sys.argv[2] if len(sys.argv) > 2 else tempfile.gettempdir()

class P(Structure):
    _fields_=[("config_filepath",c_char_p),("room_handler",c_void_p),("P2P_state_handler",c_void_p),
      ("datachannel_state_handler",c_void_p),("serverconnection_state_handler",c_void_p),
      ("SRS_state_handler",c_void_p),("SRS_response_handler",c_void_p),("recv_msg_handler",c_void_p),
      ("recv_audioframe_handler",c_void_p),("recv_frame_handler",c_void_p),("channel_network_stats_handler",c_void_p)]
ROOMCB=CFUNCTYPE(None,c_int,c_char_p); P2P=CFUNCTYPE(None,c_uint,c_int); DC=CFUNCTYPE(None,c_uint,c_char_p,c_int)
SRV=CFUNCTYPE(None,c_int); MSG=CFUNCTYPE(None,c_uint,c_char_p,c_char_p,c_size_t)
AUDF=CFUNCTYPE(None,c_uint,c_char_p,c_int,c_size_t,c_size_t,c_size_t,c_size_t,c_void_p,c_size_t)
VIDF=CFUNCTYPE(None,c_uint,c_char_p,c_int,c_size_t,c_size_t,c_size_t,c_void_p,c_size_t)
NETS=CFUNCTYPE(None,c_uint,c_void_p)
st={"joined":False,"frame":None,"count":0}
def cr(o,r): print("ROOM",o,r,flush=True)
def cp(s,x): print("P2P",s,x,flush=True)
def cd(s,l,x): print("DC",s,l,x,flush=True)
def cs(x):
    print("SERVER",x,flush=True)
    if x==2 and not st["joined"]:
        st["joined"]=True
        dll.RtcJoinRoom.restype=c_int; dll.RtcJoinRoom.argtypes=[c_char_p]
        print("RtcJoinRoom ->", dll.RtcJoinRoom(ROOM.encode()), flush=True)
def cm(*a): pass
def ca(*a): pass
def cv(sid,src,mt,w,hh,dim,data,sz):
    st["count"]+=1
    if st["frame"] is None and data and sz:
        b=ctypes.string_at(data,sz); st["frame"]=(int(w),int(hh),int(dim),b); print("GOT FRAME",w,hh,dim,sz,flush=True)
def cn(*a): pass
_r=ROOMCB(cr);_p=P2P(cp);_d=DC(cd);_s=SRV(cs);_m=MSG(cm);_a=AUDF(ca);_v=VIDF(cv);_n=NETS(cn)
cfg=os.path.join(OUTDIR,"vtsrtc_diag.cfg")
open(cfg,"w").write(json.dumps({"api_server":"120.55.189.142:9090","signaling_server":"120.55.189.142:9090/signaling","LAN":False,"ice_servers":[{"urls":["stun:120.55.189.142:3478"]},{"urls":["turn:120.55.189.142:3478"],"username":"zjlab","credential":"zjlabpw"}],"resolution_limit":[{"stereo":[1280,720]}],"vision_processing":{"downscale":1},"netstats_report":True,"use_codec_pool":False,"use_NVENC":False,"use_NVDEC":True,"ping_timeout":2000,"pong_timeout":4000,"reconnect_interval":2500}))
p=P(); p.config_filepath=cfg.encode()
p.room_handler=ctypes.cast(_r,c_void_p); p.P2P_state_handler=ctypes.cast(_p,c_void_p)
p.datachannel_state_handler=ctypes.cast(_d,c_void_p); p.serverconnection_state_handler=ctypes.cast(_s,c_void_p)
p.recv_msg_handler=ctypes.cast(_m,c_void_p); p.recv_audioframe_handler=ctypes.cast(_a,c_void_p)
p.recv_frame_handler=ctypes.cast(_v,c_void_p); p.channel_network_stats_handler=ctypes.cast(_n,c_void_p)
dll.RtcInitAgentV2.restype=c_int; dll.RtcInitAgentV2.argtypes=[POINTER(P)]
print("RtcInitAgentV2 ->", dll.RtcInitAgentV2(byref(p)), flush=True)
t0=time.time()
while time.time()-t0<20 and st["frame"] is None: time.sleep(0.2)
if st["frame"] is None:
    print("NO FRAME count=",st["count"],flush=True); sys.exit(2)
w,hh,dim,b=st["frame"]
open(os.path.join(OUTDIR,"frame_raw.bin"),"wb").write(b)
print("saved frame_raw.bin size=%d expectBGRA=%d"%(len(b),w*hh*4),flush=True)
print("first 24 bytes:", b[:24].hex(), flush=True)
from PIL import Image
import numpy as np
a=np.frombuffer(bytes(b[:w*hh*4]),dtype=np.uint8).reshape(-1,4).astype(np.int32)
means=a.mean(0); stds=a.std(0)
print("channel means=",np.round(means,1).tolist(),"stds=",np.round(stds,1).tolist(),flush=True)
alpha_idx=int(np.argmin(stds))
rest=[i for i in range(4) if i!=alpha_idx]
print("alpha_idx=",alpha_idx,"value~",round(float(means[alpha_idx]),1),"rest=",rest,flush=True)
for name,perm in [("as_is",rest),("rev",rest[::-1])]:
    img=a[:,perm].reshape(hh,w,3).clip(0,255).astype(np.uint8)
    Image.fromarray(img,"RGB").save(os.path.join(OUTDIR,"frame_perm_%s.png"%name))
    print("wrote frame_perm_%s.png order=%s"%(name,perm),flush=True)
# 也存标准 BGRA(alpha 最后) 对照
Image.frombytes("RGBA",(w,hh),bytes(b[:w*hh*4]),"raw","BGRA").convert("RGB").save(os.path.join(OUTDIR,"frame_naive_bgra.png"))
print("wrote frame_naive_bgra.png",flush=True)
dll.RtcDestoryAgent.restype=None; dll.RtcDestoryAgent()
print("done",flush=True)
