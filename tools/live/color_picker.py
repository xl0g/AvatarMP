#!/usr/bin/env python3
"""Colour picker for a served texture: open http://127.0.0.1:8765 while the game runs.

Each colour change sends `assets tint <texture> r g b` to the game's live console (tools/live/console.sh's
folder): the texture is recoloured and rewritten on the GPU, so what wears it changes at once.
"""
import http.server, json, os, time, urllib.parse

PREFIX = os.environ.get("AVATARMP_PREFIX", os.path.expanduser("~/Games/Heroic/Prefixes/default/Title"))
GAME = os.environ.get("AVATARMP_GAME_DIR", PREFIX + "/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP")
INBOX = GAME + "/AvatarMP/console/in"
DEFAULT = "blue/baked/characterart/gear/npc/rst/upperbody/g_rst_upperbody_02b/textures/g_rst_upperbody_02b_d.dds"

PAGE = """<!doctype html><meta charset=utf-8><title>AvatarMP texture colour</title>
<style>body{font:14px system-ui;background:#16181c;color:#ddd;margin:24px;max-width:640px}
input[type=text]{width:100%;background:#222;color:#ddd;border:1px solid #444;padding:6px;box-sizing:border-box}
input[type=color]{width:160px;height:120px;border:0;background:none;padding:0}
.row{margin:14px 0}.sw{display:inline-block;width:28px;height:28px;margin:2px;border-radius:4px;cursor:pointer}
#st{color:#888}</style>
<h3>Texture colour</h3>
<div class=row>Texture (game path)<br><input type=text id=tex value="__DEFAULT__"></div>
<div class=row><input type=color id=c value="#e62828"></div>
<div class=row id=sw></div>
<div id=st></div>
<script>
const sw=["#e62828","#2860e6","#28b450","#f0c020","#b040d0","#202020","#e8e8e8","#ff7a20","#20c8c8","#805030"];
for(const s of sw){const d=document.createElement('span');d.className='sw';d.style.background=s;d.onclick=()=>{c.value=s;send()};document.getElementById('sw').append(d)}
let busy=false,again=false;
async function send(){if(busy){again=true;return}busy=true;
 const v=c.value,r=parseInt(v.slice(1,3),16),g=parseInt(v.slice(3,5),16),b=parseInt(v.slice(5,7),16);
 const t=await fetch('/tint?'+new URLSearchParams({tex:tex.value,r,g,b})).then(x=>x.text()).catch(e=>String(e));
 st.textContent=t;busy=false;if(again){again=false;send()}}
c.addEventListener('input',send);
</script>"""

def console(lines, wait=5.0):
    os.makedirs(INBOX, exist_ok=True)
    log = GAME + "/AvatarMP/console.log"
    start = os.path.getsize(log) if os.path.exists(log) else 0
    ident = "%d-%d" % (time.time_ns(), os.getpid())
    tmp = os.path.join(INBOX, ident + ".tmp")
    with open(tmp, "w") as f:
        f.write("\n".join(lines) + "\n#done %s\n" % ident)
    os.rename(tmp, os.path.join(INBOX, ident + ".cmd"))
    end = time.time() + wait
    while time.time() < end:
        if os.path.exists(log):
            with open(log, "rb") as f:
                f.seek(start)
                out = f.read().decode("utf-8", "replace")
            if "#done " + ident in out:
                return "\n".join(l for l in out.splitlines() if "#done" not in l).strip()
        time.sleep(0.05)
    return "no answer from the game (is it running?)"

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, body, kind="text/plain"):
        data = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", kind + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        url = urllib.parse.urlparse(self.path)
        if url.path == "/tint":
            q = urllib.parse.parse_qs(url.query)
            tex = q.get("tex", [DEFAULT])[0].strip()
            if not tex or any(ch.isspace() for ch in tex):
                return self.reply("texture path: no spaces")
            r, g, b = (max(0, min(255, int(q.get(k, ["0"])[0]))) for k in "rgb")
            return self.reply(console(["assets tint %s %d %d %d" % (tex, r, g, b)]))
        self.reply(PAGE.replace("__DEFAULT__", DEFAULT), "text/html")

if __name__ == "__main__":
    print("colour picker on http://127.0.0.1:8765")
    http.server.ThreadingHTTPServer(("127.0.0.1", 8765), Handler).serve_forever()
