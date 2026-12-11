"""Build the Brood Warren DCDC campaign as a single offline HTML file.

Requires an activated Emscripten SDK, the production Vite build, and nlohmann/json.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", default="em++")
    parser.add_argument("--include", required=True, help="directory containing nlohmann/json.hpp")
    parser.add_argument("--output", default="build/dcdc-brood.html")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        module = Path(work) / "dcdc.js"
        sources = ("brood", "brood_recording", "brood_study", "combat", "content", "dungeon",
                   "effects", "enemies", "equipment", "movement", "projectiles", "run",
                   "simulation", "world", "connection", "browser_host")
        subprocess.run(
            [args.compiler, *["engine/src/" + part + ".cpp" for part in sources],
             "-std=c++17", "-O2", "-fexceptions", "-DDCDC_WASM", "-Iengine/include",
             "-I" + args.include, "-sSINGLE_FILE=1", "-sMODULARIZE=1", "-sEXPORT_NAME=createDcdc",
             "-sENVIRONMENT=worker", "-sALLOW_MEMORY_GROWTH=1",
             '-sEXPORTED_RUNTIME_METHODS=["cwrap"]', "--no-entry",
             "--embed-file", "data/catalogue.json@data/catalogue.json",
             "--embed-file", "data/brood-warren.json@data/brood-warren.json", "-o", str(module)],
            cwd=ROOT, check=True,
        )
        worker = module.read_text(encoding="utf-8") + r"""
createDcdc().then((module) => {
  const init = module.cwrap('dcdc_init', 'string', []);
  const recv = module.cwrap('dcdc_message', 'string', ['string']);
  const step = module.cwrap('dcdc_step', 'string', []);
  const error = init();
  if (error) throw Error(error);
  let queued = [];
  self.onmessage = ({data}) => queued.push(data);
  setInterval(() => {
    const batch = queued; queued = [];
    for (const command of batch) {
      const result = recv(command);
      if (result) self.postMessage(result);
    }
    const result = step();
    if (result) self.postMessage(result);
  }, 1000 / 60);
  self.postMessage({ready: true});
}).catch(error => self.postMessage({error: String(error)}));
"""
    dist = ROOT / "frontend/dist"
    html = (dist / "index.html").read_text(encoding="utf-8")
    def inline_script(match):
        app = (dist / match[1].lstrip("/")).read_text(encoding="utf-8")
        legacy = (dist / "brood-warren/legacy.html").read_text(encoding="utf-8")
        prelude = """
globalThis.DcdcLegacyHtml = %s;
const source = %s;
class EmbeddedSocket extends EventTarget {
  static OPEN = 1;
  readyState = 0;
  constructor() {
    super();
    const url = URL.createObjectURL(new Blob([source], {type:'application/javascript'}));
    this.worker = new Worker(url);
    URL.revokeObjectURL(url);
    this.worker.onmessage = ({data}) => {
      if (data.ready) {
        this.readyState = 1;
        this.dispatchEvent(new Event('open'));
      } else if (data.error) {
        document.querySelector('#hud').textContent = data.error;
        this.dispatchEvent(new Event('error'));
      } else this.dispatchEvent(new MessageEvent('message', {data}));
    };
  }
  send(data) { this.worker.postMessage(data); }
  close() {
    this.readyState = 3;
    this.worker.terminate();
    this.dispatchEvent(new Event('close'));
  }
}
globalThis.WebSocket = EmbeddedSocket;
""" % (json.dumps(legacy), json.dumps(worker))
        return "<script type='module'>" + (prelude + app).replace("</script", "<\\/script") + "</script>"
    html = re.sub(r'<script type="module"[^>]+src="([^"]+)"[^>]*></script>', inline_script, html)
    html = re.sub(r'<link rel="stylesheet"[^>]+href="([^"]+)"[^>]*>',
                  lambda m: "<style>" + (dist / m[1].lstrip("/")).read_text(encoding="utf-8") + "</style>", html)
    output = ROOT / args.output
    output.parent.mkdir(exist_ok=True, parents=True)
    output.write_text(html, encoding="utf-8")
    print(output)


if __name__ == "__main__":
    main()
