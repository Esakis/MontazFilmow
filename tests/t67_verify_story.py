import json, math, subprocess, sys
from pathlib import Path
import numpy as np

ffmpeg, ffprobe, burn, srtmovie = sys.argv[1:]

def run(cmd):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    if p.returncode:
        raise RuntimeError(f'command failed {p.returncode}: {p.stderr.decode(errors="replace")}')
    return p.stdout

def verify(movie, has_burn):
    print(f'file={movie} burn={has_burn}',flush=True)
    doc=json.loads(run([ffprobe,'-v','error','-count_frames','-show_streams','-of','json',movie]))
    video=[x for x in doc['streams'] if x['codec_type']=='video']; audio=[x for x in doc['streams'] if x['codec_type']=='audio']
    assert len(video)==len(audio)==1 and video[0]['codec_name']=='h264' and int(video[0]['nb_read_frames'])==360
    assert video[0]['width']==640 and video[0]['height']==360 and video[0]['avg_frame_rate']=='30/1'
    assert audio[0]['codec_name']=='aac' and int(audio[0]['sample_rate'])==48000 and audio[0]['channels']==2
    for s in (video[0],audio[0]): assert abs(float(s['duration'])-12)<=1/30+1e-6 and abs(float(s['start_time']))<=1/30+1e-6
    pts=run([ffprobe,'-v','error','-select_streams','v:0','-show_entries','frame=best_effort_timestamp_time','-of','json',movie])
    timestamps=[float(x['best_effort_timestamp_time']) for x in json.loads(pts)['frames']]
    assert len(timestamps)==360 and all(abs(t-i/30)<0.0001 for i,t in enumerate(timestamps))
    cmd=[ffmpeg,'-v','error','-xerror','-nostdin','-i',movie,'-map','0:v:0','-f','rawvideo','-pix_fmt','rgb24','-']
    proc=subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    frame_bytes=640*360*3; min_text=10**9; max_plain=0
    try:
        for i in range(360):
            buf=bytearray()
            while len(buf)<frame_bytes:
                chunk=proc.stdout.read(frame_bytes-len(buf))
                if not chunk: break
                buf.extend(chunk)
            if len(buf)!=frame_bytes: raise ValueError(f'frame {i} short={len(buf)}')
            image=np.frombuffer(buf,np.uint8).reshape((360,640,3)); pixel=image[100,320].astype(np.int16)
            if i<60: assert pixel[0]>160 and pixel[1]<90 and pixel[2]<90,(i,pixel)
            else: assert min(pixel)>10 and max(pixel)-min(pixel)<=5,(i,pixel)
            changed=int(np.count_nonzero(np.abs(image.astype(np.int16)-pixel).sum(axis=2)>90))
            if has_burn and 30<=i<90:
                min_text=min(min_text,changed); assert changed>=40,(i,changed)
            else:
                max_plain=max(max_plain,changed); assert changed<40,(i,changed)
        assert proc.stdout.read(1)==b''
        stderr=proc.stderr.read(); code=proc.wait(); assert code==0,(code,stderr)
    finally:
        if proc.poll() is None: proc.kill();proc.wait()
    pcm=np.frombuffer(run([ffmpeg,'-v','error','-xerror','-nostdin','-i',movie,'-map','0:a:0','-ac','2','-ar','48000','-c:a','pcm_f32le','-f','f32le','-']),dtype='<f4').reshape((-1,2))
    assert abs(len(pcm)-576000)<=1600 and np.isfinite(pcm).all()
    def amplitude(t,ch,hz):
        n=9600; first=int(t*48000)-n//2; samples=pcm[first:first+n,ch].astype(np.float64)
        phase=2*np.pi*hz*np.arange(n)/48000
        return float(2*abs(np.dot(samples,np.exp(-1j*phase)))/n)
    for ch in range(2):
        for t in (0.5,3.5,4.5):
            a,b,c=(amplitude(t,ch,hz) for hz in (220,440,880))
            assert a>.003 and (b>.01 and c<b*.2 if t==.5 else c>.01 and (b<c*.2 if t==3.5 else b>.003)),(t,ch,a,b,c)
        before,end=amplitude(10.5,ch,220),amplitude(11.8,ch,220)
        o1,o2=amplitude(10.5,ch,880),amplitude(11.8,ch,880)
        assert before>.003 and end<before*.5 and o1>.01 and o1*.7<o2<o1*1.3
    print(f'PASS frames=360 pts=360 PCM={len(pcm)} min_caption_pixels={min_text if has_burn else 0} max_plain_pixels={max_plain}',flush=True)

verify(burn,True)
verify(srtmovie,False)
text=Path(srtmovie).with_suffix('.srt').read_text(encoding='utf-8-sig').replace('\r\n','\n').strip()
assert text=='1\n00:00:01,000 --> 00:00:03,000\nZażółć gęślą jaźń',repr(text)
print('PASS SRT exact text and 1-3 s',flush=True)
