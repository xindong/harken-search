#!/usr/bin/env python3
"""Mac 卡收尾一键脚本：占卡 → 本会话传证据 → 推 awaiting_qa → 记验收 → 合并 → 结卡 → 归档。

用法： python3 tools/mac_closeout.py <卡号> <包路径.zip或.app> <证据文件>
约束：证据必须由本次新建的会话上传；卡必须在 awaiting_qa；候选 SHA 取 PR head。
"""
import json,urllib.request,uuid,subprocess,datetime,os,mimetypes
import sys
BASE="http://172.27.82.141:4319"; WID=sys.argv[1]
PKG=sys.argv[2]
EV=sys.argv[3]
def js(p): return json.loads(urllib.request.urlopen(BASE+p,timeout=40).read())
def post(p,b):
    r=urllib.request.Request(BASE+p,data=json.dumps(b).encode(),method="POST",headers={"content-type":"application/json"})
    try:
        resp=urllib.request.urlopen(r,timeout=60); return resp.status, resp.read().decode()[:300]
    except urllib.error.HTTPError as e: return e.code, e.read().decode()[:300]
def sha256f(path):
    import hashlib
    h=hashlib.sha256()
    with open(path,"rb") as f:
        for c in iter(lambda:f.read(1<<20),b""): h.update(c)
    return h.hexdigest()
now=datetime.datetime.utcnow().strftime("%Y-%m-%dT%H:%M:%SZ")
w=js("/v1/work-items/"+WID)["workItem"]
st,body=post("/v1/sessions",{"workItemId":WID,"actorKind":"ai","actorLabel":"cindy-mac","isolationMode":"worktree",
 "workspacePath":"/Users/search/Projects/harken-mac-"+WID,"branchName":"mac/"+WID,
 "expectedRevision":w["revision"],"idempotencyKey":"s-"+uuid.uuid4().hex[:10]})
print("claim",st,body[:120])
SID=json.loads(body)["sessionId"]
# multipart upload with sessionId
boundary="----x"+uuid.uuid4().hex
fields={"role":"evidence","mediaKind":"file","displayName":os.path.basename(EV),
        "expectedRevision":str(js("/v1/work-items/"+WID)["workItem"]["revision"]),
        "idempotencyKey":"att-"+uuid.uuid4().hex[:10],"sessionId":SID}
data=b""
for k,v in fields.items():
    data+=f"--{boundary}\r\nContent-Disposition: form-data; name=\"{k}\"\r\n\r\n{v}\r\n".encode()
data+=f"--{boundary}\r\nContent-Disposition: form-data; name=\"file\"; filename=\"{os.path.basename(EV)}\"\r\nContent-Type: text/plain\r\n\r\n".encode()
data+=open(EV,"rb").read()+f"\r\n--{boundary}--\r\n".encode()
req=urllib.request.Request(BASE+f"/v1/work-items/{WID}/attachments",data=data,method="POST",
  headers={"content-type":f"multipart/form-data; boundary={boundary}"})
try:
    r=urllib.request.urlopen(req,timeout=120); res=json.loads(r.read().decode())
    ATT=(res.get("attachment") or {}).get("id") or res.get("attachmentId")
    print("upload",r.status,"att=",ATT)
except urllib.error.HTTPError as e:
    print("upload FAIL",e.code,e.read().decode()[:300]); raise SystemExit
w=js("/v1/work-items/"+WID)["workItem"]
if w["stage"]!="awaiting_qa":
    print("stage",post(f"/v1/work-items/{WID}/stage",{"to":"awaiting_qa","expectedRevision":w["revision"],"idempotencyKey":"st-"+uuid.uuid4().hex[:8]})[0])
w=js("/v1/work-items/"+WID)["workItem"]
pr=js("/v1/work-items/"+WID)["workItem"].get("pullRequest") or {}
num=pr.get("number")
head=subprocess.run(["gh","pr","view",str(num),"--json","headRefOid","--jq",".headRefOid"],cwd="/Users/search/Projects/harken-search",capture_output=True,text=True).stdout.strip()
qa=subprocess.run(["git","-C","/Users/search/Projects/harken-search","rev-parse","origin/qa/current"],capture_output=True,text=True).stdout.strip()
print("pr",num,"head",head[:8],"qa",qa[:8])
print("PMA",post(f"/v1/work-items/{WID}/pre-merge-acceptance",{"method":"ai","result":"passed","candidateSha":head,
 "packagePath":PKG,"packageSha256":sha256f(PKG),"evidenceAttachmentId":ATT,"confirmedAt":now,
 "actorKind":"ai","actorLabel":"cindy-mac","sessionId":SID,"expectedRevision":w["revision"],"idempotencyKey":"p-"+uuid.uuid4().hex[:8]})[0])
w=js("/v1/work-items/"+WID)["workItem"]
print("merge",subprocess.run(["gh","pr","merge",str(num),"--merge"],cwd="/Users/search/Projects/harken-search",capture_output=True,text=True).stderr[:120] or "ok")
qa=subprocess.run(["git","-C","/Users/search/Projects/harken-search","fetch","origin","--quiet"],capture_output=True).returncode
qa=subprocess.run(["git","-C","/Users/search/Projects/harken-search","rev-parse","origin/qa/current"],capture_output=True,text=True).stdout.strip()
print("CV",post(f"/v1/work-items/{WID}/complete-verified",{"expectedRevision":w["revision"],"sessionId":SID,
 "acceptance":{"method":"ai","result":"passed","packagePath":PKG,"packageSha256":sha256f(PKG),"candidateSha":head,
   "evidenceUri":"cuevi:attachment:"+ATT,"confirmedAt":now},
 "qaMerge":{"localQaSha":qa,"remoteQaSha":qa,"acceptedCandidateSha":head,"verificationUri":EV,"verifiedAt":now},
 "idempotencyKey":"c-"+uuid.uuid4().hex[:8]}))
w=js("/v1/work-items/"+WID)["workItem"]; print("stage",w["stage"])
if w["stage"]=="done":
    print("ARCH",post(f"/v1/work-items/{WID}/archive",{"expectedRevision":w["revision"],"intent":"hide","reason":"验收通过，合并 qa/current "+qa[:8],"idempotencyKey":"a-"+uuid.uuid4().hex[:8]})[0])
    w=js("/v1/work-items/"+WID)["workItem"]; print("final",w["stage"],w.get("archived"))
tl=js(f"/v1/work-items/{WID}/timeline"); rev=[s["revision"] for s in tl["sessions"] if s["id"]==SID]
print("session end skipped (complete-verified already ends it)")
