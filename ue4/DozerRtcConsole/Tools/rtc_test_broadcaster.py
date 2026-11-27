# -*- coding: utf-8 -*-
# 测试广播端：开房间，发布已知彩条（BT.601 limited-range I420），用于判定接收端像素字节序。
import ctypes, os, time, json, sys
from ctypes import c_int, c_size_t, c_uint, c_void_p, c_char_p, CFUNCTYPE, POINTER, Structure, byref

BASE = r"G:\Code\remote-control-ros\ue4\DozerRtcConsole\Source\DozerRtcConsole\ThirdParty\VTSRTC\lib"
h = os.add_dll_directory(BASE)
dll = ctypes.CDLL(os.path.join(BASE, "vtsrtc.dll"))
ROOM = sys.argv[1] if len(sys.argv) > 1 else "uetest"

class YUV(Structure):
    _fields_ = [("width", c_size_t), ("height", c_size_t), ("stride_Y", c_size_t),
                ("stride_U", c_size_t), ("stride_V", c_size_t), ("buffer", c_void_p), ("sz_buffer", c_size_t)]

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

st={"logined":False}
def cr(o,r): print("ROOM",o,r,flush=True)
def cp(s,x):
    print("P2P",s,x,flush=True)
def cd(s,l,x):
    lbl=l.decode() if l else ""
    if x==1 and lbl=="device.identity.v1":
        dll.RtcSendData.restype=c_int; dll.RtcSendData.argtypes=[c_uint,c_char_p,c_char_p,c_size_t]
        print("SEND identity",s,dll.RtcSendData(s,b"device.identity.v1",b"car_1",5),flush=True)
def cs(x):
    print("SERVER",x,flush=True)
    if x==2: st["logined"]=True
def cm(*a): pass
def ca(*a): pass
def cv(*a): pass
def cn(*a): pass
_r=ROOMCB(cr);_p=P2P(cp);_d=DC(cd);_s=SRV(cs);_m=MSG(cm);_a=AUDF(ca);_v=VIDF(cv);_n=NETS(cn)
cfg=os.path.join(os.environ.get("TEMP","."),"vtsrtc_bcaster.cfg")
open(cfg,"w").write(json.dumps({"api_server":"120.55.189.142:9090","signaling_server":"120.55.189.142:9090/signaling","LAN":False,"ice_servers":[{"urls":["stun:120.55.189.142:3478"]},{"urls":["turn:120.55.189.142:3478"],"username":"zjlab","credential":"zjlabpw"}],"resolution_limit":[{"stereo":[1280,720]}],"vision_processing":{"downscale":1},"netstats_report":True,"use_codec_pool":False,"use_NVENC":True,"use_NVDEC":False,"ping_timeout":2000,"pong_timeout":4000,"reconnect_interval":2500}))
p=P(); p.config_filepath=cfg.encode()
p.room_handler=ctypes.cast(_r,c_void_p); p.P2P_state_handler=ctypes.cast(_p,c_void_p)
p.datachannel_state_handler=ctypes.cast(_d,c_void_p); p.serverconnection_state_handler=ctypes.cast(_s,c_void_p)
p.recv_msg_handler=ctypes.cast(_m,c_void_p); p.recv_audioframe_handler=ctypes.cast(_a,c_void_p)
p.recv_frame_handler=ctypes.cast(_v,c_void_p); p.channel_network_stats_handler=ctypes.cast(_n,c_void_p)
dll.RtcInitAgentV2.restype=c_int; dll.RtcInitAgentV2.argtypes=[POINTER(P)]
print("RtcInitAgentV2 ->", dll.RtcInitAgentV2(byref(p)), flush=True)
t0=time.time()
while not st["logined"] and time.time()-t0<10: time.sleep(0.1)
dll.RtcOpenRoom.restype=c_int; dll.RtcOpenRoom.argtypes=[c_char_p,c_int,ctypes.c_bool]
print("RtcOpenRoom ->", dll.RtcOpenRoom(ROOM.encode(),0,True), flush=True)
dll.RtcAddExternalVideoSource.restype=c_int; dll.RtcAddExternalVideoSource.argtypes=[c_char_p,c_int]
print("RtcAddExternalVideoSource ->", dll.RtcAddExternalVideoSource(b"stereo",3), flush=True)

W,H=640,360; cw,ch=W//2,H//2
# 8 条纯色彩条（BT.601 limited range）
BARS=[(235,235,235),(235,235,16),(16,235,235),(16,235,16),(235,16,235),(235,16,16),(16,16,235),(16,16,16)]
def yuv(r,g,b):
    y=16+(65.481*r+128.553*g+24.966*b)/255.0
    u=128+(-37.797*r-74.203*g+112.0*b)/255.0
    v=128+(112.0*r-93.786*g-18.214*b)/255.0
    return int(max(0,min(255,round(y)))),int(max(0,min(255,round(u)))),int(max(0,min(255,round(v))))
Yc=[0]*W; Uc=[0]*W; Vc=[0]*W
for x in range(W):
    bar=min(7,x*8//W); r,g,b=BARS[bar]; Yc[x],Uc[x],Vc[x]=yuv(r,g,b)
ybuf=bytearray(W*H)
for y in range(H):
    row=y*W
    ybuf[row:row+W]=bytes(Yc)
ubuf=bytearray(cw*ch); vbuf=bytearray(cw*ch)
for yy in range(ch):
    for xx in range(cw):
        x=xx*2; ubuf[yy*cw+xx]=Uc[x]; vbuf[yy*cw+xx]=Vc[x]
frame_buf=bytearray(bytes(ybuf)+bytes(ubuf)+bytes(vbuf))
dll.RtcSendFrame.restype=c_int; dll.RtcSendFrame.argtypes=[c_char_p,POINTER(YUV)]
# 另存本地参考 PNG（用同一 I420 自己转 RGB），便于对照
try:
    from PIL import Image; import numpy as np
    Y=np.frombuffer(bytes(ybuf),np.uint8).reshape(H,W).astype(np.float32)
    U=np.frombuffer(bytes(ubuf),np.uint8).reshape(ch,cw).astype(np.float32)
    V=np.frombuffer(bytes(vbuf),np.uint8).reshape(ch,cw).astype(np.float32)
    U2=np.repeat(np.repeat(U,2,0),2,1); V2=np.repeat(np.repeat(V,2,0),2,1)
    R=1.164*(Y-16)+1.596*(V2-128); G=1.164*(Y-16)-0.392*(U2-128)-0.813*(V2-128); B=1.164*(Y-16)+2.017*(U2-128)
    Image.fromarray(np.stack([R,G,B],-1).clip(0,255).astype(np.uint8)).save(os.path.join(os.environ.get("TEMP","."),"broadcaster_ref.png"))
    print("wrote broadcaster_ref.png",flush=True)
except Exception as e: print("ref err",e,flush=True)

t0=time.time(); n=0; keep=True
while time.time()-t0<40:
    cbuf=(ctypes.c_ubyte*len(frame_buf)).from_buffer(frame_buf)
    yuvf=YUV(W,H,W,cw,cw,ctypes.cast(cbuf,c_void_p),len(frame_buf))
    r=dll.RtcSendFrame(b"stereo",byref(yuvf)); n+=1
    if n%20==0: print("sent",n,"code",r,flush=True)
    time.sleep(0.1)
print("done frames",n,flush=True)
dll.RtcDestoryAgent.restype=None; dll.RtcDestoryAgent()
