import hashlib, hmac, json, os, shutil, sys

secret = sys.argv[1]
root = "/tmp/ruoyi-sandbox"
pkg = os.path.join(root, "plugins", "hello")
os.makedirs(pkg, exist_ok=True)
os.makedirs(os.path.join(root, "data"), exist_ok=True)
os.makedirs(os.path.join(root, "logs"), exist_ok=True)

so_src = "/mnt/g/back/recovered/ruoyi-cpp/build-Linux/plugins/hello.so"
so_dst = os.path.join(pkg, "hello.so")
shutil.copyfile(so_src, so_dst)
os.chmod(so_dst, 0o644)

manifest = {"id":"hello","version":"1.0.0","abi_version":"1","sdk_version":"1.2",
 "schema_version":"0","requires":[],"tables":[],"shared_tables":[],"shared_tables_provide":[],
 "ops_interface":{"load":1,"start":1,"stop":1,"unload":1,"is_ready":1,"get_limits":1,"reload":1},
 "resources":{"memory_mb":512,"cpu_seconds":55,"db_pool_size":0,"table_count":0,"qps":50,"max_body_mb":8},
 "reloadable_keys":["qps"],
 "routes":[
  {"method":"GET","path":"/greet","auth":"permission","perm":"plugin:hello:use","qps":50},
  {"method":"POST","path":"/echo","auth":"permission","perm":"plugin:hello:use","qps":50},
  {"method":"GET","path":"/admin","auth":"permission","perm":"plugin:hello:admin","qps":50},
  {"method":"POST","path":"/stress","auth":"permission","perm":"plugin:hello:use","qps":50}]}

sha = hashlib.sha256(open(so_dst,'rb').read()).hexdigest()
manifest["package_integrity"] = {"version":1,"algorithm":"sha256","files":{"hello.so":sha}}

raw = json.dumps(manifest, separators=(',',':'))
open(os.path.join(pkg,"manifest.json"),"w").write(raw)
sig = hmac.new(secret.encode(), raw.encode(), hashlib.sha256).hexdigest()
open(os.path.join(pkg,"manifest.sig"),"w").write(sig + "\n")
for n in ("manifest.json","manifest.sig"):
    os.chmod(os.path.join(pkg,n), 0o644)
print("package written:", pkg)
