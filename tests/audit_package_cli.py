"""Read-only package audit; never launches package binaries or follows links."""
import argparse, hashlib, json, os, re, struct, sys
from pathlib import Path

def digest(p):
 h=hashlib.sha256()
 with p.open('rb') as f:
  for block in iter(lambda:f.read(1024*1024),b''): h.update(block)
 return h.hexdigest()

def pe_machine(p):
 with p.open('rb') as f:
  if f.read(2)!=b'MZ': return None
  f.seek(60); b=f.read(4)
  if len(b)!=4: return 'invalid'
  offset=struct.unpack('<I',b)[0]
  if offset>p.stat().st_size-6: return 'invalid'
  f.seek(offset)
  if f.read(4)!=b'PE\0\0': return 'invalid'
  return hex(struct.unpack('<H',f.read(2))[0])

def main():
 ap=argparse.ArgumentParser(); ap.add_argument('package',type=Path); ap.add_argument('--deps',type=Path,default=Path('deps')); args=ap.parse_args()
 root=Path(os.path.abspath(args.package)); errors=[]; expected={}
 def is_reparse(path):
  st=path.lstat()
  return path.is_symlink() or bool(getattr(st, 'st_file_attributes', 0) & 0x400)
 # Reject links in every component and throughout the package before opening files.
 for path in reversed((root, *root.parents)):
  if is_reparse(path): raise ValueError('reparse point in package path: '+str(path))
 def walk_error(exc): raise exc
 for base,dirs,files in os.walk(root,followlinks=False,onerror=walk_error):
  for name in dirs+files:
   path=Path(base)/name
   if is_reparse(path): raise ValueError('reparse point in package: '+str(path.relative_to(root)))
 dep_root=Path(os.path.abspath(args.deps))
 for path in reversed((dep_root, *dep_root.parents)):
  if is_reparse(path): raise ValueError('reparse point in dependency path: '+str(path))
 for sub in ('whisper','segmentation'):
  directory=dep_root/sub
  if is_reparse(directory): raise ValueError('reparse point in dependencies: '+str(directory))
  for path in directory.iterdir():
   if is_reparse(path): raise ValueError('reparse point in dependencies: '+str(path))
 manifest=root/'SHA256SUMS.txt'
 if not manifest.is_file(): raise ValueError('missing manifest')
 for i,line in enumerate(manifest.read_text(encoding='utf-8-sig').splitlines(),1):
  m=re.fullmatch(r'([a-fA-F0-9]{64})  (.+)',line)
  if not m: errors.append(f'manifest line {i} invalid'); continue
  name=m[2]; parts=name.split('/'); key=name.casefold()
  if any(x in ('','.','..') for x in parts) or '\\' in name or ':' in name or key in expected: errors.append(f'manifest line {i} unsafe or duplicate'); continue
  expected[key]=m[1].lower()
 seen=set(); pe={}; private=0
 values=[os.path.abspath('.'),os.environ.get('USERPROFILE','')]; patterns=[w.encode(enc) for v in values if v for w in {v,v.replace('\\','/')} for enc in ('utf-8','utf-16le')]
 for base,dirs,files in os.walk(root,followlinks=False,onerror=walk_error):
  for n in dirs+files:
   p=Path(base)/n
   if p.is_symlink() or p.stat(follow_symlinks=False).st_file_attributes & 0x400: errors.append('reparse point: '+str(p.relative_to(root)))
  dirs[:]=[n for n in dirs if not ((Path(base)/n).is_symlink() or (Path(base)/n).stat(follow_symlinks=False).st_file_attributes & 0x400)]
  for n in files:
   p=Path(base)/n
   if p.is_symlink() or p.stat(follow_symlinks=False).st_file_attributes & 0x400: continue
   name=p.relative_to(root).as_posix(); key=name.casefold()
   if key=='sha256sums.txt': continue
   seen.add(key)
   if key not in expected: errors.append('extra: '+name)
   elif digest(p)!=expected[key]: errors.append('hash mismatch: '+name)
   machine=pe_machine(p)
   if p.suffix.lower() in ('.exe','.dll') and machine is None: errors.append('not PE: '+name)
   if machine is not None:
    pe[machine]=pe.get(machine,0)+1
    if machine!='0x8664': errors.append('non-x64 or invalid PE: '+name)
   with p.open('rb') as f:
    tail=b''; found=False
    while True:
     block=f.read(1024*1024)
     if not block: break
     data=tail+block
     if any(q.lower() in data.lower() for q in patterns): found=True; break
     tail=data[-max(map(len,patterns),default=1):]
    if found: private+=1; errors.append('private path in: '+name)
 for name in sorted(set(expected)-seen): errors.append('missing: '+name)
 deps=['whisper/whisper-cli.exe','whisper/whisper-cli-avx2.exe','whisper/ggml-small-q5_1.bin','segmentation/onnxruntime.dll','segmentation/human_segmentation_pphumanseg_2023mar.onnx']
 matches={}
 for name in deps:
  dst=root/name; src=dep_root/name
  if not dst.is_file() or not src.is_file(): errors.append('missing dependency: '+name); matches[name]=False
  else:
   matches[name]=digest(dst)==digest(src)
   if not matches[name]: errors.append('dependency mismatch: '+name)
 for sub in ('whisper','segmentation'):
  src=dep_root/sub
  for lic in src.glob('LICENSE-*.txt'):
   dst=root/sub/lic.name
   if not dst.is_file() or digest(dst)!=digest(lic): errors.append('license missing or mismatch: '+sub+'/'+lic.name)
 result={'manifest_sha256':digest(manifest),'manifest_entries':len(expected),'files':len(seen),'pe_machines':pe,'private_path_files':private,'dependency_matches':matches,'errors':errors}
 print(json.dumps(result,ensure_ascii=False,indent=2)); return 1 if errors else 0
if __name__=='__main__': sys.exit(main())
